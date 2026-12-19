/*
 * PlayerView.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "PlayerView.h"

#include "AICoreJson.h"
#include "ActionExecutor.h"
#include "GameReference.h"
#include "MapGrid.h"

#include "../../lib/CCreatureHandler.h"
#include "../../lib/CPlayerState.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/IGameSettings.h"
#include "../../lib/RoadHandler.h"
#include "../../lib/TerrainHandler.h"
#include "../../lib/callback/CCallback.h"
#include "../../lib/CSkillHandler.h"
#include "../../lib/constants/StringConstants.h"
#include "../../lib/entities/artifact/CArtifact.h"
#include "../../lib/entities/hero/CHeroClass.h"
#include "../../lib/gameState/InfoAboutArmy.h"
#include "../../lib/spells/CSpellHandler.h"
#include "../../lib/entities/building/CBuilding.h"
#include "../../lib/entities/faction/CTown.h"
#include "../../lib/entities/hero/CHero.h"
#include "../../lib/mapObjectConstructors/CObjectClassesHandler.h"
#include "../../lib/mapObjectConstructors/CommonConstructors.h"
#include "../../lib/mapObjects/CGCreature.h"
#include "../../lib/mapObjects/CGDwelling.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/mapObjects/CRewardableObject.h"
#include "../../lib/mapObjects/IOwnableObject.h"
#include "../../lib/mapObjects/MiscObjects.h"
#include "../../lib/mapping/CMapHeader.h"
#include "../../lib/mapping/TerrainTile.h"
#include "../../lib/networkPacks/Component.h"
#include "../../lib/pathfinder/CGPathNode.h"
#include "../../lib/pathfinder/PathfinderCache.h"
#include "../../lib/texts/CompositeTranslator.h"
#include "../../lib/texts/MetaString.h"

#include <numbers>

namespace AICore
{
namespace
{
/// Resolves the map's own texts (custom names, quests, description) before the game's
CompositeTranslator mapTranslator(const CMapHeader & header)
{
	CompositeTranslator translator;
	translator.install(header.texts);
	return translator;
}

/// Ids of our heroes for which the object counts as visited (objects that track visits per hero or per hero's bonus)
JsonNode visitedBy(const CGObjectInstance * obj, const std::vector<const CGHeroInstance *> & heroes)
{
	JsonNode result;
	result.Vector();
	for(const auto * hero : heroes)
		if(obj->wasVisited(hero))
			result.Vector().emplace_back(static_cast<int64_t>(hero->id.getNum()));
	return result;
}

/// The creatures of a dwelling as its right-click window shows them: types, and the available count where shown
JsonNode dwellingCreatures(const CGObjectInstance * obj, PlayerColor player)
{
	JsonNode result;
	result.Vector();
	if(!dynamic_cast<const CGDwelling *>(obj))
		return result;
	for(const auto & component : obj->getPopupComponents(player))
	{
		if(component.type != ComponentType::CREATURE)
			continue;
		const auto creature = component.subType.as<CreatureID>();
		if(!creature.hasValue())
			continue;
		JsonNode entry;
		entry["creature"].String() = creature.toCreature()->getJsonKey();
		if(component.value)
			entry["available"].Integer() = *component.value;
		result.Vector().push_back(entry);
	}
	return result;
}

std::string tileWords(const int3 & tile)
{
	return std::to_string(tile.x) + "," + std::to_string(tile.y) + "," + std::to_string(tile.z);
}

std::string buildingName(const BuildingID & building)
{
	static const std::map<BuildingID, std::string> names = {
		{BuildingID::VILLAGE_HALL, "villageHall"}, {BuildingID::TOWN_HALL, "townHall"}, {BuildingID::CITY_HALL, "cityHall"},
		{BuildingID::CAPITOL, "capitol"}, {BuildingID::FORT, "fort"}, {BuildingID::CITADEL, "citadel"},
		{BuildingID::CASTLE, "castle"}, {BuildingID::GRAIL, "grail"}};
	auto name = names.find(building);
	return name == names.end() ? "building #" + std::to_string(building.getNum()) : name->second;
}

/// The object a victory or defeat condition names, with its place, if the player can see it; else that it is not explored
std::string targetWords(CCallback & cc, const EventCondition & condition, const ITranslator & translator)
{
	const CGObjectInstance * target = condition.objectID.hasValue() ? cc.tryGetObj(condition.objectID) : nullptr;
	if(target)
	{
		const std::string name = target->ID == Obj::HERO ? dynamic_cast<const CGHeroInstance *>(target)->getHeroType()->getNameTranslated()
			: GameReference::plainText(target->getObjectName().toString(&translator));
		return name + " at " + tileWords(target->visitablePos());
	}
	if(cc.isInTheMap(condition.position) && cc.isVisible(condition.position))
		return "at " + tileWords(condition.position);
	return "at a place you have not explored";
}

/// One condition of a victory or defeat event in words; empty for conditions the rules already state
std::string conditionWords(CCallback & cc, const EventCondition & condition, bool negated, const ITranslator & translator)
{
	const std::string no = negated ? "not: " : "";
	switch(condition.condition)
	{
		case EventCondition::HAVE_ARTIFACT:
			return no + "a hero of yours carries the artifact " + condition.objectType.as<ArtifactID>().toArtifact()->getJsonKey();
		case EventCondition::HAVE_CREATURES:
			return no + "your heroes and towns hold " + std::to_string(condition.value) + " " + condition.objectType.as<CreatureID>().toCreature()->getJsonKey() + " in all";
		case EventCondition::HAVE_RESOURCES:
		{
			const auto resource = condition.objectType.as<GameResID>().getNum();
			const std::string name = resource >= 0 && resource < GameConstants::RESOURCE_QUANTITY ? GameConstants::RESOURCE_NAMES.at(resource) : "resource #" + std::to_string(resource);
			return no + "you have " + std::to_string(condition.value) + " " + name;
		}
		case EventCondition::HAVE_BUILDING:
			return no + "you have built " + buildingName(condition.objectType.as<BuildingID>())
				+ (condition.objectID.hasValue() || cc.isInTheMap(condition.position) ? " in the town " + targetWords(cc, condition, translator) : " in any of your towns");
		case EventCondition::CONTROL:
		case EventCondition::CONTROL_CURRENT:
		{
			const std::string type = condition.objectType.as<MapObjectID>().toEnum() == Obj::HERO ? "hero" : condition.objectType.as<MapObjectID>().toEnum() == Obj::TOWN ? "town" : MapObjectID::encode(condition.objectType.as<MapObjectID>().getNum());
			if(!condition.objectID.hasValue() && !cc.isInTheMap(condition.position))
				return (negated ? "you do not own every " : "you own every ") + type;
			return (negated ? "you do not own the " : "you own the ") + type + " " + targetWords(cc, condition, translator);
		}
		case EventCondition::DESTROY:
		{
			const std::string type = condition.objectType.as<MapObjectID>().toEnum() == Obj::HERO ? "hero" : condition.objectType.as<MapObjectID>().toEnum() == Obj::MONSTER ? "monster" : MapObjectID::encode(condition.objectType.as<MapObjectID>().getNum());
			if(!condition.objectID.hasValue() && !cc.isInTheMap(condition.position))
				return no + "every " + type + " is defeated";
			return no + "the " + type + " " + targetWords(cc, condition, translator) + " is defeated";
		}
		case EventCondition::TRANSPORT:
			return no + "a hero of yours brings the artifact " + condition.objectType.as<ArtifactID>().toArtifact()->getJsonKey() + " to the town " + targetWords(cc, condition, translator);
		case EventCondition::DAYS_PASSED:
			return no + "day " + std::to_string(condition.value) + " has passed";
		default:
			return {};
	}
}

const char * fortName(int level)
{
	static const std::array<const char *, 4> names = {"none", "fort", "citadel", "castle"};
	return names.at(std::clamp(level, 0, 3));
}
}

PlayerView::PlayerView(CCallback & cc, PathfinderCache & paths)
	: cc(cc)
	, paths(paths)
{
}

JsonNode PlayerView::describeHero(const CGHeroInstance * hero) const
{
	JsonNode result;
	result["id"].Integer() = hero->id.getNum();
	result["name"].String() = hero->getHeroType()->getNameTranslated();
	result["type"].String() = hero->getHeroType()->getJsonKey();
	result["pos"] = tileToJson(hero->visitablePos());
	result["movement"].Integer() = hero->movementPointsRemaining();
	result["mana"].Integer() = hero->mana;
	result["level"].Integer() = hero->level;
	result["experience"].Integer() = hero->exp;
	result["army"] = armyToJson(*hero);
	result["strength"].Integer() = static_cast<int64_t>(hero->getArmyStrength());
	result["in_town"].Integer() = hero->getVisitedTown() ? hero->getVisitedTown()->id.getNum() : -1;
	result["in_boat"].Bool() = hero->inBoat();
	result["in_garrison"].Bool() = ActionExecutor::inGarrison(hero);

	for(size_t i = 0; i < NPrimarySkill::names.size(); ++i)
		result["primary"][NPrimarySkill::names[i]].Integer() = hero->getPrimSkillLevel(PrimarySkill(static_cast<int>(i)));
	result["skills"].Vector();
	for(const auto & [skill, level] : hero->secSkills)
	{
		JsonNode entry;
		entry["skill"].String() = skill.toSkill()->getJsonKey();
		entry["level"].String() = NSecondarySkill::levels.at(level);
		result["skills"].Vector().push_back(entry);
	}
	result["adventure_spells"] = ActionExecutor::adventureSpells(cc, hero);
	result["spells"].Vector();
	for(const auto & spell : hero->getSpellsInSpellbook())
		result["spells"].Vector().emplace_back(spell.toSpell()->getJsonKey());
	result["artifacts"].Vector();
	for(const auto & [position, slot] : hero->artifactsWorn)
		if(!slot.locked && slot.getArt())
			result["artifacts"].Vector().emplace_back(slot.getArt()->getType()->getJsonKey());
	return result;
}

JsonNode PlayerView::describeTown(const CGTownInstance * town) const
{
	JsonNode result;
	result["id"].Integer() = town->id.getNum();
	result["name"].String() = town->getObjectName().toString(LIBRARY->staticTexts());
	result["faction"].String() = town->getFaction()->getJsonKey();
	result["pos"] = tileToJson(town->visitablePos());
	result["built_today"].Bool() = town->built >= cc.getSettings().getInteger(EGameSettings::TOWNS_BUILDINGS_PER_TURN_CAP);
	result["visiting_hero"].Integer() = town->getVisitingHero() ? town->getVisitingHero()->id.getNum() : -1;
	result["garrison_hero"].Integer() = town->getGarrisonHero() ? town->getGarrisonHero()->id.getNum() : -1;
	result["has_shipyard"].Bool() = town->hasBuilt(BuildingID::SHIPYARD);
	result["garrison"] = armyToJson(*town);
	result["garrison_strength"].Integer() = static_cast<int64_t>(town->getArmyStrength());

	const std::string hireProblem = ActionExecutor::hireHeroProblem(cc, town);
	result["hire_hero"].String() = hireProblem.empty() ? "possible" : hireProblem;

	result["built"].Vector();
	for(const auto & buildingID : town->getBuildings())
	{
		auto it = town->getTown()->buildings.find(buildingID);
		if(it != town->getTown()->buildings.end())
			result["built"].Vector().emplace_back(it->second->getJsonKey());
	}

	result["can_build"].Vector();
	for(const auto & [buildingID, building] : town->getTown()->buildings)
	{
		if(town->hasBuilt(buildingID))
			continue;
		if(!ActionExecutor::canBuildNow(cc, town, buildingID))
			continue;
		JsonNode entry;
		entry["id"].Integer() = buildingID.getNum();
		entry["name"].String() = building->getJsonKey();
		entry["cost"] = resourcesToJson(building->resources);
		// Effects that are plain numbers: daily income it adds (an upgrade replaces what it upgrades), the creatures a dwelling adds per week
		TResources income = building->produce;
		if(building->upgrade != BuildingID::NONE)
			if(auto upgraded = town->getTown()->buildings.find(building->upgrade); upgraded != town->getTown()->buildings.end())
				income -= upgraded->second->produce;
		if(income.nonZero())
			entry["income_change"] = resourcesToJson(income);
		if(const auto * creature = GameReference::dwellingCreature(*town, buildingID))
		{
			entry["dwelling"]["creature"].String() = creature->getJsonKey();
			entry["dwelling"]["growth"].Integer() = creature->getGrowth();
			// lets the town recruit the upgraded creature; growth is the level's
			entry["dwelling"]["upgrade"].Bool() = BuildingID::getUpgradeNoFromDwelling(buildingID) > 0;
		}
		result["can_build"].Vector().push_back(entry);
	}

	result["recruit"].Vector();
	for(size_t level = 0; level < town->creatures.size(); ++level)
	{
		const auto & [available, creatureIDs] = town->creatures[level];
		if(creatureIDs.empty())
			continue;
		for(const auto & creatureID : creatureIDs)
		{
			const auto * creature = creatureID.toCreature();
			JsonNode entry;
			entry["level"].Integer() = static_cast<int64_t>(level);
			entry["creature"].String() = creature->getJsonKey();
			entry["creature_id"].Integer() = creatureID.getNum();
			entry["available"].Integer() = available;
			entry["cost"] = resourcesToJson(creature->getFullRecruitCost());
			entry["ai_value"].Integer() = creature->getAIValue(); // per creature, the unit of "strength"
			result["recruit"].Vector().push_back(entry);
		}
	}
	return result;
}

JsonNode PlayerView::describeState(const JsonNode & lastResult) const
{
	const PlayerColor playerID = *cc.getPlayerID();

	JsonNode state;
	state["type"].String() = "state";
	state["player"].String() = playerID.toString();
	state["day"].Integer() = cc.getCalendar().getCurrentDay();
	state["resources"] = resourcesToJson(cc.getResourceAmount());
	if(!lastResult.isNull())
		state["last_result"] = lastResult;

	const PlayerState * me = cc.getPlayerState(playerID);
	ResourceSet income;
	for(const auto * object : me->getOwnedObjects())
		if(const auto * ownable = object->asOwnable())
			income += ownable->dailyIncome();
	state["income"] = resourcesToJson(income);
	state["days_without_town"].Integer() = me->daysWithoutCastle.value_or(0);
	state["game"] = describeGame();

	auto heroes = cc.getHeroesInfo();
	state["heroes"].Vector();
	for(const auto * hero : heroes)
		state["heroes"].Vector().push_back(describeHero(hero));

	state["towns"].Vector();
	for(const auto * town : cc.getTownsInfo())
		state["towns"].Vector().push_back(describeTown(town));

	state["map"] = mapToJson(buildMapGrid(cc, MapSymbols::shipped()), MapSymbols::shipped(), minimapCells);

	// Paths are computed once per hero and reused for every object below
	std::vector<std::pair<const CGHeroInstance *, std::shared_ptr<const CPathsInfo>>> heroPaths;
	std::vector<std::unique_ptr<HeroRoutes>> heroRoutes;
	for(const auto * hero : heroes)
	{
		heroPaths.emplace_back(hero, paths.getPathsInfo(hero));
		heroRoutes.push_back(std::make_unique<HeroRoutes>(cc, hero, *heroPaths.back().second));
	}

	// Exploration hints: per hero and per compass direction, the cheapest tile within 3 days that borders
	// unexplored fog, with how many unexplored tiles lie around it
	static const std::array<std::string, 8> DIRECTIONS = {"east", "southeast", "south", "southwest", "west", "northwest", "north", "northeast"};
	int3 mapDims = cc.getMapSize();
	auto hiddenAround = [&](const int3 & tile, int radius)
	{
		int hidden = 0;
		for(int dx = -radius; dx <= radius; ++dx)
		for(int dy = -radius; dy <= radius; ++dy)
		{
			int3 n(tile.x + dx, tile.y + dy, tile.z);
			if(cc.isInTheMap(n) && !cc.isVisible(n))
				++hidden;
		}
		return hidden;
	};
	for(size_t i = 0; i < heroPaths.size(); ++i)
	{
		const auto & [hero, heroPathsInfo] = heroPaths[i];
		const int3 from = hero->visitablePos();
		std::map<std::pair<int, size_t>, std::pair<float, int3>> best; // (level, direction) -> cheapest tile
		for(int z = 0; z < mapDims.z; ++z)
		for(int x = 0; x < mapDims.x; ++x)
		for(int y = 0; y < mapDims.y; ++y)
		{
			int3 tile(x, y, z);
			const CGPathNode * node = heroPathsInfo->getPathInfo(tile);
			if(!node || !node->reachable() || node->turns > 3 || tile == from)
				continue;
			if(node->accessible != EPathAccessibility::ACCESSIBLE || hiddenAround(tile, 1) == 0)
				continue;
			const double angle = std::atan2(static_cast<double>(tile.y - from.y), static_cast<double>(tile.x - from.x));
			const auto direction = static_cast<size_t>(std::lround(angle / (std::numbers::pi / 4) + 8)) % 8;
			auto key = std::make_pair(z, direction);
			auto it = best.find(key);
			if(it == best.end() || node->cost < it->second.first)
				best[key] = {node->cost, tile};
		}
		std::vector<std::pair<float, std::pair<size_t, int3>>> spots;
		for(const auto & [key, value] : best)
			spots.push_back({value.first, {key.second, value.second}});
		std::sort(spots.begin(), spots.end(), [](const auto & a, const auto & b){ return a.first < b.first; });
		JsonNode frontier;
		frontier.Vector();
		for(const auto & [cost, spot] : spots)
		{
			const auto & [direction, tile] = spot;
			JsonNode entry;
			entry["pos"] = tileToJson(tile);
			entry["cost"].Float() = cost;
			entry["turns"].Integer() = heroPathsInfo->getPathInfo(tile)->turns;
			entry["movement_left"].Integer() = heroPathsInfo->getPathInfo(tile)->moveRemains;
			entry["direction"].String() = tile.z != from.z ? "other level, " + DIRECTIONS[direction] : DIRECTIONS[direction];
			entry["unexplored"].Integer() = hiddenAround(tile, 3);
			frontier.Vector().push_back(entry);
		}
		state["heroes"].Vector()[i]["frontier"] = frontier;
	}

	// Every visible visitable object, with how far each of our heroes is from it
	state["objects"].Vector();
	std::set<ObjectInstanceID> seen;
	for(int z = 0; z < mapDims.z; ++z)
	for(int x = 0; x < mapDims.x; ++x)
	for(int y = 0; y < mapDims.y; ++y)
	{
		int3 tile(x, y, z);
		if(!cc.isVisible(tile))
			continue;
		for(const auto * obj : cc.getVisitableObjs(tile))
		{
			if(!obj || !seen.insert(obj->id).second)
				continue;
			if(obj->visitablePos() != tile)
				continue;

			JsonNode entry;
			entry["id"].Integer() = obj->id.getNum();
			entry["type"].String() = obj->getTypeName();
			entry["subtype"].String() = obj->getSubtypeName();
			entry["pos"] = tileToJson(tile);
			entry["owner"].String() = obj->getOwner().isValidPlayer() ? obj->getOwner().toString() : "neutral";
			if(obj->getOwner() != playerID)
			{
				if(obj->wasVisited(playerID))
					entry["visited"].Bool() = true;
				else if(JsonNode visitors = visitedBy(obj, heroes); !visitors.Vector().empty())
					entry["visited_by"] = visitors;
			}
			if(JsonNode creatures = dwellingCreatures(obj, playerID); !creatures.Vector().empty())
				entry["dwelling"] = creatures;
			// Army strength (sum of the creatures' AI values): exact for our own objects, else as far as the game shows the army
			if(obj->getOwner() == playerID)
			{
				if(const auto * armed = dynamic_cast<const CArmedInstance *>(obj); armed && armed->stacksCount() > 0)
					entry["strength"].Integer() = static_cast<int64_t>(armed->getArmyStrength());
			}
			else
				describeOtherArmy(obj, entry, heroes);

			JsonNode reach;
			reach.Struct();
			for(size_t i = 0; i < heroPaths.size(); ++i)
			{
				const auto & [hero, heroPathsInfo] = heroPaths[i];
				const CGPathNode * node = heroPathsInfo->getPathInfo(tile);
				if(!node || !node->reachable() || hero->visitablePos() == tile)
					continue;
				const Route route = heroRoutes[i]->to(tile);
				if(!route)
					continue;
				JsonNode heroReach;
				heroReach["reachable"].Bool() = true;
				heroReach["days"].Integer() = node->turns;
				heroReach["movement"].Integer() = routeMovement(*route);
				heroReach["turns"].Integer() = node->turns;
				heroReach["cost"].Float() = node->cost;
				heroReach["movement_left"].Integer() = node->moveRemains; // on arrival, in the day the hero arrives
				reach[std::to_string(hero->id.getNum())] = heroReach;
			}
			entry["reach"] = reach;
			state["objects"].Vector().push_back(entry);
		}
	}

	return state;
}

const CGHeroInstance * PlayerView::visionsViewer(const CGObjectInstance * obj, BonusSubtypeID subtype, const std::vector<const CGHeroInstance *> & heroes)
{
	for(const auto * hero : heroes)
		if(hero->hasVisions(obj, subtype))
			return hero;
	return nullptr;
}

void PlayerView::describeOtherArmy(const CGObjectInstance * obj, JsonNode & entry, const std::vector<const CGHeroInstance *> & heroes) const
{
	// What a player sees of the army in the game's windows; its strength is estimated from the same view
	auto viewer = [&](BonusSubtypeID subtype)
	{
		return visionsViewer(obj, subtype, heroes);
	};
	std::optional<ArmyDescriptor> army;
	if(obj->ID == Obj::HERO)
	{
		InfoAboutHero info;
		if(cc.getHeroInfo(obj, info, viewer(BonusCustomSubtype::visionsHeroes)))
		{
			army = info.army;
			if(info.hclass)
				entry["hero_class"].String() = info.hclass->getJsonKey();
			if(info.details)
				for(size_t i = 0; i < NPrimarySkill::names.size() && i < info.details->primskills.size(); ++i)
					entry["primary"][NPrimarySkill::names[i]].Integer() = info.details->primskills[i];
		}
	}
	else if(obj->ID == Obj::TOWN || obj->ID == Obj::GARRISON || obj->ID == Obj::GARRISON2)
	{
		InfoAboutTown info;
		if(cc.getTownInfo(obj, info, viewer(BonusCustomSubtype::visionsTowns)))
			army = info.army;
	}
	else if(obj->ID == Obj::MONSTER)
		army = ArmyDescriptor(dynamic_cast<const CArmedInstance *>(obj), viewer(BonusCustomSubtype::visionsMonsters) != nullptr);
	else if(const auto * armed = dynamic_cast<const CArmedInstance *>(obj); armed && armed->stacksCount() > 0)
	{
		// A mine's hover text names its guards roughly; a bank's window lists its guards once scouted, if the game settings show them
		const auto * rewardable = dynamic_cast<const CRewardableObject *>(obj);
		if(obj->ID == Obj::MINE || obj->ID == Obj::ABANDONED_MINE)
			army = ArmyDescriptor(armed, false);
		else if(rewardable && rewardable->wasScouted(*cc.getPlayerID()) && cc.getSettings().getBoolean(EGameSettings::BANKS_SHOW_GUARDS_COMPOSITION))
			army = ArmyDescriptor(armed, true);
	}

	if(!army)
		return;
	entry["army"] = armyDescriptorToJson(*army);
	if(!army->empty())
		entry["strength"].Integer() = army->getStrength();
}

JsonNode PlayerView::describeTile(const int3 & tile) const
{
	const PlayerColor playerID = *cc.getPlayerID();
	const auto heroes = cc.getHeroesInfo();
	const CompositeTranslator translator = mapTranslator(*cc.getMapHeader());
	const TerrainTile * terrain = cc.getTile(tile);

	JsonNode result;
	result["tile"] = tileToJson(tile);
	result["terrain"].String() = terrain->getTerrain()->getJsonKey().substr(terrain->getTerrain()->getJsonKey().rfind(':') + 1);
	if(terrain->getTerrain()->isPassable())
		result["terrain_cost"].Integer() = terrain->getTerrain()->moveCost;
	if(terrain->hasRoad())
	{
		result["road"].String() = terrain->getRoad()->getJsonKey().substr(terrain->getRoad()->getJsonKey().rfind(':') + 1);
		result["road_cost"].Integer() = terrain->getRoad()->movementCost;
	}
	if(terrain->hasFavorableWinds())
		result["favorable_winds"].Bool() = true;

	std::vector<const CGObjectInstance *> objects;
	std::set<ObjectInstanceID> seen;
	auto addObjects = [&](const std::vector<const CGObjectInstance *> & found)
	{
		for(const auto * obj : found)
			if(obj && seen.insert(obj->id).second)
				objects.push_back(obj);
	};
	addObjects(cc.getVisitableObjs(tile));
	addObjects(cc.getBlockingObjs(tile));

	result["objects"].Vector();
	for(const auto * obj : objects)
	{
		JsonNode entry;
		entry["id"].Integer() = obj->id.getNum();
		entry["type"].String() = obj->getTypeName();
		entry["subtype"].String() = obj->getSubtypeName();
		entry["name"].String() = GameReference::plainText(obj->getObjectName().toString(&translator));
		entry["owner"].String() = obj->getOwner().isValidPlayer() ? obj->getOwner().toString() : "neutral";
		if(obj->getOwner() == playerID)
		{
			result["objects"].Vector().push_back(entry);
			continue;
		}
		if(obj->wasVisited(playerID))
			entry["visited"].Bool() = true;
		else if(JsonNode visitors = visitedBy(obj, heroes); !visitors.Vector().empty())
			entry["visited_by"] = visitors;

		describeOtherArmy(obj, entry, heroes);
		if(obj->ID == Obj::HERO)
		{
			InfoAboutHero info;
			if(cc.getHeroInfo(obj, info, visionsViewer(obj, BonusCustomSubtype::visionsHeroes, heroes)) && info.details)
			{
				entry["mana"].Integer() = info.details->mana;
				entry["morale"].Integer() = info.details->morale;
				entry["luck"].Integer() = info.details->luck;
			}
		}
		else if(obj->ID == Obj::TOWN)
		{
			InfoAboutTown info;
			if(cc.getTownInfo(obj, info, visionsViewer(obj, BonusCustomSubtype::visionsTowns, heroes)))
			{
				if(info.tType)
					entry["faction"].String() = info.tType->getFaction()->getJsonKey();
				entry["fort"].String() = fortName(info.fortLevel);
				if(info.details)
				{
					entry["hall_level"].Integer() = info.details->hallLevel;
					entry["gold_income"].Integer() = info.details->goldIncome;
					entry["garrisoned_hero"].Bool() = info.details->garrisonedHero;
				}
			}
		}
		else if(obj->ID != Obj::GARRISON && obj->ID != Obj::GARRISON2)
		{
			// The right-click window: its text (for monsters, as a hero with Visions sees it) and components
			const CGHeroInstance * viewer = obj->ID == Obj::MONSTER ? visionsViewer(obj, BonusCustomSubtype::visionsMonsters, heroes) : nullptr;
			const MetaString text = viewer ? obj->getPopupText(viewer) : obj->getPopupText(playerID);
			if(std::string popup = GameReference::plainText(text.toString(&translator)); popup != entry["name"].String())
				entry["text"].String() = popup;
			for(const auto & component : obj->getPopupComponents(playerID))
				entry["shows"].Vector().emplace_back(componentLabel(component));
			if(const auto * teleport = dynamic_cast<const CGTeleport *>(obj))
			{
				// The teleporter window marks the entrances and exits of its channel that the player can see
				auto exits = teleport->getAllExits(true);
				for(const auto & id : exits)
					if(const auto * exit = cc.tryGetObj(id))
						entry["exits"].Vector().push_back(tileToJson(exit->visitablePos()));
				for(const auto & id : teleport->getAllEntrances(true))
					if(const auto * entrance = cc.tryGetObj(id); entrance && !vstd::contains(exits, id))
						entry["entrances"].Vector().push_back(tileToJson(entrance->visitablePos()));
			}
			if(obj->ID == Obj::KEYMASTER || obj->ID == Obj::BORDERGUARD || obj->ID == Obj::BORDER_GATE)
			{
				// The keymaster window marks the visible tents, guards and gates of the same colour
				for(const auto * other : cc.getAllVisitableObjs())
					if(other != obj && other->subID == obj->subID
						&& (other->ID == Obj::KEYMASTER || other->ID == Obj::BORDERGUARD || other->ID == Obj::BORDER_GATE))
						entry["same_colour"].Vector().push_back(tileToJson(other->visitablePos()));
			}
		}
		result["objects"].Vector().push_back(entry);
	}

	// A hero that steps onto the tile is attacked by these monsters
	result["guarded_by"].Vector();
	for(const auto * monster : cc.getGuardingCreatures(tile))
		if(monster && cc.isVisible(monster->visitablePos()))
			result["guarded_by"].Vector().emplace_back(static_cast<int64_t>(monster->id.getNum()));
	return result;
}

JsonNode PlayerView::describeGame() const
{
	const PlayerColor playerID = *cc.getPlayerID();
	const CMapHeader * header = cc.getMapHeader();

	JsonNode game;
	game["map_size"].String() = std::to_string(header->width) + "x" + std::to_string(header->height) + (header->levels() > 1 ? ", " + std::to_string(header->levels()) + " levels" : "");
	game["victory"].String() = header->victoryMessage.toString(LIBRARY->staticTexts());
	game["defeat"].String() = header->defeatMessage.toString(LIBRARY->staticTexts());
	for(const auto & event : header->triggeredEvents)
	{
		if(event.effect.type != EventEffect::DEFEAT)
			continue;
		event.trigger.morph([&](const EventCondition & condition) -> EventExpression::Variant
		{
			if(condition.condition == EventCondition::DAYS_WITHOUT_TOWN)
				game["days_without_town_limit"].Integer() = condition.value;
			return condition;
		});
	}

	const CompositeTranslator translator = mapTranslator(*header);
	if(const std::string description = GameReference::plainText(header->description.toString(&translator)); !description.empty())
		game["description"].String() = description;

	// Special victory and defeat conditions, besides the standard ones the rules state; a branch that holds
	// only for human (or only for AI) players is left out for the other kind
	const bool human = cc.getPlayerState(playerID)->isHuman();
	std::function<std::optional<std::string>(const EventExpression::Variant &, bool)> words;
	words = [&](const EventExpression::Variant & expression, bool negated) -> std::optional<std::string>
	{
		auto join = [&](const std::vector<EventExpression::Variant> & parts, bool partsNegated, bool all, const std::string & separator) -> std::optional<std::string>
		{
			std::vector<std::string> texts;
			bool possible = !all;
			for(const auto & part : parts)
			{
				const auto text = words(part, partsNegated);
				if(!text)
				{
					if(all)
						return std::nullopt;
					continue;
				}
				possible = true;
				if(!text->empty())
					texts.push_back(*text);
			}
			if(!possible)
				return std::nullopt;
			return boost::algorithm::join(texts, separator);
		};
		if(const auto * value = std::get_if<EventCondition>(&expression))
		{
			if(value->condition == EventCondition::IS_HUMAN)
				return human == (value->value == 1) ? std::optional<std::string>("") : std::nullopt;
			return conditionWords(cc, *value, negated, translator);
		}
		// Negated parts swap "and" and "or"
		if(const auto * all = std::get_if<EventExpression::OperatorAll>(&expression))
			return join(all->expressions, negated, true, negated ? " or " : " and ");
		if(const auto * any = std::get_if<EventExpression::OperatorAny>(&expression))
			return join(any->expressions, negated, false, negated ? " and " : " or ");
		if(const auto * none = std::get_if<EventExpression::OperatorNone>(&expression))
			return join(none->expressions, !negated, true, negated ? " or " : " and ");
		return std::string();
	};
	game["targets"].Vector();
	for(const auto & event : header->triggeredEvents)
	{
		const auto text = words(event.trigger.get(), false);
		if(!text)
		{
			// The map's victory and defeat texts name special conditions that do not apply to this kind of player
			if(event.effect.type == EventEffect::VICTORY)
				game["victory"].String() = MetaString::createFromTextID("core.vcdesc.0").toString(LIBRARY->staticTexts());
			else
				game["defeat"].String() = MetaString::createFromTextID("core.lcdesc.0").toString(LIBRARY->staticTexts());
			continue;
		}
		if(text->empty())
			continue;
		JsonNode target;
		target["effect"].String() = event.effect.type == EventEffect::VICTORY ? "victory" : "defeat";
		target["text"].String() = *text;
		game["targets"].Vector().push_back(target);
	}

	game["enemies"].Vector();
	game["allies"].Vector();
	game["defeated"].Vector();
	for(const auto & color : PlayerColor::ALL_PLAYERS())
	{
		if(color == playerID)
			continue;
		const EPlayerStatus status = cc.getPlayerStatus(color);
		if(status == EPlayerStatus::LOSER)
			game["defeated"].Vector().emplace_back(color.toString());
		if(status != EPlayerStatus::INGAME)
			continue;
		const bool ally = cc.getPlayerRelations(playerID, color) != PlayerRelations::ENEMIES;
		game[ally ? "allies" : "enemies"].Vector().emplace_back(color.toString());
	}

	// Same variable the server reads to end the game with no winner (see CGameHandler::endGameIfDayCapReached)
	if(const char * maxDays = std::getenv("VCMI_MAX_DAYS"); maxDays && std::atoi(maxDays) > 0)
		game["day_limit"].Integer() = std::atoi(maxDays);

	game["hero_cap"].Integer() = cc.getSettings().getInteger(EGameSettings::HEROES_PER_PLAYER_ON_MAP_CAP);
	game["hero_cost"].Integer() = GameConstants::HERO_GOLD_COST;
	game["buildings_per_day"].Integer() = cc.getSettings().getInteger(EGameSettings::TOWNS_BUILDINGS_PER_TURN_CAP);

	// Movement rules: points by the speed of the slowest creature, cost of a step by terrain and road
	JsonNode & movement = game["movement"];
	for(const auto & [name, setting] : {std::pair{"land", EGameSettings::HEROES_MOVEMENT_POINTS_LAND}, std::pair{"sea", EGameSettings::HEROES_MOVEMENT_POINTS_SEA}})
		for(int points : cc.getSettings().getVector(setting))
			movement[name].Vector().emplace_back(static_cast<int64_t>(points));
	movement["base_cost"].Integer() = cc.getSettings().getInteger(EGameSettings::HEROES_MOVEMENT_COST_BASE);
	for(const auto * terrain : LIBRARY->terrainTypeHandler->getObjects())
		if(terrain && terrain->isLand() && terrain->isPassable())
			movement["terrain_cost"][terrain->getJsonKey()].Integer() = terrain->moveCost;
	for(const auto * road : LIBRARY->roadTypeHandler->getObjects())
		if(road && road->getId() != RoadId::NO_ROAD)
			movement["road_cost"][road->getJsonKey()].Integer() = road->movementCost;

	const JsonNode & manaRegeneration = cc.getSettings().getValue(EGameSettings::BONUSES_PER_HERO)["manaRegeneration"];
	if(manaRegeneration["type"].String() == "MANA_REGENERATION")
		game["mana_per_day"].Integer() = manaRegeneration["val"].Integer();

	// One price for every boat type, as a shipyard charges it
	std::optional<ResourceSet> boatCost;
	bool oneBoatCost = true;
	for(const auto & subtype : LIBRARY->objtypeh->knownSubObjects(Obj::BOAT))
	{
		const auto * boat = dynamic_cast<const BoatInstanceConstructor *>(&LIBRARY->objtypeh->getHandlerFor(Obj::BOAT, subtype));
		if(!boat)
			continue;
		if(boatCost && *boatCost != boat->getBoatCost())
			oneBoatCost = false;
		boatCost = boat->getBoatCost();
	}
	if(boatCost && oneBoatCost)
		game["boat_cost"] = resourcesToJson(*boatCost);
	return game;
}
}
