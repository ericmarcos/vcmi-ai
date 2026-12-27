/*
 * ActionExecutor.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "ActionExecutor.h"

#include "AICoreJson.h"
#include "ServerStatus.h"

#include "../../lib/CCreatureHandler.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/mapping/TerrainTile.h"
#include "../../lib/spells/CSpellHandler.h"
#include "../../lib/spells/Problem.h"
#include "../../lib/spells/adventure/AdventureSpellMechanics.h"
#include "../../lib/spells/adventure/DimensionDoorEffect.h"
#include "../../lib/spells/adventure/RemoveObjectEffect.h"
#include "../../lib/spells/adventure/SummonBoatEffect.h"
#include "../../lib/spells/adventure/TownPortalEffect.h"
#include "../../lib/entities/artifact/ArtifactUtils.h"
#include "../../lib/entities/artifact/CArtifact.h"
#include "../../lib/entities/artifact/CArtifactInstance.h"
#include "../../lib/entities/building/CBuilding.h"
#include "../../lib/entities/ResourceTypeHandler.h"
#include "../../lib/gameState/UpgradeInfo.h"
#include "../../lib/mapObjects/IMarket.h"
#include "../../lib/networkPacks/ArtifactLocation.h"
#include "../../lib/entities/faction/CTown.h"
#include "../../lib/IGameSettings.h"
#include "../../lib/constants/NumericConstants.h"
#include "../../lib/callback/CCallback.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/mapObjects/army/CStackInstance.h"
#include "../../lib/mapObjects/IObjectInterface.h"
#include "../../lib/pathfinder/CGPathNode.h"
#include "../../lib/pathfinder/PathfinderCache.h"

namespace AICore
{
int ActionExecutor::moveStacks(CCallback & cc, const CArmedInstance * from, const CArmedInstance * to, KeepBack keep)
{
	std::vector<std::pair<SlotID, const CStackInstance *>> stacks;
	for(const auto & [slot, stack] : from->Slots())
		if(stack->getType())
			stacks.emplace_back(slot, stack.get());
	if(stacks.empty())
		return 0;
	// strongest last, so STRONGEST keeps it and ONE_CREATURE keeps a creature of the weakest stack moved last
	std::sort(stacks.begin(), stacks.end(), [](const auto & a, const auto & b){ return a.second->getPower() < b.second->getPower(); });
	if(keep == KeepBack::STRONGEST)
		stacks.pop_back();
	else if(keep == KeepBack::ONE_CREATURE)
		std::rotate(stacks.begin(), stacks.begin() + 1, stacks.end()); // the weakest stack goes last

	// slots `to` will have: occupied ones, and the ones this loop fills
	// requests are applied later, so counts come from this plan instead of the army
	std::map<SlotID, CreatureID> planned;
	std::map<SlotID, int> plannedCount;
	for(const auto & [slot, stack] : to->Slots())
	{
		if(!stack->getType())
			continue;
		planned[slot] = stack->getCreature()->getId();
		plannedCount[slot] = stack->getCount();
	}
	auto slotFor = [&](CreatureID creature) -> SlotID
	{
		for(const auto & [slot, existing] : planned)
			if(existing == creature)
				return slot;
		for(int i = 0; i < GameConstants::ARMY_SIZE; ++i)
			if(!planned.count(SlotID(i)))
				return SlotID(i);
		return SlotID();
	};

	int moved = 0;
	int left = static_cast<int>(stacks.size());
	for(const auto & [slot, stack] : stacks)
	{
		--left;
		const CreatureID creature = stack->getCreature()->getId();
		// A synchronous merge may remove the source stack before the callback returns.
		const int count = stack->getCount();
		const SlotID destination = slotFor(creature);
		if(!destination.validSlot())
			continue;
		const bool lastOfArmy = keep == KeepBack::ONE_CREATURE && left == 0 && moved == static_cast<int>(stacks.size()) - 1;
		if(lastOfArmy)
		{
			// a hero can't be left without troops: one creature stays
			if(count < 2)
				continue;
			plannedCount[destination] += count - 1;
			cc.splitStack(from, to, slot, destination, plannedCount[destination]);
		}
		else
		{
			if(planned.count(destination))
				cc.mergeStacks(from, to, slot, destination);
			else
				cc.swapCreatures(from, to, slot, destination);
			plannedCount[destination] += count;
		}
		planned[destination] = creature;
		++moved;
	}
	return moved;
}

int ActionExecutor::transferBetween(CCallback & cc, const CGHeroInstance * hero, const CGHeroInstance * other, const std::string & army, const std::string & artifacts)
{
	int moved = 0;
	if(army == "give")
		moved = moveStacks(cc, hero, other, KeepBack::ONE_CREATURE);
	else if(army == "take")
		moved = moveStacks(cc, other, hero, KeepBack::ONE_CREATURE);
	if(artifacts == "give")
		cc.bulkMoveArtifacts(hero->id, other->id, false, true, true);
	else if(artifacts == "take")
		cc.bulkMoveArtifacts(other->id, hero->id, false, true, true);
	return moved;
}

ActionExecutor::ActionExecutor(CCallback & cc, PathfinderCache & paths, ServerStatus & status)
	: cc(cc)
	, paths(paths)
	, status(status)
{
}

const std::vector<ActionDefinition> & ActionExecutor::definitions()
{
	static const std::vector<ActionDefinition> result = {
		{"move", "Walk a hero towards an explored tile; it stops when out of movement points and continues on later turns only if asked again. "
			"Stepping onto an object visits it (monsters and enemy heroes or towns mean a battle), and so does stepping next to a monster that guards the tile.",
			{{"hero", "hero", true, "id of one of our heroes"}, {"to", "tile", true, "destination tile [x, y, z], explored"}}},
		{"cast_adventure_spell", "Cast a listed adventure spell. Use its own targets, independent of walkability. Guarded landings may start battles. Check the next summary before planning from a new position.",
			{{"hero", "hero", true, "caster id"}, {"spell", "spell", true, "numeric adventure spell id for this hero"},
			 {"to", "tile", false, "spell target x,y,z from the caster's list; omit for automatic or untargeted spells"}}},
		{"build", "Build a structure in one of our towns (one per town per day).",
			{{"town", "town", true, "id of our town"}, {"building", "building", true, "building id"}}},
		{"recruit", "Recruit creatures in one of our towns into its garrison, or into the visiting hero when the garrison has no slot for them "
			"(use transfer_army or transfer_stack afterwards to give them to the visiting hero).",
			{{"town", "town", true, "id of our town"}, {"creature", "creature", true, "creature id"},
			 {"amount", "count", true, "how many; capped by what is available and affordable"}}},
		{"recruit_hero", "Hire a hero in the tavern of one of our towns (2500 gold).",
			{{"town", "town", true, "id of our town with a tavern"}, {"hero_index", "index", false, "which of the tavern's heroes, 0 or 1"}}},
		{"transfer_army", "Move a town's garrison into the army of the hero visiting it.",
			{{"town", "town", true, "id of our town"}, {"hero", "hero", true, "id of the hero in that town"}}},
		{"build_boat", "Build a boat at a shipyard we own (a town with a shipyard, or a shipyard object).",
			{{"object", "object", true, "id of the town or shipyard"}}},
		{"exchange", "Walk a hero onto another of our heroes (or meet it in a town) and move troops and artifacts between them. "
			"army and artifacts: give (from hero to other), take (from other to hero) or none. A hero that gives away its whole army keeps one creature.",
			{{"hero", "hero", true, "id of the hero that walks"}, {"other", "hero", true, "id of the other hero"},
			 {"army", "direction", false, "give, take or none (default give)"}, {"artifacts", "direction", false, "give, take or none (default give)"}}},
		{"swap_garrison", "Swap a town's visiting hero and garrison hero; with only one of them, it moves into or out of the garrison.",
			{{"town", "town", true, "id of our town"}}},
		{"leave_army", "Leave a visiting hero's troops in its town's garrison; the hero keeps its strongest stack.",
			{{"town", "town", true, "id of our town"}, {"hero", "hero", true, "id of the hero visiting it"}}},
		{"trade_resources", "Trade resources at a marketplace of our towns, or at a market one of our heroes stands on (such as a Trading Post). "
			"Sells whole lots of sell at the market's rate until at least amount of buy is bought, or as many lots as we have.",
			{{"market", "object", true, "id of the town or market"}, {"sell", "resource", true, "resource to sell"},
			 {"buy", "resource", true, "resource to buy"}, {"amount", "count", true, "how much of buy to get"}}},
		{"send_resources", "Send resources to another player from a marketplace of our towns, or from a market one of our heroes stands on. "
			"The player gets all of them and is told who sent them.",
			{{"market", "object", true, "id of the town or market"}, {"player", "player", true, "colour of the player who gets them"},
			 {"resource", "resource", true, "resource to send"}, {"amount", "count", true, "how much to send; at most what we have"}}},
		{"upgrade_creature", "Upgrade a whole stack of one of our heroes or towns where the game allows it "
			"(a town with the upgraded dwelling built, or a Hill Fort the hero stands on).",
			{{"army", "army", true, "id of our hero or town"}, {"slot", "slot", true, "army slot of the stack"},
			 {"creature", "creature", false, "id of the upgraded creature, when the stack has more than one upgrade"}}},
		{"split_stack", "Move some creatures of a stack into another slot of the same army.",
			{{"army", "army", true, "id of our hero or town"}, {"slot", "slot", true, "army slot of the stack"},
			 {"count", "count", true, "how many creatures move; fewer than the stack has"},
			 {"to_slot", "slot", false, "an empty slot, or a slot with the same creature (default: the first empty slot)"}}},
		{"transfer_stack", "Move creatures between two of our armies that can trade without meeting: "
			"a town and its visiting or garrison hero, or a town's visiting and garrison heroes. A hero keeps at least one creature.",
			{{"from", "army", true, "id of our hero or town the creatures leave"}, {"to", "army", true, "id of our hero or town they join"},
			 {"slot", "slot", true, "slot of the stack in from"}, {"count", "count", false, "how many (default the whole stack)"},
			 {"to_slot", "slot", false, "slot in to (default: its stack of the same creature, else the first empty slot)"}}},
		{"dismiss_stack", "Dismiss a stack of one of our heroes or towns; the creatures are lost. A hero keeps at least one stack.",
			{{"army", "army", true, "id of our hero or town"}, {"slot", "slot", true, "army slot of the stack"}}},
		{"equip_artifact", "Equip an artifact from a hero's backpack. The artifact in the chosen slot goes to the backpack.",
			{{"hero", "hero", true, "id of our hero"}, {"artifact", "artifact", true, "artifact in the hero's backpack"},
			 {"target_slot", "index", false, "equipment slot listed for this artifact (default: first free slot, else first swap)"}}},
		{"unequip_artifact", "Move an artifact a hero wears into its backpack.",
			{{"hero", "hero", true, "id of our hero"}, {"artifact", "artifact", true, "artifact the hero wears"}}},
		{"buy_artifact", "Buy a spellbook at the mage guild, or a war machine at the town building that sells it, for a hero in that town.",
			{{"hero", "hero", true, "id of our hero in the town"}, {"artifact", "artifact", true, "spellbook or war machine on sale there"}}},
		{"dig", "Dig for the Grail on the hero's tile. Needs the hero's full movement for the day and uses it all.",
			{{"hero", "hero", true, "id of our hero"}}},
		{"end_turn", "End the turn.", {}},
	};
	return result;
}

const ActionDefinition * ActionExecutor::definition(const std::string & type)
{
	for(const auto & entry : definitions())
		if(entry.type == type)
			return &entry;
	return nullptr;
}

std::string ActionExecutor::checkShape(const JsonNode & action)
{
	const std::string & type = action["type"].String();
	const auto * def = definition(type);
	if(!def)
		return "unknown action type '" + type + "'";
	for(const auto & parameter : def->parameters)
	{
		const JsonNode & value = action[parameter.name];
		if(value.isNull())
		{
			if(parameter.required)
				return "'" + type + "' needs '" + parameter.name + "'";
			continue;
		}
		if(parameter.kind == "tile")
		{
			int3 tile;
			if(!value.isVector() || !std::ranges::all_of(value.Vector(), [](const JsonNode & v){ return v.isNumber(); }) || !tileFromJson(value, tile))
				return "'" + parameter.name + "' must be [x, y, z]";
		}
		else if(parameter.kind == "direction")
		{
			if(!value.isString() || !vstd::contains(std::vector<std::string>{"give", "take", "none"}, value.String()))
				return "'" + parameter.name + "' must be give, take or none";
		}
		else if(parameter.kind == "resource" || parameter.kind == "artifact")
		{
			if(!value.isString() || value.String().empty())
				return "'" + parameter.name + "' must be " + (parameter.kind == "resource" ? "a resource" : "an artifact") + " key";
		}
		else if(parameter.kind == "player")
		{
			if(!value.isString() || value.String().empty())
				return "'" + parameter.name + "' must be a player colour";
		}
		else if(!value.isNumber() || !(value.Float() >= std::numeric_limits<int32_t>::min() && value.Float() <= std::numeric_limits<int32_t>::max())
			|| std::trunc(value.Float()) != value.Float())
			return "'" + parameter.name + "' must be a 32-bit integer";
		else if(parameter.kind == "count" && value.Integer() < 1)
			return "'" + parameter.name + "' must be at least 1";
	}
	return {};
}

std::string ActionExecutor::destinationProblem(const CCallback & cc, const JsonNode & to, int3 & tile)
{
	if(!tileFromJson(to, tile))
		return "'to' must be [x, y, z] with whole numbers";
	const std::string text = std::to_string(tile.x) + "," + std::to_string(tile.y) + "," + std::to_string(tile.z);
	if(!cc.isInTheMap(tile))
	{
		const int3 size = cc.getMapSize();
		return "'to' " + text + " is outside the map (x 0.." + std::to_string(size.x - 1) + ", y 0.." + std::to_string(size.y - 1)
			+ ", z 0.." + std::to_string(size.z - 1) + ")";
	}
	if(!cc.isVisible(tile))
		return "'to' " + text + " is not explored";
	return {};
}

std::vector<const CGObjectInstance *> ActionExecutor::visibleAttackersToday(const CCallback & cc, const CGPath & path)
{
	// Path nodes run from the destination back to the start; a step that starts no battle is safe whatever is near it
	std::vector<const CGObjectInstance *> attackers;
	for(size_t i = path.nodes.size(); i > 1; --i)
	{
		const CGPathNode & next = path.nodes[i - 2];
		if(next.turns > 0)
			break;
		if(next.action != EPathNodeAction::BATTLE && next.action != EPathNodeAction::TELEPORT_BATTLE)
			continue;
		if(!cc.isVisible(next.coord))
			break;
		for(const auto * monster : cc.getGuardingCreatures(next.coord))
			if(monster && cc.isVisible(monster->visitablePos()))
				attackers.push_back(monster);
		break;
	}
	return attackers;
}

bool ActionExecutor::canBuildNow(const CCallback & cc, const CGTownInstance * town, const BuildingID & building)
{
	return cc.canBuildStructure(town, building) == EBuildingState::ALLOWED && canBuildWhenAffordable(cc, town, building);
}

bool ActionExecutor::canBuildWhenAffordable(const CCallback & cc, const CGTownInstance * town, const BuildingID & building)
{
	// canBuildStructure checks the day's building before the resources
	const EBuildingState state = cc.canBuildStructure(town, building);
	if(state != EBuildingState::ALLOWED && state != EBuildingState::NO_RESOURCES && state != EBuildingState::CANT_BUILD_TODAY)
		return false;
	// The checks CGameHandler::buildStructure makes beyond canBuildStructure
	auto it = town->getTown()->buildings.find(building);
	if(it == town->getTown()->buildings.end())
		return false;
	switch(it->second->mode)
	{
		case CBuilding::BUILD_NORMAL:
			return true;
		case CBuilding::BUILD_GRAIL:
			return town->getVisitingHero() && town->getVisitingHero()->hasArt(ArtifactID::GRAIL);
		default:
			return false;
	}
}

const CArmedInstance * ActionExecutor::recruitDestination(const CGTownInstance * town, const CreatureID & creature)
{
	const auto * upper = town->getUpperArmy();
	if(upper->getSlotFor(creature).validSlot())
		return upper;
	const auto * visitor = town->getVisitingHero();
	if(visitor && visitor->getOwner() == town->getOwner() && visitor->getSlotFor(creature).validSlot())
		return visitor;
	return nullptr;
}

std::string ActionExecutor::hireHeroProblem(const CCallback & cc, const CGTownInstance * town)
{
	const PlayerColor player = *cc.getPlayerID();
	if(!town->hasBuilt(BuildingID::TAVERN))
		return "the town has no tavern";
	if(town->getVisitingHero())
		return "a hero is visiting the town, so a hired hero would have no place";
	if(cc.getResourceAmount()[EGameResID::GOLD] < GameConstants::HERO_GOLD_COST)
		return "needs " + std::to_string(GameConstants::HERO_GOLD_COST) + " gold";
	if(cc.getHeroCount(player, false) >= cc.getSettings().getInteger(EGameSettings::HEROES_PER_PLAYER_ON_MAP_CAP)
		|| cc.getHeroCount(player, true) >= cc.getSettings().getInteger(EGameSettings::HEROES_PER_PLAYER_TOTAL_CAP))
		return "the hero limit is reached";
	if(cc.getAvailableHeroes(town).empty())
		return "no hero in the tavern";
	return {};
}

std::string ActionExecutor::swapGarrisonProblem(const CCallback & cc, const CGTownInstance * town)
{
	const auto * visiting = town->getVisitingHero();
	const auto * garrison = town->getGarrisonHero();
	if(!visiting && !garrison)
		return "no hero in or at the town";
	if(visiting && !garrison && !visiting->canBeMergedWith(*town))
		return "the garrison's troops don't fit into the hero's army";
	if(garrison && !visiting && cc.getHeroCount(*cc.getPlayerID(), false) >= cc.getSettings().getInteger(EGameSettings::HEROES_PER_PLAYER_ON_MAP_CAP))
		return "hero limit on the map reached";
	return {};
}

bool ActionExecutor::inGarrison(const CGHeroInstance * hero)
{
	return hero->getVisitedTown() && hero->getVisitedTown()->getGarrisonHero() == hero;
}

bool ActionExecutor::canArrange(const CArmedInstance * first, const CArmedInstance * second)
{
	// The cases of CGameHandler::isAllowedExchange that need no exchange window
	if(first == second)
		return true;
	auto townOf = [](const CArmedInstance * town, const CArmedInstance * hero)
	{
		const auto * t = dynamic_cast<const CGTownInstance *>(town);
		return t && hero && (t->getVisitingHero() == hero || t->getGarrisonHero() == hero);
	};
	if(townOf(first, second) || townOf(second, first))
		return true;
	const auto * h1 = dynamic_cast<const CGHeroInstance *>(first);
	const auto * h2 = dynamic_cast<const CGHeroInstance *>(second);
	return h1 && h2 && h1->getVisitedTown() && h1->getVisitedTown() == h2->getVisitedTown();
}

std::vector<std::pair<const IMarket *, const CGHeroInstance *>> ActionExecutor::resourceMarkets(const CCallback & cc)
{
	std::vector<std::pair<const IMarket *, const CGHeroInstance *>> result;
	for(const auto * town : cc.getTownsInfo())
		if(town->allowsTrade(EMarketMode::RESOURCE_RESOURCE))
			result.emplace_back(town, nullptr);
	// A neutral market trades with the hero that visits it (TradeOnMarketplace); the hero stays on its tile
	for(const auto * hero : cc.getHeroesInfo())
		for(const auto * object : cc.getVisitableObjs(hero->visitablePos()))
		{
			const auto * market = dynamic_cast<const IMarket *>(object);
			if(!market || object == hero || object->ID == Obj::TOWN || !market->allowsTrade(EMarketMode::RESOURCE_RESOURCE))
				continue;
			if(object->getOwner().isValidPlayer() && object->getOwner() != hero->getOwner())
				continue;
			result.emplace_back(market, hero);
		}
	return result;
}

std::vector<PlayerColor> ActionExecutor::giftRecipients(const CCallback & cc, const IMarket & market)
{
	std::vector<PlayerColor> result;
	if(!market.allowsTrade(EMarketMode::RESOURCE_PLAYER))
		return result;
	for(const auto & color : PlayerColor::ALL_PLAYERS())
		if(color != *cc.getPlayerID() && cc.getPlayerStatus(color) == EPlayerStatus::INGAME)
			result.push_back(color);
	return result;
}

std::vector<ArtifactPosition> ActionExecutor::equipSlots(const CGHeroInstance * hero, const ArtifactID & artifact)
{
	std::vector<ArtifactPosition> slots;
	std::vector<ArtifactPosition> swaps;
	const auto * type = artifact.toArtifact();
	const auto & byBearer = type->getPossibleSlots();
	const auto possible = byBearer.find(ArtBearer::HERO);
	if(possible == byBearer.end())
		return slots;
	for(const auto & slot : possible->second)
	{
		if(type->canBePutAt(hero, slot))
		{
			slots.push_back(slot);
			continue;
		}
		// When the destination is taken its artifact must fit in the source backpack.
		const auto * info = hero->getSlot(slot);
		if(!info || !info->getArt() || info->locked || vstd::contains(ArtifactUtils::unmovableSlots(), slot))
			continue;
		if(type->canBePutAt(hero, slot, true) && !info->getArt()->getType()->isBig())
			swaps.push_back(slot);
	}
	slots.insert(slots.end(), swaps.begin(), swaps.end());
	return slots;
}

bool ActionExecutor::canUnequip(const CGHeroInstance * hero, const ArtifactPosition & slot)
{
	const auto * info = hero->getSlot(slot);
	if(!ArtifactUtils::isSlotEquipment(slot) || !info || !ArtifactUtils::isArtRemovable({slot, *info}))
		return false;
	return info->getArt()->getType()->canBePutAt(hero, ArtifactPosition::BACKPACK_START);
}

std::vector<ArtifactID> ActionExecutor::artifactsForSale(const CCallback & cc, const CGHeroInstance * hero)
{
	std::vector<ArtifactID> result;
	const auto * town = hero->getVisitedTown();
	if(!town || town->getOwner() != hero->getOwner())
		return result;
	// The town window sells a spellbook to its visiting hero, else to its garrison hero
	const auto * guildHero = town->getVisitingHero() ? town->getVisitingHero() : town->getGarrisonHero();
	if(guildHero == hero && town->hasBuilt(BuildingID::MAGES_GUILD_1) && !hero->getArt(ArtifactPosition::SPELLBOOK) && !hero->isCampaignYog())
		result.emplace_back(ArtifactID::SPELLBOOK);
	// War machines: only visiting heroes may use the blacksmith (CCastleBuildings::enterBlacksmith)
	if(town->getVisitingHero() != hero)
		return result;
	for(const auto & building : town->getBuildings())
	{
		const ArtifactID machine = town->getWarMachineInBuilding(building);
		if(machine.hasValue() && hero->canRecruitWarMachine(machine) && town->isWarMachineAvailable(machine) && !vstd::contains(result, machine))
			result.push_back(machine);
	}
	return result;
}

std::optional<std::string> ActionExecutor::resolveArtifactKey(const std::string & key, const std::vector<std::string> & items)
{
	std::string match;
	for(const auto & item : items)
	{
		if(item == key)
			return item;
		const auto colon = item.rfind(':');
		if(colon == std::string::npos || item.substr(colon + 1) != key)
			continue;
		if(!match.empty() && match != item)
			return std::nullopt;
		match = item;
	}
	return match;
}

int ActionExecutor::artifactPrice(const ArtifactID & artifact)
{
	return artifact == ArtifactID::SPELLBOOK ? GameConstants::SPELLBOOK_GOLD_COST : artifact.toArtifact()->getPrice();
}

namespace
{
/// One of our heroes or towns, or null
const CArmedInstance * ourArmy(const CCallback & cc, const JsonNode & id)
{
	const auto * object = cc.tryGetObj(ObjectInstanceID(static_cast<int32_t>(id.Integer())));
	if(!object || object->getOwner() != *cc.getPlayerID() || (object->ID != Obj::HERO && object->ID != Obj::TOWN))
		return nullptr;
	if(const auto * town = dynamic_cast<const CGTownInstance *>(object); town && town->getGarrisonHero())
		return nullptr; // The garrison hero is the upper army. The town's own slots are hidden.
	return dynamic_cast<const CArmedInstance *>(object);
}

/// An army slot from an action's value; invalid if out of range
SlotID armySlot(const JsonNode & value)
{
	const int64_t slot = value.Integer();
	return slot >= 0 && slot < GameConstants::ARMY_SIZE ? SlotID(static_cast<int32_t>(slot)) : SlotID();
}

std::optional<GameResID> resourceByKey(const std::string & key)
{
	for(const auto & resource : LIBRARY->resourceTypeHandler->getAllObjects())
		if(GameResID::encode(resource.getNum()) == key)
			return resource;
	return std::nullopt;
}

/// Moves count creatures from a slot of one army into another army, or into another slot of the same one,
/// with the requests the garrison window sends; toSlot may be null (a stack of the same creature, else an empty slot)
JsonNode moveCreatures(CCallback & cc, const CArmedInstance * from, const CArmedInstance * to, SlotID slot, int64_t count, const JsonNode & toSlot)
{
	if(!slot.validSlot() || !from->hasStackAtSlot(slot))
		return errorResult("no stack in that slot");
	const CCreature * creature = from->getCreature(slot);
	const int have = from->getStackCount(slot);
	if(count < 1 || count > have)
		return errorResult("count must be 1.." + std::to_string(have) + ", the creatures in the stack");
	if(from != to && count == have && from->stacksCount() == 1 && from->needsLastStack())
		return errorResult("a hero keeps at least one creature");

	SlotID destination;
	if(!toSlot.isNull())
	{
		destination = armySlot(toSlot);
		if(!destination.validSlot())
			return errorResult("to_slot must be 0.." + std::to_string(GameConstants::ARMY_SIZE - 1));
		if(from == to && destination == slot)
			return errorResult("to_slot is the stack's own slot");
		if(to->hasStackAtSlot(destination) && to->getCreature(destination) != creature)
			return errorResult("to_slot holds another creature");
	}
	else if(from == to)
		destination = to->getFreeSlot();
	else
		destination = to->getSlotFor(creature);
	if(!destination.validSlot())
		return errorResult("no free slot for that creature");

	const bool occupied = to->hasStackAtSlot(destination);
	if(count == have)
	{
		if(occupied)
			cc.mergeStacks(from, to, slot, destination);
		else
			cc.swapCreatures(from, to, slot, destination);
	}
	else
		cc.splitStack(from, to, slot, destination, static_cast<int>((occupied ? to->getStackCount(destination) : 0) + count));
	auto result = okResult();
	result["moved"].Integer() = count;
	result["to_slot"].Integer() = destination.getNum();
	return result;
}

JsonNode spellOption(const CCallback & cc, const CGHeroInstance * hero, const CSpell * spell)
{
	if(!spell->isAdventure())
		return {};
	const auto & mechanics = spell->getAdventureMechanics();
	spells::detail::ProblemImpl problem;
	if(!mechanics.canBeCast(problem, &cc, hero))
		return {};
	if(const auto * standard = dynamic_cast<const AdventureSpellMechanics *>(&mechanics); standard && standard->bonusesAlreadyActive(hero))
		return {};

	JsonNode option;
	option["id"].Integer() = spell->getIndex();
	option["name"].String() = spell->getJsonKey();
	option["cost"].Integer() = spell->getCost(hero->getSpellSchoolLevel(spell));
	const int limit = mechanics.getCastsLimit(hero, cc.getMapSize());
	if(limit > 0)
		option["remaining"].Integer() = limit - mechanics.getCastsAlreadyPerformed(hero);

	if(const auto * ranged = mechanics.getEffectAs<AdventureSpellRangedEffect>(hero))
	{
		const auto * door = mechanics.getEffectAs<DimensionDoorEffect>(hero);
		const bool checkGuards = door && cc.getSettings().getBoolean(EGameSettings::SPELLS_DIMENSION_DOOR_TRIGGERS_GUARDS);
		if(door)
			option["movement"].Integer() = door->getMovementPointsTaken();
		const int3 center = hero->getSightCenter();
		for(int y = center.y - ranged->getRangeY(); y <= center.y + ranged->getRangeY(); ++y)
			for(int x = center.x - ranged->getRangeX(); x <= center.x + ranged->getRangeX(); ++x)
			{
				const int3 tile(x, y, center.z);
				if(!cc.isInTheMap(tile) || tile == center)
					continue;
				const bool visible = cc.isVisibleFor(tile, hero->getOwner());
				// Only reveal hidden landing validity when the human casting cursor does too.
				if(!visible && (!door || !door->doesExposeFogOfWar()))
				{
					if(door && ranged->ignoresFogOfWar())
						option["blind"].Vector().push_back(tileToJson(tile));
					continue;
				}
				if(!ranged->canBeCastAtImpl(problem, &cc, hero, tile))
					continue;
				const bool guarded = checkGuards && cc.isTileGuardedUnchecked(tile);
				option[guarded ? "guarded" : "targets"].Vector().push_back(tileToJson(tile));
			}
		if(option["targets"].isNull() && option["guarded"].isNull() && option["blind"].isNull())
			return {};
	}
	else if(const auto * effect = mechanics.getEffectAs<spells::adventure::TownRelatedAdventureSpellEffect>(hero))
	{
		const auto * portal = mechanics.getEffectAs<TownPortalEffect>(hero);
		if(portal)
		{
			if(hero->movementPointsRemaining() < std::max(portal->getMovementPointsRequired(), portal->getMovementPointsTaken()))
				return {};
			option["movement"].Integer() = portal->getMovementPointsTaken();
		}
		else if(hero->getVisitedTown())
			return {};
		for(const auto * town : effect->destinations(&cc, hero))
		{
			if(portal && !cc.getTile(town->visitablePos())->entrableTerrain(cc.getTile(hero->visitablePos())))
				continue;
			option["targets"].Vector().push_back(tileToJson(town->visitablePos()));
		}
		if(option["targets"].isNull())
			return {};
		if(!effect->townSelectionAllowed())
			option["nearest"].Bool() = true;
	}
	return option;
}
}

JsonNode ActionExecutor::adventureSpells(const CCallback & cc, const CGHeroInstance * hero)
{
	JsonNode result;
	result.Vector();
	// Artifacts can grant spells outside the learned spell list.
	for(const auto * spell : LIBRARY->spellh->getObjects())
	{
		auto option = spellOption(cc, hero, spell);
		if(!option.isNull())
			result.Vector().push_back(std::move(option));
	}
	return result;
}

JsonNode ActionExecutor::castAdventureSpell(const JsonNode & action)
{
	status.waitTillFree();
	const auto heroID = ObjectInstanceID(static_cast<int32_t>(action["hero"].Integer()));
	const auto * hero = cc.getHero(heroID);
	if(!hero || heroID.getNum() != action["hero"].Integer() || hero->getOwner() != *cc.getPlayerID())
		return errorResult("no such hero");

	const CSpell * spell = nullptr;
	for(const auto * candidate : LIBRARY->spellh->getObjects())
		if(candidate->getIndex() == action["spell"].Integer())
		{
			spell = candidate;
			break;
		}
	if(!spell || !spell->isAdventure())
		return errorResult("unknown adventure spell");
	const JsonNode option = spellOption(cc, hero, spell);
	if(option.isNull())
		return errorResult("spell unavailable now; check hero, mana, movement, casts left and targets");

	int3 target(-1);
	if(!action["to"].isNull())
	{
		if(!tileFromJson(action["to"], target) || tileToJson(target) != action["to"])
			return errorResult("invalid spell tile");
		if(!vstd::contains(option["targets"].Vector(), action["to"]) && !vstd::contains(option["guarded"].Vector(), action["to"])
			&& !vstd::contains(option["blind"].Vector(), action["to"]))
			return errorResult("choose a listed spell target, or omit to for an untargeted spell");
	}
	else if(!option["nearest"].Bool() && (!option["targets"].isNull() || !option["guarded"].isNull() || !option["blind"].isNull()))
		return errorResult("this spell needs a destination");

	const auto & mechanics = spell->getAdventureMechanics();
	spells::detail::ProblemImpl problem;
	if(!mechanics.canBeCastAt(problem, &cc, hero, target))
		return errorResult("cannot cast at that destination");
	const bool door = mechanics.getEffectAs<DimensionDoorEffect>(hero);
	const AdventureSpellRangedEffect * removal = mechanics.getEffectAs<RemoveObjectEffect>(hero);
	const bool summon = mechanics.getEffectAs<SummonBoatEffect>(hero);
	const int3 boatTile = summon ? hero->bestLocation() : int3(-1);
	const int before = mechanics.getCastsAlreadyPerformed(hero);
	cc.castSpell(hero, spell->id, target);
	status.waitTillFree();

	JsonNode result = okResult();
	hero = cc.getHero(heroID);
	result["hero_alive"].Bool() = hero && hero->getOwner() == *cc.getPlayerID();
	if(result["hero_alive"].Bool())
	{
		if(mechanics.getCastsAlreadyPerformed(hero) <= before)
			return errorResult("spell cancelled, refused or already active");
		if(door && hero->visitablePos() != target)
			return errorResult("Dimension Door did not reach the destination; check remaining mana and movement");
		if(summon && cc.isVisible(boatTile) && std::ranges::none_of(cc.getVisitableObjs(boatTile), [](const auto * obj){ return obj->ID == Obj::BOAT; }))
			return errorResult("the cast spent mana but no boat appeared");
		if(removal && cc.isVisible(target) && removal->canBeCastAtImpl(problem, &cc, hero, target))
			return errorResult("the cast spent mana but the target remains");
		result["mana"].Integer() = hero->mana;
		result["movement"].Integer() = hero->movementPointsRemaining();
		result["pos"] = tileToJson(hero->visitablePos());
	}
	return result;
}

JsonNode ActionExecutor::execute(const JsonNode & action, bool & endTurn)
{
	const PlayerColor playerID = *cc.getPlayerID();
	const std::string & type = action["type"].String();

	if(auto problem = checkShape(action); !problem.empty())
		return errorResult(problem);

	if(type == "end_turn")
	{
		endTurn = true;
		return okResult();
	}

	if(type == "cast_adventure_spell")
		return castAdventureSpell(action);

	if(type == "move")
	{
		const auto * hero = cc.getHero(ObjectInstanceID(static_cast<int32_t>(action["hero"].Integer())));
		if(!hero || hero->getOwner() != playerID)
			return errorResult("no such hero");
		int3 destination;
		const std::string problem = destinationProblem(cc, action["to"], destination);
		if(!problem.empty())
			return errorResult(problem);
		if(inGarrison(hero))
			return errorResult("the hero is in a town's garrison and can't walk; swap_garrison first");
		return moveHero(hero, destination);
	}

	if(type == "build")
	{
		const auto * town = cc.getTown(ObjectInstanceID(static_cast<int32_t>(action["town"].Integer())));
		if(!town || town->getOwner() != playerID)
			return errorResult("no such town");
		BuildingID building(static_cast<int32_t>(action["building"].Integer()));
		if(!canBuildNow(cc, town, building))
			return errorResult("cannot build that now");
		if(!cc.buildBuilding(town, building))
			return errorResult("build request failed");
		return okResult();
	}

	if(type == "recruit")
	{
		const auto * town = cc.getTown(ObjectInstanceID(static_cast<int32_t>(action["town"].Integer())));
		if(!town || town->getOwner() != playerID)
			return errorResult("no such town");
		CreatureID creature(static_cast<int32_t>(action["creature"].Integer()));
		int amount = static_cast<int>(action["amount"].Integer());

		int level = -1;
		int available = 0;
		for(size_t i = 0; i < town->creatures.size(); ++i)
		{
			if(vstd::contains(town->creatures[i].second, creature))
			{
				level = static_cast<int>(i);
				available = town->creatures[i].first;
			}
		}
		if(level < 0)
			return errorResult("creature not recruitable in this town");

		vstd::amin(amount, available);
		vstd::amin(amount, cc.getResourceAmount().affordableCount(creature.toCreature()->getFullRecruitCost()));
		if(amount <= 0)
			return errorResult("nothing affordable to recruit");

		const auto * recruiter = recruitDestination(town, creature);
		if(!recruiter)
			return errorResult("no free army slot in the garrison or the visiting hero");

		cc.recruitCreatures(town, recruiter, creature, amount, level);
		auto result = okResult();
		result["amount"].Integer() = amount;
		result["into"].Integer() = recruiter->id.getNum();
		return result;
	}

	if(type == "transfer_army")
	{
		// Move every garrison stack of a town into the hero standing in it
		const auto * town = cc.getTown(ObjectInstanceID(static_cast<int32_t>(action["town"].Integer())));
		const auto * hero = cc.getHero(ObjectInstanceID(static_cast<int32_t>(action["hero"].Integer())));
		if(!town || town->getOwner() != playerID || !hero || hero->getOwner() != playerID)
			return errorResult("no such town or hero");
		if(town->getVisitingHero() != hero && town->getGarrisonHero() != hero)
			return errorResult("hero is not in that town");
		if(town->getGarrisonHero() == hero)
			return errorResult("hero is garrisoned; its army is already the town's");

		std::vector<std::pair<SlotID, const CCreature *>> stacks;
		for(const auto & [slot, stack] : town->Slots())
			if(stack->getType())
				stacks.emplace_back(slot, stack->getCreature());

		int moved = 0;
		for(const auto & [slot, creature] : stacks)
		{
			SlotID destination = hero->getSlotFor(creature);
			if(!destination.validSlot())
				continue;
			cc.mergeOrSwapStacks(town, hero, slot, destination);
			++moved;
		}
		auto result = okResult();
		result["stacks_moved"].Integer() = moved;
		return result;
	}

	if(type == "exchange")
	{
		const auto * hero = cc.getHero(ObjectInstanceID(static_cast<int32_t>(action["hero"].Integer())));
		const auto * other = cc.getHero(ObjectInstanceID(static_cast<int32_t>(action["other"].Integer())));
		if(!hero || hero->getOwner() != playerID || !other || other->getOwner() != playerID || hero == other)
			return errorResult("no such pair of our heroes");
		ServerStatus::PlannedExchange plan;
		plan.hero = hero->id;
		plan.other = other->id;
		plan.army = action["army"].isNull() ? "give" : action["army"].String();
		plan.artifacts = action["artifacts"].isNull() ? "give" : action["artifacts"].String();

		// Two heroes in one town (visiting and garrisoned) trade without meeting
		if(hero->getVisitedTown() && hero->getVisitedTown() == other->getVisitedTown())
		{
			plan.stacksMoved = transferBetween(cc, hero, other, plan.army, plan.artifacts);
			auto result = okResult();
			result["stacks_moved"].Integer() = plan.stacksMoved;
			return result;
		}

		if(inGarrison(hero))
			return errorResult("the hero is in a town's garrison and can't walk; swap_garrison first");
		if(other->getVisitedTown() || other->inBoat())
			return errorResult("the other hero is in a town or a boat; meet it elsewhere");
		status.setPlannedExchange(plan);
		JsonNode moved = moveHero(hero, other->visitablePos());
		auto done = status.plannedExchange();
		status.setPlannedExchange(std::nullopt);
		if(!moved["ok"].Bool())
			return moved;
		if(!done || done->stacksMoved < 0)
			return errorResult("the heroes did not meet (no exchange window)");
		auto result = okResult();
		result["stacks_moved"].Integer() = done->stacksMoved;
		result["artifacts_moved"].Bool() = done->artifactsMoved;
		return result;
	}

	if(type == "swap_garrison")
	{
		const auto * town = cc.getTown(ObjectInstanceID(static_cast<int32_t>(action["town"].Integer())));
		if(!town || town->getOwner() != playerID)
			return errorResult("no such town");
		if(const std::string problem = swapGarrisonProblem(cc, town); !problem.empty())
			return errorResult(problem);
		cc.swapGarrisonHero(town);
		status.waitTillFree();
		return okResult();
	}

	if(type == "leave_army")
	{
		const auto * town = cc.getTown(ObjectInstanceID(static_cast<int32_t>(action["town"].Integer())));
		const auto * hero = cc.getHero(ObjectInstanceID(static_cast<int32_t>(action["hero"].Integer())));
		if(!town || town->getOwner() != playerID || !hero || hero->getOwner() != playerID)
			return errorResult("no such town or hero");
		if(town->getVisitingHero() != hero)
			return errorResult("hero is not visiting that town");
		if(town->getGarrisonHero())
			return errorResult("the garrison has a hero; swap_garrison instead");
		const int moved = moveStacks(cc, hero, town, KeepBack::STRONGEST);
		auto result = okResult();
		result["stacks_moved"].Integer() = moved;
		return result;
	}

	if(type == "build_boat")
	{
		// object: one of our towns with a shipyard, or a shipyard we own
		const auto * object = cc.tryGetObj(ObjectInstanceID(static_cast<int32_t>(action["object"].Integer())));
		if(!object || object->getOwner() != playerID)
			return errorResult("no such object of ours");
		const auto * shipyard = dynamic_cast<const IShipyard *>(object);
		if(!shipyard)
			return errorResult("object cannot build boats");
		if(const auto * town = dynamic_cast<const CGTownInstance *>(object))
			if(!town->hasBuilt(BuildingID::SHIPYARD))
				return errorResult("town has no shipyard");
		if(shipyard->shipyardStatus() != IBoatGenerator::GOOD)
			return errorResult("boat cannot be built here now (already built, blocked or no water)");
		ResourceSet cost;
		shipyard->getBoatCost(cost);
		if(!cc.getResourceAmount().canAfford(cost))
			return errorResult("cannot afford a boat");
		cc.buildBoat(shipyard);
		return okResult();
	}

	if(type == "recruit_hero")
	{
		const auto * town = cc.getTown(ObjectInstanceID(static_cast<int32_t>(action["town"].Integer())));
		if(!town || town->getOwner() != playerID)
			return errorResult("no such town");
		if(const std::string problem = hireHeroProblem(cc, town); !problem.empty())
			return errorResult(problem);
		auto available = cc.getAvailableHeroes(town);
		const CGHeroInstance * chosen = available.front();
		if(action["hero_index"].isNumber())
		{
			auto index = static_cast<size_t>(action["hero_index"].Integer());
			if(index >= available.size())
				return errorResult("hero_index out of range");
			chosen = available[index];
		}
		cc.recruitHero(town, chosen);
		return okResult();
	}

	if(type == "trade_resources" || type == "send_resources")
	{
		const auto objectID = ObjectInstanceID(static_cast<int32_t>(action["market"].Integer()));
		const IMarket * market = nullptr;
		const CGHeroInstance * trader = nullptr;
		for(const auto & [candidate, hero] : resourceMarkets(cc))
			if(candidate->getObjInstanceID() == objectID)
			{
				market = candidate;
				trader = hero;
				break;
			}
		if(!market)
			return errorResult("no market there: use one of our towns with a marketplace, or a market one of our heroes stands on");
		if(type == "send_resources")
		{
			const auto recipients = giftRecipients(cc, *market);
			const auto recipient = std::ranges::find_if(recipients, [&](const PlayerColor & color){ return color.toString() == action["player"].String(); });
			if(recipient == recipients.end())
				return errorResult("this market can't send resources to that player");
			const auto resource = resourceByKey(action["resource"].String());
			if(!resource)
				return errorResult("unknown resource; use wood, mercury, ore, sulfur, crystal, gems or gold");
			const int64_t amount = action["amount"].Integer();
			if(const int64_t have = cc.getResourceAmount()[*resource]; amount > have)
				return errorResult("we have " + std::to_string(have) + " " + action["resource"].String());
			cc.trade(objectID, EMarketMode::RESOURCE_PLAYER, TradeItemSell(*resource), TradeItemBuy(*recipient), static_cast<ui32>(amount), trader);
			auto result = okResult();
			result["sent"].Integer() = amount;
			return result;
		}
		const auto sell = resourceByKey(action["sell"].String());
		const auto buy = resourceByKey(action["buy"].String());
		if(!sell || !buy)
			return errorResult("unknown resource; use wood, mercury, ore, sulfur, crystal, gems or gold");
		if(*sell == *buy)
			return errorResult("sell and buy are the same resource");
		const auto tradeable = market->availableItemsIds(EMarketMode::RESOURCE_RESOURCE);
		if(!vstd::contains(tradeable, TradeItemBuy(*sell)) || !vstd::contains(tradeable, TradeItemBuy(*buy)))
			return errorResult("this market does not trade that resource");
		int give = 0;
		int get = 0;
		if(!market->getOffer(sell->getNum(), buy->getNum(), give, get, EMarketMode::RESOURCE_RESOURCE) || give <= 0 || get <= 0)
			return errorResult("this market offers no such trade");
		const int64_t have = cc.getResourceAmount()[*sell];
		int64_t lots = std::min((action["amount"].Integer() + get - 1) / get, have / give);
		if(lots <= 0)
			return errorResult("one lot sells " + std::to_string(give) + " " + action["sell"].String() + " for " + std::to_string(get) + " "
				+ action["buy"].String() + "; we have " + std::to_string(have));
		cc.trade(objectID, EMarketMode::RESOURCE_RESOURCE, TradeItemSell(*sell), TradeItemBuy(*buy), static_cast<ui32>(lots * give), trader);
		auto result = okResult();
		result["sold"].Integer() = lots * give;
		result["bought"].Integer() = lots * get;
		return result;
	}

	if(type == "upgrade_creature")
	{
		const auto * army = ourArmy(cc, action["army"]);
		if(!army)
			return errorResult("no such hero or town of ours");
		const SlotID slot = armySlot(action["slot"]);
		if(!slot.validSlot() || !army->hasStackAtSlot(slot))
			return errorResult("no stack in that slot");
		UpgradeInfo info(army->getCreature(slot)->getId());
		cc.fillUpgradeInfo(army, slot, info);
		const auto & upgrades = info.getAvailableUpgrades();
		if(upgrades.empty())
			return errorResult("that stack can't be upgraded here");
		CreatureID target = upgrades.front();
		if(!action["creature"].isNull())
		{
			target = CreatureID(static_cast<int32_t>(action["creature"].Integer()));
			if(!vstd::contains(upgrades, target))
				return errorResult("not an upgrade of that stack here");
		}
		else if(upgrades.size() > 1)
			return errorResult("that stack has more than one upgrade; say which creature");
		const ResourceSet cost = info.getUpgradeCostsFor(target) * army->getStackCount(slot);
		if(!cc.getResourceAmount().canAfford(cost))
			return errorResult("the upgrade costs " + resourcesToJson(cost).toCompactString());
		cc.upgradeCreature(army, slot, target);
		auto result = okResult();
		result["creature"].String() = target.toCreature()->getJsonKey();
		result["cost"] = resourcesToJson(cost);
		return result;
	}

	if(type == "split_stack")
	{
		const auto * army = ourArmy(cc, action["army"]);
		if(!army)
			return errorResult("no such hero or town of ours");
		const SlotID slot = armySlot(action["slot"]);
		if(slot.validSlot() && army->hasStackAtSlot(slot) && action["count"].Integer() >= army->getStackCount(slot))
			return errorResult("a split leaves some of the stack in its slot; the stack has " + std::to_string(army->getStackCount(slot)));
		return moveCreatures(cc, army, army, slot, action["count"].Integer(), action["to_slot"]);
	}

	if(type == "transfer_stack")
	{
		const auto * from = ourArmy(cc, action["from"]);
		const auto * to = ourArmy(cc, action["to"]);
		if(!from || !to)
			return errorResult("no such hero or town of ours");
		if(from == to)
			return errorResult("from and to are the same army; use split_stack");
		if(!canArrange(from, to))
			return errorResult("these armies can't trade here: a town and its own heroes, or two heroes in one town; exchange meets elsewhere");
		const SlotID slot = armySlot(action["slot"]);
		const int64_t count = action["count"].isNull() && slot.validSlot() && from->hasStackAtSlot(slot) ? from->getStackCount(slot) : action["count"].Integer();
		return moveCreatures(cc, from, to, slot, count, action["to_slot"]);
	}

	if(type == "dismiss_stack")
	{
		const auto * army = ourArmy(cc, action["army"]);
		if(!army)
			return errorResult("no such hero or town of ours");
		const SlotID slot = armySlot(action["slot"]);
		if(!slot.validSlot() || !army->hasStackAtSlot(slot))
			return errorResult("no stack in that slot");
		if(army->stacksCount() == 1 && army->needsLastStack())
			return errorResult("a hero keeps at least one stack");
		cc.dismissCreature(army, slot);
		return okResult();
	}

	if(type == "equip_artifact" || type == "unequip_artifact")
	{
		const auto * hero = cc.getHero(ObjectInstanceID(static_cast<int32_t>(action["hero"].Integer())));
		if(!hero || hero->getOwner() != playerID)
			return errorResult("no such hero");
		std::vector<std::string> items;
		if(type == "equip_artifact")
		{
			for(const auto & info : hero->artifactsInBackpack)
				if(info.getArt())
					items.push_back(info.getArt()->getType()->getJsonKey());
		}
		else
		{
			for(const auto & [slot, info] : hero->artifactsWorn)
				if(!info.locked && info.getArt())
					items.push_back(info.getArt()->getType()->getJsonKey());
		}
		const auto key = resolveArtifactKey(action["artifact"].String(), items);
		if(!key)
			return errorResult("ambiguous artifact name; use the full mod:artifact key");
		if(type == "equip_artifact")
		{
			for(size_t i = 0; i < hero->artifactsInBackpack.size(); ++i)
			{
				const auto * artifact = hero->artifactsInBackpack[i].getArt();
				if(!artifact || artifact->getType()->getJsonKey() != *key)
					continue;
				const auto slots = equipSlots(hero, artifact->getTypeId());
				if(slots.empty())
					return errorResult("the hero has no slot that can take it");
				const auto slot = action["target_slot"].isNull() ? slots.front() : ArtifactPosition(static_cast<int>(action["target_slot"].Integer()));
				if(!vstd::contains(slots, slot))
					return errorResult("the artifact cannot be equipped in that slot");
				const auto * replaced = hero->getArt(slot);
				auto result = okResult();
				result["to_slot"].Integer() = slot.getNum();
				if(replaced)
					result["to_backpack"].String() = replaced->getType()->getJsonKey();
				cc.swapArtifacts(ArtifactLocation(hero->id, ArtifactPosition(ArtifactPosition::BACKPACK_START + static_cast<int>(i))), ArtifactLocation(hero->id, slot));
				return result;
			}
			return errorResult("not in the hero's backpack");
		}
		bool worn = false;
		for(const auto & [slot, info] : hero->artifactsWorn)
		{
			if(info.locked || !info.getArt() || info.getArt()->getType()->getJsonKey() != *key)
				continue;
			worn = true;
			if(!canUnequip(hero, slot))
				continue;
			cc.swapArtifacts(ArtifactLocation(hero->id, slot), ArtifactLocation(hero->id, ArtifactUtils::getArtBackpackPosition(hero, info.getArt()->getTypeId())));
			return okResult();
		}
		return errorResult(worn ? "it can't go to the backpack (a war machine, the spellbook, or the backpack is full)" : "the hero doesn't wear it");
	}

	if(type == "buy_artifact")
	{
		const auto * hero = cc.getHero(ObjectInstanceID(static_cast<int32_t>(action["hero"].Integer())));
		if(!hero || hero->getOwner() != playerID)
			return errorResult("no such hero");
		const auto sale = artifactsForSale(cc, hero);
		std::vector<std::string> items;
		for(const auto & artifact : sale)
			items.push_back(artifact.toArtifact()->getJsonKey());
		const auto key = resolveArtifactKey(action["artifact"].String(), items);
		if(!key)
			return errorResult("ambiguous artifact name; use the full mod:artifact key");
		for(const auto & artifact : sale)
		{
			if(artifact.toArtifact()->getJsonKey() != *key)
				continue;
			const int price = artifactPrice(artifact);
			if(cc.getResourceAmount()[EGameResID::GOLD] < price)
				return errorResult("needs " + std::to_string(price) + " gold");
			cc.buyArtifact(hero, artifact);
			auto result = okResult();
			result["cost"].Integer() = price;
			return result;
		}
		return errorResult("not on sale for this hero: a spellbook at its town's mage guild, war machines at buildings that sell them to a visiting hero");
	}

	if(type == "dig")
	{
		const auto * hero = cc.getHero(ObjectInstanceID(static_cast<int32_t>(action["hero"].Integer())));
		if(!hero || hero->getOwner() != playerID)
			return errorResult("no such hero");
		switch(hero->diggingStatus())
		{
			case EDiggingStatus::CAN_DIG:
				break;
			case EDiggingStatus::LACK_OF_MOVEMENT:
				return errorResult("digging needs the hero's full movement for the day");
			case EDiggingStatus::BACKPACK_IS_FULL:
				return errorResult("the hero has no room for the Grail");
			case EDiggingStatus::TILE_OCCUPIED:
				return errorResult("this tile was dug already or has an object");
			default:
				return errorResult("can't dig on this terrain");
		}
		const ObjectInstanceID heroID = hero->id;
		const bool hadGrail = hero->hasArt(ArtifactID::GRAIL);
		cc.dig(hero);
		status.waitTillFree();
		auto result = okResult();
		hero = cc.getHero(heroID);
		result["found_grail"].Bool() = hero && !hadGrail && hero->hasArt(ArtifactID::GRAIL);
		return result;
	}

	return errorResult("unknown action type '" + type + "'");
}

JsonNode ActionExecutor::moveHero(const CGHeroInstance * hero, const int3 & destination)
{
	status.waitTillFree();
	const PlayerColor playerID = *cc.getPlayerID();
	const ObjectInstanceID heroID = hero->id;
	const int3 start = hero->visitablePos();

	auto heroStillOurs = [&]() -> const CGHeroInstance *
	{
		const auto * h = cc.getHero(heroID);
		return h && h->getOwner() == playerID ? h : nullptr;
	};

	if(start == destination)
	{
		cc.moveHero(hero, hero->convertFromVisitablePos(destination), false);
		status.waitTillFree();
		return okResult();
	}

	CGPath path;
	paths.invalidatePaths();
	if(!paths.getPathsInfo(hero)->getPath(path, destination) || path.nodes.empty())
		return errorResult("no path");

	// path.nodes runs from the destination (index 0) back to the hero (last index)
	int steps = 0;
	for(int i = static_cast<int>(path.nodes.size()) - 1; i > 0; --i)
	{
		const CGPathNode & current = path.nodes[i];
		const CGPathNode & next = path.nodes[i - 1];

		hero = heroStillOurs();
		if(!hero)
			break;
		if(hero->visitablePos() != current.coord)
			break; // something on the way stopped us
		if(next.turns > 0)
			break; // out of movement points for today
		if(next.isTeleportAction())
		{
			// The hero stands on the entrance; entering it opens the exit dialog, which picks this exit
			status.setPlannedTeleportExit(next.coord);
			cc.moveHero(hero, hero->pos, false);
			status.waitTillFree();
			status.setPlannedTeleportExit(int3(-1));
			++steps;
			continue;
		}

		// Air needs transit; so does stepping onto a teleport we are about to enter on the next step,
		// so the hero waits on it instead of visiting it (and picking an exit) right away
		bool transit = next.layer == EPathfindingLayer::AIR || (i >= 2 && path.nodes[i - 2].isTeleportAction());
		cc.moveHero(hero, hero->convertFromVisitablePos(next.coord), transit, next.layer);
		status.waitTillFree();
		++steps;
	}

	auto result = okResult();
	result["steps"].Integer() = steps;
	hero = heroStillOurs();
	result["hero_alive"].Bool() = hero != nullptr;
	if(hero)
	{
		result["pos"] = tileToJson(hero->visitablePos());
		result["arrived"].Bool() = hero->visitablePos() == destination;
	}
	return result;
}
}
