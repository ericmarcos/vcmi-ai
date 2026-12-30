/*
 * OptionEnumerator.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "OptionEnumerator.h"

#include "AICoreJson.h"
#include "ActionExecutor.h"
#include "GameReference.h"

#include "../../lib/CCreatureHandler.h"
#include "../../lib/CRandomGenerator.h"
#include "../../lib/CStack.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/IGameSettings.h"
#include "../../lib/battle/BattleAttackInfo.h"
#include "../../lib/battle/CObstacleInstance.h"
#include "../../lib/battle/CPlayerBattleCallback.h"
#include "../../lib/bonuses/BonusSelector.h"
#include "../../lib/gameState/InfoAboutArmy.h"
#include "../../lib/mapping/CMapHeader.h"
#include "../../lib/texts/CompositeTranslator.h"
#include "../../lib/battle/IBattleState.h"
#include "../../lib/battle/Destination.h"
#include "../../lib/battle/actions/BattleActionType.h"
#include "../../lib/callback/CCallback.h"
#include "../../lib/constants/NumericConstants.h"
#include "../../lib/entities/hero/CHero.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/mapObjects/IObjectInterface.h"
#include "../../lib/spells/CSpellHandler.h"
#include "../../lib/spells/ISpellMechanics.h"
#include "../../lib/spells/Problem.h"
#include "../../lib/spells/effects/Effect.h"

namespace AICore
{
namespace
{
/// Move targets listed per hero, taken in turn from each kind of object (nearest of each kind first)
constexpr size_t MAX_MOVE_TARGETS_PER_HERO = 60;
/// Objects further than this many days of travel are not listed as move targets
constexpr int64_t MAX_MOVE_TARGET_DAYS = 7;

/// The amounts listed out of `most`: all of it, half of it and one
std::vector<int64_t> amountChoices(int64_t most)
{
	std::vector<int64_t> result;
	for(const int64_t amount : {most, most / 2, int64_t(1)})
		if(amount > 0 && amount <= most && !vstd::contains(result, amount))
			result.push_back(amount);
	return result;
}

bool affordable(const JsonNode & cost, const JsonNode & resources)
{
	for(const auto & [resource, amount] : cost.Struct())
		if(resources[resource].Integer() < amount.Integer())
			return false;
	return true;
}

int64_t affordableCount(const JsonNode & cost, const JsonNode & resources)
{
	int64_t result = std::numeric_limits<int64_t>::max();
	for(const auto & [resource, amount] : cost.Struct())
		if(amount.Integer() > 0)
			vstd::amin(result, resources[resource].Integer() / amount.Integer());
	return result;
}

std::string shortKey(const std::string & key)
{
	auto pos = key.rfind(':');
	return pos == std::string::npos ? key : key.substr(pos + 1);
}

std::string tileText(const JsonNode & tile)
{
	const auto & v = tile.Vector();
	return std::to_string(v[0].Integer()) + "," + std::to_string(v[1].Integer()) + "," + std::to_string(v[2].Integer());
}

std::string tileId(const JsonNode & tile)
{
	const auto & v = tile.Vector();
	return std::to_string(v[0].Integer()) + "_" + std::to_string(v[1].Integer()) + "_" + std::to_string(v[2].Integer());
}

void addUpgradeOptions(JsonNode & options, const JsonNode & army, const JsonNode & resources)
{
	for(const auto & stack : army["upgrades"].Vector())
	{
		for(const auto & upgrade : stack["to"].Vector())
		{
			if(!affordable(upgrade["cost"], resources))
				continue;
			JsonNode option;
			option["type"].String() = "upgrade_creature";
			option["army"] = army["id"];
			option["slot"] = stack["slot"];
			option["creature"] = upgrade["creature_id"];
			option["id"].String() = "upgrade:a" + std::to_string(army["id"].Integer()) + ":s" + std::to_string(stack["slot"].Integer())
				+ ":c" + std::to_string(upgrade["creature_id"].Integer());
			option["desc"].String() = "Upgrade " + std::to_string(stack["count"].Integer()) + " " + shortKey(stack["creature"].String())
				+ " to " + shortKey(upgrade["creature"].String()) + " in army #" + std::to_string(army["id"].Integer());
			options.Vector().push_back(std::move(option));
		}
	}
}

void addTradeOptions(JsonNode & options, const JsonNode & state)
{
	for(const auto & market : state["markets"].Vector())
	{
		for(const auto & [sell, rates] : market["rates"].Struct())
		{
			for(const auto & [buy, rate] : rates.Struct())
			{
				const auto give = rate[0].Integer();
				const auto get = rate[1].Integer();
				if(give <= 0 || get <= 0 || state["resources"][sell].Integer() < give)
					continue;
				const int64_t most = state["resources"][sell].Integer() / give;
				std::set<int64_t> lotCounts = {most};
				for(const int64_t lots : {1, 2, 5, 10})
					if(lots < most)
						lotCounts.insert(lots);
				for(const int64_t lots : lotCounts)
				{
					JsonNode option;
					option["type"].String() = "trade_resources";
					option["market"] = market["id"];
					option["sell"].String() = sell;
					option["buy"].String() = buy;
					option["amount"].Integer() = get * lots;
					option["id"].String() = "trade:m" + std::to_string(market["id"].Integer()) + ":" + sell + ":" + buy + (lots == 1 ? "" : ":n" + std::to_string(lots));
					option["desc"].String() = "Trade " + std::to_string(give * lots) + " " + sell + " for " + std::to_string(get * lots) + " " + buy;
					options.Vector().push_back(std::move(option));
				}
			}
		}
	}
}

/// Resources (all, half or one) sent to each player a market can send them to
void addGiftOptions(JsonNode & options, const JsonNode & state)
{
	for(const auto & market : state["markets"].Vector())
	{
		for(const auto & player : market["send_to"].Vector())
		{
			for(const auto & [resource, have] : state["resources"].Struct())
			{
				for(const int64_t amount : amountChoices(have.Integer()))
				{
					JsonNode option;
					option["type"].String() = "send_resources";
					option["market"] = market["id"];
					option["player"] = player;
					option["resource"].String() = resource;
					option["amount"].Integer() = amount;
					option["id"].String() = "send:m" + std::to_string(market["id"].Integer()) + ":" + player.String() + ":" + resource + ":n" + std::to_string(amount);
					option["desc"].String() = "Send " + std::to_string(amount) + " " + resource + " to " + player.String();
					options.Vector().push_back(std::move(option));
				}
			}
		}
	}
}

/// Splits half of a stack or one creature into a free slot, and dismisses a stack. A hero keeps its last stack
void addStackOptions(JsonNode & options, const JsonNode & armyID, const JsonNode & army, bool isHero)
{
	const std::string id = std::to_string(armyID.Integer());
	const auto & stacks = army.Vector();
	for(const auto & stack : stacks)
	{
		const std::string slot = std::to_string(stack["slot"].Integer());
		const std::string creature = shortKey(stack["creature"].String());
		const int64_t count = stack["count"].Integer();
		if(static_cast<int>(stacks.size()) < GameConstants::ARMY_SIZE)
			for(const int64_t moved : amountChoices(count))
			{
				if(moved == count)
					continue;
				JsonNode option;
				option["type"].String() = "split_stack";
				option["army"] = armyID;
				option["slot"] = stack["slot"];
				option["count"].Integer() = moved;
				option["id"].String() = "split:a" + id + ":s" + slot + ":" + creature + ":n" + std::to_string(moved);
				option["desc"].String() = "Split " + std::to_string(moved) + " of " + std::to_string(count) + " " + creature + " into a free slot of army #" + id;
				options.Vector().push_back(std::move(option));
			}
		if(isHero && stacks.size() == 1)
			continue;
		JsonNode option;
		option["type"].String() = "dismiss_stack";
		option["army"] = armyID;
		option["slot"] = stack["slot"];
		option["id"].String() = "dismiss:a" + id + ":s" + slot + ":" + creature;
		option["desc"].String() = "Dismiss " + std::to_string(count) + " " + creature + " of army #" + id;
		options.Vector().push_back(std::move(option));
	}
}

/// Moves of single stacks (all, half or one creature) from one army to another in the same town
void addTransferOptions(JsonNode & options, const JsonNode & fromID, const JsonNode & from, bool fromHero, const JsonNode & toID, const JsonNode & to)
{
	const bool freeSlot = static_cast<int>(to.Vector().size()) < GameConstants::ARMY_SIZE;
	for(const auto & stack : from.Vector())
	{
		if(!freeSlot && std::ranges::none_of(to.Vector(), [&](const JsonNode & other){ return other["creature"] == stack["creature"]; }))
			continue;
		const std::string creature = shortKey(stack["creature"].String());
		const int64_t count = stack["count"].Integer();
		for(const int64_t moved : amountChoices(count))
		{
			if(fromHero && from.Vector().size() == 1 && moved == count)
				continue;
			JsonNode option;
			option["type"].String() = "transfer_stack";
			option["from"] = fromID;
			option["to"] = toID;
			option["slot"] = stack["slot"];
			option["count"].Integer() = moved;
			option["id"].String() = "transfer:a" + std::to_string(fromID.Integer()) + ":a" + std::to_string(toID.Integer()) + ":s" + std::to_string(stack["slot"].Integer())
				+ ":" + creature + ":n" + std::to_string(moved);
			option["desc"].String() = "Move " + std::to_string(moved) + " of " + std::to_string(count) + " " + creature + " from army #" + std::to_string(fromID.Integer())
				+ " to army #" + std::to_string(toID.Integer());
			options.Vector().push_back(std::move(option));
		}
	}
}

/// Artifacts the hero can put on from its backpack (into a free slot, else in place of each artifact it wears there) or take off
void addArtifactOptions(JsonNode & options, const JsonNode & hero)
{
	const std::string id = std::to_string(hero["id"].Integer());
	for(const auto & [artifact, slots] : hero["equip_slots"].Struct())
	{
		std::vector<int64_t> targets;
		const auto freeSlot = std::ranges::find_if(slots.Vector(), [&](const JsonNode & slot){ return !vstd::contains(hero["worn_slots"].Vector(), slot); });
		if(freeSlot != slots.Vector().end())
			targets.push_back(freeSlot->Integer());
		else
			for(const auto & slot : slots.Vector())
				targets.push_back(slot.Integer());
		for(const int64_t slot : targets)
		{
			JsonNode option;
			option["type"].String() = "equip_artifact";
			option["hero"] = hero["id"];
			option["artifact"].String() = artifact;
			option["target_slot"].Integer() = slot;
			option["id"].String() = "equip:h" + id + ":" + artifact + ":s" + std::to_string(slot);
			option["desc"].String() = "Hero #" + id + " puts on " + shortKey(artifact) + " in slot " + std::to_string(slot);
			options.Vector().push_back(std::move(option));
		}
	}
	std::set<std::string> listed;
	for(const auto & artifact : hero["unequippable"].Vector())
	{
		if(!listed.insert(artifact.String()).second)
			continue;
		JsonNode option;
		option["type"].String() = "unequip_artifact";
		option["hero"] = hero["id"];
		option["artifact"] = artifact;
		option["id"].String() = "unequip:h" + id + ":" + artifact.String();
		option["desc"].String() = "Hero #" + id + " takes off " + shortKey(artifact.String());
		options.Vector().push_back(std::move(option));
	}
}

/// What one hero can give to or take from another it meets: troops, artifacts or both
void addExchangeOptions(JsonNode & options, const JsonNode & hero, const JsonNode & other)
{
	auto hasTroops = [](const JsonNode & giver)
	{
		const auto & army = giver["army"].Vector();
		return army.size() > 1 || (army.size() == 1 && army.front()["count"].Integer() > 1);
	};
	auto hasArtifacts = [](const JsonNode & giver)
	{
		return !giver["backpack"].Vector().empty() || !giver["unequippable"].Vector().empty();
	};
	auto directions = [&](const auto & movable)
	{
		std::vector<std::string> result;
		if(movable(hero))
			result.emplace_back("give");
		if(movable(other))
			result.emplace_back("take");
		result.emplace_back("none");
		return result;
	};
	const std::string heroID = std::to_string(hero["id"].Integer());
	const std::string otherID = std::to_string(other["id"].Integer());
	for(const auto & army : directions(hasTroops))
	{
		for(const auto & artifacts : directions(hasArtifacts))
		{
			if(army == "none" && artifacts == "none")
				continue;
			JsonNode option;
			option["id"].String() = "exchange:h" + heroID + ":h" + otherID + (army == "give" && artifacts == "give" ? "" : ":" + army + ":" + artifacts);
			option["type"].String() = "exchange";
			option["hero"] = hero["id"];
			option["other"] = other["id"];
			option["army"].String() = army;
			option["artifacts"].String() = artifacts;
			option["desc"].String() = hero["name"].String() + " meets " + other["name"].String() + ": troops " + army + ", artifacts " + artifacts;
			options.Vector().push_back(std::move(option));
		}
	}
}

void addSpellOptions(JsonNode & options, const JsonNode & hero)
{
	for(const auto & spell : hero["adventure_spells"].Vector())
	{
		JsonNode option;
		option["type"].String() = "cast_adventure_spell";
		option["hero"] = hero["id"];
		option["spell"] = spell["id"];
		const auto id = "cast:h" + std::to_string(hero["id"].Integer()) + ":s" + std::to_string(spell["id"].Integer());
		const auto desc = "Cast " + shortKey(spell["name"].String()) + " with hero #" + std::to_string(hero["id"].Integer());
		if(spell["nearest"].Bool() || (spell["targets"].isNull() && spell["guarded"].isNull() && spell["blind"].isNull()))
		{
			option["id"].String() = id;
			option["desc"].String() = desc;
			options.Vector().push_back(std::move(option));
			continue;
		}
		for(const auto & kind : {"targets", "guarded", "blind"})
		{
			for(const auto & tile : spell[kind].Vector())
			{
				option["to"] = tile;
				option["target_type"].String() = kind;
				option["id"].String() = id + ":t" + tileId(tile);
				option["desc"].String() = desc + " at " + tileText(tile);
				options.Vector().push_back(option);
			}
		}
	}
}
}

bool canExchange(const JsonNode & state, const JsonNode & hero, const JsonNode & other)
{
	if(hero["id"] == other["id"])
		return false;
	if(hero["in_town"].isNumber() && hero["in_town"].Integer() >= 0 && hero["in_town"] == other["in_town"])
		return true;
	if(hero["movement"].Integer() <= 0 || hero["in_garrison"].Bool() || other["in_town"].Integer() >= 0 || other["in_boat"].Bool())
		return false;
	for(const auto & object : state["objects"].Vector())
		if(object["id"] == other["id"])
		{
			const auto & reach = object["reach"][std::to_string(hero["id"].Integer())];
			return !reach.isNull() && reach["turns"].Integer() == 0;
		}
	return false;
}

JsonNode enumerateAdventureOptions(CCallback & cc, const JsonNode & state)
{
	const PlayerColor playerID = *cc.getPlayerID();
	const JsonNode & resources = state["resources"];
	JsonNode options;
	options.Vector();
	auto add = [&](JsonNode option)
	{
		options.Vector().push_back(std::move(option));
	};

	for(const auto & town : state["towns"].Vector())
	{
		const int64_t townID = town["id"].Integer();
		const std::string townName = town["name"].String();
		const auto * townObject = cc.getTown(ObjectInstanceID(static_cast<int32_t>(townID)));
		if(!townObject)
			continue;

		if(!townObject->getGarrisonHero())
			addUpgradeOptions(options, town, resources);
		if(!town["built_today"].Bool())
		{
			for(const auto & building : town["can_build"].Vector())
			{
				if(!affordable(building["cost"], resources))
					continue;
				JsonNode option;
				option["id"].String() = "build:t" + std::to_string(townID) + ":b" + std::to_string(building["id"].Integer());
				option["type"].String() = "build";
				option["town"].Integer() = townID;
				option["building"].Integer() = building["id"].Integer();
				option["desc"].String() = "Build " + shortKey(building["name"].String()) + " in " + townName;
				add(option);
			}
		}

		for(const auto & offer : town["recruit"].Vector())
		{
			int64_t amount = std::min(offer["available"].Integer(), affordableCount(offer["cost"], resources));
			if(amount <= 0)
				continue;
			CreatureID creature(static_cast<int32_t>(offer["creature_id"].Integer()));
			if(!ActionExecutor::recruitDestination(townObject, creature))
				continue;
			for(const int64_t count : amountChoices(amount))
			{
				JsonNode option;
				option["id"].String() = "recruit:t" + std::to_string(townID) + ":c" + std::to_string(creature.getNum()) + (count == amount ? "" : ":n" + std::to_string(count));
				option["type"].String() = "recruit";
				option["town"].Integer() = townID;
				option["creature"].Integer() = creature.getNum();
				option["amount"].Integer() = count;
				option["desc"].String() = "Recruit " + std::to_string(count) + " " + shortKey(offer["creature"].String()) + " in " + townName;
				add(option);
			}
		}

		if(ActionExecutor::hireHeroProblem(cc, townObject).empty())
		{
			auto available = cc.getAvailableHeroes(townObject);
			for(size_t i = 0; i < available.size(); ++i)
			{
				JsonNode option;
				option["id"].String() = "recruit_hero:t" + std::to_string(townID) + ":" + std::to_string(i);
				option["type"].String() = "recruit_hero";
				option["town"].Integer() = townID;
				option["hero_index"].Integer() = static_cast<int64_t>(i);
				option["desc"].String() = "Hire hero " + available[i]->getHeroType()->getNameTranslated() + " (level " + std::to_string(available[i]->level) + ") in " + townName;
				add(option);
			}
		}

		// Garrison: a visiting hero moves into an empty garrison (taking the troops), swaps with the garrison hero,
		// or a lone garrison hero moves out so it can walk
		const auto * visiting = townObject->getVisitingHero();
		const auto * garrisonHero = townObject->getGarrisonHero();
		if(ActionExecutor::swapGarrisonProblem(cc, townObject).empty())
		{
			JsonNode option;
			option["id"].String() = "swap_garrison:t" + std::to_string(townID);
			option["type"].String() = "swap_garrison";
			option["town"].Integer() = townID;
			option["desc"].String() = visiting && garrisonHero ? "Swap the visiting and garrison heroes of " + townName
				: visiting ? "Move the visiting hero into the garrison of " + townName : "Move the garrison hero of " + townName + " out of the garrison";
			add(option);
		}
		if(visiting && !garrisonHero && visiting->stacksCount() >= 2)
		{
			JsonNode option;
			option["id"].String() = "leave_army:t" + std::to_string(townID) + ":h" + std::to_string(visiting->id.getNum());
			option["type"].String() = "leave_army";
			option["town"].Integer() = townID;
			option["hero"].Integer() = visiting->id.getNum();
			option["desc"].String() = "Leave the visiting hero's troops (all but the strongest stack) in " + townName;
			add(option);
		}

		for(const auto & item : town["for_sale"].Vector())
		{
			if(resources["gold"].Integer() < item["cost"].Integer())
				continue;
			JsonNode option;
			option["id"].String() = "buy:h" + std::to_string(item["hero"].Integer()) + ":" + item["artifact"].String();
			option["type"].String() = "buy_artifact";
			option["hero"] = item["hero"];
			option["artifact"] = item["artifact"];
			option["desc"].String() = "Buy " + shortKey(item["artifact"].String()) + " for hero #" + std::to_string(item["hero"].Integer()) + " in " + townName;
			add(option);
		}

		// The garrison hero's army is the town's upper army; without one the town's own troops are
		if(!garrisonHero)
			addStackOptions(options, town["id"], town["garrison"], false);
		if(visiting)
		{
			static const JsonNode NO_ARMY;
			auto armyOf = [&](const JsonNode & heroID) -> const JsonNode &
			{
				const auto & heroes = state["heroes"].Vector();
				const auto hero = std::ranges::find_if(heroes, [&](const JsonNode & entry){ return entry["id"] == heroID; });
				return hero == heroes.end() ? NO_ARMY : (*hero)["army"];
			};
			const JsonNode & upperID = garrisonHero ? town["garrison_hero"] : town["id"];
			const JsonNode & upper = garrisonHero ? armyOf(upperID) : town["garrison"];
			const JsonNode & lower = armyOf(town["visiting_hero"]);
			addTransferOptions(options, upperID, upper, garrisonHero, town["visiting_hero"], lower);
			addTransferOptions(options, town["visiting_hero"], lower, true, upperID, upper);
		}

		if(town["has_shipyard"].Bool() && townObject->shipyardStatus() == IBoatGenerator::GOOD)
		{
			ResourceSet cost;
			townObject->getBoatCost(cost);
			if(cc.getResourceAmount().canAfford(cost))
			{
				JsonNode option;
				option["id"].String() = "build_boat:o" + std::to_string(townID);
				option["type"].String() = "build_boat";
				option["object"].Integer() = townID;
				option["desc"].String() = "Build a boat at " + townName;
				add(option);
			}
		}
	}

	std::map<int64_t, const JsonNode *> townsByID;
	for(const auto & town : state["towns"].Vector())
		townsByID[town["id"].Integer()] = &town;

	for(const auto & hero : state["heroes"].Vector())
	{
		const int64_t heroID = hero["id"].Integer();
		const std::string heroName = hero["name"].String();

		auto town = townsByID.find(hero["in_town"].Integer());
		if(town != townsByID.end() && !town->second->operator[]("garrison").Vector().empty()
			&& town->second->operator[]("visiting_hero").Integer() == heroID)
		{
			JsonNode option;
			option["id"].String() = "transfer_army:t" + std::to_string(town->first) + ":h" + std::to_string(heroID);
			option["type"].String() = "transfer_army";
			option["town"].Integer() = town->first;
			option["hero"].Integer() = heroID;
			option["desc"].String() = "Move the garrison of " + town->second->operator[]("name").String() + " into " + heroName + "'s army";
			add(option);
		}

		addUpgradeOptions(options, hero, resources);
		addStackOptions(options, hero["id"], hero["army"], true);
		addArtifactOptions(options, hero);
		addSpellOptions(options, hero);
		if(hero["can_dig"].Bool())
		{
			JsonNode option;
			option["id"].String() = "dig:h" + std::to_string(heroID);
			option["type"].String() = "dig";
			option["hero"].Integer() = heroID;
			option["desc"].String() = heroName + " digs for the Grail at " + tileText(hero["pos"]);
			add(option);
		}
		for(const auto & other : state["heroes"].Vector())
		{
			if(canExchange(state, hero, other))
				addExchangeOptions(options, hero, other);
		}

		if(hero["movement"].Integer() <= 0 || hero["in_garrison"].Bool())
			continue;

		// Objects this hero can reach within MAX_MOVE_TARGET_DAYS: the nearest of each kind in turn, so
		// that many objects of one kind nearby do not hide the other kinds
		std::map<std::string, std::vector<std::pair<double, const JsonNode *>>> byKind;
		const std::string heroKey = std::to_string(heroID);
		for(const auto & object : state["objects"].Vector())
		{
			const JsonNode & reach = object["reach"][heroKey];
			if(reach.isNull() || reach["turns"].Integer() > MAX_MOVE_TARGET_DAYS)
				continue;
			if(object["type"].String() == "hero" && object["owner"].String() == playerID.toString())
				continue;
			byKind[object["type"].String()].emplace_back(reach["turns"].Integer() * 1e6 + reach["cost"].Float(), &object);
		}
		for(auto & [kind, list] : byKind)
			std::sort(list.begin(), list.end(), [](const auto & a, const auto & b){ return a.first < b.first; });
		std::vector<const JsonNode *> targets;
		for(size_t round = 0; targets.size() < MAX_MOVE_TARGETS_PER_HERO; ++round)
		{
			bool any = false;
			for(const auto & [kind, list] : byKind)
			{
				if(round >= list.size() || targets.size() >= MAX_MOVE_TARGETS_PER_HERO)
					continue;
				targets.push_back(list[round].second);
				any = true;
			}
			if(!any)
				break;
		}

		for(const auto * object : targets)
		{
			const JsonNode & obj = *object;
			const JsonNode & reach = obj["reach"][heroKey];
			const int64_t turns = reach["turns"].Integer();
			const std::string owner = obj["owner"].String();
			std::string what = obj["type"].String();
			if(owner == playerID.toString())
				what += " (ours)";
			else if(owner != "neutral")
				what += " (" + owner + ")";

			JsonNode option;
			option["id"].String() = "move:h" + heroKey + ":o" + std::to_string(obj["id"].Integer());
			option["type"].String() = "move";
			option["hero"].Integer() = heroID;
			option["to"] = obj["pos"];
			option["target"].Integer() = obj["id"].Integer();
			option["target_type"].String() = obj["type"].String();
			option["turns"].Integer() = turns;
			option["cost"].Float() = reach["cost"].Float();
			option["desc"].String() = heroName + (turns == 0 ? " goes to " : " heads for ") + what + " at " + tileText(obj["pos"])
				+ (turns == 0 ? "" : " (" + std::to_string(turns) + (turns == 1 ? " more day)" : " more days)"));
			add(option);
		}

		for(const auto & spot : hero["frontier"].Vector())
		{
			const int64_t turns = spot["turns"].Integer();
			JsonNode option;
			option["id"].String() = "move:h" + heroKey + ":t" + tileId(spot["pos"]);
			option["type"].String() = "move";
			option["hero"].Integer() = heroID;
			option["to"] = spot["pos"];
			option["target_type"].String() = "explore";
			option["turns"].Integer() = turns;
			option["cost"].Float() = spot["cost"].Float();
			option["desc"].String() = heroName + " explores " + spot["direction"].String() + " towards " + tileText(spot["pos"])
				+ (turns == 0 ? "" : " (" + std::to_string(turns) + (turns == 1 ? " more day)" : " more days)"));
			add(option);
		}
	}

	for(const auto & object : state["objects"].Vector())
	{
		if(object["owner"] != state["player"] || object["type"].String() == "town" || object["type"].String() == "hero")
			continue;
		const auto * shipyard = dynamic_cast<const IShipyard *>(cc.tryGetObj(ObjectInstanceID(static_cast<int32_t>(object["id"].Integer()))));
		if(!shipyard || shipyard->shipyardStatus() != IBoatGenerator::GOOD)
			continue;
		ResourceSet cost;
		shipyard->getBoatCost(cost);
		if(!cc.getResourceAmount().canAfford(cost))
			continue;
		JsonNode option;
		option["id"].String() = "build_boat:o" + std::to_string(object["id"].Integer());
		option["type"].String() = "build_boat";
		option["object"] = object["id"];
		option["desc"].String() = "Build a boat at the shipyard at " + tileText(object["pos"]);
		add(option);
	}

	addTradeOptions(options, state);
	addGiftOptions(options, state);
	JsonNode endTurn;
	endTurn["id"].String() = "end_turn";
	endTurn["type"].String() = "end_turn";
	endTurn["desc"].String() = "End the turn";
	add(endTurn);

	return options;
}

// ---------------------------------------------------------------------------
// Battles

namespace
{
const char * sideName(BattleSide side)
{
	return side == BattleSide::LEFT_SIDE ? "left" : "right";
}

JsonNode battleTerrain(const CPlayerBattleCallback & battle)
{
	JsonNode terrain;
	terrain.Struct();
	auto add = [&](const std::string & kind, BattleHex hex)
	{
		if(hex.isAvailable())
			terrain[kind].Vector().emplace_back(static_cast<int>(hex.toInt()));
	};
	const auto gateState = battle.battleGetGateState();
	const bool openBridge = gateState == EGateState::OPENED || gateState == EGateState::DESTROYED;
	for(const auto & obstacle : battle.battleGetAllObstacles())
	{
		if(obstacle->obstacleType == CObstacleInstance::MOAT || obstacle->obstacleType == CObstacleInstance::SPELL_CREATED)
		{
			const bool moat = obstacle->obstacleType == CObstacleInstance::MOAT;
			for(const auto & hex : obstacle->getAffectedTiles())
				if(!moat || !openBridge || hex != BattleHex::GATE_BRIDGE)
					add(moat ? "moat" : "spell", hex);
		}
		else
			for(const auto & hex : obstacle->getBlockedTiles())
				add("blocked", hex);
	}
	if(!battle.hasFortifications())
		return terrain;

	for(int id = 0; id < GameConstants::BFIELD_SIZE; ++id)
	{
		const BattleHex hex(id);
		auto part = battle.battleHexToWallPart(hex);
		if(part == EWallPart::INVALID || part == EWallPart::KEEP || part == EWallPart::UPPER_TOWER || part == EWallPart::BOTTOM_TOWER)
			continue;
		if(part == EWallPart::INDESTRUCTIBLE_PART_OF_GATE)
			part = EWallPart::GATE;
		const auto state = part == EWallPart::INDESTRUCTIBLE_PART ? EWallState::INTACT : battle.battleGetWallState(part);
		if(state == EWallState::DESTROYED || (part == EWallPart::GATE && battle.battleGetGateState() == EGateState::OPENED))
			add("open", hex);
		else if(state != EWallState::NONE)
			add(state == EWallState::DAMAGED ? "damaged" : "wall", hex);
	}
	return terrain;
}

void describeBattleHeroes(const IGameInfoCallback & game, const CPlayerBattleCallback & battle, JsonNode & message)
{
	CompositeTranslator translator;
	if(const auto * header = game.getMapHeader())
		translator.install(header->texts);
	for(const auto side : {BattleSide::ATTACKER, BattleSide::DEFENDER})
	{
		const auto info = battle.battleGetHeroInfo(side);
		if(!info.details)
			continue;
		const bool mine = battle.battleGetMySide() == side;
		auto & entry = message[mine ? "hero" : "enemy_hero"];
		entry["name"].String() = info.name.toString(&translator);
		entry["primary"] = primaryToJson(info.details->primskills);
		entry["mana"].Integer() = info.details->mana;
		entry["cast_this_round"].Bool() = battle.battleCastSpells(side) > 0;
		if(mine)
		{
			const auto * hero = battle.battleGetMyHero();
			entry["can_cast_this_round"].Bool() = battle.battleCanCastSpell(hero, spells::Mode::HERO) == ESpellCastProblem::OK;
			for(const auto skill : {SecondarySkill::AIR_MAGIC, SecondarySkill::EARTH_MAGIC, SecondarySkill::FIRE_MAGIC, SecondarySkill::WATER_MAGIC})
				entry["schools"][SecondarySkill::encode(skill)].Integer() = hero->getSecSkillLevel(skill);
		}
	}
}

JsonNode attackPreview(const CPlayerBattleCallback & battle, const CStack * attacker, const CStack * target, BattleHex from, int distance, bool shot)
{
	BattleAttackInfo info(attacker, target, distance, shot);
	info.attackerPos = from;
	DamageEstimation retaliation;
	const auto estimate = battle.battleEstimateDamage(info, &retaliation);
	JsonNode result;
	result["damage_min"].Integer() = estimate.damage.min;
	result["damage_max"].Integer() = estimate.damage.max;
	result["kills_min"].Integer() = estimate.kills.min;
	result["kills_max"].Integer() = estimate.kills.max;
	if(shot)
		result["penalty"].Bool() = battle.battleHasShootingPenalty(attacker, target->getPosition());
	else
	{
		result["retaliation_min"].Integer() = retaliation.damage.min;
		result["retaliation_max"].Integer() = retaliation.damage.max;
	}
	return result;
}
}

bool battleActionAccepted(const IGameInfoCallback & game, const CPlayerBattleCallback & battle, const BattleAction & action, std::string * why)
{
	const auto * type = BattleActionType::find(action);
	if(!type)
	{
		if(why)
			*why = "unknown battle action type";
		return false;
	}
	spells::detail::ProblemImpl problem;
	if(type->validate(game, battle, action, problem))
		return true;
	if(why)
	{
		std::vector<std::string> texts;
		problem.getAll(texts);
		*why = texts.empty() ? "refused by the battle rules" : boost::algorithm::join(texts, "; ");
	}
	return false;
}

namespace
{
void addBattleSpell(BattleTurnOptions & options, const IGameInfoCallback & game, const CPlayerBattleCallback & battle,
	const CStack * actor, const CSpell * spell)
{
	const bool creature = actor != nullptr;
	const auto mode = creature ? spells::Mode::CREATURE_ACTIVE : spells::Mode::HERO;
	const spells::Caster * caster = actor;
	if(!actor)
		caster = battle.battleGetMyHero();
	if(!spell->isCombat() || !spell->canBeCast(&battle, mode, caster))
		return;

	const SpellID id(spell->getIndex());
	spells::BattleCast cast(&battle, caster, mode, spell);
	const auto mechanics = spell->battleMechanics(&cast);
	const auto types = mechanics->getTargetTypes();
	JsonNode entry;
	entry["id"].Integer() = id.getNum();
	entry["name"].String() = spell->getJsonKey();
	if(!actor)
		entry["cost"].Integer() = battle.battleGetSpellCost(spell, battle.battleGetMyHero());

	auto offer = [&](const battle::Target & target, const battle::Unit * unit)
	{
		const auto action = actor ? BattleAction::makeUnitSpell(actor, target, id) : BattleAction::makeHeroSpell(options.mySide, target, id);
		if(!battleActionAccepted(game, battle, action))
			return;
		const int hex = target.back().hexValue.toInt();
		const int64_t source = target.size() > 1 ? static_cast<int64_t>(target.front().unitValue->unitId()) : -1;
		if(!options.casts.emplace(BattleTurnOptions::CastKey{creature, id.getNum(), hex, source}, action).second)
			return;

		JsonNode item;
		item["hex"].Integer() = hex;
		// Several corpses can share a hex. The spell effect selects the eligible one.
		if(unit && !unit->alive())
		{
			const auto affected = mechanics->getAffectedStacks(target);
			const auto hit = std::ranges::find_if(affected, [&](const CStack * stack)
			{
				return stack && stack->coversPos(target.back().hexValue);
			});
			unit = hit == affected.end() ? nullptr : *hit;
		}
		if(unit)
			item["unit"].Integer() = unit->unitId();
		if(source >= 0)
			item["source_unit"].Integer() = source;
		// Mines and Fire Wall deal damage later, when the obstacle triggers.
		if(spell->isDamage() && spell->isNegative())
		{
			const auto estimate = battle.getSpellEffectValue(spell, caster, mode, target);
			item["damage"].Integer() = -estimate->hpDelta;
			item["kills"].Integer() = -estimate->unitsDelta;
			std::set<int64_t> affected;
			for(const auto * hit : mechanics->getAffectedStacks(target))
				if(hit)
					affected.insert(hit->unitId());
			if(!unit || affected.size() > 1)
			{
				item["hits"].Vector();
				for(auto hit : affected)
					item["hits"].Vector().emplace_back(hit);
			}
		}
		entry["targets"].Vector().push_back(std::move(item));
	};

	// Mirror the client's clicks. A two-step spell locks the first unit by ID.
	const auto stacks = battle.battleGetAllStacks();
	auto finish = [&](battle::Target target)
	{
		target.emplace_back();
		if(types.back() == spells::AimType::CREATURE)
		{
			for(const auto * unit : stacks)
			{
				target.back() = battle::Destination(unit->getPosition());
				offer(target, unit);
			}
		}
		// BaseMechanics normalizes obstacle clicks to locations. Only probe visible obstacles.
		else if(spell->getTargetType() == spells::AimType::OBSTACLE || types.back() == spells::AimType::OBSTACLE)
		{
			const auto & terrain = options.message["terrain"];
			for(const auto & kind : {"blocked", "spell", "moat"})
				for(const auto & hex : terrain[kind].Vector())
				{
					target.back() = battle::Destination(BattleHex(hex.Integer()));
					offer(target, nullptr);
				}
		}
		else
		{
			for(int i = 0; i < GameConstants::BFIELD_SIZE; ++i)
			{
				const BattleHex hex(i);
				if(!hex.isAvailable())
					continue;
				target.back() = battle::Destination(hex);
				offer(target, nullptr);
			}
		}
	};
	if(types.empty() || types.front() == spells::AimType::NOTHING)
		offer({battle::Destination()}, nullptr);
	else if(types.size() == 1)
		finish({});
	else if(types.size() == 2 && types.front() == spells::AimType::CREATURE)
	{
		for(const auto * unit : stacks)
		{
			if(battle.battleGetUnitOrCorpseByPos(unit->getPosition()) != unit)
				continue;
			battle::Target first{battle::Destination(unit)};
			if(mechanics->canBeCastAt(first))
				finish(first);
		}
	}
	if(!entry["targets"].Vector().empty())
		options.message[actor ? "unit_spells" : "spells"].Vector().push_back(std::move(entry));
}

void addCreatureSpells(BattleTurnOptions & options, const IGameInfoCallback & game, const CPlayerBattleCallback & battle, const CStack * actor)
{
	if(!actor->canCast() || battle.battleTacticDist())
		return;

	std::set<SpellID> spells;
	const auto bonuses = actor->getBonusesOfType(BonusType::SPELLCASTER);
	for(const auto & bonus : *bonuses)
		if(!bonus->parameters && bonus->subtype.as<SpellID>().hasValue())
			spells.insert(bonus->subtype.as<SpellID>());
	// Roll once per stack and round, even if a hero spell causes another observation.
	CRandomGenerator rng(options.message["battle_id"].Integer() * 7919 + battle.getBattle()->getRound() * 257 + actor->unitId());
	const auto rolled = battle.getRandomCastedSpell(rng, actor);
	if(rolled.hasValue())
		spells.insert(rolled);
	for(const auto & spell : spells)
		addBattleSpell(options, game, battle, actor, spell.toSpell());

	if(!actor->hasBonusOfType(BonusType::RANDOM_SPELLCASTER))
		return;
	JsonNode entry;
	entry["id"].Integer() = SpellID::NONE;
	entry["name"].String() = "random beneficial spell";
	for(const auto * unit : battle.battleGetAllStacks())
	{
		if(!unit->alive() || unit->isGhost())
			continue;
		const auto hex = unit->getPosition();
		const auto action = BattleAction::makeRandomSpell(actor, hex);
		if(!battleActionAccepted(game, battle, action))
			continue;
		options.casts.emplace(BattleTurnOptions::CastKey{true, SpellID::NONE, hex.toInt(), -1}, action);
		JsonNode item;
		item["unit"].Integer() = unit->unitId();
		item["hex"].Integer() = hex.toInt();
		entry["targets"].Vector().push_back(std::move(item));
	}
	if(!entry["targets"].Vector().empty())
		options.message["unit_spells"].Vector().push_back(std::move(entry));
}
}

BattleTurnOptions enumerateBattleTurn(const IGameInfoCallback & game, const BattleID & battleID, const CPlayerBattleCallback & battle, const CStack * stack)
{
	BattleTurnOptions result;
	result.mySide = battle.battleGetMySide();
	const BattleSide mySide = result.mySide;
	JsonNode & message = result.message;

	message["type"].String() = "battle";
	message["battle_id"].Integer() = battleID.getNum();
	message["round"].Integer() = std::max(0, battle.getBattle()->getRound());
	message["my_side"].String() = sideName(mySide);
	message["active"].Integer() = stack->unitId();
	message["terrain"] = battleTerrain(battle);
	describeBattleHeroes(game, battle, message);
	std::vector<battle::Units> order;
	battle.battleGetTurnOrder(order, 0, 1);
	message["turn_order"].Vector();
	if(!order.empty())
		for(const auto * unit : order.front())
			message["turn_order"].Vector().emplace_back(static_cast<int64_t>(unit->unitId()));

	// Units on the battlefield, and the abilities of each creature among them
	std::vector<const CStack *> enemies;
	message["units"].Vector();
	message["corpses"].Vector();
	message["abilities"].Struct();
	for(const auto * unit : battle.battleGetAllStacks(true))
	{
		if(unit->isGhost() || (!unit->alive() && unit->isTurret()))
			continue;
		JsonNode entry;
		entry["id"].Integer() = unit->unitId();
		entry["creature"].String() = unit->unitType()->getJsonKey();
		entry["side"].String() = sideName(unit->unitSide());
		entry["mine"].Bool() = unit->unitSide() == mySide;
		entry["pos"].Integer() = unit->getPosition().toInt();
		if(!unit->alive())
		{
			message["corpses"].Vector().push_back(std::move(entry));
			continue;
		}
		entry["count"].Integer() = unit->getCount();
		entry["ai_value"].Integer() = unit->unitType()->getAIValue(); // per creature, the unit of "strength"
		entry["starting_count"].Integer() = unit->unitBaseAmount();
		entry["first_hp_left"].Integer() = unit->getFirstHPleft();
		entry["total_health"].Integer() = unit->getTotalHealth();
		entry["available_health"].Integer() = unit->getAvailableHealth();
		entry["double_wide"].Bool() = unit->doubleWide();
		entry["shooter"].Bool() = unit->isShooter();
		entry["speed"].Integer() = unit->getMovementRange();
		entry["attack"].Integer() = unit->getAttack(false);
		entry["defense"].Integer() = unit->getDefense(false);
		entry["min_damage"].Integer() = unit->getMinDamage(false);
		entry["max_damage"].Integer() = unit->getMaxDamage(false);
		entry["waited"].Bool() = unit->waited();
		entry["turret"].Bool() = unit->isTurret();
		if(unit->isTurret())
			for(const auto part : {EWallPart::UPPER_TOWER, EWallPart::KEEP, EWallPart::BOTTOM_TOWER})
				if(unit->getPosition() == battle.getTowerShooterHex(part))
					entry["tower_hex"].Integer() = battle.wallPartToBattleHex(part).toInt();
		if(unit->doubleWide())
			entry["back_hex"].Integer() = unit->occupiedHex().toInt();
		entry["hp_per_creature"].Integer() = unit->getMaxHealth();
		entry["moved"].Bool() = unit->moved();
		entry["retaliated"].Bool() = unit->counterAttacks.available() < unit->counterAttacks.total();
		entry["retaliations_left"].Integer() = unit->counterAttacks.isLimited() ? std::max(0, unit->counterAttacks.available()) : -1;
		if(unit->isShooter())
		{
			entry["shots_left"].Integer() = unit->shots.isLimited() ? unit->shots.available() : -1;
			entry["melee_blocked"].Bool() = !unit->isTurret() && !unit->canShootBlocked() && battle.battleIsUnitBlocked(unit);
		}
		for(const auto & effect : unit->activeSpells())
		{
			const auto bonuses = unit->getBonuses(Selector::source(BonusSource::SPELL_EFFECT, BonusSourceID(effect)));
			if(!bonuses->empty())
				entry["effects"][effect.getSpellID().toSpell()->getJsonKey()].Integer() = bonuses->front()->turnsRemain;
		}
		message["units"].Vector().push_back(entry);
		const auto & key = unit->unitType()->getJsonKey();
		JsonNode & abilities = message["abilities"][key];
		if(abilities.isNull())
		{
			std::set<std::string> keys;
			abilities.Vector();
			for(const auto & ability : GameReference::creatureAbilities(*unit->unitType(), &keys))
				abilities.Vector().emplace_back(ability);
			for(const auto & ability : keys)
				message["ability_keys"][key].Vector().emplace_back(ability);
		}
		if(unit->unitSide() != mySide && unit->isValidTarget())
			enemies.push_back(unit);
	}

	// What the active unit can do; the reply is checked against these before it is sent
	ReachabilityInfo reach;
	BattleHexArray reachable;
	if(stack->getPosition().isValid())
	{
		reach = battle.getReachability(stack);
		reachable = battle.battleGetAvailableHexes(reach, stack, true);
	}
	BattleHexArray standable = reachable;
	if(stack->getPosition().isValid())
		standable.insert(stack->getPosition());

	message["moves"].Vector();
	for(const auto & hex : reachable)
	{
		if(hex == stack->getPosition() || !battleActionAccepted(game, battle, BattleAction::makeMove(stack, hex)))
			continue;
		result.moves.insert(hex.toInt());
		message["moves"].Vector().emplace_back(static_cast<int32_t>(hex.toInt()));
	}

	message["melee"].Vector();
	for(const auto * enemy : enemies)
	{
		if(!battle.battleCanAttackUnit(stack, enemy))
			continue;
		for(const auto & from : standable)
		{
			bool canAttack = false;
			for(const auto & targetHex : enemy->getHexes())
				if(battle.battleCanAttackFromHex(standable, stack, targetHex, from))
					canAttack = true;
			if(!canAttack)
				continue;
			// battleCanAttackFromHex is looser than the server's check (validate in
			// scripts/battleAction/meleeAttack.lua) for some positions; the server refuses those attacks
			// and the unit loses its turn, so only attacks the server accepts are offered
			const auto attack = BattleActionType::buildAutomaticAttack(battle, *stack, enemy->getPosition(), from);
			if(!attack || !battleActionAccepted(game, battle, *attack))
				continue;
			if(!result.melee.emplace(enemy->unitId(), from.toInt()).second)
				continue;
			JsonNode entry;
			entry["target"].Integer() = enemy->unitId();
			entry["from"].Integer() = from.toInt();
			entry["preview"] = attackPreview(battle, stack, enemy, from, reach.distances.at(from.toInt()), false);
			message["melee"].Vector().push_back(entry);
		}
	}

	message["ranged"].Vector();
	if(battle.battleCanShoot(stack))
	{
		for(const auto * enemy : enemies)
		{
			if(!battle.battleCanShoot(stack, enemy->getPosition()) || !battleActionAccepted(game, battle, BattleAction::makeRangedAttack(stack, enemy)))
				continue;
			result.ranged.insert(enemy->unitId());
			message["shot_previews"][std::to_string(enemy->unitId())] = attackPreview(battle, stack, enemy, stack->getPosition(), 0, true);
			message["ranged"].Vector().emplace_back(static_cast<int64_t>(enemy->unitId()));
		}
	}

	result.canWait = !stack->waited() && battleActionAccepted(game, battle, BattleAction::makeWait(stack));
	result.canRetreat = battle.battleCanFlee() && battleActionAccepted(game, battle, BattleAction::makeRetreat(mySide));
	message["can_wait"].Bool() = result.canWait;
	message["can_retreat"].Bool() = result.canRetreat;

	const int surrenderCost = battle.battleGetSurrenderCost();
	result.canSurrender = surrenderCost >= 0 && battleActionAccepted(game, battle, BattleAction::makeSurrender(mySide));
	message["can_surrender"].Bool() = result.canSurrender;
	if(surrenderCost >= 0)
		message["surrender_cost"].Integer() = surrenderCost;

	message["spells"].Vector();
	message["unit_spells"].Vector();
	if(const auto * hero = battle.battleGetMyHero())
	{
		message["hero_mana"].Integer() = hero->mana;
		if(message["hero"]["can_cast_this_round"].Bool())
			for(const auto * spell : LIBRARY->spellh->getObjects())
				addBattleSpell(result, game, battle, nullptr, spell);
	}
	addCreatureSpells(result, game, battle, stack);

	return result;
}

BattleTurnOptions::Decision BattleTurnOptions::decide(const JsonNode & reply, const IGameInfoCallback & game, const CPlayerBattleCallback & battleNow, const CStack * stack) const
{
	Decision decision = decideListed(reply, battleNow, stack);
	std::string why;
	if((decision.kind == Kind::UNIT_ACTION || decision.kind == Kind::HERO_SPELL) && !battleActionAccepted(game, battleNow, decision.action, &why))
	{
		decision.kind = Kind::INVALID;
		decision.error = "the server would refuse it: " + why;
	}
	return decision;
}

BattleTurnOptions::Decision BattleTurnOptions::decideListed(const JsonNode & reply, const CPlayerBattleCallback & battleNow, const CStack * stack) const
{
	const std::string type = reply["type"].String();
	Decision decision;
	auto invalid = [&](const std::string & why)
	{
		decision.kind = Kind::INVALID;
		decision.error = why;
		return decision;
	};
	auto unitAction = [&](const BattleAction & action)
	{
		decision.kind = Kind::UNIT_ACTION;
		decision.action = action;
		return decision;
	};

	if(type == "move")
	{
		int hex = static_cast<int>(reply["hex"].Integer());
		if(!moves.count(hex))
			return invalid("hex is not reachable");
		return unitAction(BattleAction::makeMove(stack, BattleHex(hex)));
	}
	if(type == "melee")
	{
		auto targetID = static_cast<uint32_t>(reply["target"].Integer());
		int from = static_cast<int>(reply["from"].Integer());
		const auto * target = battleNow.battleGetUnitByID(targetID);
		if(!target || !melee.count({targetID, from}))
			return invalid("not a listed melee option");
		return unitAction(BattleActionType::makeAutomaticAttack(battleNow, *stack, target->getPosition(), BattleHex(from)));
	}
	if(type == "shoot")
	{
		auto targetID = static_cast<uint32_t>(reply["target"].Integer());
		const auto * target = battleNow.battleGetUnitByID(targetID);
		if(!target || !ranged.count(targetID))
			return invalid("cannot shoot that target");
		return unitAction(BattleAction::makeRangedAttack(stack, target));
	}
	if(type == "wait")
	{
		if(!canWait)
			return invalid("unit already waited");
		return unitAction(BattleAction::makeWait(stack));
	}
	if(type == "defend")
		return unitAction(BattleAction::makeDefend(stack));
	if(type == "retreat")
	{
		if(!canRetreat)
			return invalid("cannot retreat");
		return unitAction(BattleAction::makeRetreat(mySide));
	}
	if(type == "surrender")
	{
		if(!canSurrender)
			return invalid("cannot surrender");
		return unitAction(BattleAction::makeSurrender(mySide));
	}
	if(type == "cast" || type == "unit_cast")
	{
		const auto & source = reply["source_unit"];
		if(reply["spell"].getType() != JsonNode::JsonType::DATA_INTEGER || reply["target_hex"].getType() != JsonNode::JsonType::DATA_INTEGER
			|| (!source.isNull() && (source.getType() != JsonNode::JsonType::DATA_INTEGER || source.Integer() < 0)))
			return invalid("invalid spell or destination");
		const bool creature = type == "unit_cast";
		const auto it = casts.find({creature, reply["spell"].Integer(), reply["target_hex"].Integer(), source.isNull() ? -1 : source.Integer()});
		if(it == casts.end())
			return invalid("spell or target not available");
		decision.kind = creature ? Kind::UNIT_ACTION : Kind::HERO_SPELL;
		decision.action = it->second;
		return decision;
	}
	if(type == "auto")
	{
		decision.kind = Kind::AUTO;
		return decision;
	}
	return invalid("unknown battle action '" + type + "'");
}
}
