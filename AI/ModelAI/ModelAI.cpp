/*
 * ModelAI.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "ModelAI.h"

#include "BattleOptions.h"
#include "DecisionOptions.h"

#include "../AICore/ActionExecutor.h"
#include "../AICore/GameReference.h"
#include "../AICore/MapGrid.h"

#include "../../lib/CPlayerState.h"
#include "../../lib/StartInfo.h"
#include "../../lib/UnlockGuard.h"
#include "../../lib/callback/CCallback.h"
#include "../../lib/filesystem/SavegamePath.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/mapping/CMapHeader.h"
#include "../../lib/pathfinder/CGPathNode.h"
#include "../../lib/pathfinder/PathfinderCache.h"

#ifdef ENABLE_LIBCURL
#include "../../lib/ai/DecisionClients.h"
#include "../../lib/ai/LiteLlmClient.h"
#include "../../lib/network/HttpClient.h"
#endif

namespace
{
/// Steps of the previous turn in a decision model's state, the latest ones
constexpr size_t MAX_LAST_TURN_STEPS = 20;

/// Adds the events a decision model can be told about
void addDecisionEvents(std::vector<JsonNode> & list, const JsonNode & events)
{
	for(const auto & event : events.Vector())
		if(JsonNode compact = decisionEvent(event); !compact.isNull())
			list.push_back(std::move(compact));
}

/// Rough tokens per character of a request, for cost estimates before a call
constexpr double TOKENS_PER_CHAR = 0.25;
/// How long a provider's rate limit on an API key (HTTP 429) pauses model calls before they are tried again
constexpr auto RATE_LIMIT_PAUSE = std::chrono::minutes(1);


std::string tileText(const JsonNode & tile)
{
	const auto & v = tile.Vector();
	if(v.size() != 3)
		return "?";
	return std::to_string(v[0].Integer()) + "," + std::to_string(v[1].Integer()) + "," + std::to_string(v[2].Integer());
}

/// One line of plain text, at most maxChars; safe to put in the in-game chat (no commands, no codes)
std::string plainLine(const std::string & text, size_t maxChars)
{
	std::string result;
	for(char c : text)
	{
		const auto u = static_cast<unsigned char>(c);
		if(c == '\n' || c == '\r' || c == '\t')
			result += ' ';
		else if(u >= 32 && c != '{' && c != '}')
			result += c;
	}
	boost::algorithm::trim(result);
	return AICore::GameReference::truncateText(result, maxChars);
}

/// The other players still in the game
std::vector<std::string> otherPlayers(const JsonNode & state)
{
	std::vector<std::string> result;
	for(const std::string list : {"enemies", "allies"})
		for(const auto & player : state["game"][list].Vector())
			result.push_back(player.String());
	return result;
}

std::string fileSafe(const std::string & text)
{
	std::string result;
	for(char c : text)
		result += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '.' ? c : '_';
	return result;
}

JsonNode toolCallsToJson(const std::vector<AiRouter::ToolCall> & toolCalls)
{
	JsonNode result;
	result.Vector();
	for(const auto & call : toolCalls)
	{
		JsonNode entry;
		entry["name"].String() = call.name;
		entry["arguments"] = call.arguments.isNull() ? JsonNode(call.rawArguments) : call.arguments;
		result.Vector().push_back(entry);
	}
	return result;
}

}

ModelAI::ModelAI(const std::string & opponentId)
	: opponentId(opponentId)
	, id(AiRouter::OpponentId::parse(opponentId))
#ifdef ENABLE_LIBCURL
	, cancellation(std::make_shared<HttpCancellation>())
#endif
{
	displayName = AiRouter::displayName(opponentId);
	if(id && id->isComposite())
	{
		// D6: the chat model plays the turns and dialogs, the decision model the battles
		auto parts = id->compositeParts();
		id = parts->first;
		battleId = parts->second;
	}
	else if(id && id->isModel() && id->kind() == AiRouter::ModelKind::DECISION)
		battleId = id;
}

ModelAI::~ModelAI()
{
	finish();
}

std::string ModelAI::aiName() const
{
	return "ModelAI";
}

std::string ModelAI::battlesMode() const
{
	if(battleId && id && id->kind() == AiRouter::ModelKind::CHAT)
		return "model"; // a composite: its decision model plays the battles
	if(id && id->isSubscription())
		return config.battles().empty() ? "auto" : config.battles(); // a CLI call per unit turn takes seconds: only on request
	if(cc && cc->getMapHeader() && cc->getMapHeader()->battleOnly)
		return "model"; // battle lab: every model opponent fights its own battle
	if(!config.battles().empty())
		return config.battles();
	return id && id->kind() == AiRouter::ModelKind::DECISION ? "model" : "auto";
}

bool ModelAI::controlsDialogs() const
{
	return true; // dwelling recruitment always, other dialogs per VCMI_AI_DIALOGS (answerQuestion)
}

bool ModelAI::controlsBattles() const
{
	return battlesMode() != "auto";
}

void ModelAI::interrupt()
{
#ifdef ENABLE_LIBCURL
	cancellation->cancel(); // abort a call in flight when the game ends
#endif
}

bool ModelAI::chatReady() const
{
	std::lock_guard lock(statsMutex);
#ifdef ENABLE_LIBCURL
	return modelReady && clients.chat != nullptr;
#else
	return false;
#endif
}

bool ModelAI::stopped() const
{
	{
		std::lock_guard lock(memoryMutex);
		if(modelsStopped)
			return true;
	}
	return budget && !budget->stoppedReason().empty();
}

// ---------------------------------------------------------------------------
// Setup and memory

void ModelAI::onGameStart()
{
	config = AiRouter::AiConfig::load();
	for(const auto & warning : config.warnings())
		logAi->warn("ModelAI: %s", warning);

	std::vector<std::string> promptProblems;
	prompts = PromptLibrary::load(promptProblems);
	for(const auto & problem : promptProblems)
		logAi->error("ModelAI: %s", problem);

	const JsonNode saved = savedMemory();
	messagesOn = saved.isNull() ? config.messages() : saved["message_board"].Integer() != 0;
	if(messagesOn != config.messages())
		logAi->info("ModelAI: messages between players stay %s, as in the save", messagesOn ? "on" : "off");

	{
		std::map<std::string, std::string> values = PromptLibrary::gameValues(describeGame(), playerID.toString());
		const std::string mode = battlesMode();
		values["battle_mode"] = mode == "model" ? "you choose each unit's action in battle"
			: mode == "close" ? "you choose each unit's action in close battles and against heroes; VCMI's battle AI fights the ones you are clearly winning"
			: "VCMI's battle AI fights your battles";
		values["decisions_per_turn"] = std::to_string(static_cast<int64_t>(prompts.limit("decisionsPerTurn", 60)));
		values["menu_steps"] = prompts.limit("decisionTwoStep", 0) > 0
			? " When several kinds of action are possible, first pick a group, then an action in it."
			: "";
		values["max_idle_replies"] = std::to_string(static_cast<int64_t>(prompts.limit("maxIdleReplies", 8)));
		values["max_actions"] = std::to_string(static_cast<int64_t>(prompts.limit("maxPlanSteps", 60)));
		values["max_lookups"] = std::to_string(static_cast<int64_t>(prompts.limit("maxLookupsPerDay", 24)));
		values["notes_max_chars"] = std::to_string(static_cast<int64_t>(prompts.limit("notesMaxChars", 800)));
		values["map_legend"] = AICore::MapSymbols::shipped().legend(AICore::otherTerrainNames());
		values["map_radius"] = std::to_string(static_cast<int64_t>(prompts.limit("mapRadius", 10)));
		values["map_merge_max"] = std::to_string(static_cast<int64_t>(prompts.limit("mapMergeMax", 31)));
		values["decision_map_max_tiles"] = std::to_string(static_cast<int64_t>(prompts.limit("decisionMapMaxTiles", 10368)));
		values["auto_maps_rule"] = prompts.autoMaps() ? "\n" + boost::algorithm::trim_copy(PromptLibrary::render(prompts.prompt("autoMapsRule"), values)) : "";
		values["decision_map_rule"] = prompts.autoMaps() ? "\n\n" + boost::algorithm::trim_copy(PromptLibrary::render(prompts.prompt("decisionMapRule"), values)) : "";
		values["message_max_chars"] = std::to_string(static_cast<int64_t>(prompts.limit("messageMaxChars", 400)));
		values["messages_rule"] = messagesOn ? "\n\n" + boost::algorithm::trim_copy(PromptLibrary::render(prompts.prompt("messagesRule"), values)) : "";
		values["rules"] = PromptLibrary::render(prompts.prompt("rules"), values);
		values["battle_rules"] = prompts.prompt("battleRules");
		systemText = PromptLibrary::render(prompts.prompt("system"), values);

		// Decision requests use event conditions and visible coordinates without map-authored text.
		for(const auto & [key, value] : PromptLibrary::gameValues(describeGame(false), playerID.toString()))
			values[key] = value;
		values["rules"] = PromptLibrary::render(prompts.prompt("rules"), values);
		decisionContextText = PromptLibrary::render(prompts.prompt("decisionContext"), values);
		decisionDialogContextText = PromptLibrary::render(prompts.prompt("decisionDialogContext"), values);
		decisionBattleContextText = PromptLibrary::render(prompts.prompt(prompts.prompt("decisionBattleContext").empty() ? "decisionContext" : "decisionBattleContext"), values);
	}

	setMinimapCells(static_cast<int>(prompts.limit("minimapCells", 24)));

	const StartInfo * startInfo = cc->getStartInfo();
	budget = AiRouter::GameBudget::forGame(AiRouter::GameBudget::keyOf(startInfo), config.maxCostUsd(), config.maxSubscriptionCalls());
	if(messagesOn && id && id->kind() == AiRouter::ModelKind::CHAT)
		board = MessageBoard::forGame(AiRouter::GameBudget::keyOf(startInfo));
	loadMemory();

	const std::string player = playerID.toString();
	std::vector<std::string> secrets = {config.routerKey(), config.anthropicKey(), config.openAiKey(), config.openRouterKey()};
	const std::string file = "ai-transcript-" + player + "-" + fileSafe(displayName) + "-" + std::to_string(startInfo ? startInfo->startTime : 0) + ".jsonl";
	if(transcript.open(config.transcriptsFolder(), file, secrets, savedTranscript))
	{
		JsonNode entry;
		entry["type"].String() = savedTranscript ? "load" : "start";
		entry["player"].String() = player;
		entry["opponent"].String() = opponentId;
		entry["day"].Integer() = cc->getCalendar().getCurrentDay();
		entry["battles"].String() = battlesMode();
		entry["dialogs"].String() = config.dialogs();
		entry["budget_cap_usd"].Float() = budget->cap();
		entry["budget_spent_usd"].Float() = budget->spent();
		entry["notes"].String() = notes;
		writeTranscript(entry);
		// a save made before this player's first turn ends needs the line count too
		runRequestAsync([this](){ saveMemory(); });
	}
	else
		logAi->warn("ModelAI: cannot write the transcript to %s", (config.transcriptsFolder() / file).string());

	logAi->info("ModelAI: player %s is %s; budget $%.2f per game (spent so far $%.4f); battles %s, dialogs %s; prompts %s; transcript %s",
		player, opponentId, budget->cap(), budget->spent(), battlesMode(), config.dialogs(), prompts.version(), transcript.path().string());

	if(!id || !id->isModel())
	{
		setupError = "'" + opponentId + "' is not a model opponent id";
		logAi->error("ModelAI: %s; the scripted fallback plays", setupError);
		return;
	}
	if(id->kind() == AiRouter::ModelKind::CHAT && (prompts.prompt("system").empty() || prompts.prompt("turn").empty()))
	{
		setupError = "the chat prompts in config/ai are missing";
		logAi->error("ModelAI: %s; the scripted fallback plays", setupError);
		return;
	}

#ifdef ENABLE_LIBCURL
	http = std::make_unique<HttpClient>();
	if(!AiRouter::ModelClients::create(*id, config, *http, clients, setupError))
	{
		logAi->error("ModelAI: %s; the scripted fallback plays", setupError);
		return;
	}

	subscription = clients.subscription;
	if(subscription)
		logAi->info("ModelAI: player %s plans through the host's own %s CLI (%s); calls count against the game's call cap of %d",
			playerID.toString(), id->cli(), id->model, budget->callCapacity());
	std::vector<AiRouter::ModelInfo> models;
	if(clients.chat)
	{
		// Confirms the router or provider serves the model, and learns its prices for estimates
		std::string error;
		if(!clients.chat->listModelInfo(models, error, std::min(config.callTimeout(), std::chrono::milliseconds(20000))))
		{
			setupError = "router check failed: " + error;
			logAi->error("ModelAI: %s; the scripted fallback plays", setupError);
			return;
		}
	}
	if(!models.empty())
	{
		auto it = std::find_if(models.begin(), models.end(), [&](const AiRouter::ModelInfo & m){ return m.model == id->model; });
		if(it == models.end())
		{
			setupError = "the router does not list model '" + id->model + "'";
			logAi->error("ModelAI: %s; the scripted fallback plays", setupError);
			return;
		}
		if(!it->available)
			logAi->warn("ModelAI: model %s is marked unavailable (%s); trying anyway", id->model, it->unavailableReason);
		inputCostPerToken = it->inputCostPerToken;
		logAi->info("ModelAI: router lists %d models; %s has a %d-token context window", models.size(), id->model, it->contextWindow);
	}
	else if(id->router == "openai-decisions" || id->router == "litellm-decisions")
		inputCostPerToken = AiRouter::OpenAiDecisionsClient::DEFAULT_INPUT_COST_PER_TOKEN;

	if(battleId && clients.chat)
	{
		std::string battleError;
		if(AiRouter::ModelClients::create(*battleId, config, *http, battleClients, battleError))
			logAi->info("ModelAI: player %s plays battles with %s", playerID.toString(), battleId->toString());
		else
			logAi->warn("ModelAI: battle model %s unavailable (%s); VCMI's battle AI plays the battles", battleId->toString(), battleError);
	}

	std::lock_guard lock(statsMutex);
	modelReady = true;
#else
	setupError = "this build has no libcurl";
	logAi->error("ModelAI: %s; the scripted fallback plays", setupError);
#endif
}

JsonNode ModelAI::savedMemory() const
{
	const PlayerState * state = cc->getPlayerState(playerID);
	return state && state->playerLocalSettings ? std::as_const(*state->playerLocalSettings)["modelAI"] : JsonNode();
}

void ModelAI::loadMemory()
{
	const JsonNode saved = savedMemory();
	if(saved.isNull())
		return;
	if(board)
		board->merge(saved["messages"]);
	std::lock_guard lock(memoryMutex);
	notes = saved["notes"].String();
	intent = saved["intent"].String();
	messagesRead = saved["messages_read"].Integer();
	for(const auto & event : saved["last_turn"].Vector())
		turnEvents.push_back(event.String());
	// onTurnStarted makes these the last turn's
	const JsonNode & decisionMemory = saved["decision"];
	decisionsToday = decisionMemory["last_turn"].Vector();
	eventsSinceLastTurn = decisionMemory["events"].Vector();
	if(saved["transcript_lines"].isNumber())
		savedTranscript = {static_cast<uint64_t>(saved["transcript_lines"].Integer()), static_cast<uint64_t>(saved["transcript_archived"].Integer())};
	const double spent = saved["budget"]["spent_usd"].Float();
	budget->restore(spent, saved["budget"]["calls"].Integer(), saved["budget"]["subscription_calls"].Integer());
	logAi->info("ModelAI: player %s restored its notes (%d characters) and the game's spend so far ($%.4f) from the save",
		playerID.toString(), notes.size(), budget->spent());
}

void ModelAI::saveMemory()
{
	const PlayerState * state = cc->getPlayerState(playerID);
	JsonNode local = state && state->playerLocalSettings ? *state->playerLocalSettings : JsonNode();
	JsonNode memory;
	{
		std::lock_guard lock(memoryMutex);
		memory["opponent"].String() = opponentId;
		stampSettings(memory);
		memory["notes"].String() = notes;
		memory["intent"].String() = intent;
		if(board)
		{
			memory["messages"] = messagesToJson(board->visibleTo(playerID.toString()));
			memory["messages_read"].Integer() = messagesRead;
		}
		memory["last_turn"].Vector();
		for(const auto & event : turnEvents)
			memory["last_turn"].Vector().emplace_back(event);
	}
	// Seen since the last state: the next turn's summary lists them, so a game loaded from this save does too
	const JsonNode pending = pendingSeenEvents();
	for(const auto & event : pending.Vector())
		memory["last_turn"].Vector().emplace_back(eventText(event));
	if(id && id->kind() == AiRouter::ModelKind::DECISION)
	{
		std::lock_guard lock(memoryMutex);
		memory["decision"]["last_turn"].Vector() = decisionsToday;
		addDecisionEvents(memory["decision"]["events"].Vector(), pending);
	}
	JsonNode spent = budget->toJson();
	memory["budget"]["spent_usd"] = spent["spent_usd"];
	memory["budget"]["calls"] = spent["calls"];
	if(!spent["subscription_calls"].isNull())
		memory["budget"]["subscription_calls"] = spent["subscription_calls"];
	// a loaded game restores the transcript to this position, so it holds no days from a discarded future
	if(transcript.isOpen())
	{
		const auto position = transcript.position();
		memory["transcript_lines"].Integer() = static_cast<int64_t>(position.lines);
		memory["transcript_archived"].Integer() = static_cast<int64_t>(position.archived);
	}
	local["modelAI"] = memory;
	cc->saveLocalState(local);
}

void ModelAI::addEvent(const std::string & text)
{
	std::lock_guard lock(memoryMutex);
	turnEvents.push_back(text);
}

void ModelAI::say(const std::string & text)
{
	showInChat("[" + plainLine(displayName, 40) + "] " + plainLine(text, static_cast<size_t>(prompts.limit("intentMaxChars", 240)) + 40));
}

void ModelAI::showInChat(const std::string & line)
{
	if(!prompts.chatMessages() || status.gameEnded())
		return;
	try
	{
		// Called with the game-state lock released (model calls); sending a request needs it
		std::shared_lock gsLock(CGameState::mutex);
		cc->sendMessage(line);
		logAi->info("ModelAI %s says: %s", playerID.toString(), line);
	}
	catch(const std::exception & e)
	{
		logAi->debug("ModelAI: chat message not sent: %s", e.what());
	}
}

bool ModelAI::humanPlays() const
{
	const auto & players = cc->getStartInfo()->playerInfos;
	return std::ranges::any_of(players, [](const auto & player){ return player.second.isControlledByHuman(); });
}

void ModelAI::stopModels(const std::string & reason)
{
	{
		std::lock_guard lock(memoryMutex);
		if(modelsStopped)
			return;
		modelsStopped = true;
		stopReason = reason;
	}
	logAi->warn("ModelAI %s: %s; the scripted fallback plays for the rest of the game", playerID.toString(), reason);
	if(budget->stopModels(reason))
		say(reason + ". Model players play with the scripted fallback for the rest of the game.");
	JsonNode entry;
	entry["type"].String() = "models_stopped";
	entry["player"].String() = playerID.toString();
	entry["reason"].String() = reason;
	writeTranscript(entry);
}

// ---------------------------------------------------------------------------
// Turns

void ModelAI::onTurnStarted()
{
	if(const std::string reason = capReached(); !reason.empty())
		holdAtCap(reason);
	turn = TurnState();
	turn.started = std::chrono::steady_clock::now();
	waitedThisTurnMs = 0;
	const int64_t day = cc->getCalendar().getCurrentDay();
	const JsonNode seen = takeSeenEvents();
	{
		std::lock_guard lock(memoryMutex);
		// events since the last turn: this player's actions and what it saw in the other players' turns
		for(const auto & event : seen.Vector())
			turnEvents.push_back(eventText(event));
		lastTurnEvents = turnEvents;
		turnEvents.clear();

		decisionsLastTurn = std::exchange(decisionsToday, {});
		if(decisionsLastTurn.size() > MAX_LAST_TURN_STEPS)
			decisionsLastTurn.erase(decisionsLastTurn.begin(), decisionsLastTurn.end() - MAX_LAST_TURN_STEPS);
		eventsToday.clear();
		if(turns > 0) // events of a loaded save are kept for the first turn
			eventsSinceLastTurn.clear();
		addDecisionEvents(eventsSinceLastTurn, seen);
	}
	std::lock_guard lock(statsMutex);
	turnSpentUsd = 0;
	++turns;
	if(firstDay == 0)
		firstDay = day;
	lastDay = day;
}

void ModelAI::onTurnEnding()
{
	{
		std::lock_guard lock(memoryMutex);
		messagesRead = std::max(messagesRead, turn.messagesSeen);
	}
	// before the turn ends, so that the line count in the memory includes the turn's line
	writeTurnEntry();
	saveMemory();
}

void ModelAI::onTurnFinished()
{
	if(!turn.entryWritten)
		writeTurnEntry();
}

void ModelAI::stampSettings(JsonNode & entry) const
{
	prompts.stampSettings(entry);
	entry["message_board"].Integer() = messagesOn ? 1 : 0;
}

void ModelAI::writeTranscript(JsonNode & entry)
{
	stampSettings(entry);
	transcript.write(entry);
}

void ModelAI::writeTurnEntry()
{
	turn.entryWritten = true;
	JsonNode entry;
	entry["type"].String() = "turn";
	entry["player"].String() = playerID.toString();
	{
		std::lock_guard lock(statsMutex);
		entry["day"].Integer() = lastDay;
		entry["spent_usd"].Float() = turnSpentUsd;
	}
	{
		std::lock_guard lock(memoryMutex);
		entry["intent"].String() = intent;
		entry["notes"].String() = notes;
	}
	entry["steps"].Vector() = turn.log;
	entry["replans"].Integer() = turn.replans;
	entry["lookups"].Integer() = turn.lookupsRun;
	entry["map_queries"].Integer() = turn.mapQueriesRun;
	entry["path_queries"].Integer() = turn.pathQueriesRun;
	entry["tile_queries"].Integer() = turn.tileQueriesRun;
	if(turn.fallback)
		entry["fallback"].String() = turn.fallbackReason;
	entry["seconds"].Float() = std::chrono::duration<double>(std::chrono::steady_clock::now() - turn.started).count();
	if(waitedThisTurnMs > 0)
		entry["waited_for_credits_seconds"].Float() = static_cast<double>(waitedThisTurnMs) / 1000;
	writeTranscript(entry);
}

JsonNode ModelAI::chooseAction(const JsonNode & state)
{
	if(id && id->kind() == AiRouter::ModelKind::DECISION)
		return chooseDecisionAction(state);
	return chooseChatAction(state, checkPendingResult(state));
}

JsonNode ModelAI::fallbackAction(const JsonNode & state, const std::string & reason)
{
	std::lock_guard lock(statsMutex);
	if(!turn.fallback)
	{
		turn.fallback = true;
		turn.fallbackReason = reason;
		++fallbackTurns;
		++fallbackReasons[reason];
	}
	++fallbackActions;
	return fallback.chooseAction(state);
}

std::string ModelAI::checkPendingResult(const JsonNode & state)
{
	// What the player saw since the last state follows the pending step in the day's events ("Since your last reply")
	auto finishStep = [&]()
	{
		for(const auto & event : state["events"].Vector())
		{
			const std::string text = eventText(event);
			addEvent(text);
			if(turn.pending && event["type"].String() == "message")
				turn.callResults[turn.pending->callId] += "\n" + text;
		}
		turn.pending.reset();
	};
	if(!turn.pending)
	{
		finishStep();
		return {};
	}
	const PlanStep step = *turn.pending;

	const JsonNode & result = state["last_result"];
	JsonNode entry = result;
	entry["step"].String() = step.label;
	turn.log.push_back(std::move(entry));

	if(!result["ok"].Bool())
	{
		{
			std::lock_guard lock(statsMutex);
			++failedModelActions;
		}
		turn.callResults[step.callId] = "failed: " + result["error"].String();
		const std::string what = step.label + " failed: " + result["error"].String();
		addEvent(what);
		finishStep();
		return what;
	}
	std::string done = "done";
	if(!result["arrived"].isNull() && !result["arrived"].Bool())
		done += "; the hero stopped on the way (out of movement points) and is not there yet";
	if(!result["amount"].isNull())
		done += "; amount " + std::to_string(result["amount"].Integer());
	if(!result["hero_alive"].isNull() && !result["hero_alive"].Bool())
		done += "; the hero was lost";
	if(step.tool == "cast_adventure_spell")
	{
		if(result["mana"].isNumber())
			done += " at " + result["pos"].toCompactString() + " with " + std::to_string(result["mana"].Integer())
				+ " mana and " + std::to_string(result["movement"].Integer()) + " movement left";
		if(!result["view"].isNull())
			done += ". Revealed positions by type and owner: " + result["view"]["objects"].toCompactString();
	}
	for(const std::string key : {"into", "sold", "bought", "cost", "creature", "moved", "to_slot", "to_backpack", "found_grail", "stacks_moved", "artifacts_moved"})
		if(!result[key].isNull())
			done += "; " + key + " " + result[key].toCompactString();
	turn.callResults[step.callId] = done;
	addEvent(step.label + (result["arrived"].isNull() || result["arrived"].Bool() ? "" : " (still on the way)"));
	finishStep();
	if(step.tool == "build")
		turn.builtTowns.insert(step.action["town"].Integer());

	if((step.tool == "move" || step.tool == "cast_adventure_spell") && !result["hero_alive"].isNull() && !result["hero_alive"].Bool())
		return "the hero was lost during: " + step.label;
	{
		std::lock_guard lock(memoryMutex);
		if(lostBattles > turn.lostBattlesAtStep)
			return "a battle was lost during: " + step.label;
	}

	// An enemy hero close to our heroes that wasn't visible when the plan was made
	const std::string me = state["player"].String();
	for(const auto & object : state["objects"].Vector())
	{
		if(object["type"].String() != "hero" || object["owner"].String() == me || object["owner"].String() == "neutral"
			|| vstd::contains(state["game"]["allies"].Vector(), object["owner"]))
			continue;
		const int64_t enemyID = object["id"].Integer();
		if(turn.enemyHeroesAtPlan.count(enemyID))
			continue;
		turn.enemyHeroesAtPlan.insert(enemyID);
		for(const auto & [heroID, reach] : object["reach"].Struct())
			if(reach["turns"].Integer() <= 1)
				return "an enemy hero (" + object["owner"].String() + ", strength " + std::to_string(object["strength"].Integer()) + ") appeared at " + tileText(object["pos"]);
	}
	return {};
}

JsonNode ModelAI::chooseChatAction(const JsonNode & state, const std::string & interruption)
{
	if(stopped())
		return fallbackAction(state, "the game's AI budget is used up");
	if(!chatReady())
		return fallbackAction(state, setupError.empty() ? "the model is not ready" : "setup: " + setupError);
	if(turn.fallback)
		return fallbackAction(state, turn.fallbackReason);
	if(turnTimeUp())
	{
		{
			std::lock_guard lock(statsMutex);
			++skippedForTurnTime;
		}
		addEvent("ran out of time for this turn; the scripted fallback finished it");
		return fallbackAction(state, "turn time limit");
	}

	if(subscription && !introduced)
	{
		introduced = true;
		say("Plans its turns through the host's own " + std::string(id->cli() == "claude" ? "Claude Code" : "Codex") + " sign-in (model "
			+ id->model + ", the host's subscription). Battles: " + (battleId ? AiRouter::displayName(battleId->toString()) : battlesMode() == "model" ? std::string("the same model")
				: battlesMode() == "close" ? std::string("the same model, and VCMI's battle AI once it is clearly winning") : std::string("VCMI's battle AI")) + ".");
	}
	if(rateLimited())
		return fallbackAction(state, "the provider reported a rate limit");

	if(!turn.planned)
	{
		// After three failed turns in a row (router down, model gone), try again only every fourth
		// turn, so a human doesn't wait through two timed-out calls every turn
		int64_t turnNumber = 0;
		{
			std::lock_guard lock(statsMutex);
			turnNumber = turns;
		}
		if(failedPlanStreak >= 3 && turnNumber % 4 != 0)
			return fallbackAction(state, "model calls paused after repeated failures");
		if(!startDay(state))
		{
			if(stopped())
				return fallbackAction(state, "the game's AI budget is used up");
			if(turn.refusedByTurnCap)
				return fallbackAction(state, "the turn's AI budget is used up");
			++failedPlanStreak;
			return fallbackAction(state, "the planning call failed");
		}
		failedPlanStreak = 0;
	}
	else if(!interruption.empty() && actionsLeft() > 0)
	{
		continueDay(state, interruption); // if it fails, the rest of the old reply goes on
		if(stopped())
			return fallbackAction(state, "the game's AI budget is used up");
	}

	const double ratio = prompts.limit("battleRatioToEngage", 1.0);
	while(!turn.steps.empty())
	{
		PlanStep step = turn.steps.front();
		turn.steps.pop_front();
		if(step.tool == "end_turn" || actionsLeft() <= 0)
		{
			turn.ended = true;
			turn.lookups -= dropSteps(turn.steps);
			break;
		}

		// Map queries run here, after the actions before them, and take no action step
		if(isMapQuery(step.tool))
		{
			const AICore::MapReply answer = answerMapQuery(state, step);
			turn.callResults[step.callId] = answer.text;
			JsonNode entry;
			entry["query"].String() = step.label;
			entry["result_chars"].Integer() = static_cast<int64_t>(answer.text.size());
			if(answer.error)
				entry["error"].Bool() = true;
			turn.log.push_back(entry);
			continue;
		}

		if(step.tool == "message" || step.tool == "read_messages")
		{
			JsonNode entry;
			if(step.tool == "message")
			{
				const std::string result = sendMessage(state, step);
				turn.callResults[step.callId] = result;
				entry["message"].String() = step.label;
				entry["result"].String() = result;
			}
			else
			{
				const std::string player = playerID.toString();
				const std::string answer = readMessagesText(board->visibleTo(player), player, step.query, static_cast<size_t>(prompts.limit("messagesReadMaxChars", 6000)));
				turn.callResults[step.callId] = answer;
				entry["query"].String() = step.label;
				entry["result_chars"].Integer() = static_cast<int64_t>(answer.size());
				std::lock_guard lock(statsMutex);
				++messageReads;
			}
			turn.log.push_back(entry);
			continue;
		}

		// One building per town per day: a second one would only be refused
		if(step.tool == "build" && turn.builtTowns.count(step.action["town"].Integer()))
		{
			JsonNode entry;
			entry["step"].String() = step.label;
			entry["skipped"].String() = "the town already built today";
			turn.log.push_back(entry);
			turn.callResults[step.callId] = "not run: the town already built today (one building per day)";
			addEvent("skipped " + step.label + ": the town already built today (one building per day)");
			continue;
		}

		// The plan decides whether to fight: a move onto a stronger army, or past a stronger monster that attacks it, needs accept_battle
		if(const std::string reason = step.tool == "move" && !step.acceptBattle ? battleSkipReason(state, step, attackersOnRoute(step.action), ratio) : ""; !reason.empty())
		{
			{
				std::lock_guard lock(statsMutex);
				++skippedBattles;
			}
			const std::string what = "skipped " + step.label + ": " + reason + " (accept_battle not set)";
			addEvent(what);
			JsonNode entry;
			entry["step"].String() = step.label;
			entry["skipped"].String() = what;
			turn.log.push_back(entry);
			turn.callResults[step.callId] = "not run: " + reason + " and accept_battle was not set";
			continue;
		}

		turn.pending = step;
		++turn.stepsTaken;
		{
			std::lock_guard lock(memoryMutex);
			turn.lostBattlesAtStep = lostBattles;
		}
		std::lock_guard lock(statsMutex);
		++modelActions;
		return step.action;
	}

	// The reply's calls all ran without end_turn: send their results and ask for more. Actions are bounded by the day's
	// actions, replies that only looked things up by the day's lookups, and one note-only reply a day is free
	if(!turn.ended && !turn.lookupsOnly && !turn.noteOnly && turn.stepsTaken == turn.stepsAtReply)
		++turn.idleReplies;
	if(!turn.ended && actionsLeft() > 0 && turn.idleReplies < static_cast<int>(prompts.limit("maxIdleReplies", 8)))
	{
		if(continueDay(state, "") && !turn.ended)
			return chooseChatAction(state, {});
	}

	// Reported in the next day's summary, as a fact
	std::vector<std::string> idle;
	for(const auto & hero : state["heroes"].Vector())
		if(hero["movement"].Integer() > 0 && !hero["in_garrison"].Bool())
			idle.push_back(hero["name"].String() + " (" + std::to_string(hero["movement"].Integer()) + " movement points)");
	if(!idle.empty())
		addEvent("the day ended with movement left: " + boost::algorithm::join(idle, ", "));

	JsonNode endTurn;
	endTurn["type"].String() = "end_turn";
	return endTurn;
}

int ModelAI::actionsLeft() const
{
	return static_cast<int>(prompts.limit("maxPlanSteps", 60)) - turn.stepsTaken;
}

ChatObservation ModelAI::observe(const JsonNode & state)
{
	ChatObservation observation = ChatObservation::build(state, prompts);
	observation.values["actions_left"] = std::to_string(actionsLeft());
	observation.values["lookups_left"] = std::to_string(lookupsLeft());
	if(!board)
		return observation;
	const std::string player = playerID.toString();
	observation.messageRecipients = board->openRecipients(player, state["day"].Integer(), otherPlayers(state));
	const auto visible = board->visibleTo(player);
	std::lock_guard lock(memoryMutex);
	observation.values["messages"] = messageSection(visible, player, messagesRead, *observation.messageRecipients, prompts) + "\n\n";
	turn.messagesInSummary = visible.empty() ? 0 : visible.back().id;
	return observation;
}

std::string ModelAI::sendMessage(const JsonNode & state, const PlanStep & step)
{
	const std::string player = playerID.toString();
	const auto maxChars = static_cast<size_t>(prompts.limit("messageMaxChars", 400));
	const auto result = board->send(player, step.query["to"].String(), step.query["text"].String(), state["day"].Integer(), otherPlayers(state), maxChars);
	if(!result.message)
		return "refused: " + result.error;
	const PlayerMessage & message = *result.message;

	JsonNode entry;
	entry["type"].String() = "message";
	entry["event"].String() = "sent";
	entry["player"].String() = player;
	entry["day"].Integer() = message.day;
	entry["id"].Integer() = message.id;
	entry["to"].String() = message.to;
	entry["text"].String() = message.text;
	entry["after_actions"].Integer() = turn.stepsTaken;
	writeTranscript(entry);

	// A save made later in this turn holds the message too
	runRequestAsync([this](){ saveMemory(); });

	// The prompt promises that nobody else sees a private message
	if(message.to == MessageBoard::ALL || !humanPlays())
		showInChat("[" + message.from + " to " + message.to + "] " + plainLine(message.text, maxChars));
	return "sent";
}

void ModelAI::recordDelivery(const JsonNode & state)
{
	const std::string player = playerID.toString();
	int64_t seenBefore = turn.messagesSeen;
	{
		std::lock_guard lock(memoryMutex);
		seenBefore = std::max(seenBefore, messagesRead);
	}
	for(const auto & message : board->visibleTo(player))
	{
		if(!isNewMessage(message, player, seenBefore) || message.id > turn.messagesInSummary)
			continue;
		JsonNode entry;
		entry["type"].String() = "message";
		entry["event"].String() = "delivered";
		entry["player"].String() = player;
		entry["day"].Integer() = state["day"].Integer();
		entry["id"].Integer() = message.id;
		entry["from"].String() = message.from;
		entry["to"].String() = message.to;
		writeTranscript(entry);
	}
	turn.messagesSeen = std::max(turn.messagesSeen, turn.messagesInSummary);
}

bool ModelAI::startDay(const JsonNode & state)
{
	const ChatObservation observation = observe(state);
	std::map<std::string, std::string> values = observation.values;
	{
		std::lock_guard lock(memoryMutex);
		// Events that arrived at the start of this turn before the first planning call belong in the day's opening summary
		lastTurnEvents.insert(lastTurnEvents.end(), turnEvents.begin(), turnEvents.end());
		turnEvents.clear();
		values["notes"] = notes.empty() ? "none yet" : notes;
		values["last_turn"] = eventList(lastTurnEvents, prompts, static_cast<size_t>(prompts.limit("maxEventLines", 25)), "nothing to report");
		turn.eventsSent = 0;
	}
	turn.conversation.Vector() = {systemMessage(systemText), userMessage(PromptLibrary::render(prompts.prompt("turn"), values))};
	return askForActions(state, observation, "plan");
}

bool ModelAI::continueDay(const JsonNode & state, const std::string & interruption)
{
	// After a reply that only looked things up or wrote notes, the game is as the last summary shows it: no new summary
	const bool unchanged = !needsNewSummary(turn.lookupsOnly, turn.noteOnly, interruption);
	if(!unchanged)
		++turn.replans;
	// Every call of the last reply gets a result; calls not run yet are dropped
	for(const auto & callId : turn.openCalls)
	{
		JsonNode message;
		message["role"].String() = "tool";
		message["tool_call_id"].String() = callId;
		message["content"].String() = callResult(turn.callResults, callId, interruption);
		turn.conversation.Vector().push_back(message);
	}
	turn.openCalls.clear();
	turn.callResults.clear();
	turn.lookups -= dropSteps(turn.steps);

	const int64_t messagesShown = turn.messagesInSummary;
	const ChatObservation observation = observe(state);
	if(unchanged)
	{
		turn.messagesInSummary = messagesShown;
		return askForActions(state, observation, turn.lookupsOnly ? "lookup" : "note");
	}
	std::map<std::string, std::string> values = observation.values;
	{
		std::lock_guard lock(memoryMutex);
		const std::vector<std::string> newEvents(turnEvents.begin() + static_cast<std::ptrdiff_t>(std::min(turn.eventsSent, turnEvents.size())), turnEvents.end());
		turn.eventsSent = turnEvents.size();
		values["events"] = eventList(newEvents, prompts, static_cast<size_t>(prompts.limit("maxEventLines", 25)), "nothing else");
		// The day's first summary, which holds the notes, is shortened in later calls
		values["notes"] = notes.empty() ? "none yet" : notes;
	}
	values["interruption"] = interruption.empty() ? "" : "Your remaining calls were not run: " + interruption + "\n\n";
	turn.conversation.Vector().push_back(userMessage(PromptLibrary::render(prompts.prompt("continue"), values)));
	return askForActions(state, observation, "continue");
}

bool ModelAI::askForActions(const JsonNode & state, const ChatObservation & observation, const std::string & purpose)
{
	const JsonNode tools = buildPlanTools(prompts, board != nullptr);
	const int maxTokens = static_cast<int>(prompts.limit(purpose == "plan" ? "planMaxTokens" : "replanMaxTokens", 1500));

	CallResult result = callChat(purpose, compactConversation(turn.conversation), tools, maxTokens, [](const AiRouter::ChatResponse & response) -> std::string
	{
		return response.toolCalls.empty() ? "the model called no tool" : "";
	});
	turn.refusedByTurnCap = result.refusedByBudget && !stopped();
	turn.planned = true;
	if(!result.ok)
		return false;
	if(board)
		recordDelivery(state);

	// The reply as the model sent it, with an id on every call so each result can answer it
	JsonNode assistant = result.response.message;
	assistant["role"].String() = "assistant";
	assistant["tool_calls"].Vector().clear();
	std::vector<AiRouter::ToolCall> calls = result.response.toolCalls;
	for(size_t i = 0; i < calls.size(); ++i)
	{
		if(calls[i].id.empty())
			calls[i].id = "call_" + std::to_string(turn.conversation.Vector().size()) + "_" + std::to_string(i);
		JsonNode call;
		call["id"].String() = calls[i].id;
		call["type"].String() = "function";
		call["function"]["name"].String() = calls[i].name;
		call["function"]["arguments"].String() = calls[i].rawArguments.empty() ? calls[i].arguments.toCompactString() : calls[i].rawArguments;
		assistant["tool_calls"].Vector().push_back(call);
	}
	turn.conversation.Vector().push_back(assistant);

	const int maxQueries = static_cast<int>(prompts.limit("maxLookupsPerDay", 24));
	AcceptedReply reply = acceptReply(calls, observation, turn.lookups, maxQueries);
	turn.openCalls = reply.openCalls;
	turn.callResults = reply.results;
	JsonNode lookupLog;
	lookupLog.Vector();
	for(const auto & step : reply.lookups)
	{
		const std::string answer = answerLookup(step);
		turn.callResults[step.callId] = answer;
		JsonNode lookup;
		lookup["call"].String() = step.label;
		lookup["result_chars"].Integer() = static_cast<int64_t>(answer.size());
		if(answer.starts_with("refused:"))
			lookup["error"].Bool() = true;
		lookupLog.Vector().push_back(lookup);
	}
	JsonNode rejected;
	rejected.Vector();
	for(const auto & text : reply.rejected)
		rejected.Vector().emplace_back(text);
	for(const auto & call : calls)
		if(auto result = reply.results.find(call.id); result != reply.results.end() && result->second == "refused: no lookups left today")
		{
			JsonNode refused;
			refused["call"].String() = call.name;
			refused["result_chars"].Integer() = static_cast<int64_t>(result->second.size());
			refused["error"].Bool() = true;
			lookupLog.Vector().push_back(refused);
		}
	const std::string newIntent = reply.note ? reply.note->intent : "";
	const std::string newNotes = reply.note ? reply.note->notes : "";
	const std::deque<PlanStep> & steps = reply.steps;

	// Models that send one call per reply often start the day with a note alone, so the first such reply is not an idle one
	turn.lookupsOnly = reply.queriesOnly;
	turn.noteOnly = steps.empty() && !turn.lookupsOnly && reply.note && !turn.noteOnlyUsed;
	if(turn.noteOnly)
		turn.noteOnlyUsed = true;

	turn.steps = steps;
	turn.stepsAtReply = turn.stepsTaken;
	for(auto enemy : observation.visibleEnemyHeroes)
		turn.enemyHeroesAtPlan.insert(enemy);

	const auto maxNotes = static_cast<size_t>(prompts.limit("notesMaxChars", 800));
	const auto maxIntent = static_cast<size_t>(prompts.limit("intentMaxChars", 240));
	std::string announced;
	{
		std::lock_guard lock(memoryMutex);
		if(!newIntent.empty())
			intent = plainLine(newIntent, maxIntent);
		if(!newNotes.empty())
		{
			auto [kept, result] = keptNotes(newNotes, maxNotes);
			notes = kept;
			turn.callResults[reply.note->callId] = result;
		}
		announced = intent;
	}

	JsonNode entry;
	entry["type"].String() = "plan";
	entry["purpose"].String() = purpose;
	entry["player"].String() = playerID.toString();
	entry["day"].Integer() = state["day"].Integer();
	entry["intent"].String() = newIntent;
	entry["steps"].Vector();
	for(const auto & step : steps)
		entry["steps"].Vector().emplace_back(step.label);
	entry["rejected_calls"] = rejected;
	if(!lookupLog.Vector().empty())
		entry["lookups"] = lookupLog;
	writeTranscript(entry);

	if(purpose == "plan" && !newIntent.empty() && !humanPlays())
		say("Day " + std::to_string(state["day"].Integer()) + ": " + announced);
	return true;
}

int ModelAI::lookupsLeft() const
{
	return std::max(0, static_cast<int>(prompts.limit("maxLookupsPerDay", 24)) - turn.lookups);
}

std::set<int64_t> ModelAI::attackersOnRoute(const JsonNode & move)
{
	std::set<int64_t> attackers;
	std::shared_lock gsLock(CGameState::mutex);
	const auto * hero = cc->getHero(ObjectInstanceID(static_cast<int32_t>(move["hero"].Integer())));
	int3 target;
	if(!hero || hero->getOwner() != playerID || !AICore::ActionExecutor::destinationProblem(*cc, move["to"], target).empty())
		return attackers;
	CGPath path;
	if(!paths().getPathsInfo(hero)->getPath(path, target))
		return attackers;
	// Only monsters the player can see count
	for(const auto * monster : AICore::ActionExecutor::visibleAttackersToday(*cc, path))
		attackers.insert(monster->id.getNum());
	return attackers;
}

AICore::MapReply ModelAI::answerMapQuery(const JsonNode & state, const PlanStep & step)
{
	const auto maxChars = static_cast<size_t>(prompts.limit("mapMaxChars", 20000));
	AICore::MapReply reply;
	if(step.tool == "get_map")
		reply = AICore::getMap(AICore::mapRowsFromState(state), step.query, maxChars);
	else if(step.tool == "inspect_tile")
	{
		// The live map, as a right-click shows it now
		std::shared_lock gsLock(CGameState::mutex);
		const int3 size = cc->getMapSize();
		reply = AICore::inspectTiles(size.x, size.y, size.z, step.query, static_cast<size_t>(prompts.limit("inspectMaxChars", 6000)),
			[&](const int3 & tile) { return cc->isVisible(tile); },
			[&](const int3 & tile) { return describeTile(tile); });
	}
	else
	{
		// Live routes for the state the summary shows: the turn's thread releases the game state while the model thinks
		std::shared_lock gsLock(CGameState::mutex);
		const int3 size = cc->getMapSize();
		const CGHeroInstance * hero = nullptr;
		reply = AICore::findPath(size.x, size.y, size.z, step.query, maxChars,
			[&](const JsonNode & id) -> std::optional<int3>
			{
				if(id.getType() == JsonNode::JsonType::DATA_INTEGER && id.Integer() >= 0 && id.Integer() <= std::numeric_limits<int32_t>::max())
					hero = cc->getHero(ObjectInstanceID(static_cast<int32_t>(id.Integer())));
				if(!hero || hero->getOwner() != playerID)
					return std::nullopt;
				return hero->visitablePos();
			},
			[&](const int3 & tile) { return cc->isVisible(tile); },
			[&, routes = std::shared_ptr<AICore::HeroRoutes>(), heroPaths = std::shared_ptr<const CPathsInfo>()](const int3 & tile) mutable
			{
				if(!routes)
				{
					heroPaths = paths().getPathsInfo(hero);
					routes = std::make_shared<AICore::HeroRoutes>(*cc, hero, *heroPaths);
				}
				return routes->to(tile);
			},
			[&](const std::vector<AICore::RouteStep> & route) { return routeBattles(route); });
	}
	++(step.tool == "get_map" ? turn.mapQueriesRun : step.tool == "find_path" ? turn.pathQueriesRun : turn.tileQueriesRun);
	std::lock_guard lock(statsMutex);
	++(step.tool == "get_map" ? mapQueries : step.tool == "find_path" ? pathQueries : tileQueries);
	return reply;
}

std::string ModelAI::answerLookup(const PlanStep & step)
{
	++turn.lookupsRun;
	return lookupText(step.query);
}

std::string ModelAI::lookupText(const JsonNode & query)
{
	{
		std::lock_guard lock(statsMutex);
		++lookups;
	}
	std::string answer;
	if(query["kind"].String() == "thieves_guild")
	{
		std::shared_lock gsLock(CGameState::mutex);
		answer = thievesGuildText(describeThievesGuild());
	}
	else
	{
		// The turn's thread releases the game state while the model thinks
		std::shared_lock gsLock(CGameState::mutex);
		const CGTownInstance * town = nullptr;
		if(!query["town"].isNull())
		{
			town = cc->getTown(ObjectInstanceID(static_cast<int32_t>(query["town"].Integer())));
			if(!town || town->getOwner() != playerID)
				return "refused: #" + std::to_string(query["town"].Integer()) + " is not one of your towns";
		}
		answer = AICore::GameReference::lookup(query["kind"].String(), query["name"].String(), town);
	}
	const auto maxChars = static_cast<size_t>(prompts.limit("lookupMaxChars", 1500));
	return AICore::GameReference::truncateText(answer, maxChars);
}

JsonNode ModelAI::systemMessage(const std::string & text) const
{
	JsonNode message;
	message["role"].String() = "system";
	message["content"].String() = text;
	return message;
}

JsonNode ModelAI::userMessage(const std::string & text) const
{
	JsonNode message;
	message["role"].String() = "user";
	message["content"].String() = text;
	return message;
}

// ---------------------------------------------------------------------------
// Calls

bool ModelAI::rateLimited() const
{
	const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	return now < rateLimitedUntilMs;
}

bool ModelAI::turnTimeUp() const
{
	const auto limit = config.turnTimeout();
	return limit.count() > 0 && std::chrono::steady_clock::now() - turn.started - std::chrono::milliseconds(waitedThisTurnMs.load()) > limit;
}

std::string ModelAI::saveGame(const std::string & title)
{
	try
	{
		std::shared_lock gsLock(CGameState::mutex);
		const std::string name = SavegamePath::getPath(*cc->getStartInfo(), *cc->getMapHeader(), title + " " + playerID.toString());
		cc->save(name, false);
		return name;
	}
	catch(const std::exception & e)
	{
		logAi->error("ModelAI %s: could not save the game: %s", playerID.toString(), e.what());
		return {};
	}
}

std::string ModelAI::capReached() const
{
	{
		std::lock_guard lock(statsMutex);
		if(!modelReady || !config.stopsAtCap())
			return {};
	}
	if(subscription)
		return budget->allowsSubscriptionCall() ? "" : "The subscription call cap for this game is used up";
	return budget->allows(0) ? "" : "The AI budget for this game is used up";
}

void ModelAI::holdAtCap(const std::string & reason)
{
	const int64_t day = cc->getCalendar().getCurrentDay();
	saveMemory();
	auto unlock = vstd::makeUnlockSharedGuard(CGameState::mutex);
	const std::string saveName = saveGame("AI cap reached");
	logAi->warn("ModelAI %s: %s; the game is held, saved as '%s'", playerID.toString(), reason, saveName);
	say(reason + ". The game stops here" + (saveName.empty() ? std::string() : ", saved as \"" + saveName + "\"") + ". Load it with a higher cap to go on.");

	JsonNode entry;
	entry["type"].String() = "cap_reached";
	entry["player"].String() = playerID.toString();
	entry["day"].Integer() = day;
	entry["reason"].String() = reason;
	entry["save"].String() = saveName;
	entry["spent_usd"].Float() = budget->spent();
	entry["subscription_calls"].Integer() = budget->subscriptionCallsMade();
	writeTranscript(entry);

	while(!status.gameEnded())
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
	throw std::runtime_error("held at the cap");
}

bool ModelAI::waitForCredits(const std::string & error, const std::function<bool()> & call)
{
	const auto started = std::chrono::steady_clock::now();
	const auto retry = std::max(config.creditRetry(), std::chrono::milliseconds(1000));
	const int64_t retryMinutes = std::chrono::duration_cast<std::chrono::minutes>(retry).count();
	const std::string every = retryMinutes > 0 ? std::to_string(retryMinutes) + " minutes" : std::to_string(retry.count() / 1000) + " seconds";

	const std::string saveName = saveGame("AI out of credits");
	logAi->warn("ModelAI %s: out of credits (%s); saved as '%s', calling again every %s", playerID.toString(), error, saveName, every);
	const std::string who = subscription ? "The host's " + std::string(id && id->cli() == "codex" ? "Codex" : "Claude Code") + " sign-in is out of credits or past its usage limit"
		: std::string("The AI provider reports that the account's credits are used up");
	say(who + ". The game " + (saveName.empty() ? std::string("") : "is saved as \"" + saveName + "\" and ") + "waits for this player, calling again every " + every + ".");

	JsonNode entry;
	entry["type"].String() = "credits_wait";
	entry["player"].String() = playerID.toString();
	entry["error"].String() = error;
	entry["save"].String() = saveName;
	writeTranscript(entry);

	int64_t attempts = 0;
	bool ended = false;
	do
	{
		const auto until = std::chrono::steady_clock::now() + retry;
		while(std::chrono::steady_clock::now() < until && !status.gameEnded()
#ifdef ENABLE_LIBCURL
			&& !cancellation->isCancelled()
#endif
		)
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
		ended = status.gameEnded();
#ifdef ENABLE_LIBCURL
		ended |= cancellation->isCancelled();
#endif
		if(ended)
			break;
		++attempts;
	}
	while(call());

	const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
	waitedThisTurnMs += waited.count();
	JsonNode back;
	back["type"].String() = "credits_back";
	back["player"].String() = playerID.toString();
	back["waited_seconds"].Float() = static_cast<double>(waited.count()) / 1000;
	back["calls"].Integer() = attempts;
	back["game_ended"].Bool() = ended;
	writeTranscript(back);
	if(ended)
		return false;
	logAi->info("ModelAI %s: credits are back after %d s", playerID.toString(), waited.count() / 1000);
	say("Credits are back after " + std::to_string(waited.count() / 60000) + " minutes; this player goes on.");
	return true;
}

bool ModelAI::budgetAllows(size_t requestChars)
{
	const bool stopsAtCap = config.stopsAtCap(); // then the caps are checked between turns
	if(subscription)
	{
		if(stopsAtCap || budget->allowsSubscriptionCall())
			return true;
		stopModels("The subscription call cap for this game is used up");
		return false;
	}
	const double estimate = static_cast<double>(requestChars) * TOKENS_PER_CHAR * inputCostPerToken;
	if(!stopsAtCap && !budget->allows(estimate))
	{
		// no amounts: the chat reaches guests too, and only the host sees the spend (W11)
		stopModels("The AI budget for this game is used up");
		return false;
	}
	const double turnCap = config.maxTurnCostUsd();
	std::lock_guard lock(statsMutex);
	return turnCap <= 0 || turnSpentUsd + estimate <= turnCap;
}

void ModelAI::recordCall(const AiRouter::Usage & callUsage, bool ok, std::chrono::milliseconds latency, const std::string & error, const std::string & purpose)
{
	budget->record(playerID.toString(), callUsage, latency, ok, subscription);
	std::lock_guard lock(statsMutex);
	turnSpentUsd += callUsage.costUsd;
	++calls;
	++callsByPurpose[purpose];
	usage += callUsage;
	totalLatency += latency;
	if(!ok)
	{
		++failedCalls;
		lastError = error;
	}
}

ModelAI::CallResult ModelAI::callChat(const std::string & purpose, const JsonNode & messages, const JsonNode & tools, int maxTokens,
	const std::function<std::string(const AiRouter::ChatResponse &)> & validate, std::chrono::milliseconds timeout)
{
	CallResult result;
#ifdef ENABLE_LIBCURL
	for(int attempt = 0; attempt < 2; ++attempt)
	{
		if(status.gameEnded())
		{
			result.error = "the game ended";
			break;
		}
		if(attempt > 0)
		{
			std::lock_guard lock(statsMutex);
			++retries;
		}

		AiRouter::ChatRequest request;
		request.model = clients.model;
		request.messages = messages;
		request.tools = tools;
		request.toolChoice = tools.isNull() ? "" : "required";
		request.maxTokens = maxTokens;
		request.effort = config.reasoningEffort();
		request.timeout = timeout.count() > 0 ? timeout : AiRouter::callTimeoutFor(config, *id);
		request.cancellation = cancellation;

		if(!budgetAllows(messages.toCompactString().size() + tools.toCompactString().size()))
		{
			std::lock_guard lock(statsMutex);
			++skippedForBudget;
			result.refusedByBudget = true;
			result.error = "budget";
			return result;
		}

		AiRouter::ChatResponse response = clients.chat->chat(request);
		if(response.outOfCredits && !waitForCredits(response.error, [&](){ response = clients.chat->chat(request); return response.outOfCredits; }))
		{
			result.error = "the game ended";
			return result;
		}
		const std::string error = response.ok ? validate(response) : response.error;
		recordCall(response.usage, error.empty(), response.latency, error, purpose);

		JsonNode entry;
		entry["type"].String() = "call";
		entry["purpose"].String() = purpose;
		entry["attempt"].Integer() = attempt;
		entry["player"].String() = playerID.toString();
		entry["model"].String() = clients.model;
		entry["effort"].String() = config.reasoningEffort().empty() ? "default" : config.reasoningEffort();
		entry["prompt"] = messages.Vector().empty() ? JsonNode() : messages.Vector().back()["content"];
		entry["tools"].Vector();
		for(const auto & tool : tools.Vector())
			entry["tools"].Vector().push_back(tool["function"]["name"]);
		entry["reply"] = response.message;
		entry["tool_calls"] = toolCallsToJson(response.toolCalls);
		entry["ok"].Bool() = error.empty();
		if(!error.empty())
			entry["error"].String() = error;
		entry["http_status"].Integer() = response.httpStatus;
		entry["latency_ms"].Integer() = response.latency.count();
		entry["usage"] = response.usage.toJson();
		writeTranscript(entry);

		result.response = response;
		if(error.empty())
		{
			result.ok = true;
			result.error.clear();
			return result;
		}
		result.error = error;
		logAi->warn("ModelAI %s: %s call failed: %s", playerID.toString(), purpose, error);
		if(response.rateLimited)
		{
			// a provider's rate limit lifts within minutes: no retry; the fallback plays meanwhile
			const auto now = std::chrono::steady_clock::now().time_since_epoch();
			rateLimitedUntilMs = std::chrono::duration_cast<std::chrono::milliseconds>(now + RATE_LIMIT_PAUSE).count();
			if(!rateLimitAnnounced.exchange(true))
				say("The AI provider reports a rate limit; the scripted fallback plays meanwhile (asked again after a minute).");
			break;
		}
		// HTTP 4xx (bad request, auth) won't get better on a retry; transport errors, 5xx and bad replies might
		if((response.httpStatus >= 400 && response.httpStatus < 500) || status.gameEnded())
			break;
	}
#else
	result.error = "this build has no libcurl";
#endif
	return result;
}

// ---------------------------------------------------------------------------
// Dialogs

JsonNode ModelAI::autoRecruit(const JsonNode & question)
{
	// The scripted answer at a visited dwelling: recruit what can be afforded, most expensive creatures first
	std::vector<const JsonNode *> offers;
	for(const auto & offer : question["offers"].Vector())
		if(offer["available"].Integer() > 0)
			offers.push_back(&offer);
	std::sort(offers.begin(), offers.end(), [](const JsonNode * a, const JsonNode * b){ return (*a)["cost"]["gold"].Integer() > (*b)["cost"]["gold"].Integer(); });
	JsonNode reply;
	reply["value"].Integer() = 0;
	reply["recruit"].Vector();
	for(const auto * offer : offers)
	{
		JsonNode order;
		order["creature"].Integer() = (*offer)["creature_id"].Integer();
		order["amount"].Integer() = (*offer)["available"].Integer();
		reply["recruit"].Vector().push_back(order);
	}
	return reply;
}

JsonNode ModelAI::answerQuestion(const JsonNode & question)
{
	const std::string kind = question["kind"].String();
	const bool recruit = kind == "recruit";
	const auto & choices = question["choices"].Vector();
	bool anyOffer = false;
	for(const auto & offer : question["offers"].Vector())
		anyOffer = anyOffer || offer["available"].Integer() > 0;
	const bool asked = recruit ? anyOffer : choices.size() >= 2 && kind != "teleport";
	if(asked && config.dialogs() != "default" && id && id->kind() == AiRouter::ModelKind::DECISION)
		return answerDecisionQuestion(question);
	if(config.dialogs() == "default" || !asked || !chatReady() || stopped() || failedPlanStreak >= 3 || rateLimited())
		return recruit ? autoRecruit(question) : JsonNode();

	const DialogPrompt dialog = dialogPrompt(question, prompts);
	std::map<std::string, std::string> v = dialog.values;
	{
		std::lock_guard lock(statsMutex);
		v["day"] = std::to_string(lastDay);
	}
	{
		std::lock_guard lock(memoryMutex);
		v["intent"] = intent.empty() ? "none yet" : intent;
		v["notes"] = notes.empty() ? "none yet" : notes;
	}
	const int maxLookups = static_cast<int>(prompts.limit("dialogLookups", 2));
	int remainingLookups = maxLookups;
	v["lookup"] = maxLookups > 0 ? " You may call lookup first for the game's data on something named here." : "";
	JsonNode messages;
	messages.Vector() = {systemMessage(systemText), userMessage(PromptLibrary::render(prompts.prompt("dialog"), v))};

	auto valid = [&](const AiRouter::ChatResponse & response, bool lookupsAllowed) -> std::string
	{
		if(response.toolCalls.empty())
			return "the model called no tool";
		for(const auto & call : response.toolCalls)
		{
			if(!call.arguments.isStruct())
				return "tool arguments must be an object";
			if(call.name == "lookup" && lookupsAllowed)
				continue;
			if(call.name != dialog.toolName)
				return "the model called " + call.name + " instead of " + dialog.toolName;
			if(recruit)
			{
				for(const auto & [name, amount] : call.arguments.Struct())
				{
					if(dialog.tool["function"]["parameters"]["properties"][name].isNull())
						return "unknown creature " + name;
					if(amount.getType() != JsonNode::JsonType::DATA_INTEGER || amount.Integer() < 0)
						return "the amount of " + name + " is not a whole number of at least 0";
				}
				return "";
			}
			for(const auto & choice : choices)
				if(call.arguments["value"].getType() == JsonNode::JsonType::DATA_INTEGER && choice["value"].Integer() == call.arguments["value"].Integer())
					return "";
			return "the answer is not one of the choices";
		}
		return "";
	};

	// Lookups first, then the answer: each reply with only lookups gets their results and the question goes on
	for(int round = 0; round <= maxLookups; ++round)
	{
		const bool lookupsAllowed = remainingLookups > 0;
		JsonNode tools;
		tools.Vector().push_back(dialog.tool);
		if(lookupsAllowed)
			tools.Vector().push_back(referenceLookupTool(prompts));
		CallResult result = callChat("dialog", messages, tools, static_cast<int>(prompts.limit("dialogMaxTokens", 300)),
			[&](const AiRouter::ChatResponse & response) { return valid(response, lookupsAllowed); });
		if(!result.ok)
			return recruit ? autoRecruit(question) : JsonNode();

		for(const auto & call : result.response.toolCalls)
		{
			if(call.name != dialog.toolName)
				continue;
			{
				std::lock_guard lock(statsMutex);
				++dialogAnswers;
			}
			JsonNode reply;
			reply["value"].Integer() = recruit ? 0 : call.arguments["value"].Integer();
			if(recruit)
			{
				const RecruitOrders orders = recruitOrders(question, call.arguments);
				reply["recruit"] = orders.orders;
				addEvent("at a dwelling, " + orders.text);
			}
			return reply;
		}

		appendLookupResults(messages, result.response, remainingLookups, "dialog", round);
	}
	return recruit ? autoRecruit(question) : JsonNode();
}

JsonNode ModelAI::answerDecisionQuestion(const JsonNode & question)
{
	const std::string kind = question["kind"].String();
	const bool recruit = kind == "recruit";
	const JsonNode byRules = recruit ? autoRecruit(question) : JsonNode();
	const AiRouter::IDecisionClient * decider = battleDecider();
	int64_t day = 0;
	{
		std::lock_guard lock(statsMutex);
		if(!modelReady)
			return byRules;
		day = lastDay;
	}
	// The options of a commander's level-up say nothing about what they do
	if(!decider || stopped() || kind == "commander_level_up")
		return byRules;
	DecisionDialog dialog = buildDecisionDialog(question);
	if(!dialog.known)
		return byRules;
	dialog.state["day"].Integer() = day;

	auto decide = [&](const std::string & text, const std::vector<AiRouter::DecisionOption> & options, const std::string & step) -> std::optional<AiRouter::DecisionOption>
	{
		AiRouter::DecisionRequest request;
		request.model = clients.model;
		request.context = decisionDialogContextText;
		request.state = dialog.state;
		request.question = text;
		request.options = options;
		request.timeout = AiRouter::callTimeoutFor(config, *id);
		request.cancellation = cancellation;
		shuffleDecision(request, "dialog:" + kind + ":" + step);
		const DecisionResult result = callDecision("dialog", *decider, request);
		if(!result.ok || result.response.confidence < prompts.limit("decisionMinConfidence", 0.0) / static_cast<double>(options.size()))
			return std::nullopt;
		for(const auto & option : options)
			if(option.value == result.response.choice)
				return option;
		return std::nullopt;
	};
	auto remember = [&](const std::string & answer)
	{
		{
			std::lock_guard lock(statsMutex);
			++dialogAnswers;
		}
		std::lock_guard lock(memoryMutex);
		decisionsToday.emplace_back(answer);
	};

	JsonNode reply;
	if(!recruit)
	{
		const auto answer = decide(dialog.question, dialog.options, question["hero_state"]["level"].isNull() ? "" : std::to_string(question["hero_state"]["level"].Integer()));
		if(!answer)
			return byRules;
		remember(dialog.question + " " + answer->description);
		reply["value"].Integer() = std::stoll(answer->value);
		return reply;
	}

	JsonNode amounts;
	for(const auto & offer : question["offers"].Vector())
	{
		// The most this offer can add after the creatures already chosen, by the limits recruitOrders applies
		const std::string name = parameterName(offer["creature"].String());
		JsonNode trial = amounts;
		trial[name] = offer["available"];
		int64_t most = 0;
		const RecruitOrders possible = recruitOrders(question, trial);
		for(const auto & order : possible.orders.Vector())
			if(order["creature"] == offer["creature_id"])
				most = order["amount"].Integer();
		if(most <= 0)
			continue;
		const auto creature = decisionKey(offer["creature"].String());
		const auto answer = decide("How many " + creature + " does the hero recruit here?", recruitChoices(offer, most), creature);
		if(!answer)
			return byRules;
		amounts[name].Integer() = std::stoll(answer->value);
		remember("at a dwelling: " + answer->description);
		dialog.state["recruited_here"][creature] = amounts[name];
	}
	reply["value"].Integer() = 0;
	reply["recruit"] = recruitOrders(question, amounts).orders;
	return reply;
}

void ModelAI::appendLookupResults(JsonNode & messages, const AiRouter::ChatResponse & response, int & remainingLookups, const std::string & context, int round)
{
	JsonNode assistant = response.message;
	assistant["role"].String() = "assistant";
	assistant["tool_calls"].Vector().clear();
	std::vector<JsonNode> answers;
	for(size_t i = 0; i < response.toolCalls.size(); ++i)
	{
		const auto & call = response.toolCalls[i];
		const std::string callId = call.id.empty() ? context + "_" + std::to_string(round) + "_" + std::to_string(i) : call.id;
		JsonNode entry;
		entry["id"].String() = callId;
		entry["type"].String() = "function";
		entry["function"]["name"].String() = call.name;
		entry["function"]["arguments"].String() = call.rawArguments.empty() ? call.arguments.toCompactString() : call.rawArguments;
		assistant["tool_calls"].Vector().push_back(entry);
		JsonNode query;
		query["kind"] = call.arguments["kind"];
		query["name"] = call.arguments["name"];
		JsonNode answer;
		answer["role"].String() = "tool";
		answer["tool_call_id"].String() = callId;
		if(!remainingLookups)
			answer["content"].String() = "refused: no lookups left for this " + context;
		else
		{
			--remainingLookups;
			const JsonNode & kind = query["kind"];
			if(!kind.isString() || kind.String() == "building" || !vstd::contains(AICore::GameReference::lookupKinds(), kind.String())
				|| !query["name"].isString() || query["name"].String().empty())
				answer["content"].String() = "refused: lookup needs a listed kind and a name";
			else
				answer["content"].String() = lookupText(query);
		}
		answers.push_back(answer);
	}
	messages.Vector().push_back(assistant);
	for(auto & answer : answers)
		messages.Vector().push_back(std::move(answer));
}

// ---------------------------------------------------------------------------
// Battles

JsonNode ModelAI::chooseBattleAction(const JsonNode & battle)
{
	JsonNode autoReply;
	autoReply["type"].String() = "auto";
	if(battlesMode() == "close" && isBattleOneSided(battle, prompts.limit("closeBattleRatio", 3.0)))
	{
		std::lock_guard lock(statsMutex);
		++oneSidedBattleTurns;
		return autoReply;
	}
	bool ready = false;
	{
		std::lock_guard lock(statsMutex);
		ready = modelReady;
	}
	const AiRouter::IDecisionClient * decider = battleDecider();
	if(!ready || stopped() || failedPlanStreak >= 3 || (!decider && !chatReady()))
	{
		std::lock_guard lock(statsMutex);
		++battleFallbacks;
		return autoReply;
	}

	if(decider)
		return decisionBattleAction(battle);
	std::vector<BattleChoice> choices = pruneBattleOptions(battle, static_cast<size_t>(prompts.limit("battleOptions", 32)));
	if(choices.empty())
	{
		std::lock_guard lock(statsMutex);
		++battleFallbacks;
		return autoReply;
	}
	if(choices.size() == 1)
		return choices.front().reply;
	return chatBattleAction(battle, choices);
}

JsonNode ModelAI::chatBattleAction(const JsonNode & battle, const std::vector<BattleChoice> & choices)
{
	JsonNode autoReply;
	autoReply["type"].String() = "auto";
	auto useBattleAI = [&]()
	{
		std::lock_guard lock(statsMutex);
		++battleFallbacks;
		return autoReply;
	};
	std::string optionText;
	JsonNode ids;
	for(const auto & choice : choices)
	{
		optionText += (optionText.empty() ? "" : "\n") + choice.id + ": " + choice.description;
		ids.Vector().emplace_back(choice.id);
	}
	std::map<std::string, std::string> v;
	v["side"] = battle["my_side"].String();
	v["units"] = describeBattleUnits(battle);
	v["abilities"] = describeBattleAbilities(battle);
	v["active"] = describeActiveUnit(battle);
	v["options"] = optionText;
	{
		std::lock_guard lock(memoryMutex);
		v["intent"] = intent.empty() ? "none yet" : intent;
	}
	const int maxLookups = static_cast<int>(prompts.limit("battleLookups", 2));
	int remainingLookups = maxLookups;
	v["lookup"] = remainingLookups > 0 ? " You may first call lookup for a creature, spell, skill or artifact." : "";
	JsonNode messages;
	messages.Vector() = {systemMessage(systemText), userMessage(PromptLibrary::render(prompts.prompt("battle"), v))};

	JsonNode tool;
	tool["type"].String() = "function";
	tool["function"]["name"].String() = "battle_action";
	tool["function"]["description"].String() = prompts.toolDescription("battle_action");
	tool["function"]["parameters"]["type"].String() = "object";
	tool["function"]["parameters"]["properties"]["option"]["type"].String() = "string";
	tool["function"]["parameters"]["properties"]["option"]["enum"] = ids;
	tool["function"]["parameters"]["required"].Vector().emplace_back("option");

	auto findChoice = [&](const AiRouter::ChatResponse & response) -> const BattleChoice *
	{
		if(response.toolCalls.size() != 1)
			return nullptr;
		const auto & call = response.toolCalls.front();
		if(call.name != "battle_action" || !call.arguments.isStruct() || !call.arguments["option"].isString())
			return nullptr;
		for(const auto & choice : choices)
			if(choice.id == call.arguments["option"].String())
				return &choice;
		return nullptr;
	};
	// a CLI call starts a process first, so it gets the timeout of the other calls
	const std::chrono::milliseconds timeout(subscription ? 0 : static_cast<int64_t>(prompts.limit("battleCallTimeoutS", 10) * 1000));
	for(int round = 0; round <= maxLookups; ++round)
	{
		JsonNode tools;
		tools.Vector().push_back(tool);
		if(remainingLookups > 0)
			tools.Vector().push_back(referenceLookupTool(prompts));
		auto valid = [&](const AiRouter::ChatResponse & response) -> std::string
		{
			if(findChoice(response))
				return {};
			if(remainingLookups > 0 && !response.toolCalls.empty() && std::all_of(response.toolCalls.begin(), response.toolCalls.end(),
				[](const auto & call){ return call.name == "lookup" && call.arguments.isStruct(); }))
				return {};
			return "choose one listed battle action or request lookups first";
		};
		CallResult result = callChat("battle", messages, tools, static_cast<int>(prompts.limit("battleMaxTokens", 300)), valid, timeout);
		if(!result.ok)
			return useBattleAI();
		if(const auto * picked = findChoice(result.response))
		{
			stageBattleReasoning(battle, picked->description, result.response.content);
			std::lock_guard lock(statsMutex);
			++battleDecisions;
			return picked->reply;
		}
		appendLookupResults(messages, result.response, remainingLookups, "battle", round);
	}
	return useBattleAI();
}

void ModelAI::stageBattleReasoning(const JsonNode & battle, const std::string & actionDesc, const std::string & reasoningText,
	std::optional<double> confidence, std::vector<std::pair<std::string, double>> scores)
{
	AiRouter::BattleReasoningEntry entry;
	entry.player = playerID.toString();
	entry.modelName = displayName;
	entry.round = static_cast<int>(battle["round"].Integer());
	const int64_t activeId = battle["active"].Integer();
	for(const auto & unit : battle["units"].Vector())
	{
		if(unit["id"].Integer() == activeId)
		{
			entry.unitCreatureKey = unit["creature"].String();
			entry.unitCount = unit["count"].Integer();
			break;
		}
	}
	entry.chosenAction = actionDesc;
	entry.reasoning = reasoningText;
	entry.confidence = confidence;
	entry.scores = std::move(scores);
	std::lock_guard lock(reasoningMutex);
	pendingBattleReasoning = std::move(entry);
}

void ModelAI::commitPendingBattleReasoning()
{
	std::lock_guard lock(reasoningMutex);
	if(pendingBattleReasoning)
	{
		revealedBattleReasoning.push_back(std::move(*pendingBattleReasoning));
		pendingBattleReasoning.reset();
	}
}

std::vector<AiRouter::BattleReasoningEntry> ModelAI::battleReasoningEntries() const
{
	std::lock_guard lock(reasoningMutex);
	return revealedBattleReasoning;
}

void ModelAI::onBattleResult(const JsonNode & summary)
{
	{
		// the battle's line comes with the seen events
		std::lock_guard lock(memoryMutex);
		if(!summary["won"].Bool())
			++lostBattles;
	}
	// battles in other players' turns write transcript lines after this player's turn ended
	runRequestAsync([this](){ saveMemory(); });
}

// ---------------------------------------------------------------------------
// Decision models (W7): single decisions over the enumerated options

const AiRouter::IDecisionClient * ModelAI::battleDecider() const
{
#ifdef ENABLE_LIBCURL
	if(!battleId)
		return nullptr;
	if(clients.decision)
		return clients.decision.get();
	return battleClients.decision.get();
#else
	return nullptr;
#endif
}

bool ModelAI::holdBackDecision()
{
	if(failedDecisionStreak < 3)
		return false;
	return ++decisionsHeldBack % 8 != 0;
}

ModelAI::DecisionResult ModelAI::callDecision(const std::string & purpose, const AiRouter::IDecisionClient & client, AiRouter::DecisionRequest request)
{
	DecisionResult result;
	// After three failed calls in a row (router down), only every eighth call is tried, so battles
	// and turns don't wait through timeouts
	if(holdBackDecision())
		return result;
	for(int attempt = 0; attempt < 2; ++attempt)
	{
		if(status.gameEnded())
			break;
		if(attempt > 0)
		{
			std::lock_guard lock(statsMutex);
			++retries;
		}
		const size_t chars = request.state.toCompactString().size() + request.context.size() + request.map.size() + request.question.size() + request.options.size() * 60;
		if(!budgetAllows(chars))
		{
			std::lock_guard lock(statsMutex);
			++skippedForBudget;
			result.refusedByBudget = true;
			return result;
		}

		AiRouter::DecisionResponse response = client.decide(request);
		if(response.outOfCredits && !waitForCredits(response.error, [&](){ response = client.decide(request); return response.outOfCredits; }))
			return result;
		bool listed = false;
		for(const auto & option : request.options)
			listed |= option.value == response.choice;
		const bool ok = response.ok && listed;
		const std::string error = response.ok && !listed ? "the model chose an option that is not listed" : response.error;
		recordCall(response.usage, ok, response.latency, error, purpose);

		JsonNode entry;
		entry["type"].String() = "decision";
		entry["purpose"].String() = purpose;
		entry["attempt"].Integer() = attempt;
		entry["player"].String() = playerID.toString();
		entry["model"].String() = request.model;
		entry["state"] = request.state;
		entry["map_chars"].Integer() = static_cast<int64_t>(request.map.size());
		entry["options"].Integer() = static_cast<int64_t>(request.options.size());
		entry["question"].String() = request.question;
		entry["menu"].Vector();
		for(const auto & option : request.options)
		{
			JsonNode offered;
			offered["value"].String() = option.value;
			offered["description"].String() = option.description;
			entry["menu"].Vector().push_back(offered);
		}
		entry["choice"].String() = response.choice;
		for(const auto & option : request.options)
			if(option.value == response.choice)
				entry["choice_description"].String() = option.description;
		entry["confidence"].Float() = response.confidence;
		entry["ok"].Bool() = ok;
		if(!error.empty())
			entry["error"].String() = error;
		if(response.refusal)
			entry["refusal"].Bool() = true;
		entry["http_status"].Integer() = response.httpStatus;
		entry["latency_ms"].Integer() = response.latency.count();
		entry["usage"] = response.usage.toJson();
		writeTranscript(entry);

		result.response = response;
		failedDecisionStreak = ok ? 0 : failedDecisionStreak + 1;
		if(ok)
		{
			result.ok = true;
			std::lock_guard lock(statsMutex);
			confidenceSum += response.confidence;
			++confidenceCount;
			return result;
		}
		logAi->warn("ModelAI %s: %s decision failed: %s", playerID.toString(), purpose, error);
		if((response.httpStatus >= 400 && response.httpStatus < 500) || status.gameEnded())
			break;
		// The same request is often refused again; with the options in another order it is usually answered
		if(response.refusal)
			std::reverse(request.options.begin(), request.options.end());
	}
	return result;
}

JsonNode ModelAI::chooseDecisionAction(const JsonNode & state)
{
	if(stopped())
		return fallbackAction(state, "the game's AI budget is used up");
	const AiRouter::IDecisionClient * decider = battleDecider();
	bool ready = false;
	{
		std::lock_guard lock(statsMutex);
		ready = modelReady;
		lastDay = state["day"].Integer();
	}
	if(!ready || !decider)
		return fallbackAction(state, setupError.empty() ? "the model is not ready" : "setup: " + setupError);
	if(turn.fallback)
		return fallbackAction(state, turn.fallbackReason);
	if(turnTimeUp())
	{
		{
			std::lock_guard lock(statsMutex);
			++skippedForTurnTime;
		}
		return fallbackAction(state, "turn time limit");
	}

	// The previous pick's result: an option that failed is not offered again this turn
	if(!turn.pendingOption.empty())
	{
		const JsonNode & result = state["last_result"];
		JsonNode entry;
		entry["step"].String() = turn.pendingOption;
		entry["ok"].Bool() = result["ok"].Bool();
		if(!result["error"].isNull())
			entry["error"] = result["error"];
		turn.log.push_back(entry);
		{
			std::lock_guard lock(memoryMutex);
			decisionsToday.emplace_back(turn.pendingDescription + actionResultText(result, turn.pendingSnapshot, decisionSnapshot(state, turn.pendingAction)));
		}
		if(!result["ok"].Bool())
		{
			turn.failedOptions.insert(turn.pendingOption);
			std::lock_guard lock(statsMutex);
			++failedModelActions;
		}
		else
		{
			// Made: repeating these the same turn would go nowhere, or back and forth between two of them
			static const std::set<std::string> ONCE = {"move", "exchange", "equip", "unequip", "transfer", "split"};
			if(ONCE.count(turn.pendingOption.substr(0, turn.pendingOption.find(':'))))
				turn.failedOptions.insert(turn.pendingOption);
		}
		turn.pendingOption.clear();
	}
	{
		std::lock_guard lock(memoryMutex);
		addDecisionEvents(eventsToday, state["events"]);
	}

	JsonNode endTurn;
	endTurn["type"].String() = "end_turn";
	const int maxDecisions = static_cast<int>(prompts.limit("decisionsPerTurn", 60));
	if(turn.decisionsTaken >= maxDecisions)
		return endTurn;

	const DecisionMenu menu = buildAdventureMenu(state, static_cast<size_t>(prompts.limit("decisionOptions", 64)), turn.failedOptions);
	if(menu.options.size() < 2)
		return endTurn; // only end_turn is left

	AiRouter::DecisionRequest request;
	request.model = clients.model;
	request.context = decisionContextText;
	if(turn.decisionsTaken == 0)
	{
		std::shared_lock gsLock(CGameState::mutex);
		turn.rankings = decisionRankings(describeThievesGuild());
	}
	auto describe = [&](const std::set<int64_t> & focus)
	{
		JsonNode result = adventureDecisionState(state, focus);
		result["steps_left_today"].Integer() = maxDecisions - turn.decisionsTaken;
		if(!turn.rankings.isNull())
			result["thieves_guild_rankings"] = turn.rankings;
		std::lock_guard lock(memoryMutex);
		result["today_done"].Vector() = decisionsToday;
		result["last_turn_done"].Vector() = decisionsLastTurn;
		result["events_today"].Vector() = eventsToday;
		result["events_since_last_turn"].Vector() = eventsSinceLastTurn;
		return result;
	};
	request.state = describe({});
	if(prompts.autoMaps())
		request.map = AICore::decisionMapText(AICore::mapRowsFromState(state), static_cast<int64_t>(prompts.limit("decisionMapMaxTiles", 10368)),
			static_cast<int>(prompts.limit("mapRadius", 10)), static_cast<int>(prompts.limit("mapMergeMax", 31)));
	request.question = "Which of these actions does the player take next today?";
	request.options = menu.options;
	request.timeout = AiRouter::callTimeoutFor(config, *id);
	request.cancellation = cancellation;

	const auto started = std::chrono::steady_clock::now();
	// Two steps: first the kind of action (a hero, or a town's building, recruiting...), then one action of that kind
	if(prompts.limit("decisionTwoStep", 0) > 0 && menu.groups.size() > 2)
	{
		AiRouter::DecisionRequest kind = request;
		kind.question = "Which kind of action does the player take next today?";
		kind.options = menu.groups;
		shuffleDecision(kind, std::to_string(turn.decisionsTaken) + ":kind");
		DecisionResult kindResult = callDecision("adventure_kind", *decider, kind);
		if(!kindResult.ok)
			return fallbackAction(state, stopped() ? "the game's AI budget is used up" : "the decision call failed");
		auto group = menu.groupOptions.find(kindResult.response.choice);
		if(group == menu.groupOptions.end())
			return endTurn; // the end_turn group
		request.question = "Which of these actions does the player take?";
		request.options = group->second;

		// The heroes and towns these actions are about keep their details, the others only a summary
		std::set<int64_t> focus;
		for(const auto & option : request.options)
		{
			const JsonNode & action = menu.actions.at(option.value);
			for(const auto * field : {"hero", "other", "town", "army", "market", "object", "target", "from", "to"})
				if(action[field].isNumber())
					focus.insert(action[field].Integer());
		}
		request.state = describe(focus);
	}
	else
	{
		// The list may leave options out; the groups cover them all
		request.state["still_possible"].Vector();
		for(const auto & group : menu.groups)
			if(group.value != "end_turn")
				request.state["still_possible"].Vector().emplace_back(group.description);
	}
	shuffleDecision(request, std::to_string(turn.decisionsTaken));
	DecisionResult result;
	if(request.options.size() == 1)
	{
		result.ok = true;
		result.response.choice = request.options.front().value;
		result.response.confidence = 1;
	}
	else
		result = callDecision("adventure", *decider, request);
	{
		std::lock_guard lock(statsMutex);
		adventureDecisionLatency += std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
	}
	if(!result.ok)
		return fallbackAction(state, stopped() ? "the game's AI budget is used up" : "the decision call failed");

	++turn.decisionsTaken;
	{
		std::lock_guard lock(statsMutex);
		++decisions;
	}
	// Unsure means less confident than decisionMinConfidence times a uniform pick (1 / options)
	const double adventureThreshold = prompts.limit("decisionMinConfidence", 0.0) / static_cast<double>(request.options.size());
	if(result.response.confidence < adventureThreshold)
	{
		// Unsure: the scripted fallback plays this step (its pick is not offered as the model's)
		{
			std::lock_guard lock(statsMutex);
			++lowConfidence;
			++fallbackActions;
		}
		return fallback.chooseAction(state);
	}

	const std::string & choice = result.response.choice;
	auto action = menu.actions.find(choice);
	if(action == menu.actions.end() || action->second["type"].String() == "end_turn")
		return endTurn;
	turn.pendingOption = choice;
	turn.pendingAction = action->second;
	turn.pendingSnapshot = decisionSnapshot(state, action->second);
	for(const auto & option : request.options)
		if(option.value == choice)
			turn.pendingDescription = option.description;
	// The facts about the place were true before the visit, so the list of steps leaves them out
	if(action->second["type"].String() == "move")
		turn.pendingDescription = turn.pendingDescription.substr(0, turn.pendingDescription.find("; "));
	std::lock_guard lock(statsMutex);
	++modelActions;
	return action->second;
}

void ModelAI::shuffleDecision(AiRouter::DecisionRequest & request, const std::string & step) const
{
	if(prompts.limit("decisionShuffle", 0) <= 0)
		return;
	int64_t day = 0;
	{
		std::lock_guard lock(statsMutex);
		day = lastDay;
	}
	shuffleOptions(request.options, playerID.toString() + ":" + std::to_string(day) + ":" + step);
}

JsonNode ModelAI::decisionBattleAction(const JsonNode & battle)
{
	JsonNode autoReply;
	autoReply["type"].String() = "auto";
	const AiRouter::IDecisionClient * decider = battleDecider();

	AiRouter::DecisionRequest request;
	request.model = battleId ? battleId->model : clients.model;
	request.context = decisionBattleContextText;
	request.state = battleDecisionState(battle);
	request.map = describeBattleField(battle);
	request.timeout = std::chrono::milliseconds(static_cast<int64_t>(prompts.limit("battleCallTimeoutS", 10) * 1000));
	request.cancellation = cancellation;

	// All options in one question while they fit; else first the kind of action, then one action of that kind
	const BattleMenu menu = buildBattleMenu(battle, static_cast<size_t>(prompts.limit("decisionBattleOptions", 64)));
	const std::string step = "battle:" + std::to_string(battle["battle_id"].Integer()) + ":" + std::to_string(battle["round"].Integer()) + ":" + std::to_string(battle["active"].Integer());
	const auto started = std::chrono::steady_clock::now();
	DecisionResult result;
	std::string chosen;
	request.options = menu.options;
	if(!menu.groups.empty())
	{
		request.options = menu.groups;
		request.question = "Which kind of action does the active unit or its hero take now?";
		shuffleDecision(request, step + ":kind");
		result = callDecision("battle_kind", *decider, request);
		if(result.ok)
			chosen = result.response.choice;
		if(const auto group = menu.groupOptions.find(chosen); group != menu.groupOptions.end())
		{
			request.options = group->second;
			chosen.clear();
		}
	}
	else if(menu.options.size() == 1)
	{
		return menu.choices.begin()->second.reply;
	}
	if(chosen.empty() && (menu.groups.empty() || result.ok))
	{
		request.question = "What does the active unit or its hero do now?";
		shuffleDecision(request, step);
		result = callDecision("battle", *decider, request);
		chosen = result.response.choice;
	}
	{
		std::lock_guard lock(statsMutex);
		battleDecisionLatency += std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
		++battleDecisionCalls;
	}
	if(!result.ok)
	{
		std::lock_guard lock(statsMutex);
		++battleFallbacks;
		return autoReply;
	}

	if(result.response.confidence < prompts.limit("decisionMinConfidence", 0.0) / static_cast<double>(request.options.size()))
	{
		{
			std::lock_guard lock(statsMutex);
			++battleLowConfidence;
		}
		// Composite profiles ask their chat model (unless it is a CLI, seconds per call); otherwise VCMI's battle AI plays this unit turn
		if(chatReady() && !subscription && !rateLimited())
		{
			{
				std::lock_guard lock(statsMutex);
				++chatBattleRescues;
			}
			return chatBattleAction(battle, pruneBattleOptions(battle, static_cast<size_t>(prompts.limit("battleOptions", 32))));
		}
		std::lock_guard lock(statsMutex);
		++battleFallbacks;
		return autoReply;
	}

	if(const auto choice = menu.choices.find(chosen); choice != menu.choices.end())
	{
		std::vector<std::pair<std::string, double>> ranked(result.response.scores.begin(), result.response.scores.end());
		std::sort(ranked.begin(), ranked.end(), [](const auto & a, const auto & b){ return a.second > b.second; });
		if(ranked.size() > 4)
			ranked.resize(4);
		stageBattleReasoning(battle, choice->second.description, "", result.response.confidence, std::move(ranked));
		std::lock_guard lock(statsMutex);
		++battleDecisions;
		return choice->second.reply;
	}
	std::lock_guard lock(statsMutex);
	++battleFallbacks;
	return autoReply;
}

// ---------------------------------------------------------------------------
// Results

JsonNode ModelAI::aiResults() const
{
	JsonNode result;
	{
		std::lock_guard lock(statsMutex);
		result["opponent"].String() = opponentId;
		result["kind"].String() = id ? AiRouter::toString(id->kind()) : "unknown";
		result["model_ready"].Bool() = modelReady;
		stampSettings(result);
		if(!setupError.empty())
			result["setup_error"].String() = setupError;
		if(!lastError.empty())
			result["last_error"].String() = lastError;
		result["turns"].Integer() = turns;
		const int64_t days = turns;
		result["calls"].Integer() = calls;
		result["calls_per_day"].Float() = days ? static_cast<double>(calls) / static_cast<double>(days) : 0.0;
		for(const auto & [purpose, count] : callsByPurpose)
			result["calls_by_purpose"][purpose].Integer() = count;
		result["failed_calls"].Integer() = failedCalls;
		result["retries"].Integer() = retries;
		result["average_latency_ms"].Integer() = calls ? totalLatency.count() / calls : 0;
		result["usage"] = usage.toJson();
		result["model_actions"].Integer() = modelActions;
		result["failed_model_actions"].Integer() = failedModelActions;
		result["skipped_battles"].Integer() = skippedBattles;
		result["lookups"].Integer() = lookups;
		result["map_queries"].Integer() = mapQueries;
		result["path_queries"].Integer() = pathQueries;
		result["tile_queries"].Integer() = tileQueries;
		if(board)
		{
			result["messages_sent"].Struct();
			for(const auto & message : board->visibleTo(playerID.toString()))
				if(message.from == playerID.toString())
					++result["messages_sent"][message.to].Integer();
			result["message_reads"].Integer() = messageReads;
		}
		result["fallback_actions"].Integer() = fallbackActions;
		result["fallback_turns"].Integer() = fallbackTurns;
		for(const auto & [reason, count] : fallbackReasons)
			result["fallback_reasons"][reason].Integer() = count;
		result["skipped_for_budget"].Integer() = skippedForBudget;
		result["skipped_for_turn_time"].Integer() = skippedForTurnTime;
		result["dialog_answers"].Integer() = dialogAnswers;
		result["battle_decisions"].Integer() = battleDecisions;
		result["battle_fallbacks"].Integer() = battleFallbacks;
		if(battlesMode() == "close")
			result["one_sided_battle_turns"].Integer() = oneSidedBattleTurns;
		// Share of steps the model chose; the rest were played by VCMI (scripted policy, BattleAI)
		if(modelActions + fallbackActions > 0)
			result["model_share"].Float() = static_cast<double>(modelActions) / static_cast<double>(modelActions + fallbackActions);
		if(battleDecisions + battleFallbacks > 0)
			result["battle_model_share"].Float() = static_cast<double>(battleDecisions) / static_cast<double>(battleDecisions + battleFallbacks);
		if(battleId)
		{
			result["battle_model"].String() = battleId->toString();
			result["battle_low_confidence"].Integer() = battleLowConfidence;
			result["battle_decision_calls"].Integer() = battleDecisionCalls;
			result["battle_decision_average_ms"].Integer() = battleDecisionCalls ? battleDecisionLatency.count() / battleDecisionCalls : 0;
			if(id && id->kind() == AiRouter::ModelKind::CHAT)
				result["chat_battle_rescues"].Integer() = chatBattleRescues;
		}
		if(id && id->kind() == AiRouter::ModelKind::DECISION)
		{
			result["decisions"].Integer() = decisions;
			result["low_confidence"].Integer() = lowConfidence;
			result["adventure_decision_average_ms"].Integer() = decisions ? adventureDecisionLatency.count() / decisions : 0;
		}
		if(confidenceCount)
			result["average_confidence"].Float() = confidenceSum / static_cast<double>(confidenceCount);
		result["battles"].String() = battlesMode() == "model" ? "model"
			: (battlesMode() == "close" ? "model in close battles, else battle AI (" : "battle AI (") + getBattleAIName() + ")";
#ifdef ENABLE_LIBCURL
		const bool hasChat = clients.chat != nullptr;
#else
		const bool hasChat = false;
#endif
		result["dialogs"].String() = config.dialogs() == "default" || !hasChat ? "default answers" : "model";
		result["transcript"].String() = transcript.path().string();
	}
	std::lock_guard lock(memoryMutex);
	if(modelsStopped)
		result["models_stopped"].String() = stopReason;
	result["notes"].String() = notes;
	return result;
}
