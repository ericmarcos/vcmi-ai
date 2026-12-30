/*
 * ModelAI.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "BattleOptions.h"
#include "ChatObservation.h"
#include "MessageBoard.h"
#include "PromptLibrary.h"
#include "ScriptedPolicy.h"
#include "Transcript.h"

#include "../AICore/CoreAdventureAI.h"
#include "../AICore/MapGrid.h"
#include "../../lib/ai/AiBudget.h"
#include "../../lib/ai/AiCatalog.h"
#include "../../lib/ai/AiConfig.h"

class HttpClient;
class HttpCancellation;

/// Adventure AI played by an AI model through a router (opponent ids such as "litellm:<model>",
/// "openai-decisions:gpt-6-luna", "openrouter-decisions:typesafe/jev-1.14").
///
/// Chat models (W6, docs/ai/PLAN-ai-opponents.md): one planning call per turn returns an ordered
/// list of actions (tool calls generated from AICore's action definitions) plus an intent and
/// notes. The actions run through ActionExecutor; a shorter re-plan call is made only when an
/// action fails, a battle is lost, a hero is lost or an enemy hero shows up. Dialogs get a small
/// call with the current intent (VCMI_AI_DIALOGS=default keeps the rule-based answers); battles
/// follow VCMI_AI_BATTLES (chat default: VCMI's battle AI; "model": one call per unit turn;
/// "close": the same, except that VCMI's battle AI plays while a battle without enemy hero is one-sided).
/// Prompts, observation templates and limits are data in config/ai/ (D10).
///
/// Decision models still use milestone B's single pick per turn (W7 replaces it).
///
/// Every call counts against the game's budget (VCMI_AI_MAX_COST_USD, shared by all model
/// players and kept in the save with the notes) and the optional per-turn cap; each call has a
/// timeout and one retry, each turn a wall-clock limit. When the budget can't pay for another
/// call, every model player switches to the scripted fallback for the rest of the game and says
/// so in the in-game chat and the results file. Calls run on AI worker threads with the game-state
/// lock released, never on the network thread (D11). Each turn's intent goes to the in-game chat
/// when no human plays, and every call and turn to a JSON lines transcript.
class DLL_EXPORT ModelAI : public AICore::CoreAdventureAI, public AiRouter::IAiResultsReporter, public AiRouter::IBattleReasoningProvider
{
	std::string opponentId;
	std::optional<AiRouter::OpponentId> id;
	std::string displayName; ///< short model name for the in-game chat
	AiRouter::AiConfig config;
	PromptLibrary prompts;
	/// Prompts with this game's rules filled in, rendered once in onGameStart
	std::string systemText;
	std::string decisionContextText;
	std::string decisionBattleContextText;
	std::string decisionDialogContextText;
	std::shared_ptr<AiRouter::GameBudget> budget;
	bool messagesOn = false; ///< VCMI_AI_MESSAGES of this game, from the save if there is one
	std::shared_ptr<MessageBoard> board; ///< chat models with messagesOn only
	std::shared_ptr<HttpCancellation> cancellation;
	/// The decision model that plays battles: the opponent itself for decision models, the second
	/// half of a composite id (D6: chat model for the turns, decision model for battles)
	std::optional<AiRouter::OpponentId> battleId;
#ifdef ENABLE_LIBCURL
	std::unique_ptr<HttpClient> http;
	AiRouter::ModelClients clients;
	AiRouter::ModelClients battleClients; ///< composites only
#endif
	double inputCostPerToken = 0; ///< from the router's model info, for estimates before a call
	bool subscription = false; ///< plans through the player's own CLI (W12): calls count against the call cap
	bool introduced = false; ///< subscription players say once which CLI and model plan their turns
	std::atomic<int64_t> rateLimitedUntilMs{0}; ///< steady-clock time until which a provider's rate limit pauses calls
	std::atomic<bool> rateLimitAnnounced{false};
	/// Whether the provider reported a rate limit recently; calls wait until it should have lifted
	bool rateLimited() const;
	std::atomic<int64_t> waitedThisTurnMs{0}; ///< time this turn spent waiting for credits; not counted against the turn limit
	/// Saves the game and holds the player until its credits or usage window are back, calling `call` again every
	/// VCMI_AI_CREDIT_RETRY_S seconds while it returns true (still out of credits). False if the game ended meanwhile.
	bool waitForCredits(const std::string & error, const std::function<bool()> & call);
	/// Saves the game as "<title> <player>"; returns the save's name, empty if it failed. Call without the game-state lock
	std::string saveGame(const std::string & title);
	/// With VCMI_AI_AT_CAP=stop: why no new turn may start, empty while the caps allow one
	std::string capReached() const;
	/// Saves the game and holds this player until the game ends, then throws. Call with the game-state lock, before the turn changes anything
	void holdAtCap(const std::string & reason);
	/// Whether this turn has used up VCMI_AI_TURN_TIMEOUT_S, not counting waits for credits
	bool turnTimeUp() const;
	ScriptedPolicy fallback;
	Transcript transcript;

	/// The turn in progress; touched only by the turn's worker thread
	struct TurnState
	{
		bool planned = false;
		bool fallback = false; ///< the scripted fallback plays the rest of this turn
		std::string fallbackReason;
		int replans = 0; ///< replies after the first one this day (results sent back, the model goes on)
		int stepsTaken = 0;
		int stepsAtReply = 0; ///< stepsTaken when the last reply arrived
		int idleReplies = 0; ///< replies that ran no action this day, those that only looked things up and the first note-only one not included
		std::deque<PlanStep> steps;
		std::optional<PlanStep> pending; ///< sent to the executor; its result comes with the next state
		int lostBattlesAtStep = 0;
		std::set<int64_t> enemyHeroesAtPlan;
		std::set<int64_t> builtTowns; ///< towns that got a building this turn (one per day)
		bool refusedByTurnCap = false; ///< the last planning call was refused by VCMI_AI_MAX_TURN_COST_USD
		std::vector<JsonNode> log; ///< steps with results, for the transcript
		int decisionsTaken = 0; ///< decision models: picks made this turn
		std::string pendingOption; ///< decision models: the option sent to the executor
		std::string pendingDescription; ///< decision models: its description
		JsonNode pendingAction; ///< decision models: the action itself
		JsonNode pendingSnapshot; ///< decision models: decisionSnapshot before it
		JsonNode rankings; ///< decision models: the Thieves' Guild rankings, read once a turn
		std::set<std::string> failedOptions; ///< decision models: options that failed this turn, and moves already made
		std::chrono::steady_clock::time_point started;
		JsonNode conversation; ///< chat models: this day's messages (system, summaries, replies, tool results)
		std::vector<std::string> openCalls; ///< chat models: ids of the last reply's tool calls, in order
		std::map<std::string, std::string> callResults; ///< chat models: tool call id -> what came of it
		size_t eventsSent = 0; ///< chat models: turnEvents already shown to the model this day
		bool ended = false; ///< chat models: the model called end_turn
		int lookups = 0; ///< chat models: queries (lookup and map queries) accepted this day, those still waiting to run included
		int lookupsRun = 0; ///< chat models: lookup calls run this day, counted like the statistics
		int mapQueriesRun = 0;
		int pathQueriesRun = 0;
		int tileQueriesRun = 0;
		bool lookupsOnly = false; ///< chat models: the last reply only looked things up, so the summary it saw is still current
		bool noteOnly = false; ///< chat models: the last reply was the day's first one with only a note, so the summary it saw is still current
		bool noteOnlyUsed = false; ///< chat models: a note-only reply already went uncounted this day
		int64_t messagesInSummary = 0; ///< id of the last message the newest summary could show
		int64_t messagesSeen = 0; ///< the same for the newest summary that the model answered
		bool entryWritten = false; ///< the turn's transcript line is written
	};
	TurnState turn;
	double turnSpentUsd = 0; ///< guarded by statsMutex (dialog and battle threads add to it)
	std::atomic<int> failedPlanStreak = 0; ///< turns in a row whose planning call failed; 3+ pauses dialog and battle calls too
	std::atomic<int> failedDecisionStreak = 0; ///< decision calls in a row that failed; 3+ lets only every 8th through
	std::atomic<int> decisionsHeldBack = 0;
	/// Whether to skip a decision call because the last ones all failed (router down)
	bool holdBackDecision();

	/// Memory shared by the turn, dialog and battle threads
	mutable std::mutex memoryMutex;
	std::string intent;
	std::string notes;
	int64_t messagesRead = 0; ///< id of the last message seen in an earlier turn; later ones are new
	std::vector<std::string> lastTurnEvents; ///< what happened in the previous turn, for its prompt
	std::vector<std::string> turnEvents; ///< what happened in this turn so far
	std::vector<JsonNode> decisionsToday; ///< decision models: this turn's picks and dialog answers with their outcome
	std::vector<JsonNode> decisionsLastTurn; ///< decision models: those of the previous turn
	std::vector<JsonNode> eventsToday; ///< decision models: decisionEvent() of what the player saw this turn
	std::vector<JsonNode> eventsSinceLastTurn; ///< decision models: the same for the time between the turns
	int lostBattles = 0;
	std::optional<Transcript::Position> savedTranscript; ///< end of the transcript in the loaded save, from its memory
	bool modelsStopped = false; ///< the game's budget is used up: fallback for the rest of the game
	std::string stopReason;

	// Statistics for the results file
	mutable std::mutex statsMutex;
	bool modelReady = false;
	std::string setupError;
	std::string lastError;
	int64_t calls = 0;
	int64_t failedCalls = 0;
	int64_t retries = 0;
	std::map<std::string, int64_t> callsByPurpose;
	int64_t modelActions = 0;
	int64_t failedModelActions = 0;
	int64_t skippedBattles = 0; ///< moves onto stronger armies the model didn't accept a battle for
	int64_t lookups = 0; ///< lookup calls run (answered, possibly with an error); budget refusals and dropped calls not included
	int64_t mapQueries = 0; ///< get_map calls run, counted like lookups
	int64_t pathQueries = 0; ///< find_path calls run, counted like lookups
	int64_t tileQueries = 0; ///< inspect_tile calls run, counted like lookups
	int64_t messageReads = 0; ///< read_messages calls run, counted like lookups
	int64_t fallbackActions = 0;
	int64_t fallbackTurns = 0;
	int64_t turns = 0;
	int64_t skippedForBudget = 0;
	int64_t skippedForTurnTime = 0;
	int64_t dialogAnswers = 0;
	int64_t battleDecisions = 0;
	int64_t battleFallbacks = 0;
	int64_t oneSidedBattleTurns = 0; ///< unit turns left to the battle AI by "close"
	int64_t decisions = 0; ///< decision-model picks on the adventure map
	int64_t lowConfidence = 0; ///< adventure picks below decisionMinConfidence (the fallback played the step)
	int64_t battleLowConfidence = 0; ///< battle picks below it (BattleAI, or the chat model in composites, played)
	int64_t chatBattleRescues = 0; ///< composites: low-confidence battle picks the chat model made instead
	std::chrono::milliseconds battleDecisionLatency{0}; ///< wall time of battle decisions, retries included
	int64_t battleDecisionCalls = 0;
	std::chrono::milliseconds adventureDecisionLatency{0};
	double confidenceSum = 0;
	int64_t confidenceCount = 0;

	/// Battle reasoning entries staged per unit turn and revealed only after the action is applied (W14)
	mutable std::mutex reasoningMutex;
	std::optional<AiRouter::BattleReasoningEntry> pendingBattleReasoning;
	std::vector<AiRouter::BattleReasoningEntry> revealedBattleReasoning;
	void stageBattleReasoning(const JsonNode & battle, const std::string & actionDesc, const std::string & reasoningText,
		std::optional<double> confidence = std::nullopt, std::vector<std::pair<std::string, double>> scores = {});
	int64_t firstDay = 0;
	int64_t lastDay = 0;
	std::map<std::string, int64_t> fallbackReasons;
	std::chrono::milliseconds totalLatency{0};
	AiRouter::Usage usage;

	/// "auto", "model" or "close"
	std::string battlesMode() const;
	bool chatReady() const;
	bool stopped() const;

	// Chat calls
	struct CallResult
	{
		bool ok = false;
		bool refusedByBudget = false;
		std::string error;
		AiRouter::ChatResponse response;
	};
	/// One chat call with one retry, budget checks, statistics and a transcript line per attempt.
	/// validate: returns an error for a reply that should be retried, empty if usable.
	CallResult callChat(const std::string & purpose, const JsonNode & messages, const JsonNode & tools, int maxTokens,
		const std::function<std::string(const AiRouter::ChatResponse &)> & validate, std::chrono::milliseconds timeout = std::chrono::milliseconds(0));
	bool budgetAllows(size_t requestChars);
	void recordCall(const AiRouter::Usage & callUsage, bool ok, std::chrono::milliseconds latency, const std::string & error, const std::string & purpose);
	/// Every model player stops calling models for the rest of the game (budget used up)
	void stopModels(const std::string & reason);

	// Chat turns
	JsonNode chooseChatAction(const JsonNode & state, const std::string & interruption);
	/// Asks for a plan (reason empty) or a re-plan; false if no usable plan came back
	/// Chat models play a day as a tool loop: the first call gets the day's summary; each later call
	/// gets the results of the previous reply's tool calls and a new summary. False if the call failed.
	bool startDay(const JsonNode & state);
	/// interruption: why the rest of the last reply's calls were not run, or empty when they all ran
	bool continueDay(const JsonNode & state, const std::string & interruption);
	/// Actions the model may still take this day
	int actionsLeft() const;
	bool askForActions(const JsonNode & state, const ChatObservation & observation, const std::string & purpose);
	int lookupsLeft() const;
	/// The result of a lookup call of the turn: the game data asked for, or why it was refused
	std::string answerLookup(const PlanStep & step);
	/// The game data a lookup query ({kind, name, town}) asks for, cut to lookupMaxChars; any thread, game-state lock released
	void appendLookupResults(JsonNode & messages, const AiRouter::ChatResponse & response, int & remainingLookups, const std::string & context, int round);
	std::string lookupText(const JsonNode & query);
	/// The scripted answer to a dwelling's "recruit" question
	static JsonNode autoRecruit(const JsonNode & question);
	/// The reply to a get_map or find_path call for the state the step runs in
	AICore::MapReply answerMapQuery(const JsonNode & state, const PlanStep & step);
	/// The observation of a state, with the message section and the recipients left when there is a board
	ChatObservation observe(const JsonNode & state);
	/// Runs a message step; returns the call's result
	std::string sendMessage(const JsonNode & state, const PlanStep & step);
	/// Notes the messages of the summary the model just answered as delivered
	void recordDelivery(const JsonNode & state);
	/// Ids of the visible monsters that attack the hero on today's part of the route of a move
	std::set<int64_t> attackersOnRoute(const JsonNode & move);
	JsonNode fallbackAction(const JsonNode & state, const std::string & reason);
	/// Why the result of the pending step calls for a re-plan, empty if it doesn't
	std::string checkPendingResult(const JsonNode & state);

	// Decision models (W7)
	const AiRouter::IDecisionClient * battleDecider() const;
	struct DecisionResult
	{
		bool ok = false;
		bool refusedByBudget = false;
		AiRouter::DecisionResponse response;
	};
	/// One decision call with one retry, budget checks, statistics and a transcript line
	DecisionResult callDecision(const std::string & purpose, const AiRouter::IDecisionClient & client, AiRouter::DecisionRequest request);
	JsonNode chooseDecisionAction(const JsonNode & state);
	/// Puts the request's options in an order set by the player, the day and the given step, if decisionShuffle is on
	void shuffleDecision(AiRouter::DecisionRequest & request, const std::string & step) const;
	/// Dialogs of a decision model: one decision, or one per creature offered at a dwelling
	JsonNode answerDecisionQuestion(const JsonNode & question);
	JsonNode decisionBattleAction(const JsonNode & battle);
	JsonNode chatBattleAction(const JsonNode & battle, const std::vector<BattleChoice> & choices);

	JsonNode systemMessage(const std::string & text) const;
	JsonNode userMessage(const std::string & text) const;
	void say(const std::string & text);
	/// Sends a line to the in-game chat, if chatMessages is on
	void showInChat(const std::string & line);
	/// Whether a human plays in this game; the prompts promise that other players do not see the intent
	bool humanPlays() const;
	void addEvent(const std::string & text);
	void saveMemory();
	/// The memory in the loaded save, null in a new game
	JsonNode savedMemory() const;
	void loadMemory();
	void writeTurnEntry();
	/// Stamps the template version, the automatic map setting and message_board on a transcript entry, saved memory or results
	void stampSettings(JsonNode & entry) const;
	/// Stamps the settings on a transcript entry and writes it
	void writeTranscript(JsonNode & entry);

protected:
	std::string aiName() const override;
	void onGameStart() override;
	JsonNode chooseAction(const JsonNode & state) override;
	void onTurnStarted() override;
	void onTurnFinished() override;
	void onTurnEnding() override;
	bool controlsDialogs() const override;
	JsonNode answerQuestion(const JsonNode & question) override;
	bool controlsBattles() const override;
	JsonNode chooseBattleAction(const JsonNode & battle) override;
	void onBattleResult(const JsonNode & summary) override;
	void interrupt() override;

public:
	explicit ModelAI(const std::string & opponentId);
	~ModelAI() override;

	JsonNode aiResults() const override;
	void commitPendingBattleReasoning() override;
	std::vector<AiRouter::BattleReasoningEntry> battleReasoningEntries() const override;
};
