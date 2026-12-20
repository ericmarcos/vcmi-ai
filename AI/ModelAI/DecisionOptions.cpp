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
	std::vector<Option> economy, moves, exploring, spells, trades, upgrades;
	std::optional<Option> endTurn;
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
			}
			entry.description = "build " + (name.empty() ? "building #" + std::to_string(option["building"].Integer()) : name) + " in town #"
				+ std::to_string(option["town"].Integer()) + (facts.empty() ? "" : " (" + facts + ")");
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
			economy.emplace_back(entry, action);
			addToGroup("recruit:t" + std::to_string(option["town"].Integer()), entry);
		}
		else if(type == "recruit_hero")
		{
			entry.description = "hire hero " + std::to_string(option["hero_index"].Integer()) + " of the tavern in town #" + std::to_string(option["town"].Integer()) + " (" + std::to_string(GameConstants::HERO_GOLD_COST) + " gold)";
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
			entry.description = "trade " + std::to_string(rate[0].Integer()) + " " + sellKey + " for "
				+ std::to_string(option["amount"].Integer()) + " " + buyKey + " at market #" + marketID;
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
				+ ") and gives it its troops and artifacts";
			economy.emplace_back(entry, action);
			addToGroup("hero:h" + std::to_string(option["hero"].Integer()), entry);
		}
		else if(type == "swap_garrison")
		{
			entry.description = "swap the visiting and garrison heroes of town #" + std::to_string(option["town"].Integer());
			economy.emplace_back(entry, action);
			addToGroup("garrison:t" + std::to_string(option["town"].Integer()), entry);
		}
		else if(type == "leave_army")
		{
			entry.description = "leave hero #" + std::to_string(option["hero"].Integer()) + "'s weaker troops in town #" + std::to_string(option["town"].Integer());
			economy.emplace_back(entry, action);
			addToGroup("garrison:t" + std::to_string(option["town"].Integer()), entry);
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
			// Movement points left on arrival: on the target object's reach, or on the frontier tile
			JsonNode movementLeft;
			if(auto target = objects.find(option["target"].Integer()); option["target"].isNumber() && target != objects.end())
				movementLeft = (*target->second)["reach"][std::to_string(heroID)]["movement_left"];
			else if(hero != heroes.end())
				for(const auto & spot : (*hero->second)["frontier"].Vector())
					if(spot["pos"] == option["to"])
						movementLeft = spot["movement_left"];
			const int64_t heroMovement = hero == heroes.end() ? 0 : (*hero->second)["movement"].Integer();
			std::string travel = turns == 0 ? ", reached today" : ", reached in " + std::to_string(turns) + (turns == 1 ? " more day" : " more days");
			if(turns == 0 && movementLeft.isNumber())
				travel += " using " + std::to_string(heroMovement - movementLeft.Integer()) + " of " + std::to_string(heroMovement) + " movement";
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
				entry.description = heroText + " explores towards " + tileText(option["to"]) + (direction.empty() ? "" : " (" + direction + ")") + travel;
				exploring.emplace_back(entry, action);
				addToGroup("hero:h" + std::to_string(heroID), entry);
				continue;
			}
			std::string what = decisionKey(option["target_type"].String());
			std::string guard;
			auto object = objects.find(option["target"].Integer());
			if(object != objects.end())
			{
				const JsonNode & obj = *object->second;
				const std::string owner = obj["owner"].String();
				const bool recruits = std::ranges::any_of(obj["dwelling"].Vector(), [](const JsonNode & creature){ return creature["available"].Integer() > 0; });
				if(!obj["subtype"].String().empty() && decisionKey(obj["subtype"].String()) != what)
					what += " " + decisionKey(obj["subtype"].String());
				const bool ally = vstd::contains(state["game"]["allies"].Vector(), obj["owner"]);
				if(owner == me)
					what += " (ours)";
				else if(owner != "neutral" && !owner.empty())
					what += std::string(ally ? " (ally " : " (enemy ") + decisionKey(owner) + ")";
				if(obj["visited"].Bool() || std::ranges::any_of(obj["visited_by"].Vector(), [&](const JsonNode & visitor){ return visitor.Integer() == heroID; }))
					what += " (visited)";
				if(recruits)
					what += " (creatures to recruit)";
				const int64_t strength = owner == me || ally ? 0 : obj["strength"].Integer();
				const std::string army = armyKeys(obj["army"]);
				if(strength > 0)
					guard = army.empty() ? ", defended by strength " + std::to_string(strength) + " (a battle)"
						: ", defended by " + army + " (strength " + std::to_string(strength) + ", a battle)";
			}
			entry.description = heroText + " goes to " + what + " #" + std::to_string(option["target"].Integer()) + " at " + tileText(option["to"]) + guard + travel;
			moves.emplace_back(entry, action);
			addToGroup("hero:h" + std::to_string(heroID), entry);
		}
	}

	// When the options do not fit, the groups take turns; the menu lists them group by group
	DecisionMenu menu;
	const size_t room = std::max<size_t>(maxOptions, 2) - (endTurn ? 1 : 0);
	const std::array groups = {&economy, &moves, &exploring, &spells, &upgrades, &trades};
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
		const auto & options = grouped.at(key);
		const std::string id = key.substr(key.find(':') + 2);
		auto count = [&](const std::string & one, const std::string & many)
		{
			return std::to_string(options.size()) + " " + (options.size() == 1 ? one : many);
		};
		std::string description;
		if(titles.count(key))
			description = titles.at(key);
		else if(boost::algorithm::starts_with(key, "hero:"))
		{
			auto hero = heroes.find(std::stoll(id));
			description = "act with hero #" + id + (hero == heroes.end() ? "" : " (strength " + std::to_string((*hero->second)["strength"].Integer())
				+ ", " + std::to_string((*hero->second)["movement"].Integer()) + " movement left)") + ": " + count("place to go or hero to meet", "places to go or heroes to meet");
		}
		else if(boost::algorithm::starts_with(key, "build:"))
			description = "build in town #" + id + ": " + count("building", "buildings") + " possible now";
		else if(boost::algorithm::starts_with(key, "recruit:"))
			description = "recruit creatures in town #" + id + ": " + count("kind", "kinds") + " affordable now";
		else if(boost::algorithm::starts_with(key, "hire:"))
			description = "hire a hero in town #" + id + " (" + std::to_string(GameConstants::HERO_GOLD_COST) + " gold): " + count("hero", "heroes") + " in the tavern";
		else if(boost::algorithm::starts_with(key, "garrison:"))
			description = "move troops or heroes between town #" + id + "'s garrison and its heroes: " + count("way", "ways");
		else
			description = "build a boat at #" + id;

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
				if(first["to"].isVector() && last["to"].isVector())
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

JsonNode adventureDecisionState(const JsonNode & state)
{
	const std::string me = state["player"].String();
	JsonNode result;
	copyNumbers(result, state, {"day", "day_of_week", "week"});
	result["resources"] = numericMap(state["resources"]);
	result["income_per_day"] = numericMap(state["income"]);
	if(state["days_without_town"].Integer() > 0)
		result["days_without_town"].Integer() = state["days_without_town"].Integer();
	result["heroes"].Vector();
	for(const auto & hero : state["heroes"].Vector())
	{
		JsonNode entry;
		copyNumbers(entry, hero, {"id", "movement", "level", "strength", "mana", "max_mana"});
		copyPosition(entry, hero);
		entry["army"] = compactArmy(hero["army"]);
		copyNumbers(entry["primary"], hero["primary"], {"attack", "defence", "spellpower", "knowledge"});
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
		result["heroes"].Vector().push_back(std::move(entry));
	}
	result["towns"].Vector();
	for(const auto & town : state["towns"].Vector())
	{
		JsonNode entry;
		copyNumbers(entry, town, {"id", "visiting_hero", "garrison_hero", "garrison_strength"});
		copyPosition(entry, town);
		entry["faction"].String() = decisionKey(town["faction"].String());
		entry["garrison"] = compactArmy(town["garrison"]);
		if(town["garrison_hero"].isNumber() && town["garrison_hero"].Integer() >= 0)
			for(const auto & hero : result["heroes"].Vector())
				if(hero["id"] == town["garrison_hero"])
				{
					entry["garrison"] = hero["army"];
					entry["garrison_strength"] = hero["strength"];
					break;
				}
		entry["built"].Vector();
		for(const auto & building : town["built"].Vector())
		{
			const auto key = decisionKey(building.String());
			if(!key.empty())
				entry["built"].Vector().emplace_back(key);
		}
		entry["built_today"].Bool() = town["built_today"].Bool();
		entry["hire_hero"].Bool() = town["hire_hero"].String() == "possible";
		result["towns"].Vector().push_back(std::move(entry));
	}
	result["enemies"].Vector();
	for(const auto & object : state["objects"].Vector())
	{
		const std::string owner = object["owner"].String();
		const std::string type = object["type"].String();
		if(owner == me || owner == "neutral" || owner.empty() || (type != "hero" && type != "town")
			|| vstd::contains(state["game"]["allies"].Vector(), object["owner"]))
			continue;
		JsonNode entry;
		entry["type"].String() = type;
		copyNumbers(entry, object, {"id", "strength", "fort_level"});
		copyPosition(entry, object);
		if(!object["army"].Vector().empty())
			entry["army"].String() = armyKeys(object["army"]);
		result["enemies"].Vector().push_back(std::move(entry));
	}
	return result;
}

JsonNode battleDecisionState(const JsonNode & battle)
{
	JsonNode result;
	result["my_side"].String() = decisionKey(battle["my_side"].String());
	copyNumbers(result, battle, {"active", "round", "hero_mana"});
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
