/*
 * DecisionOptions.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "DecisionOptions.h"

#include "BattleOptions.h"

#include "../../lib/battle/BattleHex.h"
#include "../../lib/constants/NumericConstants.h"

namespace
{
bool identifier(const std::string & key)
{
	return !key.empty() && std::ranges::all_of(key, [](unsigned char c)
	{
		return std::isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':';
	});
}
}

std::string decisionKey(const std::string & key)
{
	if(!identifier(key))
		return {};
	const auto pos = key.rfind(':');
	return key.substr(pos == std::string::npos ? 0 : pos + 1, 64);
}

namespace
{
void copyNumbers(JsonNode & dest, const JsonNode & src, std::initializer_list<const char *> fields)
{
	for(const auto * field : fields)
		if(src[field].isNumber())
			dest[field] = src[field];
}

void copyPosition(JsonNode & dest, const JsonNode & src)
{
	const auto & pos = src["pos"];
	if(pos.isVector() && pos.Vector().size() == 3 && std::ranges::all_of(pos.Vector(), [](const auto & n){ return n.isNumber(); }))
		dest["pos"] = pos;
}

JsonNode numericMap(const JsonNode & values)
{
	JsonNode result;
	result.Struct();
	for(const auto & [key, value] : values.Struct())
	{
		const auto name = decisionKey(key);
		if(value.isNumber() && !name.empty())
			result[name] = value;
	}
	return result;
}

JsonNode compactArmy(const JsonNode & army)
{
	JsonNode result;
	result.Vector();
	for(const auto & stack : army.Vector())
	{
		JsonNode entry;
		entry["creature"].String() = decisionKey(stack["creature"].String());
		copyNumbers(entry, stack, {"slot", "count"});
		result.Vector().push_back(std::move(entry));
	}
	return result;
}

/// "10-19 blackDragon, 7 goldGolem": the army of a map object we don't own, as far as it is seen; keys and numbers only
std::string armyKeys(const JsonNode & army)
{
	std::string text;
	for(const auto & stack : army.Vector())
	{
		std::string count = stack["count"].isNull() ? stack["count_range"].String() : std::to_string(stack["count"].Integer());
		if(count.find_first_not_of("0123456789-+") != std::string::npos)
			count = "unknown";
		text += (text.empty() ? "" : ", ") + count + " " + decisionKey(stack["creature"].String());
	}
	return text;
}

/// "1000 gold 5 wood", from a resource object; empty if all zero
std::string resourcesText(const JsonNode & resources)
{
	static const std::vector<std::string> ORDER = {"gold", "wood", "ore", "mercury", "sulfur", "crystal", "gems"};
	std::string text;
	auto append = [&](const std::string & resource, const JsonNode & amount)
	{
		if(!amount.isNumber() || amount.Integer() == 0)
			return;
		const auto key = decisionKey(resource);
		text += (text.empty() ? "" : " ") + std::to_string(amount.Integer()) + " " + (key.empty() ? "unknown resource" : key);
	};
	for(const auto & resource : ORDER)
		append(resource, resources[resource]);
	for(const auto & [resource, amount] : resources.Struct())
		if(!vstd::contains(ORDER, resource))
			append(resource, amount);
	return text;
}

std::string tileText(const JsonNode & tile)
{
	const auto & v = tile.Vector();
	if(v.size() != 3)
		return "?";
	return std::to_string(v[0].Integer()) + "," + std::to_string(v[1].Integer()) + "," + std::to_string(v[2].Integer());
}

JsonNode keyList(const JsonNode & keys)
{
	JsonNode result;
	result.Vector();
	for(const auto & key : keys.Vector())
		if(const auto name = decisionKey(key.String()); !name.empty())
			result.Vector().emplace_back(name);
	return result;
}

/// {"logistics": "basic"}
JsonNode skillMap(const JsonNode & skills)
{
	JsonNode result;
	result.Struct();
	for(const auto & skill : skills.Vector())
		if(const auto name = decisionKey(skill["skill"].String()); !name.empty())
			result[name].String() = decisionKey(skill["level"].String());
	return result;
}

/// The amounts of a cost above what the player has
JsonNode shortfall(const JsonNode & cost, const JsonNode & resources)
{
	JsonNode result;
	for(const auto & [resource, amount] : cost.Struct())
		if(const auto name = decisionKey(resource); !name.empty() && amount.Integer() > resources[resource].Integer())
			result[name].Integer() = amount.Integer() - resources[resource].Integer();
	return result;
}

/// A cost without its zero amounts
JsonNode costMap(const JsonNode & cost)
{
	JsonNode result = numericMap(cost);
	std::erase_if(result.Struct(), [](const auto & entry){ return entry.second.Integer() == 0; });
	return result;
}

/// "forecast: win, losing 2 pikeman (+640 experience)", "too close to call" or "loss, with 80% of the enemy left"; one part each for the fewest and the most enemies; empty without a forecast
std::string forecastText(const JsonNode & forecast)
{
	std::vector<std::string> parts;
	for(const auto & entry : forecast.Vector())
	{
		std::vector<std::string> losses;
		for(const auto & [creature, count] : entry["losses"].Struct())
			losses.push_back(std::to_string(count.Integer()) + " " + decisionKey(creature));
		const std::string & result = entry["result"].String();
		std::string text = result == "close" ? "too close to call" : result == "win"
			? "win, losing " + (losses.empty() ? "nothing" : boost::algorithm::join(losses, " and ")) + " (+" + std::to_string(entry["experience"].Integer()) + " experience)"
			: "loss, with " + std::to_string(entry["enemy_left_percent"].Integer()) + "% of the enemy left";
		if(forecast.Vector().size() == 2)
			text = (parts.empty() ? "against the fewest " : "against the most ") + text;
		parts.push_back(text);
	}
	if(parts.size() == 2 && parts[0].substr(parts[0].find("fewest ") + 7) == parts[1].substr(parts[1].find("most ") + 5))
		parts = {parts[0].substr(parts[0].find("fewest ") + 7)};
	return parts.empty() ? "" : "forecast: " + boost::algorithm::join(parts, ", ");
}

/// "; the route also fights monster #41 at 7,7,0 (1-4 blackDragon, strength 5000)" for the visible armies on a route
std::string routeBattlesText(const JsonNode & foes, const JsonNode & target, const std::map<int64_t, const JsonNode *> & objects)
{
	std::vector<std::string> battles;
	std::set<int64_t> told;
	if(target.isNumber())
		told.insert(target.Integer());
	for(const auto & foe : foes.Vector())
	{
		told.insert(foe["id"].Integer());
		std::string text = decisionKey(foe["type"].String()) + " #" + std::to_string(foe["id"].Integer()) + " at " + tileText(foe["pos"]);
		std::vector<std::string> facts;
		if(const auto object = objects.find(foe["id"].Integer()); object != objects.end())
			if(const auto army = armyKeys((*object->second)["army"]); !army.empty())
				facts.push_back(army);
		if(foe["strength"].isNumber())
			facts.push_back("strength " + std::to_string(foe["strength"].Integer()));
		if(foe["optional"].Bool())
			facts.emplace_back("optional");
		if(foe["same_battle_as"].isNumber() && told.contains(foe["same_battle_as"].Integer()))
			facts.emplace_back("in the same battle");
		else if(const auto forecast = forecastText(foe["forecast"]); !forecast.empty())
			facts.push_back(forecast);
		battles.push_back(text + (facts.empty() ? "" : " (" + boost::algorithm::join(facts, ", ") + ")"));
	}
	return battles.empty() ? "" : "; battle on the way with " + boost::algorithm::join(battles, " and ");
}

/// "knight, level 1, attack 2, defence 2, spellpower 1, knowledge 1; skills basic leadership; army 20 pikeman (strength 1600)"
std::string tavernHeroText(const JsonNode & hero)
{
	std::string text = decisionKey(hero["hero_class"].String()) + ", level " + std::to_string(hero["level"].Integer());
	for(const std::string name : {"attack", "defence", "spellpower", "knowledge"})
		text += ", " + name + " " + std::to_string(hero["primary"][name].Integer());
	std::vector<std::string> skills;
	for(const auto & skill : hero["skills"].Vector())
		skills.push_back(decisionKey(skill["level"].String()) + " " + decisionKey(skill["skill"].String()));
	return text + "; skills " + (skills.empty() ? "none" : boost::algorithm::join(skills, ", "))
		+ "; army " + armyKeys(hero["army"]) + " (strength " + std::to_string(hero["strength"].Integer()) + ")";
}

/// "gives its troops and takes the other's artifacts"
std::string exchangeText(const std::string & army, const std::string & artifacts)
{
	std::vector<std::string> parts;
	for(const auto & [direction, what] : {std::pair{army, "troops"}, std::pair{artifacts, "artifacts"}})
	{
		if(direction == "give")
			parts.push_back(std::string("gives it its ") + what);
		else if(direction == "take")
			parts.push_back(std::string("takes its ") + what);
	}
	return boost::algorithm::join(parts, " and ");
}

/// What a visit of the hero to the object does, as facts after the move's description
std::string visitText(const JsonNode & object, const JsonNode & hero, const JsonNode & state, bool ours, bool visited)
{
	std::vector<std::string> facts;
	if(const auto & about = object["about"].String(); !about.empty())
		facts.push_back(boost::algorithm::trim_right_copy_if(about, boost::algorithm::is_any_of(". ")));
	if(!object["produces"].isNull())
		facts.push_back("produces " + resourcesText(object["produces"]) + " a day for its owner");
	std::vector<std::string> shown;
	for(const auto & component : object["shows"].Vector())
	{
		// "spell:core:haste:0", "secondary_skill:core:estates:1"
		if(!identifier(component.String()))
			continue;
		std::vector<std::string> parts;
		boost::algorithm::split(parts, component.String(), boost::algorithm::is_any_of(":"));
		std::erase(parts, "core");
		if(parts.size() > 1 && parts.back() == "0")
			parts.pop_back();
		else if(parts.size() > 2 && parts.front() == "secondary_skill")
			parts.back() = parts.back() == "1" ? "basic" : parts.back() == "2" ? "advanced" : "expert";
		shown.push_back(boost::algorithm::replace_all_copy(boost::algorithm::join(parts, " "), "_", " "));
	}
	if(!shown.empty())
		facts.push_back("offers " + boost::algorithm::join(shown, ", "));
	if(!object["reveals"].isNull())
		facts.push_back("a visit reveals the map within " + std::to_string(object["reveals"]["radius"].Integer()) + " tiles, "
			+ std::to_string(object["reveals"]["unexplored"].Integer()) + " of them unexplored now");
	if(object["restores_mana"].Bool())
		facts.push_back("this hero has " + std::to_string(hero["mana"].Integer()) + " of " + std::to_string(hero["max_mana"].Integer()) + " mana");
	const bool noSpellbook = hero["has_spellbook"].isBool() && !hero["has_spellbook"].Bool();
	const auto tooHigh = [&](int64_t level){ return hero["max_spell_level"].isNumber() && level > hero["max_spell_level"].Integer(); };
	if(!object["teaches_spell_level"].isNull())
	{
		if(noSpellbook)
			facts.emplace_back("this hero has no spellbook, so it can't learn the spell");
		else if(tooHigh(object["teaches_spell_level"].Integer()))
			facts.push_back("this hero can learn spells up to level " + std::to_string(hero["max_spell_level"].Integer()) + " only, so it can't learn this one");
	}
	const std::string & limit = object["visit_limit"].String();
	const JsonNode & reset = object["next_reset_day"];
	if(object["visit_changes_nothing"].Bool())
		facts.emplace_back("already ours, a visit changes nothing");
	else if(visited)
		facts.push_back("a visit gives this hero nothing " + (reset.isNumber() ? "before day " + std::to_string(reset.Integer())
			: limit == "until its bonus ends" ? "while its bonus from the last visit lasts" : "more"));
	else if(limit == "until its bonus ends")
		facts.emplace_back("works again for a hero once its bonus has ended");
	else if(reset.isNumber())
		facts.push_back("works once for the first hero to come, again from day " + std::to_string(reset.Integer()));
	else if(limit == "once")
		facts.emplace_back("works once, for the first hero to come");
	else if(limit == "once per player and type")
		facts.emplace_back("works once per player for all places of this type");
	else if(!limit.empty())
		facts.push_back("works " + limit);
	if(ours && object["type"].String() == "town")
	{
		for(const auto & town : state["towns"].Vector())
		{
			if(town["id"] != object["id"])
				continue;
			if(!town["garrison_hero"].isNumber() || town["garrison_hero"].Integer() < 0)
				facts.push_back("its garrison has strength " + std::to_string(town["garrison_strength"].Integer()));
			size_t unknown = 0;
			size_t learnable = 0;
			int64_t level = 0;
			for(const auto & spells : town["mage_guild_spells"].Vector())
			{
				const size_t count = std::ranges::count_if(spells.Vector(), [&](const JsonNode & spell){ return !vstd::contains(hero["spells"].Vector(), spell); });
				unknown += count;
				learnable += noSpellbook || tooHigh(++level) ? 0 : count;
			}
			if(!town["mage_guild_spells"].Vector().empty())
				facts.push_back("its mage guild has " + std::to_string(unknown) + " spells this hero does not know" + (unknown == learnable ? ""
					: noSpellbook ? ", but it has no spellbook to learn them" : ", " + std::to_string(learnable) + " of them low enough in level for it to learn"));
		}
	}
	return facts.empty() ? "" : "; " + boost::algorithm::join(facts, "; ");
}
}

DecisionMenu buildAdventureMenu(const JsonNode & state, size_t maxOptions, const std::set<std::string> & exclude)
{
	const std::string me = state["player"].String();
	std::map<int64_t, const JsonNode *> heroes;
	for(const auto & hero : state["heroes"].Vector())
		heroes[hero["id"].Integer()] = &hero;
	std::map<int64_t, const JsonNode *> objects;
	for(const auto & object : state["objects"].Vector())
		objects[object["id"].Integer()] = &object;

	std::map<int64_t, const JsonNode *> towns;
	for(const auto & town : state["towns"].Vector())
		towns[town["id"].Integer()] = &town;

	using Option = std::pair<AiRouter::DecisionOption, JsonNode>;
	std::vector<Option> economy, moves, exploring, spells, trades, upgrades, arranging;
	std::optional<Option> endTurn;
	std::map<std::string, std::string> shortNames; ///< option id -> what its group's description calls it
	std::map<std::string, std::string> titles;
	std::vector<std::string> groupOrder;
	std::map<std::string, std::vector<AiRouter::DecisionOption>> grouped;
	auto addToGroup = [&](const std::string & group, const AiRouter::DecisionOption & entry)
	{
		if(!grouped.count(group))
			groupOrder.push_back(group);
		grouped[group].push_back(entry);
	};
	auto strengthOf = [](const JsonNode * node, const std::string & key)
	{
		return node ? std::to_string((*node)[key].Integer()) : std::string("?");
	};
	auto armyName = [&](const JsonNode & armyID)
	{
		return (heroes.count(armyID.Integer()) ? "hero #" : "town #") + std::to_string(armyID.Integer());
	};
	auto stackOf = [&](const JsonNode & armyID, const JsonNode & slot) -> const JsonNode *
	{
		const auto hero = heroes.find(armyID.Integer());
		const auto town = towns.find(armyID.Integer());
		if(hero == heroes.end() && town == towns.end())
			return nullptr;
		const auto & stacks = (hero != heroes.end() ? (*hero->second)["army"] : (*town->second)["garrison"]).Vector();
		const auto stack = std::ranges::find_if(stacks, [&](const JsonNode & entry){ return entry["slot"] == slot; });
		return stack == stacks.end() ? nullptr : &*stack;
	};

	for(const auto & option : state["options"].Vector())
	{
		const std::string id = option["id"].String();
		const std::string type = option["type"].String();
		if(!identifier(id) || exclude.count(id))
			continue;
		JsonNode action = option;
		action.Struct().erase("id");
		action.Struct().erase("desc");
		AiRouter::DecisionOption entry;
		entry.value = id;

		if(type == "end_turn")
		{
			entry.description = "end the turn";
			endTurn = std::make_pair(entry, action);
			continue;
		}
		if(type == "build")
		{
			std::string name;
			std::string title;
			std::string facts;
			for(const auto & town : state["towns"].Vector())
			{
				if(town["id"].Integer() != option["town"].Integer())
					continue;
				for(const auto & building : town["can_build"].Vector())
				{
					if(building["id"].Integer() != option["building"].Integer())
						continue;
					name = decisionKey(building["name"].String());
					facts = "costs " + resourcesText(building["cost"]);
					if(!building["income_change"].isNull())
						facts += "; daily income " + resourcesText(building["income_change"]) + " more";
					const JsonNode & dwelling = building["dwelling"];
					if(!dwelling.isNull())
						facts += dwelling["upgrade"].Bool() ? "; lets the town recruit " + decisionKey(dwelling["creature"].String())
							: "; " + std::to_string(dwelling["growth"].Integer()) + " " + decisionKey(dwelling["creature"].String()) + " to recruit each week";
				}
				for(const auto & building : town["unbuilt"].Vector())
					if(building["id"] == option["building"])
					{
						if(!building["title"].String().empty())
							title = " (" + building["title"].String() + ")";
						if(!building["description"].String().empty())
							facts += "; " + building["description"].String();
					}
			}
			entry.description = "build " + (name.empty() ? "building #" + std::to_string(option["building"].Integer()) : name) + title + " in town #"
				+ std::to_string(option["town"].Integer()) + (facts.empty() ? "" : " (" + facts + ")");
			shortNames[id] = name;
			economy.emplace_back(entry, action);
			addToGroup("build:t" + std::to_string(option["town"].Integer()), entry);
		}
		else if(type == "recruit")
		{
			std::string creature = "creature #" + std::to_string(option["creature"].Integer());
			std::string cost;
			for(const auto & town : state["towns"].Vector())
			{
				if(town["id"].Integer() != option["town"].Integer())
					continue;
				for(const auto & offer : town["recruit"].Vector())
				{
					if(offer["creature_id"].Integer() != option["creature"].Integer())
						continue;
					creature = decisionKey(offer["creature"].String());
					cost = " (" + resourcesText(offer["cost"]) + " each";
					if(!offer["ai_value"].isNull())
						cost += "; adds strength " + std::to_string(offer["ai_value"].Integer() * option["amount"].Integer());
					cost += offer["into"].isNumber() && offer["into"] == town["visiting_hero"]
						? "; they join visiting hero #" + std::to_string(offer["into"].Integer()) + ")" : "; they join the town's garrison)";
				}
			}
			entry.description = "recruit " + std::to_string(option["amount"].Integer()) + " " + creature + " in town #" + std::to_string(option["town"].Integer()) + cost;
			shortNames[id] = creature;
			economy.emplace_back(entry, action);
			addToGroup("recruit:t" + std::to_string(option["town"].Integer()), entry);
		}
		else if(type == "recruit_hero")
		{
			entry.description = "hire hero " + std::to_string(option["hero_index"].Integer()) + " of the tavern in town #" + std::to_string(option["town"].Integer()) + " (" + std::to_string(GameConstants::HERO_GOLD_COST) + " gold)";
			if(const auto town = towns.find(option["town"].Integer()); town != towns.end())
			{
				const auto & offered = (*town->second)["tavern_heroes"].Vector();
				if(const auto index = static_cast<size_t>(option["hero_index"].Integer()); index < offered.size())
				{
					entry.description += ": " + tavernHeroText(offered[index]);
					shortNames[id] = decisionKey(offered[index]["hero_class"].String());
				}
			}
			economy.emplace_back(entry, action);
			addToGroup("hire:t" + std::to_string(option["town"].Integer()), entry);
		}
		else if(type == "cast_adventure_spell")
		{
			const auto hero = heroes.find(option["hero"].Integer());
			if(hero == heroes.end())
				continue;
			const auto & available = (*hero->second)["adventure_spells"].Vector();
			const auto spell = std::ranges::find_if(available, [&](const auto & item){ return item["id"] == option["spell"]; });
			if(spell == available.end())
				continue;
			const auto caster = std::to_string(hero->first);
			const std::string group = "cast:h" + caster + ":s" + std::to_string(option["spell"].Integer());
			const auto title = "hero #" + caster + " casts " + decisionKey((*spell)["name"].String()) + " (" + std::to_string((*spell)["cost"].Integer()) + " mana)";
			titles[group] = title;
			entry.description = title;
			if(!option["to"].isNull())
			{
				entry.description += " at " + tileText(option["to"]);
				if(option["target_type"].String() == "guarded")
					entry.description += " (guarded, possible battle)";
				else if(option["target_type"].String() == "blind")
					entry.description += " (unexplored, may fail)";
			}
			else if((*spell)["nearest"].Bool() && !(*spell)["targets"].Vector().empty())
				entry.description += " to nearest town at " + tileText((*spell)["targets"].Vector().front());
			spells.emplace_back(entry, action);
			addToGroup(group, entry);
		}
		else if(type == "trade_resources")
		{
			const auto & markets = state["markets"].Vector();
			const auto market = std::ranges::find_if(markets, [&](const auto & item){ return item["id"] == option["market"]; });
			if(market == markets.end())
				continue;
			const auto & sell = option["sell"].String();
			const auto & buy = option["buy"].String();
			const auto sellKey = decisionKey(sell);
			const auto buyKey = decisionKey(buy);
			const auto & rate = (*market)["rates"][sell][buy];
			if(rate.Vector().size() != 2 || sellKey.empty() || buyKey.empty())
				continue;
			const auto marketID = std::to_string(option["market"].Integer());
			const std::string group = "trade:m" + marketID + ":" + sellKey;
			titles[group] = "sell " + sellKey + " at market #" + marketID;
			const int64_t lots = rate[1].Integer() > 0 ? option["amount"].Integer() / rate[1].Integer() : 1;
			entry.description = "trade " + std::to_string(rate[0].Integer() * lots) + " " + sellKey + " for "
				+ std::to_string(option["amount"].Integer()) + " " + buyKey + " at market #" + marketID;
			shortNames[id] = "for " + buyKey;
			trades.emplace_back(entry, action);
			addToGroup(group, entry);
		}
		else if(type == "send_resources")
		{
			const auto player = decisionKey(option["player"].String());
			const auto resource = decisionKey(option["resource"].String());
			if(player.empty() || resource.empty())
				continue;
			const auto marketID = std::to_string(option["market"].Integer());
			const std::string recipient = player + (vstd::contains(state["game"]["allies"].Vector(), option["player"]) ? " (ally)" : " (enemy)");
			const std::string group = "send:m" + marketID + ":" + player;
			titles[group] = "send resources to " + recipient + " from market #" + marketID;
			entry.description = "send " + std::to_string(option["amount"].Integer()) + " " + resource + " to " + recipient + " from market #" + marketID;
			shortNames[id] = resource;
			trades.emplace_back(entry, action);
			addToGroup(group, entry);
		}
		else if(type == "upgrade_creature")
		{
			const auto armyID = option["army"].Integer();
			const bool hero = heroes.count(armyID);
			const auto & owners = hero ? heroes : towns;
			if(!owners.count(armyID))
				continue;
			const std::string army = (hero ? "hero #" : "town #") + std::to_string(armyID);
			const std::string group = "upgrade:a" + std::to_string(armyID);
			for(const auto & stack : (*owners.at(armyID))["upgrades"].Vector())
			{
				if(stack["slot"] != option["slot"])
					continue;
				for(const auto & upgrade : stack["to"].Vector())
				{
					if(upgrade["creature_id"] != option["creature"])
						continue;
					const auto cost = resourcesText(upgrade["cost"]);
					titles[group] = "upgrade troops of " + army;
					entry.description = "upgrade " + std::to_string(stack["count"].Integer()) + " " + decisionKey(stack["creature"].String())
						+ " to " + decisionKey(upgrade["creature"].String()) + " in " + army + " slot " + std::to_string(stack["slot"].Integer())
						+ " (" + (cost.empty() ? "free" : cost) + ")";
					upgrades.emplace_back(entry, action);
					addToGroup(group, entry);
				}
			}
		}
		else if(type == "transfer_army")
		{
			auto town = towns.find(option["town"].Integer());
			auto hero = heroes.find(option["hero"].Integer());
			entry.description = "give the garrison of town #" + std::to_string(option["town"].Integer()) + " (strength "
				+ strengthOf(town == towns.end() ? nullptr : town->second, "garrison_strength") + ") to hero #" + std::to_string(option["hero"].Integer())
				+ " (strength " + strengthOf(hero == heroes.end() ? nullptr : hero->second, "strength") + ")";
			economy.emplace_back(entry, action);
			addToGroup("garrison:t" + std::to_string(option["town"].Integer()), entry);
		}
		else if(type == "exchange")
		{
			auto giver = heroes.find(option["hero"].Integer());
			auto taker = heroes.find(option["other"].Integer());
			entry.description = "hero #" + std::to_string(option["hero"].Integer()) + " (strength " + strengthOf(giver == heroes.end() ? nullptr : giver->second, "strength")
				+ ") meets hero #" + std::to_string(option["other"].Integer()) + " (strength " + strengthOf(taker == heroes.end() ? nullptr : taker->second, "strength")
				+ ") and " + exchangeText(option["army"].isNull() ? "give" : option["army"].String(), option["artifacts"].isNull() ? "give" : option["artifacts"].String());
			shortNames[id] = "hero #" + std::to_string(option["other"].Integer());
			economy.emplace_back(entry, action);
			addToGroup("exchange:h" + std::to_string(option["hero"].Integer()), entry);
		}
		else if(type == "swap_garrison")
		{
			const auto town = towns.find(option["town"].Integer());
			const bool visitor = town != towns.end() && (*town->second)["visiting_hero"].Integer() >= 0;
			const bool guard = town != towns.end() && (*town->second)["garrison_hero"].Integer() >= 0;
			entry.description = visitor == guard ? "swap the visiting and garrison heroes of town #"
				: visitor ? "move the visiting hero into the garrison, with its troops, of town #" : "move the garrison hero out of the garrison of town #";
			entry.description += std::to_string(option["town"].Integer());
			economy.emplace_back(entry, action);
			addToGroup("garrison:t" + std::to_string(option["town"].Integer()), entry);
		}
		else if(type == "leave_army")
		{
			entry.description = "leave hero #" + std::to_string(option["hero"].Integer()) + "'s weaker troops in town #" + std::to_string(option["town"].Integer());
			economy.emplace_back(entry, action);
			addToGroup("garrison:t" + std::to_string(option["town"].Integer()), entry);
		}
		else if(type == "transfer_stack")
		{
			const auto * stack = stackOf(option["from"], option["slot"]);
			if(!stack)
				continue;
			entry.description = "move " + std::to_string(option["count"].Integer()) + " of " + std::to_string((*stack)["count"].Integer()) + " "
				+ decisionKey((*stack)["creature"].String()) + " from " + armyName(option["from"]) + " to " + armyName(option["to"]);
			const auto & hero = heroes.count(option["from"].Integer()) ? option["from"] : option["to"];
			arranging.emplace_back(entry, action);
			addToGroup("garrison:t" + std::to_string((*heroes.at(hero.Integer()))["in_town"].Integer()), entry);
		}
		else if(type == "split_stack" || type == "dismiss_stack")
		{
			const auto * stack = stackOf(option["army"], option["slot"]);
			if(!stack)
				continue;
			const std::string creature = std::to_string((*stack)["count"].Integer()) + " " + decisionKey((*stack)["creature"].String());
			entry.description = type == "split_stack"
				? "split " + std::to_string(option["count"].Integer()) + " of " + creature + " into a free slot of " + armyName(option["army"])
				: "dismiss " + creature + " of " + armyName(option["army"]) + " (the creatures are lost)";
			arranging.emplace_back(entry, action);
			addToGroup("army:a" + std::to_string(option["army"].Integer()), entry);
		}
		else if(type == "equip_artifact" || type == "unequip_artifact")
		{
			const auto hero = heroes.find(option["hero"].Integer());
			const auto artifact = decisionKey(option["artifact"].String());
			if(hero == heroes.end() || artifact.empty())
				continue;
			entry.description = "hero #" + std::to_string(hero->first) + (type == "equip_artifact" ? " puts on " : " takes off ") + artifact;
			const auto & slots = (*hero->second)["worn_slots"].Vector();
			const auto & worn = (*hero->second)["artifacts"].Vector();
			for(size_t i = 0; i < slots.size() && i < worn.size(); ++i)
				if(slots[i] == option["target_slot"])
					entry.description += " in place of " + decisionKey(worn[i].String());
			shortNames[id] = artifact;
			arranging.emplace_back(entry, action);
			addToGroup("artifacts:h" + std::to_string(hero->first), entry);
		}
		else if(type == "buy_artifact")
		{
			const auto artifact = decisionKey(option["artifact"].String());
			if(artifact.empty())
				continue;
			std::string price;
			for(const auto & town : state["towns"].Vector())
				for(const auto & item : town["for_sale"].Vector())
					if(item["hero"] == option["hero"] && item["artifact"] == option["artifact"])
						price = " (" + std::to_string(item["cost"].Integer()) + " gold)";
			entry.description = "buy " + artifact + " for hero #" + std::to_string(option["hero"].Integer()) + price;
			shortNames[id] = artifact;
			economy.emplace_back(entry, action);
			addToGroup("buy:h" + std::to_string(option["hero"].Integer()), entry);
		}
		else if(type == "dig")
		{
			const auto hero = heroes.find(option["hero"].Integer());
			if(hero == heroes.end())
				continue;
			entry.description = "hero #" + std::to_string(hero->first) + " digs for the Grail at " + tileText((*hero->second)["pos"])
				+ " (uses all its movement; the puzzle map is " + std::to_string(state["game"]["puzzle"]["revealed_percent"].Integer()) + "% uncovered)";
			arranging.emplace_back(entry, action);
			addToGroup("dig:h" + std::to_string(hero->first), entry);
		}
		else if(type == "build_boat")
		{
			entry.description = "build a boat at #" + std::to_string(option["object"].Integer());
			economy.emplace_back(entry, action);
			addToGroup("boat:o" + std::to_string(option["object"].Integer()), entry);
		}
		else if(type == "move")
		{
			const int64_t heroID = option["hero"].Integer();
			auto hero = heroes.find(heroID);
			const int64_t heroStrength = hero == heroes.end() ? 0 : (*hero->second)["strength"].Integer();
			const std::string heroText = "hero #" + std::to_string(heroID) + " (strength " + std::to_string(heroStrength) + ")";
			const int64_t turns = option["turns"].Integer();
			// Movement points left on arrival and the battles on the way: on the target object's reach, or on the frontier tile
			JsonNode route;
			if(auto target = objects.find(option["target"].Integer()); option["target"].isNumber() && target != objects.end())
				route = (*target->second)["reach"][std::to_string(heroID)];
			else if(hero != heroes.end())
				for(const auto & spot : (*hero->second)["frontier"].Vector())
					if(spot["pos"] == option["to"])
						route = spot;
			const JsonNode & movementLeft = route["movement_left"];
			const int64_t heroMovement = hero == heroes.end() ? 0 : (*hero->second)["movement"].Integer();
			std::string travel = turns == 0 ? ", reached today" : ", reached in " + std::to_string(turns) + (turns == 1 ? " more day" : " more days");
			if(turns == 0 && movementLeft.isNumber())
				travel += " using " + std::to_string(heroMovement - movementLeft.Integer()) + " of " + std::to_string(heroMovement) + " movement";
			travel += routeBattlesText(route["guarded_by"], option["target"], objects);
			if(option["target_type"].String() == "explore")
			{
				std::string direction;
				if(hero != heroes.end())
				{
					for(const auto & spot : (*hero->second)["frontier"].Vector())
					{
						if(spot["pos"] != option["to"])
							continue;
						// "east", or "other level, east"
						const std::string & text = spot["direction"].String();
						const bool otherLevel = text.find(',') != std::string::npos;
						direction = decisionKey(otherLevel ? boost::algorithm::trim_copy(text.substr(text.find(',') + 1)) : text) + (otherLevel ? " on the other level" : "")
							+ ", " + std::to_string(spot["unexplored"].Integer()) + " unexplored tiles around it";
					}
				}
				shortNames[id] = "explore";
				entry.description = heroText + " explores towards " + tileText(option["to"]) + (direction.empty() ? "" : " (" + direction + ")") + travel;
				exploring.emplace_back(entry, action);
				addToGroup("hero:h" + std::to_string(heroID), entry);
				continue;
			}
			std::string what = decisionKey(option["target_type"].String());
			std::string guard;
			std::string facts;
			auto object = objects.find(option["target"].Integer());
			if(object != objects.end())
			{
				const JsonNode & obj = *object->second;
				const std::string owner = obj["owner"].String();
				if(!obj["subtype"].String().empty() && decisionKey(obj["subtype"].String()) != what)
					what += " " + decisionKey(obj["subtype"].String());
				const bool visited = obj["visited"].Bool() || std::ranges::any_of(obj["visited_by"].Vector(), [&](const JsonNode & visitor){ return visitor.Integer() == heroID; });
				shortNames[id] = what + (owner == me ? " (ours)" : visited ? " (visited)" : "");
				facts = visitText(obj, hero == heroes.end() ? JsonNode() : *hero->second, state, owner == me, visited);
				const bool ally = vstd::contains(state["game"]["allies"].Vector(), obj["owner"]);
				if(owner == me)
					what += " (ours)";
				else if(owner != "neutral" && !owner.empty())
					what += std::string(ally ? " (ally " : " (enemy ") + decisionKey(owner) + ")";
				if(visited)
					what += " (visited)";
				if(!obj["fort"].String().empty())
					what += obj["fort"].String() == "none" ? " (no fort)" : " (" + decisionKey(obj["fort"].String()) + ")";
				std::vector<std::string> recruits;
				for(const auto & creature : obj["dwelling"].Vector())
					recruits.push_back((creature["available"].isNumber() ? std::to_string(creature["available"].Integer()) + " " : "") + decisionKey(creature["creature"].String()));
				if(!recruits.empty())
					what += " (recruits " + boost::algorithm::join(recruits, ", ") + ")";
				const int64_t strength = owner == me || ally ? 0 : obj["strength"].Integer();
				const std::string army = armyKeys(obj["army"]);
				if(strength > 0)
					guard = army.empty() ? ", defended by strength " + std::to_string(strength) + " (a battle)"
						: ", defended by " + army + " (strength " + std::to_string(strength) + ", a battle)";
				if(const auto forecast = forecastText(route["forecast"]); !forecast.empty())
					guard += ", " + forecast;
			}
			entry.description = heroText + " goes to " + what + " #" + std::to_string(option["target"].Integer()) + " at " + tileText(option["to"]) + guard + travel + facts;
			moves.emplace_back(entry, action);
			addToGroup("hero:h" + std::to_string(heroID), entry);
		}
	}

	// When the options do not fit, the groups take turns; the menu lists them group by group
	DecisionMenu menu;
	const size_t room = std::max<size_t>(maxOptions, 2) - (endTurn ? 1 : 0);
	const std::array groups = {&economy, &moves, &exploring, &spells, &upgrades, &trades, &arranging};
	std::array<size_t, groups.size()> taken{};
	size_t total = 0;
	for(bool any = true; any && total < room;)
	{
		any = false;
		for(size_t g = 0; g < groups.size() && total < room; ++g)
		{
			if(taken[g] < groups[g]->size())
			{
				++taken[g];
				++total;
				any = true;
			}
		}
	}
	for(size_t g = 0; g < groups.size(); ++g)
	{
		for(size_t i = 0; i < taken[g]; ++i)
		{
			const auto & [entry, action] = (*groups[g])[i];
			menu.options.push_back(entry);
			menu.actions[entry.value] = action;
		}
	}
	if(endTurn)
	{
		menu.options.push_back(endTurn->first);
		menu.actions[endTurn->first.value] = endTurn->second;
	}

	// Two-step menus: every option is reachable through its group, so actions holds them all
	for(const auto * group : groups)
		for(const auto & [entry, action] : *group)
			menu.actions[entry.value] = action;
	for(const auto & key : groupOrder)
	{
		auto & options = grouped.at(key);
		if(boost::algorithm::starts_with(key, "hero:"))
			std::ranges::stable_sort(options, {}, [&](const AiRouter::DecisionOption & option)
			{
				const auto & action = menu.actions.at(option.value);
				return std::pair(action["turns"].Integer(), action["cost"].Float());
			});
		const std::string id = key.substr(key.find(':') + 2);
		// The names of the group's options, each once
		std::vector<std::string> names;
		for(const auto & option : options)
			if(const auto name = shortNames.find(option.value); name != shortNames.end() && !name->second.empty() && !vstd::contains(names, name->second))
				names.push_back(name->second);
		std::string contents = boost::algorithm::join(names, ", ");
		contents = contents.empty() ? "" : ": " + contents;
		std::string description;
		if(options.size() == 1)
			description = options.front().description; // the second question is skipped
		else if(titles.count(key))
			description = titles.at(key) + contents;
		else if(boost::algorithm::starts_with(key, "hero:"))
		{
			auto hero = heroes.find(std::stoll(id));
			description = "move hero #" + id + (hero == heroes.end() ? "" : " (strength " + std::to_string((*hero->second)["strength"].Integer())
				+ ", " + std::to_string((*hero->second)["movement"].Integer()) + " movement left)") + ", " + std::to_string(options.size()) + " places" + contents;
		}
		else if(boost::algorithm::starts_with(key, "exchange:"))
			description = "hero #" + id + " meets another of our heroes to move troops or artifacts" + contents;
		else if(boost::algorithm::starts_with(key, "build:"))
			description = "build in town #" + id + contents;
		else if(boost::algorithm::starts_with(key, "recruit:"))
			description = "recruit creatures in town #" + id + contents;
		else if(boost::algorithm::starts_with(key, "hire:"))
			description = "hire a hero in town #" + id + " (" + std::to_string(GameConstants::HERO_GOLD_COST) + " gold)" + contents;
		else if(boost::algorithm::starts_with(key, "garrison:"))
			description = "move troops or heroes between town #" + id + "'s garrison and its heroes";
		else if(boost::algorithm::starts_with(key, "artifacts:"))
			description = "change the artifacts hero #" + id + " wears" + contents;
		else if(boost::algorithm::starts_with(key, "buy:"))
			description = "buy for hero #" + id + " in its town" + contents;
		else
			description = "split or dismiss troops of " + armyName(JsonNode(static_cast<int64_t>(std::stoll(id))));

		const auto pageSize = std::max<size_t>(1, maxOptions);
		for(size_t start = 0; start < options.size(); start += pageSize)
		{
			const auto end = std::min(start + pageSize, options.size());
			std::string page = key;
			std::string title = description;
			if(options.size() > pageSize)
			{
				page += ":p" + std::to_string(start / pageSize + 1);
				title += " (choices " + std::to_string(start + 1) + "-" + std::to_string(end) + ")";
				const auto & first = menu.actions.at(options.at(start).value);
				const auto & last = menu.actions.at(options.at(end - 1).value);
				if(first["turns"].isNumber() && last["turns"].isNumber())
					title += ", reached in " + std::to_string(first["turns"].Integer()) + " to " + std::to_string(last["turns"].Integer()) + " more days";
				else if(first["to"].isVector() && last["to"].isVector())
					title += " from " + tileText(first["to"]) + " through " + tileText(last["to"]);
			}
			menu.groups.push_back({page, title});
			menu.groupOptions[page].assign(options.begin() + start, options.begin() + end);
		}
	}
	if(endTurn)
		menu.groups.push_back({endTurn->first.value, endTurn->first.description});
	return menu;
}

JsonNode heroDecisionState(const JsonNode & hero, bool details, bool effects)
{
	JsonNode entry;
	copyNumbers(entry, hero, {"id", "level", "movement", "max_movement", "strength", "mana", "max_mana", "slots_used"});
	copyPosition(entry, hero);
	entry["hero_class"].String() = decisionKey(hero["hero_class"].String());
	entry["army"] = compactArmy(hero["army"]);
	copyNumbers(entry["primary"], hero["primary"], {"attack", "defence", "spellpower", "knowledge"});
	if(hero["in_town"].Integer() >= 0)
		copyNumbers(entry, hero, {"in_town"});
	for(const auto * field : {"in_garrison", "in_boat"})
		if(hero[field].Bool())
			entry[field].Bool() = true;
	if(!details)
		return entry;

	copyNumbers(entry, hero, {"experience_to_next_level", "morale", "luck"});
	entry["skills"] = skillMap(hero["skills"]);
	entry["spells"] = keyList(hero["spells"]);
	entry["artifacts"] = keyList(hero["artifacts"]);
	entry["backpack"] = keyList(hero["backpack"]);
	for(const auto & [name, text] : hero["effects"].Struct())
		if(const auto key = decisionKey(name); !key.empty() && (effects || key == "specialty"))
			entry["effects"][key] = text;
	for(const auto & buff : hero["buffs"].Vector())
	{
		JsonNode compact;
		compact["source"].String() = decisionKey(buff["source"].String());
		for(const auto & time : buff["until"].Vector())
		{
			// "today", "this week", "3 days", "next battle"
			const std::string text = decisionKey(boost::algorithm::replace_all_copy(time.String(), " ", "_"));
			if(!text.empty())
				compact["until"].Vector().emplace_back(text);
		}
		entry["temporary_bonuses"].Vector().push_back(std::move(compact));
	}
	entry["adventure_spells"].Vector();
	for(const auto & spell : hero["adventure_spells"].Vector())
	{
		JsonNode compact;
		copyNumbers(compact, spell, {"id", "cost", "movement", "remaining"});
		compact["name"].String() = decisionKey(spell["name"].String());
		if(spell["nearest"].isBool())
			compact["nearest"] = spell["nearest"];
		for(const auto * kind : {"targets", "guarded", "blind"})
			if(spell[kind].isVector())
				compact[kind].Integer() = spell[kind].Vector().size();
		entry["adventure_spells"].Vector().push_back(std::move(compact));
	}
	return entry;
}

namespace
{
JsonNode townDecisionState(const JsonNode & town, const JsonNode & state, bool details)
{
	JsonNode entry;
	copyNumbers(entry, town, {"id", "visiting_hero", "garrison_hero", "garrison_strength"});
	copyPosition(entry, town);
	entry["faction"].String() = decisionKey(town["faction"].String());
	entry["garrison"] = compactArmy(town["garrison"]);
	if(town["garrison_hero"].isNumber() && town["garrison_hero"].Integer() >= 0)
		for(const auto & hero : state["heroes"].Vector())
			if(hero["id"] == town["garrison_hero"])
			{
				entry["garrison"] = compactArmy(hero["army"]);
				entry["garrison_strength"] = hero["strength"];
			}
	entry["built_today"].Bool() = town["built_today"].Bool();
	entry["hire_hero"].Bool() = town["hire_hero"].String() == "possible";
	if(!entry["hire_hero"].Bool())
		entry["hire_hero_problem"] = town["hire_hero"];
	entry["hire_hero_cost"] = costMap(town["hire_hero_cost"]);
	if(JsonNode missing = shortfall(town["hire_hero_cost"], state["resources"]); !missing.isNull())
		entry["hire_hero_short"] = std::move(missing);
	if(!details)
		return entry;

	entry["built"] = keyList(town["built"]);
	for(const auto & building : town["unbuilt"].Vector())
	{
		JsonNode compact;
		compact["building"].String() = decisionKey(building["name"].String());
		if(!building["title"].String().empty())
			compact["title"] = building["title"];
		compact["cost"] = costMap(building["cost"]);
		if(!building["needs"].Vector().empty())
			compact["needs"] = keyList(building["needs"]);
		if(JsonNode missing = shortfall(building["cost"], state["resources"]); !missing.isNull())
			compact["short"] = std::move(missing);
		entry["not_built"].Vector().push_back(std::move(compact));
	}
	for(const auto & offer : town["recruit"].Vector())
	{
		JsonNode compact;
		compact["creature"].String() = decisionKey(offer["creature"].String());
		copyNumbers(compact, offer, {"available", "growth"});
		if(offer["ai_value"].isNumber())
			compact["strength_each"] = offer["ai_value"];
		compact["cost"] = costMap(offer["cost"]);
		entry["recruit"].Vector().push_back(std::move(compact));
	}
	for(const auto & level : town["mage_guild_spells"].Vector())
		entry["mage_guild_spells"].Vector().push_back(keyList(level));
	for(const auto & hero : town["tavern_heroes"].Vector())
		entry["tavern_heroes"].Vector().emplace_back(tavernHeroText(hero));
	return entry;
}

/// Tiles between two positions on the same level, counting a diagonal step as one; nothing for different levels
std::optional<int64_t> tileDistance(const JsonNode & from, const JsonNode & to)
{
	const auto & a = from.Vector();
	const auto & b = to.Vector();
	if(a.size() != 3 || b.size() != 3 || a[2] != b[2])
		return std::nullopt;
	return std::max(std::abs(a[0].Integer() - b[0].Integer()), std::abs(a[1].Integer() - b[1].Integer()));
}

JsonNode enemyDecisionState(const JsonNode & object, const JsonNode & state)
{
	JsonNode entry;
	entry["type"].String() = decisionKey(object["type"].String());
	entry["owner"].String() = decisionKey(object["owner"].String());
	copyNumbers(entry, object, {"id", "strength", "fort_level", "hall_level", "gold_income", "mana", "morale", "luck"});
	copyPosition(entry, object);
	for(const auto * field : {"hero_class", "faction"})
		if(const auto key = decisionKey(object[field].String()); !key.empty())
			entry[field].String() = key;
	if(!object["primary"].isNull())
		copyNumbers(entry["primary"], object["primary"], {"attack", "defence", "spellpower", "knowledge"});
	if(object["garrisoned_hero"].Bool())
		entry["garrisoned_hero"].Bool() = true;
	if(!object["army"].Vector().empty())
		entry["army"].String() = armyKeys(object["army"]);
	for(const auto & [hero, reach] : object["reach"].Struct())
		if(identifier(hero) && reach["turns"].isNumber())
			entry["days_for_our_heroes"][hero] = reach["turns"];
	std::optional<int64_t> nearest;
	for(const auto & town : state["towns"].Vector())
		if(const auto distance = tileDistance(object["pos"], town["pos"]); distance && (!nearest || *distance < *nearest))
			nearest = distance;
	if(nearest)
		entry["tiles_to_our_nearest_town"].Integer() = *nearest;
	return entry;
}
}

JsonNode adventureDecisionState(const JsonNode & state, const std::set<int64_t> & focus)
{
	const std::string me = state["player"].String();
	const JsonNode & game = state["game"];
	auto detailed = [&](const JsonNode & entry)
	{
		return focus.empty() || focus.count(entry["id"].Integer());
	};
	JsonNode result;
	result["player"].String() = decisionKey(me);
	copyNumbers(result, state, {"day", "day_of_week", "week"});
	if(const int64_t limit = game["day_limit"].Integer(); limit > 0)
		result["days_left"].Integer() = std::max<int64_t>(0, limit - state["day"].Integer());
	for(const auto * list : {"enemies", "allies", "defeated"})
		if(!game[list].Vector().empty())
			result["players"][list] = keyList(game[list]);
	copyNumbers(result, game, {"hero_cap", "mana_per_day"});
	if(!game["puzzle"].isNull())
	{
		copyNumbers(result["puzzle"], game["puzzle"], {"revealed_percent"});
		if(game["puzzle"]["grail"].isVector())
			result["puzzle"]["grail"].String() = tileText(game["puzzle"]["grail"]);
	}
	result["resources"] = numericMap(state["resources"]);
	result["income_per_day"] = numericMap(state["income"]);
	if(state["days_without_town"].Integer() > 0)
		result["days_without_town"].Integer() = state["days_without_town"].Integer();
	result["heroes"].Vector();
	for(const auto & hero : state["heroes"].Vector())
		result["heroes"].Vector().push_back(heroDecisionState(hero, detailed(hero), !focus.empty()));
	result["towns"].Vector();
	for(const auto & town : state["towns"].Vector())
		result["towns"].Vector().push_back(townDecisionState(town, state, detailed(town)));

	result["our_places"].Struct();
	result["enemies"].Vector();
	for(const auto & object : state["objects"].Vector())
	{
		const std::string owner = object["owner"].String();
		const std::string type = object["type"].String();
		if(owner == me && type != "hero" && type != "town")
		{
			const auto subtype = decisionKey(object["subtype"].String());
			++result["our_places"][decisionKey(type) + (subtype.empty() || subtype == type ? "" : " " + subtype)].Integer();
		}
		if(owner == me || owner == "neutral" || owner.empty() || (type != "hero" && type != "town")
			|| vstd::contains(game["allies"].Vector(), object["owner"]))
			continue;
		result["enemies"].Vector().push_back(enemyDecisionState(object, state));
	}
	return result;
}

JsonNode decisionEvent(const JsonNode & event)
{
	JsonNode result;
	copyNumbers(result, event, {"id", "hero_id", "town_id", "strength", "experience", "count"});
	copyPosition(result, event);
	for(const auto * field : {"type", "player", "owner", "enemy_player", "outcome", "object_type", "object_subtype", "kind"})
		if(const auto key = decisionKey(event[field].String()); !key.empty())
			result[field].String() = key;
	for(const auto * field : {"from", "to"})
		if(event[field].isVector())
			result[field].String() = tileText(event[field]);
	for(const auto * field : {"from_fog", "into_fog", "victory"})
		if(event[field].Bool())
			result[field].Bool() = true;
	for(const auto * field : {"losses", "enemy_losses"})
		if(event[field].isVector())
			result[field].String() = event[field].Vector().empty() ? "none" : armyKeys(event[field]);
	for(const auto & component : event["components"].Vector())
		if(identifier(component.String()))
			result["components"].Vector().push_back(component);
	if(!event["game_text"].String().empty())
		result["text"] = event["game_text"];
	else if(event["type"].String() == "message" && result["components"].isNull())
		return JsonNode(); // nothing but a text that may be the map's
	return result;
}

JsonNode decisionRankings(const JsonNode & thievesGuild)
{
	JsonNode result;
	for(const auto & [name, places] : thievesGuild["rankings"].Struct())
		for(const auto & place : places.Vector())
			result[decisionKey(name)].Vector().push_back(keyList(place));
	return result;
}

JsonNode decisionSnapshot(const JsonNode & state, const JsonNode & action)
{
	JsonNode result;
	result["resources"] = state["resources"];
	for(const auto & hero : state["heroes"].Vector())
		if(action["hero"].isNumber() && hero["id"].Integer() == action["hero"].Integer())
			for(const auto * field : {"experience", "mana", "strength", "primary", "spells", "skills", "artifacts", "backpack", "buffs"})
				result["hero"][field] = hero[field];
	for(const auto & object : state["objects"].Vector())
		if(action["target"].isNumber() && object["id"].Integer() == action["target"].Integer())
		{
			result["owner"] = object["owner"];
			result["unexplored"] = object["reveals"]["unexplored"];
		}
	return result;
}

std::string actionResultText(const JsonNode & result, const JsonNode & snapshotBefore, const JsonNode & snapshotAfter)
{
	const JsonNode & before = snapshotBefore["resources"];
	const JsonNode & after = snapshotAfter["resources"];
	if(!result["ok"].Bool())
		return " (failed" + (result["exception"].Bool() || result["error"].String().empty() ? "" : ": " + result["error"].String()) + ")";
	std::vector<std::string> facts;
	if(result["hero_alive"].isBool() && !result["hero_alive"].Bool())
		facts.emplace_back("the hero was lost");
	else if(!snapshotBefore["owner"].isNull() && snapshotAfter["owner"].isNull())
		facts.emplace_back("reached, it is gone from the map now"); // the hero stays next to what it picks up or defeats
	else if(result["arrived"].isBool())
		facts.push_back(result["arrived"].Bool() ? "arrived" : "stopped on the way at " + tileText(result["pos"]));
	if(result["found_grail"].isBool())
		facts.emplace_back(result["found_grail"].Bool() ? "found the Grail" : "nothing found");
	std::string gains;
	for(const auto & [resource, amount] : after.Struct())
	{
		const int64_t change = amount.Integer() - before[resource].Integer();
		if(const auto name = decisionKey(resource); change != 0 && !name.empty())
			gains += (gains.empty() ? "" : " ") + std::string(change > 0 ? "+" : "") + std::to_string(change) + " " + name;
	}
	if(!gains.empty())
		facts.push_back(gains);

	const JsonNode & heroBefore = snapshotBefore["hero"];
	const JsonNode & heroAfter = snapshotAfter["hero"];
	const size_t known = facts.size();
	if(!heroBefore.isNull() && !heroAfter.isNull())
	{
		for(const auto * field : {"experience", "mana", "strength"})
			if(const int64_t change = heroAfter[field].Integer() - heroBefore[field].Integer(); change != 0)
				facts.push_back(std::string(change > 0 ? "+" : "") + std::to_string(change) + " " + field);
		for(const auto * field : {"primary", "spells", "skills", "artifacts", "backpack", "buffs"})
			if(heroAfter[field] != heroBefore[field])
				facts.push_back(std::string("hero's ") + (std::string(field) == "buffs" ? "temporary bonuses" : std::string(field) == "primary" ? "primary skills" : field) + " changed");
	}
	const JsonNode & owner = snapshotAfter["owner"];
	if(!owner.isNull() && owner != snapshotBefore["owner"])
		facts.push_back("now owned by " + decisionKey(owner.String()));
	if(const int64_t revealed = snapshotBefore["unexplored"].Integer() - snapshotAfter["unexplored"].Integer(); snapshotAfter["unexplored"].isNumber() && revealed > 0)
		facts.push_back(std::to_string(revealed) + " tiles revealed");
	// The target still stands and nothing about it, the hero or the resources is different
	if(result["arrived"].Bool() && gains.empty() && facts.size() == known && !owner.isNull() && !heroAfter.isNull())
		facts.emplace_back("the visit changed nothing");
	return facts.empty() ? " (done)" : " (" + boost::algorithm::join(facts, "; ") + ")";
}

DecisionDialog buildDecisionDialog(const JsonNode & question)
{
	DecisionDialog result;
	const std::string & kind = question["kind"].String();
	const JsonNode & hero = question["hero_state"];
	const std::string who = hero.isNull() ? "the hero" : "hero #" + std::to_string(hero["id"].Integer());

	JsonNode & dialog = result.state;
	dialog["kind"].String() = decisionKey(kind);
	if(!hero.isNull())
		dialog["hero"] = heroDecisionState(hero, true, true);
	if(!question["resources"].isNull())
		dialog["resources"] = numericMap(question["resources"]);
	copyNumbers(dialog, question, {"level", "max_skills", "cost"});
	if(const auto skill = decisionKey(question["primary_skill"].String()); !skill.empty())
		dialog["primary_skill_gained"].String() = skill;
	if(const auto & object = question["object"]; !object.isNull())
	{
		JsonNode & place = dialog["place"];
		place["type"].String() = decisionKey(object["type"].String());
		place["subtype"].String() = decisionKey(object["subtype"].String());
		copyNumbers(place, object, {"id", "strength"});
		copyPosition(place, object);
		if(!object["army"].Vector().empty())
			place["army"].String() = armyKeys(object["army"]);
	}
	if(!question["game_text"].String().empty())
		dialog["text"] = question["game_text"];
	for(const auto & component : question["components"].Vector())
		if(identifier(component.String()))
			dialog["shows"].Vector().push_back(component);

	auto label = [](const JsonNode & choice)
	{
		// "resource:gold:1000" -> "resource gold 1000"
		const std::string & text = choice["label"].String();
		return identifier(text) ? boost::algorithm::replace_all_copy(text, ":", " ") : "choice " + std::to_string(choice["value"].Integer());
	};
	static const std::map<std::string, std::string> nextLevel = {{"basic", "advanced"}, {"advanced", "expert"}};
	for(const auto & choice : question["choices"].Vector())
	{
		AiRouter::DecisionOption option;
		option.value = std::to_string(choice["value"].Integer());
		const auto next = nextLevel.find(choice["current_level"].String());
		const auto skill = decisionKey(choice["label"].String());
		if(kind == "level_up" || (kind == "university" && !choice["current_level"].isNull()))
		{
			option.description = next == nextLevel.end() ? "learn basic " + skill + " (a new skill)" : "raise " + skill + " from " + next->first + " to " + next->second;
			if(!choice["effect"].String().empty())
				option.description += ": " + choice["effect"].String();
		}
		else if(kind == "university")
			option.description = "learn nothing and leave";
		else if(kind == "yes_no")
			option.description = choice["value"].Integer() == 1 ? "yes" : "no";
		else
			option.description = choice["value"].Integer() == 0 ? "take nothing" : "take " + label(choice);
		result.options.push_back(option);
	}

	if(kind == "level_up")
		result.question = "Which secondary skill does " + who + " learn at this level?";
	else if(kind == "university")
		result.question = "Which secondary skill does " + who + " buy at this university?";
	else if(kind == "yes_no")
		result.question = "Does " + who + " say yes to the question of this dialog?";
	else
		result.question = "Which of these does " + who + " take?";
	// Without the game's text, a place or a component nothing says what the question is about
	result.known = kind != "yes_no" || !dialog["text"].isNull() || !dialog["place"].isNull() || !dialog["shows"].isNull();
	return result;
}

std::vector<AiRouter::DecisionOption> recruitChoices(const JsonNode & offer, int64_t most)
{
	std::vector<AiRouter::DecisionOption> result;
	const auto creature = decisionKey(offer["creature"].String());
	std::set<int64_t> amounts;
	for(const int64_t amount : {most, most / 2, int64_t(1)})
	{
		if(amount <= 0 || !amounts.insert(amount).second)
			continue;
		JsonNode total;
		for(const auto & [resource, price] : offer["cost"].Struct())
			total[resource].Integer() = price.Integer() * amount;
		const auto cost = resourcesText(total);
		result.push_back({std::to_string(amount), "recruit " + std::to_string(amount) + " " + creature + " (" + (cost.empty() ? "free" : cost) + ")"});
	}
	result.push_back({"0", "recruit no " + creature});
	return result;
}

void shuffleOptions(std::vector<AiRouter::DecisionOption> & options, const std::string & seed)
{
	// FNV-1a and a plain modulo give every platform the same order, unlike std::hash and std::shuffle
	uint64_t hash = 14695981039346656037ULL;
	for(const unsigned char c : seed)
		hash = (hash ^ c) * 1099511628211ULL;
	std::mt19937_64 generator(hash);
	for(size_t i = options.size(); i > 1; --i)
		std::swap(options[i - 1], options[generator() % i]);
}

JsonNode battleDecisionState(const JsonNode & battle)
{
	JsonNode result;
	result["my_side"].String() = decisionKey(battle["my_side"].String());
	copyNumbers(result, battle, {"active", "round", "hero_mana"});
	for(const auto * side : {"hero", "enemy_hero"})
	{
		const JsonNode & hero = battle[side];
		if(hero.isNull())
			continue;
		JsonNode & entry = result[side];
		copyNumbers(entry, hero, {"mana"});
		copyNumbers(entry["primary"], hero["primary"], {"attack", "defence", "spellpower", "knowledge"});
		for(const auto * field : {"cast_this_round", "can_cast_this_round"})
			if(hero[field].isBool())
				entry[field] = hero[field];
		if(!hero["schools"].isNull())
			entry["schools"] = numericMap(hero["schools"]);
	}
	if(const JsonNode & last = battle["last_result"]; !last.isNull() && !last["ok"].Bool())
		result["last_action_refused"].Bool() = true;
	std::map<int64_t, char> symbols;
	describeBattleField(battle, &symbols);
	for(const auto & id : battle["turn_order"].Vector())
		if(id.isNumber())
			result["turn_order"].Vector().push_back(id);
	result["abilities"].Struct();
	for(const auto & [creature, abilities] : battle["ability_keys"].Struct())
	{
		const auto key = decisionKey(creature);
		if(key.empty())
			continue;
		for(const auto & ability : abilities.Vector())
		{
			const auto name = decisionKey(ability.String());
			if(!name.empty())
				result["abilities"][key].Vector().emplace_back(name);
		}
	}
	result["units"].Vector();
	for(const auto & unit : battle["units"].Vector())
	{
		JsonNode entry;
		entry["creature"].String() = decisionKey(unit["creature"].String());
		copyNumbers(entry, unit, {"id", "count", "speed", "attack", "defense", "min_damage", "max_damage", "first_hp_left",
			"hp_per_creature", "retaliations_left", "shots_left", "back_hex", "tower_hex"});
		for(const auto * field : {"mine", "shooter", "waited", "retaliated", "moved", "melee_blocked", "turret"})
			if(unit[field].isBool())
				entry[field] = unit[field];
		entry["health"].Integer() = (unit["available_health"].isNumber() ? unit["available_health"] : unit["total_health"]).Integer();
		entry["hex"].Integer() = unit["pos"].Integer();
		entry["symbol"].String() = std::string(1, symbols.at(unit["id"].Integer()));
		copyNumbers(entry, unit, {"starting_count"});
		if(const BattleHex hex(static_cast<si16>(unit["pos"].Integer())); hex.isValid())
		{
			entry["x"].Integer() = hex.getX();
			entry["y"].Integer() = hex.getY();
		}
		if(unit["effects"].isStruct())
			entry["effects"] = numericMap(unit["effects"]);
		result["units"].Vector().push_back(std::move(entry));
	}
	if(!battle["corpses"].Vector().empty())
	{
		result["corpses"].Vector();
		for(const auto & corpse : battle["corpses"].Vector())
		{
			JsonNode entry;
			entry["creature"].String() = decisionKey(corpse["creature"].String());
			copyNumbers(entry, corpse, {"id"});
			if(corpse["mine"].isBool())
				entry["mine"] = corpse["mine"];
			if(corpse["pos"].isNumber())
				entry["hex"] = corpse["pos"];
			result["corpses"].Vector().push_back(std::move(entry));
		}
	}
	return result;
}
