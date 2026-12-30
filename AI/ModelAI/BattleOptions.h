/*
 * BattleOptions.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/ai/AiTypes.h"
#include "../../lib/json/JsonNode.h"

/// A battle choice offered to a model: an id, a one-line description and the protocol v2 reply it
/// stands for ({"type": "melee", "target": 5, "from": 40}, ...).
struct BattleChoice
{
	std::string id; ///< e.g. "shoot:12", "melee:12:45", "move:40", "cast:15:40", "wait", "defend", "retreat"
	std::string description;
	JsonNode reply;
};

/// Turns a protocol v2 "battle" message (AICore::enumerateBattleTurn) into at most maxChoices
/// choices. Action kinds and spell targets take turns. Keep distinct area hits, tactical
/// movement positions and a spread of distances. Every reply comes from the listed options.
std::vector<BattleChoice> pruneBattleOptions(const JsonNode & battle, size_t maxChoices);

/// The full menu of a decision model for one unit turn. While at most maxOptions choices exist, options lists them all
/// and groups is empty. Otherwise groups lists the kinds of action (a target to attack, a spell, a page of moves...),
/// where a value of groupOptions leads to a second question and any other value is a choice itself.
/// Only the targets of one spell are cut to maxOptions, in the order pruneBattleOptions ranks them
struct BattleMenu
{
	std::vector<AiRouter::DecisionOption> options;
	std::vector<AiRouter::DecisionOption> groups;
	std::map<std::string, std::vector<AiRouter::DecisionOption>> groupOptions;
	std::map<std::string, BattleChoice> choices; ///< by option value
};
BattleMenu buildBattleMenu(const JsonNode & battle, size_t maxOptions);

/// Whether our units are at least ratio times as strong as the enemy's (sum of AI values); never against an enemy hero
bool isBattleOneSided(const JsonNode & battle, double ratio);

/// The battlefield as text, one symbol per hex; symbols = unit id -> its symbol
std::string describeBattleField(const JsonNode & battle, std::map<int64_t, char> * symbols = nullptr);
/// Current round, queue, heroes, staggered battlefield and one line per unit
std::string describeBattleUnits(const JsonNode & battle);
/// The abilities of each creature in the battle, one per line under the creature's name
std::string describeBattleAbilities(const JsonNode & battle);
/// The active unit, for prompts
std::string describeActiveUnit(const JsonNode & battle);
