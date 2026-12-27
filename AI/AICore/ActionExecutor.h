/*
 * ActionExecutor.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/json/JsonNode.h"

class CCallback;
class PathfinderCache;
struct CGPath;

class CArmedInstance;
class CGObjectInstance;
class CGHeroInstance;
class CGTownInstance;
class BuildingID;
class CreatureID;
class ArtifactID;
class ArtifactPosition;
class PlayerColor;
class IMarket;
class int3;

namespace AICore
{
class ServerStatus;

/// One parameter of an adventure-map action. `kind` says what the value refers to, so front ends
/// can offer the right values: "hero", "town", "object", "army" (map object ids; an army is one of our heroes or towns),
/// "building", "creature" (ids), "count", "index" and "slot" (plain integers), "tile" ([x, y, z]), "direction" ("give",
/// "take" or "none"), "resource" (a resource key such as "wood"), "artifact" (an artifact key such as "spellBook")
/// and "player" (a colour such as "blue").
struct ActionParameter
{
	std::string name;
	std::string kind;
	bool required = true;
	std::string description;
};

/// An action ActionExecutor runs; tools for chat models are generated from these
struct ActionDefinition
{
	std::string type;
	std::string description;
	std::vector<ActionParameter> parameters;
};

/// Runs protocol v2 adventure-map actions for one player and reports the outcome as
/// {"ok": true, ...} or {"ok": false, "error": "..."}. Actions are validated first with the rules
/// the server applies, so an invalid action is reported here instead of being rejected by the server.
///
/// Actions: cast_adventure_spell {hero, spell, to?}, end_turn, move {hero, to: [x,y,z]} (walks the whole path today, through teleports and
/// boats), build {town, building}, recruit {town, creature, amount}, transfer_army {town, hero},
/// build_boat {object}, recruit_hero {town, hero_index?}, exchange {hero, other, army?, artifacts?}
/// (army and artifacts: give, take or none), swap_garrison {town}, leave_army {town, hero}, trade_resources {market, sell, buy, amount},
/// send_resources {market, player, resource, amount},
/// upgrade_creature {army, slot, creature?}, split_stack {army, slot, count, to_slot?}, transfer_stack {from, to, slot, count?, to_slot?},
/// dismiss_stack {army, slot}, equip_artifact {hero, artifact, target_slot?}, unequip_artifact {hero, artifact}, buy_artifact {hero, artifact}, dig {hero}.
///
/// Call from an AI worker thread with a shared lock on the game state held.
class ActionExecutor
{
	CCallback & cc;
	PathfinderCache & paths;
	ServerStatus & status;
	JsonNode castAdventureSpell(const JsonNode & action);

public:
	ActionExecutor(CCallback & cc, PathfinderCache & paths, ServerStatus & status);

	static JsonNode adventureSpells(const CCallback & cc, const CGHeroInstance * hero);

	/// Every action execute() accepts, with its parameters
	static const std::vector<ActionDefinition> & definitions();
	static const ActionDefinition * definition(const std::string & type);
	/// Empty if the action's type is known and every parameter it has (and every required one) has
	/// the right JSON type; otherwise why not. execute() checks this before anything else.
	static std::string checkShape(const JsonNode & action);
	/// Why a move's "to" is no tile the player may send a hero to (malformed, outside the map, not explored); empty if it is one
	static std::string destinationProblem(const CCallback & cc, const JsonNode & to, int3 & tile);
	/// Visible monsters that attack the hero at the first battle of the path's part walked today; empty if that battle's tile is hidden
	static std::vector<const CGObjectInstance *> visibleAttackersToday(const CCallback & cc, const CGPath & path);

	/// Whether the server would build it now: canBuildStructure allows it and it is built the normal
	/// way (not an automatic or special building, and a grail building only with the grail in town)
	static bool canBuildNow(const CCallback & cc, const CGTownInstance * town, const BuildingID & building);
	/// Whether canBuildNow would hold if the player could afford the building and the town had not built today
	static bool canBuildWhenAffordable(const CCallback & cc, const CGTownInstance * town, const BuildingID & building);
	/// Recruit into the town's upper army, then an owned visiting hero if the upper army has no slot.
	static const CArmedInstance * recruitDestination(const CGTownInstance * town, const CreatureID & creature);
	/// Why the server would refuse to hire a hero in our town now (the checks of HeroPoolProcessor::hireHero),
	/// or an empty string if it would hire one
	static std::string hireHeroProblem(const CCallback & cc, const CGTownInstance * town);
	/// Why the server would refuse swap_garrison in our town now (the checks of CGameHandler::garrisonSwap),
	/// or an empty string if it would swap
	static std::string swapGarrisonProblem(const CCallback & cc, const CGTownInstance * town);
	/// Whether the hero stands in a town's garrison, where it can't walk until swap_garrison takes it out
	static bool inGarrison(const CGHeroInstance * hero);
	/// Whether the server lets the player move troops between the two armies without an exchange window:
	/// the same army, a town and its visiting or garrison hero, or two heroes in one town
	static bool canArrange(const CArmedInstance * first, const CArmedInstance * second);
	/// Markets where the player can trade resources now: our towns with a marketplace, and market objects
	/// one of our heroes stands on; each with the hero that trades there (null for our towns)
	static std::vector<std::pair<const IMarket *, const CGHeroInstance *>> resourceMarkets(const CCallback & cc);
	/// The players still in the game that the market can send our resources to
	static std::vector<PlayerColor> giftRecipients(const CCallback & cc, const IMarket & market);
	/// Resolve an artifact against the items for one action. Empty if absent, nullopt if the short key is ambiguous.
	static std::optional<std::string> resolveArtifactKey(const std::string & key, const std::vector<std::string> & items);
	/// Legal destinations for a backpack artifact, free slots before swaps.
	static std::vector<ArtifactPosition> equipSlots(const CGHeroInstance * hero, const ArtifactID & artifact);
	/// Whether the artifact worn in that slot can be moved into the hero's backpack
	static bool canUnequip(const CGHeroInstance * hero, const ArtifactPosition & slot);
	/// The artifacts the hero can buy in the town it is in now if the player has the gold: a spellbook at the
	/// mage guild, war machines at the buildings that sell them (visiting hero only, as the town window allows)
	static std::vector<ArtifactID> artifactsForSale(const CCallback & cc, const CGHeroInstance * hero);
	/// The price in gold of an artifact artifactsForSale lists
	static int artifactPrice(const ArtifactID & artifact);

	/// Which troops moveStacks leaves behind
	enum class KeepBack
	{
		NOTHING,
		STRONGEST, ///< the strongest stack
		ONE_CREATURE ///< one creature, if everything would go (heroes can't be left without troops)
	};
	/// Moves stacks from one army into another the server lets us arrange (same town, or an open
	/// exchange window): same creatures merge, others go to free slots. Returns the stacks moved.
	static int moveStacks(CCallback & cc, const CArmedInstance * from, const CArmedInstance * to, KeepBack keep);
	/// The transfers of an exchange: army and artifacts are "give" (hero to other), "take" or "none"
	static int transferBetween(CCallback & cc, const CGHeroInstance * hero, const CGHeroInstance * other, const std::string & army, const std::string & artifacts);

	/// endTurn is set when the action ends the turn
	JsonNode execute(const JsonNode & action, bool & endTurn);
	JsonNode moveHero(const CGHeroInstance * hero, const int3 & destination);
};
}
