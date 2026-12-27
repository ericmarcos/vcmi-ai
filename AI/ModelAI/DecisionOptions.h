/*
 * DecisionOptions.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/ai/AiTypes.h"

/// Short entity identifier for state and action labels. Reject free text.
std::string decisionKey(const std::string & key);

/// What a decision model chooses from on the adventure map: the state's options with
/// descriptions made only of ids, game keys and numbers. Decision models don't treat their input
/// as hostile, so no free text goes in: no hero, town or player names, no texts from the map file, no chat.
/// The adventure map is sent separately, as map format 1 symbols (DecisionRequest::map).
struct DecisionMenu
{
	std::vector<AiRouter::DecisionOption> options; ///< the flat menu, end_turn last; value = the option's id
	std::map<std::string, JsonNode> actions; ///< option id -> the action to run, for every option of every group
	/// Kinds of action for a two-step pick, end_turn last: one hero's moves, meetings, artifacts or troops, or one town's
	/// building, recruiting, hiring or garrison actions; value = the group's key, description = what it holds,
	/// or the option itself when the group holds one
	std::vector<AiRouter::DecisionOption> groups;
	std::map<std::string, std::vector<AiRouter::DecisionOption>> groupOptions; ///< group key -> its options, at most maxOptions
};

/// Flat and two-step menus share actions. The flat menu rotates among action kinds.
/// The two-step menu groups by hero, town, army, spell or market, with end_turn last.
/// Exclude contains failed actions and moves already made this turn.
DecisionMenu buildAdventureMenu(const JsonNode & state, size_t maxOptions, const std::set<std::string> & exclude);

/// The state a decision model sees on the adventure map, as compact JSON without free text. Heroes and towns outside
/// a non-empty focus (object ids) keep their summary only: no skills, spells, artifacts, buildings or offers
JsonNode adventureDecisionState(const JsonNode & state, const std::set<int64_t> & focus = {});
/// One of our heroes (PlayerView::describeHero), without its name; effects adds the game's texts for its skills and artifacts
JsonNode heroDecisionState(const JsonNode & hero, bool details, bool effects = false);
/// An event of SeenEvents without names and map texts; null for a message that then says nothing
JsonNode decisionEvent(const JsonNode & event);
/// The rankings of the Thieves' Guild window: per row, the players of each place
JsonNode decisionRankings(const JsonNode & thievesGuild);
/// What an action can change: the resources, its hero and the owner and surroundings of its target
JsonNode decisionSnapshot(const JsonNode & state, const JsonNode & action);
/// " (arrived; +500 gold)" or " (failed: why)": what came of an action, from its result and the snapshots around it
std::string actionResultText(const JsonNode & result, const JsonNode & before, const JsonNode & after);

/// A dialog question as a decision: "state" describes the dialog and the option values are the numbers of its choices
struct DecisionDialog
{
	JsonNode state;
	std::string question;
	std::vector<AiRouter::DecisionOption> options;
	bool known = false; ///< whether the state says what the question is about
};
DecisionDialog buildDecisionDialog(const JsonNode & question);
/// How many creatures of a dwelling's offer to recruit: all of `most`, half, one or none; the option value is the amount
std::vector<AiRouter::DecisionOption> recruitChoices(const JsonNode & offer, int64_t most);

/// Reorders options by a seed, the same way on every platform: decision models favour the first options of a list
void shuffleOptions(std::vector<AiRouter::DecisionOption> & options, const std::string & seed);
/// The battle as a decision model sees it, as compact JSON without free text
JsonNode battleDecisionState(const JsonNode & battle);
