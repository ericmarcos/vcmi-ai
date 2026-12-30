/*
 * ChatObservation.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/json/JsonNode.h"

class PromptLibrary;

namespace AiRouter
{
struct ToolCall;
}

/// A tile a chat model may send a hero to: a listed place, an exploration tile or one of our towns
struct ChatDestination
{
	std::string tile; ///< "x,y,z"
	int64_t object = -1; ///< map object id, -1 for exploration tiles
	std::string type; ///< VCMI object type name, or "explore"
	std::string owner; ///< "neutral", "ours" or a player colour
	int64_t strength = 0; ///< army strength of what defends it, 0 if nothing
};

/// What a chat model sees of one protocol v2 "state": the sections of the turn prompt (compact
/// text, not object dumps) and the values its tools may use. Built from the state only, so it can
/// be computed with the game-state lock released, and tested without a game.
struct ChatObservation
{
	/// Template values: day, week, day_of_week, days_left, player, players, targets, resources, income, mines,
	/// markets, puzzle and rankings (each empty, or lines that start with a line break), heroes,
	/// towns, known_towns, threats, objects, frontier, actions (possibleActionsText), and auto_maps: the automatic map text with a heading and an
	/// empty line after it, or empty when limits.autoMaps is 0
	std::map<std::string, std::string> values;
	std::map<std::string, ChatDestination> destinations; ///< by tile
	std::map<int64_t, int64_t> heroStrength;
	std::map<int64_t, std::string> heroNames;
	std::set<int64_t> visibleEnemyHeroes;
	/// Who the player can still write to this turn; not set without a message board. Filled by ModelAI, not from the state
	std::optional<std::vector<std::string>> messageRecipients;

	static ChatObservation build(const JsonNode & state, const PromptLibrary & prompts);
};

/// The text of a thieves_guild lookup, from PlayerView::describeThievesGuild
std::string thievesGuildText(const JsonNode & guild);

/// One step of a plan, converted from a tool call
struct PlanStep
{
	std::string tool; ///< tool name, e.g. "move", "note", "lookup", "get_map", "inspect_tile", "message", "end_turn"
	std::string callId; ///< id of the tool call, to send its result back
	JsonNode action; ///< ActionExecutor action; null for "note", "message" and the queries
	bool acceptBattle = false;
	std::string intent; ///< "note" only
	std::string notes; ///< "note" only
	JsonNode query; ///< "lookup": kind, name, and town for a building; map queries: the arguments as sent; "message": to, text; "read_messages": player, from_day, to_day
	std::string error; ///< not empty if the call could not be converted
	std::string label; ///< one line for transcripts and prompts
};

/// The actions possible now and the values their parameters can take: {"build": {"town": [3], "building": [11]}, ...}.
/// Parameters that take any value (tiles, counts, directions, free slots) are left out, and so is end_turn, which is always possible.
JsonNode possibleActions(const JsonNode & state);
/// possibleActions as lines of a summary
std::string possibleActionsText(const JsonNode & actions);

/// The tools of a planning call: "note", the queries, with messages also "message" and "read_messages", and one per action of
/// AICore::ActionExecutor::definitions(). They stay the same for a whole game, because they come first in a provider's
/// prompt cache: a change would make every token after them uncached. What is possible now goes into the summary.
JsonNode buildPlanTools(const PromptLibrary & prompts, bool messages);

/// Converts a tool call of a planning reply into a plan step (never throws; errors in .error)
PlanStep toPlanStep(const AiRouter::ToolCall & call, const ChatObservation & observation);

/// A planning reply sorted before any of its calls runs
struct AcceptedReply
{
	std::vector<std::string> openCalls; ///< ids of the calls read, in order, up to end_turn
	std::deque<PlanStep> steps; ///< actions, messages and queued queries in call order, up to end_turn
	std::vector<PlanStep> lookups; ///< lookup calls, answered at once
	std::map<std::string, std::string> results; ///< call id -> result of the calls answered without running (note, refusals)
	std::vector<std::string> rejected; ///< "name: error" of the calls that could not be converted
	std::optional<PlanStep> note;
	bool queriesOnly = false; ///< the reply made lookups or queued queries and nothing else that runs
};

/// Map queries: get_map, find_path and inspect_tile, which run in their place among a reply's actions
bool isMapQuery(const std::string & tool);
/// Queries that run in their place among a reply's actions: the map queries and read_messages
bool isQueuedQuery(const std::string & tool);

/// Sorts a reply's calls. lookup and each queued query take one of the day's queries (queriesUsed out of
/// maxQueries) when accepted; once none is left they are refused.
AcceptedReply acceptReply(const std::vector<AiRouter::ToolCall> & calls, const ChatObservation & observation, int & queriesUsed, int maxQueries);

/// The notes kept from a note call, cut to maxChars, and the call's result: "noted", or how much was cut
std::pair<std::string, std::string> keptNotes(const std::string & notes, size_t maxChars);

/// Whether the call after this reply gets a new summary: not after a reply that only made queries,
/// or the day's first note-only reply, unless the plan was interrupted
bool needsNewSummary(bool queriesOnly, bool noteOnly, const std::string & interruption);

/// Drops the steps not run yet; returns how many queries they had reserved
int dropSteps(std::deque<PlanStep> & steps);

/// The result sent back for a call of the last reply: its own, or why it did not run
std::string callResult(const std::map<std::string, std::string> & results, const std::string & callId, const std::string & interruption);

/// Why a move is skipped without accept_battle, or empty: the army on its destination, or the strongest of
/// the monsters that attack the hero on the way (ids of state objects), is stronger than ratio times the hero's
std::string battleSkipReason(const JsonNode & state, const PlanStep & step, const std::set<int64_t> & attackers, double ratio);

/// The messages to send for a day's next call: every user message but the last is replaced by a
/// short line, so only the newest summary is sent in full (replies and tool results are kept)
JsonNode compactConversation(const JsonNode & conversation);

/// The lines of one of our heroes (a PlayerView hero) as the turn summary shows them; townNames name its town by id
std::vector<std::string> heroSummaryLines(const JsonNode & hero, const PromptLibrary & prompts, const std::map<int64_t, std::string> & townNames);

/// One line of an event of a state's "events" (AICore::SeenEvents)
std::string eventText(const JsonNode & event);

/// Event lines in the "lastTurn" line format, the newest maxLines of them; the older ones are counted in a first line
std::string eventList(const std::vector<std::string> & events, const PromptLibrary & prompts, size_t maxLines, const std::string & empty);

/// A dialog question as the chat-dialog prompt shows it: its values (question, choices, context, tool) and the tool
/// that answers it: "answer" with one of the choices, or "recruit_creatures" with an amount per offer at a dwelling
struct DialogPrompt
{
	std::map<std::string, std::string> values;
	JsonNode tool;
	std::string toolName;
};
DialogPrompt dialogPrompt(const JsonNode & question, const PromptLibrary & prompts);

/// Shared lookup tool for dialogs and battles: creatures, spells, skills and artifacts
JsonNode referenceLookupTool(const PromptLibrary & prompts);

/// The recruit orders of a recruit_creatures call for a "recruit" question, in the order of its offers: each amount cut to
/// what is available, what the resources left after the earlier orders pay for, and the hero's free slots
struct RecruitOrders
{
	JsonNode orders; ///< [{creature (id), amount}]
	std::string text; ///< e.g. "recruited 5 griffin, 2 griffin cut to what the resources pay for"
};
RecruitOrders recruitOrders(const JsonNode & question, const JsonNode & arguments);
/// The name of a creature in the arguments of recruitOrders: its key as a tool parameter name
std::string parameterName(const std::string & key);
