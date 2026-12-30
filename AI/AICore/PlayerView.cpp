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
#include "BattleForecast.h"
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
#include "../../lib/entities/artifact/CArtifactInstance.h"
#include "../../lib/entities/ResourceTypeHandler.h"
#include "../../lib/gameState/UpgradeInfo.h"
#include "../../lib/mapObjects/IMarket.h"
#include "../../lib/entities/hero/CHeroClass.h"
#include "../../lib/gameState/InfoAboutArmy.h"
#include "../../lib/spells/CSpellHandler.h"
#include "../../lib/entities/building/CBuilding.h"
#include "../../lib/entities/faction/CTown.h"
#include "../../lib/entities/hero/CHero.h"
#include "../../lib/entities/hero/CHeroHandler.h"
#include "../../lib/bonuses/BonusSelector.h"
#include "../../lib/gameState/SThievesGuildInfo.h"
#include "../../lib/mapObjectConstructors/CObjectClassesHandler.h"
#include "../../lib/mapObjectConstructors/CommonConstructors.h"
#include "../../lib/mapObjects/CGCreature.h"
#include "../../lib/mapObjects/CGDwelling.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/mapObjects/CRewardableObject.h"
#include "../../lib/mapObjects/FlaggableMapObject.h"
#include "../../lib/mapObjects/IOwnableObject.h"
#include "../../lib/mapObjects/MiscObjects.h"
#include "../../lib/mapping/CMapHeader.h"
#include "../../lib/mapping/TerrainTile.h"
#include "../../lib/networkPacks/Component.h"
#include "../../lib/pathfinder/CGPathNode.h"
#include "../../lib/pathfinder/PathfinderCache.h"
#include "../../lib/texts/CGeneralTextHandler.h"
#include "../../lib/texts/CompositeTranslator.h"
#include "../../lib/texts/MetaString.h"

#include <numbers>

namespace AICore
{
namespace
{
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

/// What a visit to the object does, from the game data: its right-click description, how often it works and what it reveals.
/// Texts written in a map are left out
void describeVisit(const CCallback & cc, const CGObjectInstance * obj, JsonNode & entry)
{
	const PlayerColor player = *cc.getPlayerID();
	const auto * mine = dynamic_cast<const CGMine *>(obj);
	if(obj->getOwner() == player && (mine || dynamic_cast<const FlaggableMapObject *>(obj)))
		entry["visit_changes_nothing"].Bool() = true;
	else if(mine && !mine->isAbandoned())
		entry["produces"][mine->producedResource.toResource()->getJsonKey()].Integer() = mine->producedQuantity; // without the bonuses of its owner
	if(const auto * artifact = dynamic_cast<const CGArtifact *>(obj); artifact && artifact->getArtifactType() != ArtifactID::SPELL_SCROLL)
		entry["about"].String() = GameReference::plainText(artifact->getArtifactType().toArtifact()->getDescriptionTranslated());

	// Pandora's boxes, events and quests derive from this class and carry texts of the map
	if(typeid(*obj) != typeid(CRewardableObject))
		return;
	const auto & rewardable = dynamic_cast<const CRewardableObject &>(*obj);
	const auto & configuration = rewardable.configuration;
	if(const std::string about = GameReference::plainText(configuration.description.toString(LIBRARY->generaltexth.get())); !about.empty())
		entry["about"].String() = about;
	if(rewardable.stacksCount() == 0) // else the window shows the guards
		for(const auto & component : obj->getPopupComponents(player))
			entry["shows"].Vector().emplace_back(componentLabel(component));

	const bool shrine = obj->ID == Obj::SHRINE_OF_MAGIC_INCANTATION || obj->ID == Obj::SHRINE_OF_MAGIC_GESTURE || obj->ID == Obj::SHRINE_OF_MAGIC_THOUGHT;
	for(const auto & info : configuration.info)
		if((shrine || rewardable.wasScouted(player)) && !info.reward.spells.empty()) // the type of a shrine tells the level
			entry["teaches_spell_level"].Integer() = info.reward.spells.front().toSpell()->getLevel();

	// Only an object with a single reward has no outcome left to discover; other entries hold the texts of visits without one
	auto isReward = [](const Rewardable::VisitInfo & info){ return info.visitType == Rewardable::EEventType::EVENT_FIRST_VISIT; };
	if(std::ranges::count_if(configuration.info, isReward) == 1)
	{
		const auto & reward = std::ranges::find_if(configuration.info, isReward)->reward;
		if(reward.manaPercentage >= 0 || reward.manaDiff > 0)
			entry["restores_mana"].Bool() = true;
		if(reward.revealTiles && !reward.revealTiles->hide && reward.revealTiles->radius > 0)
		{
			FowTilesType hidden;
			cc.getTilesInRange(hidden, obj->visitablePos(), reward.revealTiles->radius, ETileVisibility::HIDDEN, player);
			entry["reveals"]["radius"].Integer() = reward.revealTiles->radius;
			entry["reveals"]["unexplored"].Integer() = hidden.size();
		}
	}

	static const std::map<Rewardable::EVisitMode, std::string> LIMITS = {
		{Rewardable::VISIT_ONCE, "once"}, {Rewardable::VISIT_HERO, "once per hero"}, {Rewardable::VISIT_BONUS, "until its bonus ends"},
		{Rewardable::VISIT_PLAYER, "once per player"}, {Rewardable::VISIT_PLAYER_GLOBAL, "once per player and type"}};
	if(const auto limit = LIMITS.find(configuration.visitMode); limit != LIMITS.end())
		entry["visit_limit"].String() = limit->second;
	const Calendar calendar = cc.getCalendar();
	if(const int period = configuration.getResetDuration(calendar); period > 0 && configuration.resetParameters.visitors)
		entry["next_reset_day"].Integer() = calendar.getCurrentDay() + period - (calendar.getCurrentDay() - 1) % period;
}

/// The stacks of an army as describeOtherArmy() shows it, with the fewest or the most creatures of its counts; empty if they are not known
std::vector<ForecastStack> seenStacks(const JsonNode & seen, TerrainId terrain, bool most)
{
	std::vector<ForecastStack> result;
	for(const auto & stack : seen["army"].Vector())
	{
		int count = static_cast<int>(stack["count"].Integer());
		if(stack["count"].isNull())
		{
			// "10-19"
			std::vector<std::string> bounds;
			boost::algorithm::split(bounds, stack["count_range"].String(), boost::algorithm::is_any_of("-"));
			if(bounds.size() != 2)
				return {};
			count = std::stoi(bounds[most ? 1 : 0]);
		}
		const CreatureID creature(static_cast<int32_t>(stack["creature_id"].Integer()));
		ForecastStack & entry = result.emplace_back(*creature.toCreature(), creature, count, terrain);
		for(const bool shooting : {false, true})
		{
			entry.attack[shooting] += seen["primary"]["attack"].Integer();
			entry.defence[shooting] += seen["primary"]["defence"].Integer();
		}
		entry.morale += static_cast<int32_t>(seen["morale"].Integer());
		entry.luck += static_cast<int32_t>(seen["luck"].Integer());
	}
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
std::string targetWords(CCallback & cc, const EventCondition & condition, const ITranslator * translator)
{
	const CGObjectInstance * target = condition.objectID.hasValue() ? cc.tryGetObj(condition.objectID) : nullptr;
	if(target && cc.isVisible(target->visitablePos()))
	{
		if(!translator)
			return "at " + tileWords(target->visitablePos());
		const std::string name = target->ID == Obj::HERO ? translator->translate(dynamic_cast<const CGHeroInstance *>(target)->getNameTextID())
			: GameReference::plainText(target->getObjectName().toString(translator));
		return name + " at " + tileWords(target->visitablePos());
	}
	if(!condition.objectID.hasValue() && cc.isInTheMap(condition.position) && cc.isVisible(condition.position))
		return "at " + tileWords(condition.position);
	return "at a place you have not explored";
}

/// One condition of a victory or defeat event in words; empty for conditions the rules already state
std::string conditionWords(CCallback & cc, const EventCondition & condition, bool negated, const ITranslator * translator)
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

std::vector<si32> primarySkills(const CGHeroInstance * hero)
{
	std::vector<si32> values;
	for(size_t i = 0; i < NPrimarySkill::names.size(); ++i)
		values.push_back(hero->getPrimSkillLevel(PrimarySkill(static_cast<int>(i))));
	return values;
}

JsonNode skillsToJson(const CGHeroInstance * hero)
{
	JsonNode result;
	result.Vector();
	for(const auto & [skill, level] : hero->secSkills)
	{
		JsonNode entry;
		entry["skill"].String() = skill.toSkill()->getJsonKey();
		entry["level"].String() = NSecondarySkill::levels.at(level);
		result.Vector().push_back(entry);
	}
	return result;
}

/// Temporary bonuses of a hero from map objects, buildings and spells: their source and when each runs out
JsonNode heroBuffs(const CCallback & cc, const CGHeroInstance * hero)
{
	std::map<std::string, std::set<std::string>> until;
	const auto bonuses = hero->getBonuses(Selector::all);
	for(const auto & bonus : *bonuses)
	{
		if(bonus->type == BonusType::NONE || (bonus->duration & BonusDuration::PERMANENT))
			continue;
		std::string source;
		if(bonus->source == BonusSource::SPELL_EFFECT && bonus->sid.as<SpellWithMasteryID>().getSpellID().hasValue())
			source = bonus->sid.as<SpellWithMasteryID>().getSpellID().toSpell()->getJsonKey();
		else if(bonus->source == BonusSource::OBJECT_TYPE)
			source = MapObjectID::encode(bonus->sid.as<MapObjectID>().getNum());
		else if(const auto * object = bonus->source == BonusSource::OBJECT_INSTANCE ? cc.tryGetObj(bonus->sid.as<ObjectInstanceID>()) : nullptr)
			source = object->getTypeName();
		if(source.empty())
			continue;
		if(bonus->duration & BonusDuration::ONE_DAY)
			until[source].insert("today");
		if(bonus->duration & BonusDuration::ONE_WEEK)
			until[source].insert("this week");
		if(bonus->duration & BonusDuration::N_DAYS)
			until[source].insert(std::to_string(bonus->turnsRemain) + " days");
		if(bonus->duration & BonusDuration::ONE_BATTLE)
			until[source].insert("next battle");
	}
	JsonNode result;
	result.Vector();
	for(const auto & [source, times] : until)
	{
		JsonNode entry;
		entry["source"].String() = source;
		for(const auto & time : times)
			entry["until"].Vector().emplace_back(time);
		result.Vector().push_back(entry);
	}
	return result;
}

/// The stacks of one of our armies that can be upgraded where it is, as the creature window offers them
JsonNode upgradesToJson(const CCallback & cc, const CArmedInstance * army)
{
	JsonNode result;
	result.Vector();
	for(const auto & [slot, stack] : army->Slots())
	{
		if(!stack->getType())
			continue;
		UpgradeInfo info(stack->getCreature()->getId());
		cc.fillUpgradeInfo(army, slot, info);
		if(info.getAvailableUpgrades().empty())
			continue;
		JsonNode entry;
		entry["slot"].Integer() = slot.getNum();
		entry["creature"].String() = stack->getCreature()->getJsonKey();
		entry["count"].Integer() = stack->getCount();
		for(const auto & upgrade : info.getAvailableUpgrades())
		{
			JsonNode option;
			option["creature"].String() = upgrade.toCreature()->getJsonKey();
			option["creature_id"].Integer() = upgrade.getNum();
			option["cost"] = resourcesToJson(info.getUpgradeCostsFor(upgrade) * stack->getCount());
			entry["to"].Vector().push_back(option);
		}
		result.Vector().push_back(entry);
	}
	return result;
}

/// A hero of the tavern as its hero window shows it
JsonNode tavernHero(const CGHeroInstance * hero, const ITranslator & translator)
{
	JsonNode result;
	result["name"].String() = translator.translate(hero->getNameTextID());
	result["hero_class"].String() = hero->getHeroClass()->getJsonKey();
	result["level"].Integer() = hero->level;
	result["specialty"].String() = hero->getHeroType()->getSpecialtyNameTranslated();
	result["primary"] = primaryToJson(primarySkills(hero));
	result["skills"] = skillsToJson(hero);
	result["army"] = armyToJson(*hero);
	result["strength"].Integer() = static_cast<int64_t>(hero->getArmyStrength());
	return result;
}
}

PlayerView::PlayerView(CCallback & cc, PathfinderCache & paths)
	: cc(cc)
	, paths(paths)
{
	translator.install(cc.getMapHeader()->texts);
}

JsonNode PlayerView::describeHero(const CGHeroInstance * hero) const
{
	JsonNode result;
	result["id"].Integer() = hero->id.getNum();
	result["name"].String() = translator.translate(hero->getNameTextID());
	result["type"].String() = hero->getHeroType()->getJsonKey();
	result["hero_class"].String() = hero->getHeroClass()->getJsonKey();
	result["pos"] = tileToJson(hero->visitablePos());
	result["movement"].Integer() = hero->movementPointsRemaining();
	result["max_movement"].Integer() = hero->movementPointsLimit();
	result["mana"].Integer() = hero->mana;
	result["max_mana"].Integer() = hero->manaLimit();
	result["morale"].Integer() = hero->moraleVal();
	result["luck"].Integer() = hero->luckVal();
	result["level"].Integer() = hero->level;
	result["experience"].Integer() = hero->exp;
	result["effects"]["specialty"].String() = GameReference::plainText(hero->getHeroType()->getSpecialtyDescriptionTranslated());
	for(const auto & [skill, level] : hero->secSkills)
		result["effects"][skill.toSkill()->getJsonKey()].String() = GameReference::plainText(skill.toSkill()->getDescriptionTranslated(level));
	if(hero->level < cc.getHeroLevelLimit())
		result["experience_to_next_level"].Integer() = LIBRARY->heroh->reqExp(hero->level + 1) - hero->exp;
	result["specialty"].String() = hero->getHeroType()->getSpecialtyNameTranslated();
	result["army"] = armyToJson(*hero);
	result["slots_used"].Integer() = hero->stacksCount();
	result["slots"].Integer() = GameConstants::ARMY_SIZE;
	result["strength"].Integer() = static_cast<int64_t>(hero->getArmyStrength());
	result["in_town"].Integer() = hero->getVisitedTown() ? hero->getVisitedTown()->id.getNum() : -1;
	result["in_boat"].Bool() = hero->inBoat();
	result["in_garrison"].Bool() = ActionExecutor::inGarrison(hero);

	result["primary"] = primaryToJson(primarySkills(hero));
	result["skills"] = skillsToJson(hero);
	result["buffs"] = heroBuffs(cc, hero);
	result["adventure_spells"] = ActionExecutor::adventureSpells(cc, hero);
	result["has_spellbook"].Bool() = hero->hasSpellbook();
	result["max_spell_level"].Integer() = hero->maxSpellLevel();
	result["spells"].Vector();
	for(const auto & spell : hero->getSpellsInSpellbook())
		result["spells"].Vector().emplace_back(spell.toSpell()->getJsonKey());
	result["artifacts"].Vector();
	for(const auto & [position, slot] : hero->artifactsWorn)
		if(!slot.locked && slot.getArt())
		{
			result["artifacts"].Vector().emplace_back(slot.getArt()->getType()->getJsonKey());
			result["worn_slots"].Vector().emplace_back(position.getNum());
			result["effects"][slot.getArt()->getType()->getJsonKey()].String() = GameReference::plainText(slot.getArt()->getType()->getDescriptionTranslated());
		}
	result["backpack"].Vector();
	result["equippable"].Vector();
	for(const auto & slot : hero->artifactsInBackpack)
		if(slot.getArt())
		{
			const std::string key = slot.getArt()->getType()->getJsonKey();
			result["backpack"].Vector().emplace_back(key);
			result["effects"][key].String() = GameReference::plainText(slot.getArt()->getType()->getDescriptionTranslated());
			if(!result["equip_slots"][key].isNull())
				continue;
			const auto slots = ActionExecutor::equipSlots(hero, slot.getArt()->getTypeId());
			if(!slots.empty())
				result["equippable"].Vector().emplace_back(key);
			auto & targets = result["equip_slots"][key].Vector();
			for(const auto & target : slots)
				targets.emplace_back(target.getNum());
		}
	result["unequippable"].Vector();
	for(const auto & [position, slot] : hero->artifactsWorn)
		if(ActionExecutor::canUnequip(hero, position))
			result["unequippable"].Vector().emplace_back(slot.getArt()->getType()->getJsonKey());
	result["upgrades"] = upgradesToJson(cc, hero);
	result["can_dig"].Bool() = hero->diggingStatus() == EDiggingStatus::CAN_DIG;
	return result;
}

JsonNode PlayerView::describeTown(const CGTownInstance * town) const
{
	JsonNode result;
	result["id"].Integer() = town->id.getNum();
	result["name"].String() = town->getObjectName().toString(&translator);
	result["faction"].String() = town->getFaction()->getJsonKey();
	result["pos"] = tileToJson(town->visitablePos());
	result["built_today"].Bool() = town->built >= cc.getSettings().getInteger(EGameSettings::TOWNS_BUILDINGS_PER_TURN_CAP);
	result["visiting_hero"].Integer() = town->getVisitingHero() ? town->getVisitingHero()->id.getNum() : -1;
	result["garrison_hero"].Integer() = town->getGarrisonHero() ? town->getGarrisonHero()->id.getNum() : -1;
	result["has_shipyard"].Bool() = town->hasBuilt(BuildingID::SHIPYARD);
	result["garrison"] = armyToJson(*town);
	result["garrison_strength"].Integer() = static_cast<int64_t>(town->getArmyStrength());
	result["upgrades"] = upgradesToJson(cc, town);
	// Spellbooks and war machines the town's heroes can buy here
	result["for_sale"].Vector();
	for(const auto * hero : {town->getVisitingHero(), town->getGarrisonHero()})
		if(hero && hero->getOwner() == town->getOwner())
			for(const auto & artifact : ActionExecutor::artifactsForSale(cc, hero))
			{
				JsonNode entry;
				entry["hero"].Integer() = hero->id.getNum();
				entry["artifact"].String() = artifact.toArtifact()->getJsonKey();
				entry["cost"].Integer() = ActionExecutor::artifactPrice(artifact);
				result["for_sale"].Vector().push_back(entry);
			}

	const std::string hireProblem = ActionExecutor::hireHeroProblem(cc, town);
	result["hire_hero"].String() = hireProblem.empty() ? "possible" : hireProblem;
	result["hire_hero_cost"]["gold"].Integer() = GameConstants::HERO_GOLD_COST;
	if(town->hasBuilt(BuildingID::TAVERN))
	{
		result["tavern_heroes"].Vector();
		for(const auto * hero : cc.getAvailableHeroes(town))
			result["tavern_heroes"].Vector().push_back(tavernHero(hero, translator));
	}

	// The scrolls of the mage guild window: the spells of each built level
	if(town->hasBuilt(BuildingSubID::AURORA_BOREALIS))
		result["mage_guild_all_spells"].Bool() = true;
	else
	{
		for(int level = 0; level < town->mageGuildLevel() && level < static_cast<int>(town->spells.size()); ++level)
		{
			JsonNode spells;
			spells.Vector();
			const auto shown = std::min<size_t>(town->spellsAtLevel(level + 1, false), town->spells[level].size());
			for(size_t i = 0; i < shown; ++i)
				spells.Vector().emplace_back(town->spells[level][i].toSpell()->getJsonKey());
			result["mage_guild_spells"].Vector().push_back(spells);
		}
	}

	result["built"].Vector();
	for(const auto & buildingID : town->getBuildings())
	{
		auto it = town->getTown()->buildings.find(buildingID);
		if(it != town->getTown()->buildings.end())
			result["built"].Vector().emplace_back(it->second->getJsonKey());
	}

	result["unbuilt"] = GameReference::unbuiltBuildings(*town);

	result["can_build"].Vector();
	for(const auto & [buildingID, building] : town->getTown()->buildings)
	{
		if(town->hasBuilt(buildingID))
			continue;
		if(!ActionExecutor::canBuildWhenAffordable(cc, town, buildingID))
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
			const auto * destination = ActionExecutor::recruitDestination(town, creatureID);
			entry["into"].Integer() = destination ? destination->id.getNum() : -1;
			entry["growth"].Integer() = town->creatureGrowth(static_cast<int>(level));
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
	const auto calendar = cc.getCalendar();
	state["day"].Integer() = calendar.getCurrentDay();
	state["day_of_week"].Integer() = calendar.getDayOfWeek();
	state["week"].Integer() = (calendar.getCurrentDay() - 1) / calendar.getDaysInWeek() + 1;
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

	if(const JsonNode guild = describeThievesGuild(); !guild.isNull())
		state["thieves_guild"] = guild;

	// Resource markets, with every rate as the marketplace window shows it: give `sell` to get `buy`
	state["markets"].Vector();
	for(const auto & [market, hero] : ActionExecutor::resourceMarkets(cc))
	{
		const auto * object = cc.getObj(market->getObjInstanceID());
		JsonNode entry;
		entry["id"].Integer() = object->id.getNum();
		entry["type"].String() = object->getTypeName();
		if(hero)
			entry["hero"].Integer() = hero->id.getNum();
		if(object->ID == Obj::TOWN)
			entry["marketplaces"].Integer() = market->getMarketEfficiency();
		const auto items = market->availableItemsIds(EMarketMode::RESOURCE_RESOURCE);
		for(const auto & sell : items)
			for(const auto & buy : items)
			{
				int give = 0;
				int get = 0;
				if(sell == buy || !market->getOffer(sell.getNum(), buy.getNum(), give, get, EMarketMode::RESOURCE_RESOURCE))
					continue;
				JsonNode & rate = entry["rates"][GameResID::encode(sell.getNum())][GameResID::encode(buy.getNum())];
				rate.Vector() = {JsonNode(static_cast<int64_t>(give)), JsonNode(static_cast<int64_t>(get))};
			}
		entry["send_to"].Vector();
		for(const auto & color : ActionExecutor::giftRecipients(cc, *market))
			entry["send_to"].Vector().emplace_back(color.toString());
		state["markets"].Vector().push_back(entry);
	}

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
			if(const Route route = heroRoutes[i]->to(tile))
			{
				const JsonNode battles = routeBattles(*route);
				for(const auto & battle : battles.Vector())
					for(const auto & foe : battle["against"].Vector())
						entry["guarded_by"].Vector().push_back(foe);
				if(!entry["guarded_by"].isNull())
					forecastBattles(hero, entry["guarded_by"]);
			}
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
			describeVisit(cc, obj, entry);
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
				const JsonNode battles = routeBattles(*route);
				JsonNode foes;
				for(const auto & battle : battles.Vector())
					vstd::concatenate(foes.Vector(), battle["against"].Vector());
				forecastBattles(hero, foes);
				for(const auto & foe : foes.Vector())
				{
					if(foe["id"].Integer() != obj->id.getNum())
						heroReach["guarded_by"].Vector().push_back(foe);
					else if(!foe["forecast"].isNull())
						heroReach["forecast"] = foe["forecast"];
				}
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
			entry["name"].String() = info.name.toString(&translator);
			if(info.hclass)
				entry["hero_class"].String() = info.hclass->getJsonKey();
			if(info.details)
			{
				entry["primary"] = primaryToJson(info.details->primskills);
				entry["mana"].Integer() = info.details->mana;
				entry["morale"].Integer() = info.details->morale;
				entry["luck"].Integer() = info.details->luck;
			}
		}
	}
	else if(obj->ID == Obj::TOWN || obj->ID == Obj::GARRISON || obj->ID == Obj::GARRISON2)
	{
		InfoAboutTown info;
		if(cc.getTownInfo(obj, info, viewer(BonusCustomSubtype::visionsTowns)))
		{
			army = info.army;
			if(obj->ID == Obj::TOWN)
			{
				if(info.tType)
					entry["faction"].String() = info.tType->getFaction()->getJsonKey();
				entry["fort"].String() = fortName(info.fortLevel);
				entry["fort_level"].Integer() = info.fortLevel;
				if(info.details)
				{
					entry["hall_level"].Integer() = info.details->hallLevel;
					entry["gold_income"].Integer() = info.details->goldIncome;
					entry["garrisoned_hero"].Bool() = info.details->garrisonedHero;
				}
			}
		}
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

JsonNode PlayerView::routeBattles(const std::vector<RouteStep> & route) const
{
	const PlayerColor playerID = *cc.getPlayerID();
	const auto heroes = cc.getHeroesInfo();
	auto enemy = [&](const CGObjectInstance * obj)
	{
		return obj->getOwner() != playerID && (!obj->getOwner().isValidPlayer() || cc.getPlayerRelations(playerID, obj->getOwner()) == PlayerRelations::ENEMIES);
	};
	JsonNode result;
	result.Vector();
	std::set<ObjectInstanceID> fought;
	for(const auto & step : route)
	{
		if((!step.battle && !step.visit) || !cc.isVisible(step.tile))
			continue;

		JsonNode battle;
		battle["tile"] = tileToJson(step.tile);
		battle["day"].Integer() = step.day;
		auto add = [&](const CGObjectInstance * obj, bool guards, bool optional)
		{
			if(!fought.insert(obj->id).second)
				return;
			JsonNode seen;
			describeOtherArmy(obj, seen, heroes);
			if(guards && seen["strength"].isNull())
				return;
			JsonNode entry;
			entry["id"].Integer() = obj->id.getNum();
			entry["type"].String() = obj->getTypeName();
			entry["pos"] = tileToJson(obj->visitablePos());
			if(!seen["strength"].isNull())
				entry["strength"] = seen["strength"];
			if(optional)
				entry["optional"].Bool() = true;
			battle["against"].Vector().push_back(entry);
		};
		if(step.battle)
			for(const auto * monster : cc.getGuardingCreatures(step.tile))
				if(monster && cc.isVisible(monster->visitablePos()))
					add(monster, false, false);
		for(const auto * obj : cc.getVisitableObjs(step.tile))
		{
			if(!obj || !enemy(obj))
				continue;
			if(step.battle && (obj->ID == Obj::HERO || obj->ID == Obj::TOWN || obj->ID == Obj::GARRISON || obj->ID == Obj::GARRISON2 || obj->ID == Obj::MONSTER))
				add(obj, false, false);
			else if(obj->ID == Obj::MINE || obj->ID == Obj::ABANDONED_MINE)
				add(obj, true, true);
			else if(const auto * rewardable = dynamic_cast<const CRewardableObject *>(obj))
				add(obj, true, !rewardable->configuration.forceCombat);
		}
		if(!battle["against"].isNull())
			result.Vector().push_back(battle);
	}
	return result;
}

void PlayerView::forecastBattles(const CGHeroInstance * hero, JsonNode & foes) const
{
	const auto heroes = cc.getHeroesInfo();
	std::array<std::map<SlotID, int32_t>, 2> left; // of the hero's stacks, after the battles against the fewest and the most creatures
	for(auto & counts : left)
		for(const auto & [slot, stack] : hero->Slots())
			counts[slot] = stack->getCount();
	const ForecastSpells allSpells(*hero);
	std::array<ForecastSpells, 2> spells = {allSpells, allSpells};

	for(auto & foe : foes.Vector())
	{
		const CGObjectInstance * object = cc.getObj(ObjectInstanceID(static_cast<int32_t>(foe["id"].Integer())));
		TerrainId terrain = cc.getTile(object->visitablePos())->getTerrainID();
		JsonNode seen;
		describeOtherArmy(object, seen, heroes);

		ForecastWalls walls;
		int32_t extraExperience = object->ID == Obj::HERO ? 500 : 0; // as BattleResultProcessor adds
		if(object->ID == Obj::HERO || object->ID == Obj::TOWN)
		{
			const CGTownInstance * town = nullptr;
			const CGObjectInstance * visitor = nullptr;
			for(const auto * other : cc.getVisitableObjs(object->visitablePos()))
			{
				if(other && other->ID == Obj::TOWN)
					town = dynamic_cast<const CGTownInstance *>(other);
				else if(other && other->ID == Obj::HERO)
					visitor = other;
			}
			JsonNode garrison;
			if(town)
				describeOtherArmy(town, garrison, heroes);
			// A hero in a town defends it together with the garrison, unless another hero leads the garrison
			const bool together = town && visitor && !garrison["garrisoned_hero"].Bool();
			if(together)
			{
				foe["same_battle_as"].Integer() = (object == visitor ? town->id : visitor->id).getNum();
				const auto fought = std::ranges::find_if(foes.Vector(), [&](const JsonNode & other){ return other["id"] == foe["same_battle_as"] && !other["forecast"].isNull(); });
				if(fought != foes.Vector().end())
				{
					foe["forecast"] = (*fought)["forecast"];
					continue;
				}
				seen = JsonNode();
				describeOtherArmy(visitor, seen, heroes);
				vstd::concatenate(seen["army"].Vector(), garrison["army"].Vector());
				extraExperience = 500;
			}
			if(town && (together || object == town))
			{
				if(garrison["fort_level"].isNull())
					return;
				walls = ForecastWalls(*town->getTown(), static_cast<int32_t>(garrison["fort_level"].Integer()), *hero);
				if(town->getBattleTerrain() != TerrainId::NONE)
					terrain = town->getBattleTerrain();
				extraExperience += 500;
			}
		}

		const bool exact = left[0] == left[1] && spells[0].mana == spells[1].mana
			&& std::ranges::all_of(seen["army"].Vector(), [](const JsonNode & stack){ return !stack["count"].isNull(); });
		bool alwaysWon = true;
		JsonNode forecast;
		for(size_t most = 0; most < (exact ? 1 : 2); ++most)
		{
			std::vector<ForecastStack> theirs = seenStacks(seen, terrain, most);
			std::vector<ForecastStack> ours;
			double strength = 0;
			for(const auto & [slot, count] : left[most])
			{
				ours.emplace_back(hero->getStack(slot), hero->getStack(slot).getId(), count, terrain);
				strength += count * ours.back().value;
			}
			if(theirs.empty() || ours.empty())
				return;
			if(object->ID == Obj::MONSTER)
				theirs = splitMonsters(theirs.front(), strength);

			const ForecastOutcome outcome = forecastBattle(ours, spells[most], theirs, walls, cc.getSettings());
			JsonNode entry;
			entry["result"].String() = outcome.close ? "close" : outcome.won ? "win" : "loss";
			entry["losses"].Struct();
			for(size_t i = 0; i < ours.size(); ++i)
				if(const int32_t lost = ours[i].count - outcome.attackersLeft[i]; lost > 0)
					entry["losses"][ours[i].creature.toCreature()->getJsonKey()].Integer() += lost;
			if(outcome.won && !outcome.close)
				entry["experience"].Integer() = hero->calculateXp(outcome.healthKilled + extraExperience);
			else
				entry["enemy_left_percent"].Integer() = std::lround(outcome.defendersLeft * 100);
			forecast.Vector().push_back(entry);

			alwaysWon &= outcome.won && !outcome.close;
			spells[most].mana = outcome.manaLeft;
			size_t i = 0;
			for(auto & [slot, count] : left[most])
				count = outcome.attackersLeft[i++];
			std::erase_if(left[most], [](const auto & stack){ return stack.second <= 0; });
		}
		foe["forecast"] = forecast;
		if(exact)
		{
			left[1] = left[0];
			spells[1] = spells[0];
		}
		if(!alwaysWon)
			return;
	}
}

JsonNode PlayerView::describeThievesGuild() const
{
	const CGTownInstance * tavern = nullptr;
	for(const auto * town : cc.getTownsInfo())
		if(town->hasBuilt(BuildingID::TAVERN))
		{
			tavern = town;
			break;
		}
	JsonNode result;
	if(!tavern)
		return result;

	SThievesGuildInfo info;
	cc.getThievesGuildInfo(info, tavern);
	result["taverns"].Integer() = cc.getPlayerState(*cc.getPlayerID())->valOfBonuses(BonusType::THIEVES_GUILD_ACCESS);
	const std::vector<std::pair<std::string, const std::vector<std::vector<PlayerColor>> *>> rankings = {
		{"towns", &info.numOfTowns}, {"heroes", &info.numOfHeroes}, {"gold", &info.gold}, {"wood_and_ore", &info.woodOre},
		{"rare_resources", &info.mercSulfCrystGems}, {"obelisks", &info.obelisks}, {"artifacts", &info.artifacts},
		{"army_strength", &info.army}, {"income", &info.income}};
	result["rankings"].Struct();
	for(const auto & [name, places] : rankings)
	{
		if(places->empty())
			continue;
		JsonNode & ranking = result["rankings"][name];
		for(const auto & place : *places)
		{
			JsonNode colours;
			for(const auto & colour : place)
				colours.Vector().emplace_back(colour.toString());
			ranking.Vector().push_back(colours);
		}
	}
	for(const auto & [colour, hero] : info.colorToBestHero)
	{
		if(!hero.hclass)
			continue;
		JsonNode & entry = result["best_hero"][colour.toString()];
		entry["name"].String() = hero.name.toString(&translator);
		entry["hero_class"].String() = hero.hclass->getJsonKey();
		if(hero.details)
			entry["primary"] = primaryToJson(hero.details->primskills);
	}
	for(const auto & [colour, creature] : info.bestCreature)
		if(creature.hasValue())
			result["best_creature"][colour.toString()].String() = creature.toCreature()->getJsonKey();
	return result;
}

JsonNode PlayerView::describeTile(const int3 & tile) const
{
	const PlayerColor playerID = *cc.getPlayerID();
	const auto heroes = cc.getHeroesInfo();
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
			if(obj && (obj->ID != Obj::HERO || cc.isVisible(obj->visitablePos())) && seen.insert(obj->id).second)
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
		if(JsonNode creatures = dwellingCreatures(obj, playerID); !creatures.Vector().empty())
			entry["dwelling"] = std::move(creatures);
		if(obj->wasVisited(playerID))
			entry["visited"].Bool() = true;
		else if(JsonNode visitors = visitedBy(obj, heroes); !visitors.Vector().empty())
			entry["visited_by"] = visitors;

		describeOtherArmy(obj, entry, heroes);
		if(obj->ID != Obj::HERO && obj->ID != Obj::TOWN && obj->ID != Obj::GARRISON && obj->ID != Obj::GARRISON2)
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

JsonNode PlayerView::describeGame(bool includeMapText) const
{
	const PlayerColor playerID = *cc.getPlayerID();
	const CMapHeader * header = cc.getMapHeader();

	JsonNode game;
	game["map_size"].String() = std::to_string(header->width) + "x" + std::to_string(header->height) + (header->levels() > 1 ? ", " + std::to_string(header->levels()) + " levels" : "");
	if(includeMapText)
	{
		game["victory"].String() = header->victoryMessage.toString(&translator);
		game["defeat"].String() = header->defeatMessage.toString(&translator);
		if(const std::string description = GameReference::plainText(header->description.toString(&translator)); !description.empty())
			game["description"].String() = description;
	}

	// Special victory and defeat conditions, besides the standard ones the rules state; a branch that holds
	// only for human (or only for AI) players is left out for the other kind
	const bool human = cc.getPlayerState(playerID)->isHuman();
	bool filtered = false;
	bool standardWin = false;
	std::optional<int> daysWithoutTown;
	std::function<std::optional<std::string>(const EventExpression::Variant &, bool)> words;
	words = [&](const EventExpression::Variant & expression, bool negated) -> std::optional<std::string>
	{
		auto join = [&](const std::vector<EventExpression::Variant> & parts, bool partsNegated, bool all, const std::string & separator) -> std::optional<std::string>
		{
			std::vector<std::string> texts;
			bool possible = all;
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
			if(value->condition == EventCondition::IS_HUMAN || value->condition == EventCondition::CONST_VALUE)
			{
				const bool matches = value->condition == EventCondition::IS_HUMAN ? human == (value->value == 1) : value->value != 0;
				if(matches != negated)
					return std::string();
				filtered = true;
				return std::nullopt;
			}
			if(value->condition == EventCondition::STANDARD_WIN && !negated)
				standardWin = true;
			if(value->condition == EventCondition::DAYS_WITHOUT_TOWN && !negated)
				daysWithoutTown = value->value;
			return conditionWords(cc, *value, negated, includeMapText ? &translator : nullptr);
		}
		// Negated parts swap "and" and "or"
		if(const auto * all = std::get_if<EventExpression::OperatorAll>(&expression))
			return join(all->expressions, negated, !negated, negated ? " or " : " and ");
		if(const auto * any = std::get_if<EventExpression::OperatorAny>(&expression))
			return join(any->expressions, negated, negated, negated ? " and " : " or ");
		if(const auto * none = std::get_if<EventExpression::OperatorNone>(&expression))
			return join(none->expressions, !negated, !negated, negated ? " or " : " and ");
		return std::string();
	};
	game["targets"].Vector();
	// Map headers have one description per outcome, shared by all players.
	struct Outcome
	{
		bool filtered = false;
		std::vector<std::string> conditions;
	};
	Outcome win, loss;
	for(const auto & event : header->triggeredEvents)
	{
		const bool victory = event.effect.type == EventEffect::VICTORY;
		auto & outcome = victory ? win : loss;
		filtered = false;
		standardWin = false;
		daysWithoutTown.reset();
		const auto text = words(event.trigger.get(), false);
		outcome.filtered |= filtered;
		if(!text)
			continue;
		if(victory && standardWin)
			outcome.conditions.push_back(includeMapText ? MetaString::createFromTextID("core.vcdesc.0").toString(&translator) : "defeat all enemies");
		if(!victory && daysWithoutTown)
			game["days_without_town_limit"].Integer() = *daysWithoutTown;
		if(text->empty())
			continue;
		outcome.conditions.push_back(*text);
		JsonNode target;
		target["effect"].String() = victory ? "victory" : "defeat";
		target["text"].String() = *text;
		game["targets"].Vector().push_back(target);
	}
	if(win.filtered || !includeMapText)
		game["victory"].String() = boost::algorithm::join(win.conditions, " or ");
	if(loss.filtered || !includeMapText)
	{
		if(loss.conditions.empty())
			loss.conditions.push_back(includeMapText ? MetaString::createFromTextID("core.lcdesc.0").toString(&translator) : "lose all your towns and heroes");
		game["defeat"].String() = boost::algorithm::join(loss.conditions, " or ");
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

	// The puzzle map: how much of it the visited obelisks uncovered; once all of it is, it shows the Grail's tile
	double revealed = 0;
	const int3 grail = cc.getGrailPos(&revealed);
	if(revealed > 0)
	{
		game["puzzle"]["revealed_percent"].Integer() = static_cast<int64_t>(revealed * 100);
		if(revealed >= 1 && cc.isInTheMap(grail))
			game["puzzle"]["grail"] = tileToJson(grail);
	}
	return game;
}
}
