/*
 * ChatObservation.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "ChatObservation.h"

#include "PromptLibrary.h"

#include "../AICore/ActionExecutor.h"
#include "../AICore/GameReference.h"
#include "../AICore/MapGrid.h"
#include "../AICore/OptionEnumerator.h"
#include "../../lib/ai/AiTypes.h"
#include "../../lib/constants/StringConstants.h"
#include "../../lib/texts/TextOperations.h"

namespace
{
const std::string THIEVES_GUILD = "thieves_guild";
/// Parameter kinds that take values the state does not list
const std::vector<std::string> FREE_KINDS = {"tile", "count", "direction", "slot"};
const std::vector<std::string> RESOURCE_ORDER = {"gold", "wood", "ore", "mercury", "sulfur", "crystal", "gems"};

std::string shortKey(const std::string & key)
{
	auto pos = key.rfind(':');
	return pos == std::string::npos ? key : key.substr(pos + 1);
}

std::string tileText(const JsonNode & tile)
{
	const auto & v = tile.Vector();
	if(v.size() != 3)
		return "?";
	return std::to_string(v[0].Integer()) + "," + std::to_string(v[1].Integer()) + "," + std::to_string(v[2].Integer());
}

/// The arguments of a map query on one line, e.g. " hero=12 targets=5,7 3,4,0"
std::string queryArguments(const JsonNode & args)
{
	std::string text;
	if(!args.isStruct())
		return args.isNull() ? text : " " + args.toCompactString();
	for(const auto & [name, value] : args.Struct())
	{
		std::string shown;
		if(value.isVector())
		{
			std::vector<std::string> items;
			for(const auto & item : value.Vector())
			{
				std::vector<std::string> fields;
				for(const std::string field : {"x", "y", "z"})
					if(item.isStruct() && !item[field].isNull())
						fields.push_back(item[field].toCompactString());
				items.push_back(fields.empty() ? item.toCompactString() : boost::algorithm::join(fields, ","));
			}
			shown = boost::algorithm::join(items, " ");
		}
		else
			shown = value.toCompactString();
		boost::algorithm::trim(shown);
		text += " " + name + "=" + shown;
	}
	return text;
}

/// Dimension Door can have hundreds of destinations. Group consecutive x coordinates by row.
std::string spellTargets(const JsonNode & targets)
{
	if(targets.Vector().size() <= 8)
	{
		std::vector<std::string> tiles;
		for(const auto & tile : targets.Vector())
			tiles.push_back(tileText(tile));
		return boost::algorithm::join(tiles, " ");
	}

	std::map<std::pair<int64_t, int64_t>, std::set<int64_t>> rows;
	for(const auto & tile : targets.Vector())
	{
		const auto & xyz = tile.Vector();
		rows[{xyz[2].Integer(), xyz[1].Integer()}].insert(xyz[0].Integer());
	}
	std::string text;
	int64_t level = -1;
	for(const auto & [row, xs] : rows)
	{
		if(level != row.first)
		{
			level = row.first;
			text += (text.empty() ? "z=" : " z=") + std::to_string(level);
		}
		text += " y=" + std::to_string(row.second) + " x=";
		for(auto it = xs.begin(); it != xs.end();)
		{
			if(it != xs.begin())
				text += ",";
			const auto first = *it++;
			text += std::to_string(first);
			while(it != xs.end() && *it == *std::prev(it) + 1)
				++it;
			if(*std::prev(it) != first)
				text += ".." + std::to_string(*std::prev(it));
		}
	}
	return text;
}

std::string spellLine(const JsonNode & spell)
{
	std::string text = "  Cast #" + std::to_string(spell["id"].Integer()) + " " + shortKey(spell["name"].String())
		+ " (" + std::to_string(spell["cost"].Integer()) + " mana";
	if(spell["movement"].isNumber())
		text += ", " + std::to_string(spell["movement"].Integer()) + " movement";
	if(spell["remaining"].isNumber())
		text += ", " + std::to_string(spell["remaining"].Integer()) + (spell["remaining"].Integer() == 1 ? " cast left today" : " casts left today");
	text += ")";
	if(!spell["targets"].Vector().empty())
		text += (spell["nearest"].Bool() ? " automatic nearest town " : " to ") + spellTargets(spell["targets"]);
	if(!spell["guarded"].Vector().empty())
		text += " guarded (battle) " + spellTargets(spell["guarded"]);
	if(!spell["blind"].Vector().empty())
		text += " unexplored (may fail) " + spellTargets(spell["blind"]);
	return text;
}

std::string joinLines(const std::vector<std::string> & lines, const std::string & empty = "none")
{
	if(lines.empty())
		return empty;
	std::string text;
	for(const auto & line : lines)
		text += (text.empty() ? "" : "\n") + line;
	return text;
}

/// An army; with slots, each stack starts with its slot, as the stack tools take it: "[0] 12 pikeman"
std::string armyText(const JsonNode & army, bool slots = false)
{
	std::string text;
	for(const auto & stack : army.Vector())
		text += (text.empty() ? "" : ", ") + (slots ? "[" + std::to_string(stack["slot"].Integer()) + "] " : "")
			+ std::to_string(stack["count"].Integer()) + " " + shortKey(stack["creature"].String());
	return text.empty() ? "no troops" : text;
}

/// Another player's or a neutral army as far as it is seen: "10-19 blackDragon, 7 goldGolem"
std::string otherArmyText(const JsonNode & army)
{
	std::string text;
	for(const auto & stack : army.Vector())
	{
		const std::string count = stack["count"].isNull() ? stack["count_range"].String() : std::to_string(stack["count"].Integer());
		text += (text.empty() ? "" : ", ") + count + " " + shortKey(stack["creature"].String());
	}
	return text;
}

std::string primaryText(const JsonNode & primary)
{
	std::string text;
	for(const std::string name : {"attack", "defence", "spellpower", "knowledge"})
		if(!primary[name].isNull())
			text += (text.empty() ? "" : ", ") + name + " " + std::to_string(primary[name].Integer());
	return text;
}

/// ", guarded by 10-19 blackDragon (strength 61000)" for an army we can see, ", guarded (strength 61000)" otherwise
std::string defendersText(const JsonNode & object, const std::string & word, int64_t strength)
{
	const std::string army = otherArmyText(object["army"]);
	return ", " + word + (army.empty() ? "" : " by " + army) + " (strength " + std::to_string(strength) + ")";
}

std::string costText(const JsonNode & cost)
{
	std::string text;
	for(const auto & resource : RESOURCE_ORDER)
		if(cost[resource].Integer() > 0)
			text += (text.empty() ? "" : " ") + std::to_string(cost[resource].Integer()) + " " + resource;
	return text.empty() ? "free" : text;
}

/// The stacks an army can upgrade where it is (PlayerView "upgrades"): "[0] 12 pikeman to halberdier (#5, 360 gold)"
std::string upgradesText(const JsonNode & upgrades)
{
	std::vector<std::string> stacks;
	for(const auto & stack : upgrades.Vector())
	{
		std::vector<std::string> options;
		for(const auto & option : stack["to"].Vector())
			options.push_back(shortKey(option["creature"].String()) + " (#" + std::to_string(option["creature_id"].Integer()) + ", " + costText(option["cost"]) + ")");
		stacks.push_back("[" + std::to_string(stack["slot"].Integer()) + "] " + std::to_string(stack["count"].Integer()) + " "
			+ shortKey(stack["creature"].String()) + " to " + boost::algorithm::join(options, " or "));
	}
	return boost::algorithm::join(stacks, ", ");
}

std::string objectWhat(const JsonNode & object, const std::string & me)
{
	std::string what = object["type"].String();
	const std::string subtype = shortKey(object["subtype"].String());
	if(!subtype.empty() && subtype != what && subtype != "object")
		what += " (" + subtype + ")";
	const std::string owner = object["owner"].String();
	if(owner == me)
		what += " [ours]";
	else if(owner != "neutral" && !owner.empty())
		what += " [" + owner + "]";
	return what;
}

/// " (visited)" when the player visited it, " (visited by Gelu, Bron)" when only some of our heroes did
std::string visitedText(const JsonNode & object, const std::map<int64_t, std::string> & heroNames)
{
	if(object["visited"].Bool())
		return " (visited)";
	const auto & visitors = object["visited_by"].Vector();
	if(visitors.empty())
		return "";
	if(heroNames.size() > 1 && visitors.size() == heroNames.size())
		return " (visited by all your heroes)";
	std::vector<std::string> names;
	for(const auto & visitor : visitors)
	{
		auto name = heroNames.find(visitor.Integer());
		names.push_back(name == heroNames.end() ? "#" + std::to_string(visitor.Integer()) : name->second);
	}
	return " (visited by " + boost::algorithm::join(names, ", ") + ")";
}

/// ", recruits gnoll (5 available)" for a dwelling, the count where the game shows it
std::string dwellingText(const JsonNode & object)
{
	std::vector<std::string> creatures;
	for(const auto & entry : object["dwelling"].Vector())
		creatures.push_back(shortKey(entry["creature"].String()) + (entry["available"].isNull() ? "" : " (" + std::to_string(entry["available"].Integer()) + " available)"));
	return creatures.empty() ? "" : ", recruits " + boost::algorithm::join(creatures, ", ");
}

std::string daysText(int64_t turns)
{
	return std::to_string(turns) + "d";
}

/// " (battle with #41 monster at 7,7,0, strength 5000)" for the visible armies a route fights on the way
std::string battlesText(const JsonNode & foes)
{
	std::vector<std::string> battles;
	for(const auto & foe : foes.Vector())
		battles.push_back("#" + std::to_string(foe["id"].Integer()) + " " + foe["type"].String() + " at " + tileText(foe["pos"])
			+ (foe["strength"].isNull() ? "" : ", strength " + std::to_string(foe["strength"].Integer()))
			+ (foe["optional"].Bool() ? " (optional)" : ""));
	return battles.empty() ? "" : " (battle on the way with " + boost::algorithm::join(battles, "; ") + ")";
}

/// "0d (uses 420 of 1560 movement)" for today, "2d" otherwise, and the battles on the way
std::string reachText(const JsonNode & reach, int64_t heroMovement)
{
	const int64_t turns = reach["turns"].Integer();
	const std::string battles = battlesText(reach["guarded_by"]);
	if(turns != 0 || reach["movement_left"].isNull())
		return daysText(turns) + battles;
	return daysText(turns) + " (uses " + std::to_string(heroMovement - reach["movement_left"].Integer()) + " of " + std::to_string(heroMovement) + " movement)" + battles;
}

std::string signedText(int64_t value)
{
	return (value > 0 ? "+" : "") + std::to_string(value);
}

/// ", morale +1, luck -1" without the values that are 0
std::string moraleLuckText(const JsonNode & entry)
{
	std::string text;
	for(const std::string name : {"morale", "luck"})
		if(entry[name].Integer() != 0)
			text += ", " + name + " " + signedText(entry[name].Integer());
	return text;
}

std::string skillsText(const JsonNode & skills)
{
	std::vector<std::string> names;
	for(const auto & skill : skills.Vector())
		names.push_back(skill["level"].String() + " " + shortKey(skill["skill"].String()));
	return names.empty() ? "none" : boost::algorithm::join(names, ", ");
}

std::string artifactName(const std::string & key, const std::vector<std::string> & items)
{
	const auto name = shortKey(key);
	return AICore::ActionExecutor::resolveArtifactKey(name, items) ? name : key;
}

std::string keysText(const JsonNode & keys)
{
	std::vector<std::string> names;
	for(const auto & key : keys.Vector())
		names.push_back(shortKey(key.String()));
	return names.empty() ? "none" : boost::algorithm::join(names, ", ");
}
}

std::string thievesGuildText(const JsonNode & guild)
{
	if(guild.isNull())
		return "the Thieves' Guild needs a town of yours with a tavern";
	static const std::vector<std::pair<std::string, std::string>> rows = {
		{"towns", "towns"}, {"heroes", "heroes"}, {"gold", "gold"}, {"wood_and_ore", "wood and ore"}, {"rare_resources", "mercury, sulfur, crystal and gems"},
		{"obelisks", "obelisks visited"}, {"artifacts", "artifacts"}, {"army_strength", "army strength"}, {"income", "income"}};
	std::vector<std::string> lines;
	lines.push_back("Thieves' Guild rankings, first place first (" + std::to_string(guild["taverns"].Integer()) + " taverns; more taverns show more rows):");
	for(const auto & [key, label] : rows)
	{
		if(guild["rankings"][key].isNull())
			continue;
		std::vector<std::string> places;
		for(const auto & place : guild["rankings"][key].Vector())
		{
			std::vector<std::string> colours;
			for(const auto & colour : place.Vector())
				colours.push_back(colour.String());
			places.push_back(boost::algorithm::join(colours, " = "));
		}
		lines.push_back(label + ": " + boost::algorithm::join(places, ", "));
	}
	std::vector<std::string> heroes;
	for(const auto & [colour, hero] : guild["best_hero"].Struct())
		heroes.push_back(colour + " " + hero["name"].String() + " (" + shortKey(hero["hero_class"].String()) + (hero["primary"].isNull() ? "" : "; " + primaryText(hero["primary"])) + ")");
	if(!heroes.empty())
		lines.push_back("best hero: " + boost::algorithm::join(heroes, ", "));
	std::vector<std::string> creatures;
	for(const auto & [colour, creature] : guild["best_creature"].Struct())
		creatures.push_back(colour + " " + shortKey(creature.String()));
	if(!creatures.empty())
		lines.push_back("best creature: " + boost::algorithm::join(creatures, ", "));
	return boost::algorithm::join(lines, "\n");
}

std::vector<std::string> heroSummaryLines(const JsonNode & hero, const PromptLibrary & prompts, const std::map<int64_t, std::string> & townNames)
{
	std::vector<std::string> lines;
	std::map<std::string, std::string> v;
	v["id"] = std::to_string(hero["id"].Integer());
	v["name"] = hero["name"].String();
	v["pos"] = tileText(hero["pos"]);
	v["level"] = std::to_string(hero["level"].Integer());
	v["next_level"] = hero["experience_to_next_level"].isNull() ? "" : " (" + std::to_string(hero["experience_to_next_level"].Integer()) + " experience to the next)";
	v["movement"] = std::to_string(hero["movement"].Integer());
	v["max_movement"] = std::to_string(hero["max_movement"].Integer());
	v["mana"] = std::to_string(hero["mana"].Integer());
	v["max_mana"] = std::to_string(hero["max_mana"].Integer());
	v["morale_luck"] = moraleLuckText(hero);
	v["army"] = armyText(hero["army"], true);
	v["slots"] = std::to_string(hero["slots_used"].Integer()) + " of " + std::to_string(hero["slots"].Integer());
	v["strength"] = std::to_string(hero["strength"].Integer());
	auto town = townNames.find(hero["in_town"].Integer());
	v["in_town"] = town == townNames.end() ? "" : hero["in_garrison"].Bool() ? ", in the garrison of " + town->second
		+ " (can't walk until swap_garrison takes it out)" : ", in " + town->second;
	if(hero["in_boat"].Bool())
		v["in_town"] += ", in a boat";
	lines.push_back(PromptLibrary::fill(prompts.line("hero"), v));

	if(hero["primary"].isNull())
		return lines;
	std::map<std::string, std::string> details;
	details["primary"] = primaryText(hero["primary"]);
	details["specialty"] = hero["specialty"].String();
	details["skills"] = skillsText(hero["skills"]);
	details["spells"] = keysText(hero["spells"]);
	std::vector<std::string> items;
	for(const auto & key : hero["artifacts"].Vector())
		items.push_back(key.String());
	for(const auto & key : hero["backpack"].Vector())
		items.push_back(key.String());
	std::vector<std::string> worn;
	const auto & slots = hero["worn_slots"].Vector();
	const auto & artifacts = hero["artifacts"].Vector();
	const bool showSlots = !hero["backpack"].Vector().empty() && slots.size() == artifacts.size();
	for(size_t i = 0; i < artifacts.size(); ++i)
		worn.push_back((showSlots ? "[" + std::to_string(slots[i].Integer()) + "] " : "") + artifactName(artifacts[i].String(), items));
	details["artifacts"] = worn.empty() ? "none" : boost::algorithm::join(worn, ", ");
	details["backpack"] = "";
	if(!hero["backpack"].Vector().empty())
	{
		std::vector<std::string> backpack;
		for(const auto & key : hero["backpack"].Vector())
		{
			std::vector<std::string> targets;
			for(const auto & slot : hero["equip_slots"][key.String()].Vector())
				targets.push_back(std::to_string(slot.Integer()));
			backpack.push_back(artifactName(key.String(), items) + (targets.empty() ? "" : " slots [" + boost::algorithm::join(targets, ",") + "]"));
		}
		details["backpack"] = "; backpack: " + boost::algorithm::join(backpack, ", ");
	}
	std::vector<std::string> buffs;
	for(const auto & buff : hero["buffs"].Vector())
	{
		std::vector<std::string> until;
		for(const auto & time : buff["until"].Vector())
			until.push_back(time.String());
		buffs.push_back(shortKey(buff["source"].String()) + " (" + boost::algorithm::join(until, ", ") + ")");
	}
	details["buffs"] = buffs.empty() ? "" : "; temporary bonuses: " + boost::algorithm::join(buffs, ", ");
	lines.push_back(PromptLibrary::fill(prompts.line("heroDetails"), details));
	for(const auto & spell : hero["adventure_spells"].Vector())
		lines.push_back(spellLine(spell));
	if(!hero["upgrades"].Vector().empty())
		lines.push_back(PromptLibrary::fill(prompts.line("upgrades"), {{"upgrades", upgradesText(hero["upgrades"])}}));
	return lines;
}

ChatObservation ChatObservation::build(const JsonNode & state, const PromptLibrary & prompts)
{
	ChatObservation result;
	const std::string me = state["player"].String();
	const int64_t day = state["day"].Integer();
	auto & values = result.values;
	values["day"] = std::to_string(day);
	values["week"] = std::to_string(state["week"].isNumber() ? state["week"].Integer() : (day - 1) / 7 + 1);
	values["day_of_week"] = std::to_string(state["day_of_week"].isNumber() ? state["day_of_week"].Integer() : (day - 1) % 7 + 1);
	values["player"] = me;

	std::string resources;
	for(const auto & resource : RESOURCE_ORDER)
		resources += (resources.empty() ? "" : ", ") + resource + " " + std::to_string(state["resources"][resource].Integer());
	values["resources"] = resources;
	std::string income;
	for(const auto & resource : RESOURCE_ORDER)
		if(resource == "gold" || state["income"][resource].Integer() != 0)
			income += (income.empty() ? "" : ", ") + resource + " " + std::to_string(state["income"][resource].Integer());
	values["income"] = income;
	const int64_t dayLimit = state["game"]["day_limit"].Integer();
	values["days_left"] = dayLimit > 0 ? "; the game ends after day " + std::to_string(dayLimit) : "";

	auto colours = [&](const std::string & field)
	{
		std::vector<std::string> names;
		for(const auto & colour : state["game"][field].Vector())
			names.push_back(colour.String());
		return names;
	};
	std::string players = "enemies " + (colours("enemies").empty() ? std::string("none") : boost::algorithm::join(colours("enemies"), ", "));
	if(!colours("allies").empty())
		players += "; allies " + boost::algorithm::join(colours("allies"), ", ");
	if(!colours("defeated").empty())
		players += "; defeated " + boost::algorithm::join(colours("defeated"), ", ");
	values["players"] = players;
	std::string targets;
	for(const auto & target : state["game"]["targets"].Vector())
		targets += "- " + std::string(target["effect"].String() == "victory" ? "Victory" : "Defeat") + " if " + target["text"].String() + "\n";
	values["targets"] = targets.empty() ? "" : PromptLibrary::fill(prompts.line("targets"), {{"targets", boost::algorithm::trim_right_copy(targets)}}) + "\n\n";

	std::map<int64_t, int64_t> heroMovement;
	for(const auto & hero : state["heroes"].Vector())
	{
		result.heroStrength[hero["id"].Integer()] = hero["strength"].Integer();
		result.heroNames[hero["id"].Integer()] = hero["name"].String();
		heroMovement[hero["id"].Integer()] = hero["movement"].Integer();
	}
	std::map<int64_t, std::string> townNames;
	for(const auto & town : state["towns"].Vector())
		townNames[town["id"].Integer()] = town["name"].String();

	// Heroes
	std::vector<std::string> heroLines;
	for(const auto & hero : state["heroes"].Vector())
		for(auto & line : heroSummaryLines(hero, prompts, townNames))
			heroLines.push_back(std::move(line));
	values["heroes"] = joinLines(heroLines, "none (hire one in a town with a tavern)");

	// Towns: what can be built and recruited now (affordable), from the state's options
	std::map<int64_t, std::vector<std::string>> buildable;
	std::map<int64_t, std::vector<std::string>> recruitable;
	for(const auto & option : state["options"].Vector())
	{
		const std::string & type = option["type"].String();
		if(type == "build")
			buildable[option["town"].Integer()].push_back("#" + std::to_string(option["building"].Integer()));
		else if(type == "recruit")
			recruitable[option["town"].Integer()].push_back("#" + std::to_string(option["creature"].Integer()));
	}
	std::vector<std::string> townLines;
	bool tavernShown = false; // the tavern offers the same heroes in each of the player's towns
	for(const auto & town : state["towns"].Vector())
	{
		const int64_t townID = town["id"].Integer();
		std::map<std::string, std::string> v;
		v["id"] = std::to_string(townID);
		v["name"] = town["name"].String();
		v["faction"] = shortKey(town["faction"].String());
		v["pos"] = tileText(town["pos"]);
		v["garrison"] = armyText(town["garrison"], true);
		const int64_t visiting = town["visiting_hero"].Integer();
		v["visiting"] = result.heroNames.count(visiting) ? ", visited by " + result.heroNames[visiting] + " (#" + std::to_string(visiting) + ")" : "";
		const int64_t garrisoned = town["garrison_hero"].Integer();
		if(result.heroNames.count(garrisoned))
			v["garrison"] = "held by " + result.heroNames[garrisoned] + " (#" + std::to_string(garrisoned) + ")";
		v["built_today"] = town["built_today"].Bool() ? ", already built today" : "";
		townLines.push_back(PromptLibrary::fill(prompts.line("town"), v));
		if(!town["hire_hero"].isNull())
		{
			std::vector<std::string> built;
			for(const auto & building : town["built"].Vector())
				built.push_back(shortKey(building.String()));
			std::map<std::string, std::string> builtValues;
			builtValues["buildings"] = built.empty() ? "nothing" : boost::algorithm::join(built, ", ");
			builtValues["hire"] = town["hire_hero"].String();
			townLines.push_back(PromptLibrary::fill(prompts.line("townBuilt"), builtValues));
		}
		if(town["mage_guild_all_spells"].Bool())
			townLines.push_back(PromptLibrary::fill(prompts.line("townMageGuild"), {{"spells", "every spell of the game"}}));
		else if(!town["mage_guild_spells"].Vector().empty())
		{
			std::vector<std::string> levels;
			for(size_t level = 0; level < town["mage_guild_spells"].Vector().size(); ++level)
				levels.push_back("level " + std::to_string(level + 1) + ": " + keysText(town["mage_guild_spells"].Vector()[level]));
			townLines.push_back(PromptLibrary::fill(prompts.line("townMageGuild"), {{"spells", boost::algorithm::join(levels, "; ")}}));
		}
		if(!tavernShown && !town["tavern_heroes"].Vector().empty())
		{
			tavernShown = true;
			size_t index = 0;
			for(const auto & candidate : town["tavern_heroes"].Vector())
			{
				std::map<std::string, std::string> c;
				c["index"] = std::to_string(index++);
				c["name"] = candidate["name"].String();
				c["hero_class"] = shortKey(candidate["hero_class"].String());
				c["level"] = std::to_string(candidate["level"].Integer());
				c["specialty"] = candidate["specialty"].String();
				c["primary"] = primaryText(candidate["primary"]);
				c["skills"] = skillsText(candidate["skills"]);
				c["army"] = armyText(candidate["army"]);
				c["strength"] = std::to_string(candidate["strength"].Integer());
				townLines.push_back(PromptLibrary::fill(prompts.line("tavernHero"), c));
			}
		}

		const auto & affordable = buildable[townID];
		std::vector<std::string> buildings;
		std::vector<std::string> later;
		for(const auto & building : town["can_build"].Vector())
		{
			const std::string id = "#" + std::to_string(building["id"].Integer());
			std::string text = id + " " + shortKey(building["name"].String()) + " (" + costText(building["cost"]);
			if(!building["income_change"].isNull())
				text += "; daily income +" + costText(building["income_change"]);
			const JsonNode & dwelling = building["dwelling"];
			if(!dwelling.isNull())
				text += dwelling["upgrade"].Bool() ? "; lets the town recruit " + shortKey(dwelling["creature"].String())
					: "; " + std::to_string(dwelling["growth"].Integer()) + " " + shortKey(dwelling["creature"].String()) + " to recruit each week";
			text += ")";
			if(vstd::contains(affordable, id) && !town["built_today"].Bool())
				buildings.push_back(text);
			else
				later.push_back(id + " " + shortKey(building["name"].String()) + " (" + costText(building["cost"]) + ")");
		}
		std::string buildText = buildings.empty() ? "nothing affordable" : boost::algorithm::join(buildings, ", ");
		if(!later.empty())
			buildText += "; not affordable yet: " + boost::algorithm::join(later, ", ");
		if(!town["built_today"].Bool())
			townLines.push_back(PromptLibrary::fill(prompts.line("townBuild"), {{"buildings", buildText}}));
		else if(!later.empty())
			townLines.push_back(PromptLibrary::fill(prompts.line("townBuildTomorrow"), {{"buildings", boost::algorithm::join(later, ", ")}}));
		std::vector<std::string> blockedBuildings;
		for(const auto & building : town["unbuilt"].Vector())
			if(!building["needs"].Vector().empty())
				blockedBuildings.push_back("#" + std::to_string(building["id"].Integer()) + " " + shortKey(building["name"].String()) + " (" + costText(building["cost"])
					+ "; needs " + keysText(building["needs"]) + ")");
		if(!blockedBuildings.empty())
			townLines.push_back(PromptLibrary::fill(prompts.line("townBlocked"), {{"buildings", boost::algorithm::join(blockedBuildings, ", ")}}));

		std::vector<std::string> creatures;
		for(const auto & offer : town["recruit"].Vector())
		{
			const std::string id = "#" + std::to_string(offer["creature_id"].Integer());
			std::string status;
			if(offer["available"].Integer() > 0)
			{
				if(offer["into"].isNumber() && offer["into"].Integer() < 0)
					status = ", no army slot";
				else if(!vstd::contains(recruitable[townID], id))
					status = ", not affordable";
				else if(offer["into"].isNumber() && offer["into"].Integer() == visiting)
					status = ", into visiting hero #" + std::to_string(visiting);
			}
			else if(offer["growth"].Integer() <= 0)
				continue;
			creatures.push_back(id + " " + shortKey(offer["creature"].String()) + " x" + std::to_string(offer["available"].Integer())
				+ " (" + costText(offer["cost"]) + " each" + status
				+ (offer["growth"].isNull() ? "" : ", +" + std::to_string(offer["growth"].Integer()) + " a week") + ")");
		}
		if(!creatures.empty())
			townLines.push_back(PromptLibrary::fill(prompts.line("townRecruit"), {{"creatures", boost::algorithm::join(creatures, ", ")}}));
		if(!town["upgrades"].Vector().empty())
			townLines.push_back(PromptLibrary::fill(prompts.line("upgrades"), {{"upgrades", upgradesText(town["upgrades"])}}));
		std::vector<std::string> sale, saleKeys;
		for(const auto & item : town["for_sale"].Vector())
			saleKeys.push_back(item["artifact"].String());
		for(const auto & item : town["for_sale"].Vector())
		{
			const int64_t buyer = item["hero"].Integer();
			sale.push_back(artifactName(item["artifact"].String(), saleKeys) + " for " + (result.heroNames.count(buyer) ? result.heroNames[buyer] : "#" + std::to_string(buyer))
				+ " (" + std::to_string(item["cost"].Integer()) + " gold)");
		}
		if(!sale.empty())
			townLines.push_back(PromptLibrary::fill(prompts.line("townForSale"), {{"items", boost::algorithm::join(sale, ", ")}}));

		ChatDestination home;
		home.tile = tileText(town["pos"]);
		home.object = townID;
		home.type = "town";
		home.owner = "ours";
		result.destinations[home.tile] = home;
	}
	values["towns"] = joinLines(townLines, "none (days in a row without a town: " + std::to_string(state["days_without_town"].Integer()) + ")");

	// Resource markets: the rates against gold, one line per set of markets that share them
	std::vector<std::pair<std::string, std::vector<std::string>>> markets; // rates text -> where
	for(const auto & market : state["markets"].Vector())
	{
		std::vector<std::string> sell;
		std::vector<std::string> buy;
		for(const auto & resource : RESOURCE_ORDER)
		{
			const JsonNode & toGold = market["rates"][resource]["gold"];
			const JsonNode & fromGold = market["rates"]["gold"][resource];
			if(toGold.Vector().size() == 2)
				sell.push_back(resource + " " + (toGold[0].Integer() == 1 ? std::to_string(toGold[1].Integer()) : std::to_string(toGold[1].Integer()) + " per " + std::to_string(toGold[0].Integer())));
			if(fromGold.Vector().size() == 2)
				buy.push_back(resource + " " + (fromGold[1].Integer() == 1 ? std::to_string(fromGold[0].Integer()) : std::to_string(fromGold[0].Integer()) + " per " + std::to_string(fromGold[1].Integer())));
		}
		std::map<std::string, std::string> v;
		v["sell"] = sell.empty() ? "none" : boost::algorithm::join(sell, ", ");
		v["buy"] = buy.empty() ? "none" : boost::algorithm::join(buy, ", ");
		const std::string rates = PromptLibrary::fill(prompts.line("market"), v);
		std::string where = "#" + std::to_string(market["id"].Integer());
		if(market["type"].String() == "town")
			where += market["marketplaces"].isNull() ? "" : " (" + std::to_string(market["marketplaces"].Integer()) + " marketplaces)";
		else
			where += " " + market["type"].String() + (result.heroNames.count(market["hero"].Integer()) ? " where " + result.heroNames[market["hero"].Integer()] + " stands" : "");
		auto group = std::ranges::find_if(markets, [&](const auto & entry){ return entry.first == rates; });
		if(group == markets.end())
			markets.emplace_back(rates, std::vector<std::string>{where});
		else
			group->second.push_back(where);
	}
	values["markets"] = "";
	for(const auto & [rates, where] : markets)
		values["markets"] += "\nMarket " + boost::algorithm::join(where, ", ") + ": " + rates;
	const JsonNode & puzzle = state["game"]["puzzle"];
	values["puzzle"] = puzzle.isNull() ? "" : "\n" + PromptLibrary::fill(prompts.line("puzzle"), {{"revealed", std::to_string(puzzle["revealed_percent"].Integer())},
		{"grail", puzzle["grail"].isNull() ? "" : "; the Grail is buried at " + tileText(puzzle["grail"])}});

	values["rankings"] = state["thieves_guild"].isNull() ? "" : "\n" + thievesGuildText(state["thieves_guild"]);

	// Every known object, grouped by kind, nearest first within a kind
	const auto maxObjects = static_cast<size_t>(prompts.limit("maxObjects", 60));
	const auto maxPerKind = static_cast<size_t>(prompts.limit("maxPlacesPerKind", 8));
	struct Place
	{
		const JsonNode * object;
		int64_t turns; ///< fewest days of travel for any of our heroes; max() if none can reach it
		double cost;
		std::vector<std::string> reach; ///< first hero to arrive first
	};
	auto placeOf = [&](const JsonNode & object)
	{
		Place place{&object, std::numeric_limits<int64_t>::max(), 0, {}};
		std::vector<std::pair<int64_t, const JsonNode *>> arrivals;
		for(const auto & [heroID, heroReach] : object["reach"].Struct())
			arrivals.emplace_back(std::stoll(heroID), &heroReach);
		std::ranges::stable_sort(arrivals, {}, [](const auto & arrival){ return std::make_pair((*arrival.second)["turns"].Integer(), (*arrival.second)["cost"].Float()); });
		if(!arrivals.empty())
		{
			place.turns = (*arrivals.front().second)["turns"].Integer();
			place.cost = (*arrivals.front().second)["cost"].Float();
		}
		for(const auto & [id, heroReach] : arrivals)
			place.reach.push_back((result.heroNames.count(id) ? result.heroNames[id] : "#" + std::to_string(id)) + " " + reachText(*heroReach, heroMovement[id]));
		return place;
	};
	auto nearer = [](const Place & a, const Place & b)
	{
		return a.turns < b.turns || (a.turns == b.turns && a.cost < b.cost);
	};
	auto placeReach = [](const Place & place)
	{
		return place.reach.empty() ? std::string("no hero of yours can reach it now") : boost::algorithm::join(place.reach, ", ");
	};
	auto addDestination = [&](const Place & place, int64_t strength)
	{
		if(place.reach.empty())
			return;
		const JsonNode & object = *place.object;
		const std::string owner = object["owner"].String();
		ChatDestination destination;
		destination.tile = tileText(object["pos"]);
		destination.object = object["id"].Integer();
		destination.type = object["type"].String();
		destination.owner = owner == me ? "ours" : owner;
		destination.strength = strength;
		result.destinations[destination.tile] = destination;
	};

	std::map<std::string, int64_t> mines;
	std::vector<std::string> threatLines;
	std::vector<Place> knownTowns;
	std::map<std::string, std::vector<Place>> byKind;
	for(const auto & object : state["objects"].Vector())
	{
		const std::string owner = object["owner"].String();
		const std::string type = object["type"].String();
		const bool enemy = owner != me && owner != "neutral" && !owner.empty() && !vstd::contains(state["game"]["allies"].Vector(), object["owner"]);
		if(type == "hero" && owner == me)
			continue;
		if(type == "mine" && owner == me)
		{
			++mines[shortKey(object["subtype"].String())]; // a second visit does nothing; counted in Mines
			continue;
		}
		Place place = placeOf(object);
		if(type == "hero" && enemy)
		{
			result.visibleEnemyHeroes.insert(object["id"].Integer());
			std::map<std::string, std::string> v;
			v["what"] = "#" + std::to_string(object["id"].Integer()) + " hero" + (object["name"].isNull() ? "" : " " + object["name"].String())
				+ " [" + owner + "]" + (object["hero_class"].isNull() ? "" : " (" + shortKey(object["hero_class"].String()) + ")");
			v["pos"] = tileText(object["pos"]);
			v["strength"] = std::to_string(object["strength"].Integer());
			const std::string army = otherArmyText(object["army"]);
			v["army"] = (army.empty() ? "army not seen" : army) + (object["primary"].isNull() ? "" : "; " + primaryText(object["primary"]))
				+ (object["mana"].isNull() ? "" : ", mana " + std::to_string(object["mana"].Integer()) + moraleLuckText(object));
			v["distance"] = placeReach(place);
			threatLines.push_back(PromptLibrary::fill(prompts.line("threat"), v));
			addDestination(place, object["strength"].Integer());
			continue;
		}
		if(type == "town")
		{
			if(owner != me)
				knownTowns.push_back(place);
			continue;
		}
		byKind[type].push_back(std::move(place));
	}

	std::vector<std::string> townListLines;
	std::stable_sort(knownTowns.begin(), knownTowns.end(), nearer);
	for(const auto & place : knownTowns)
	{
		const JsonNode & object = *place.object;
		const int64_t strength = object["strength"].Integer();
		std::map<std::string, std::string> v;
		v["place"] = "#" + std::to_string(object["id"].Integer()) + " " + objectWhat(object, me);
		if(!object["fort"].isNull())
			v["place"] += object["fort"].String() == "none" ? ", no fort" : ", " + object["fort"].String();
		if(!object["gold_income"].isNull())
			v["place"] += ", income " + std::to_string(object["gold_income"].Integer()) + " gold";
		if(object["garrisoned_hero"].Bool())
			v["place"] += ", hero in the garrison";
		v["pos"] = tileText(object["pos"]);
		v["strength"] = strength > 0 ? defendersText(object, "defended", strength) : ", no defenders";
		v["reach"] = placeReach(place);
		townListLines.push_back(PromptLibrary::fill(prompts.line("object"), v));
		addDestination(place, strength);
	}

	// Kinds take turns, nearest place first within a kind; a kind whose nearest place is nearer goes first in each round.
	// First the nearest place of each kind, then every place within nearPlaceDays, then up to maxPlacesPerKind of each kind
	std::vector<std::pair<const std::string, std::vector<Place>> *> order;
	for(auto & entry : byKind)
	{
		std::stable_sort(entry.second.begin(), entry.second.end(), nearer);
		order.push_back(&entry);
	}
	std::stable_sort(order.begin(), order.end(), [&](const auto * a, const auto * b){ return nearer(a->second.front(), b->second.front()); });
	std::map<std::string, size_t> shown;
	size_t listed = 0;
	auto listPlaces = [&](size_t perKind, int64_t maxDays)
	{
		for(bool added = true; added;)
		{
			added = false;
			for(const auto * entry : order)
			{
				size_t & count = shown[entry->first];
				if(listed >= maxObjects || count >= std::min(perKind, entry->second.size()) || entry->second[count].reach.empty() || entry->second[count].turns > maxDays)
					continue;
				++count;
				++listed;
				added = true;
			}
		}
	};
	constexpr auto NO_LIMIT = std::numeric_limits<int64_t>::max();
	listPlaces(1, NO_LIMIT);
	listPlaces(std::numeric_limits<size_t>::max(), static_cast<int64_t>(prompts.limit("nearPlaceDays", 1)));
	listPlaces(maxPerKind, NO_LIMIT);

	const auto maxHeroes = static_cast<size_t>(prompts.limit("maxHeroesPerPlace", 2));
	std::vector<std::string> placeLines;
	for(const auto & [kind, list] : byKind)
	{
		const size_t count = shown[kind];
		const size_t reachable = std::ranges::count_if(list, [](const Place & place){ return !place.reach.empty(); });
		for(size_t i = 0; i < count; ++i)
		{
			const Place & place = list[i];
			const JsonNode & object = *place.object;
			const std::string owner = object["owner"].String();
			const int64_t strength = owner == me ? 0 : object["strength"].Integer();
			std::map<std::string, std::string> v;
			v["place"] = "#" + std::to_string(object["id"].Integer()) + " " + objectWhat(object, me) + visitedText(object, result.heroNames) + dwellingText(object);
			v["pos"] = tileText(object["pos"]);
			v["strength"] = strength > 0 ? defendersText(object, "guarded", strength) : "";
			const size_t heroes = std::min(maxHeroes, place.reach.size());
			v["reach"] = boost::algorithm::join(std::vector<std::string>(place.reach.begin(), place.reach.begin() + heroes), ", ")
				+ (heroes < place.reach.size() ? ", " + std::to_string(place.reach.size() - heroes) + " more later" : "");
			placeLines.push_back(PromptLibrary::fill(prompts.line("object"), v));
			addDestination(place, strength);
		}
		if(reachable > count)
			placeLines.push_back("  (" + std::to_string(reachable - count) + " more " + kind + (count > 0 ? " further away)" : " in reach)"));
	}

	// Places no hero can reach now: those near a hero or town in short form, the others as counts
	const auto nearTiles = static_cast<int64_t>(prompts.limit("mapRadius", 10));
	auto distance = [&](const JsonNode & pos)
	{
		int64_t nearest = NO_LIMIT;
		for(const auto * own : {&state["heroes"], &state["towns"]})
			for(const auto & from : own->Vector())
				if(from["pos"][2].Integer() == pos[2].Integer())
					vstd::amin(nearest, std::max(std::abs(from["pos"][0].Integer() - pos[0].Integer()), std::abs(from["pos"][1].Integer() - pos[1].Integer())));
		return nearest;
	};
	std::vector<std::pair<int64_t, const JsonNode *>> blocked;
	std::map<std::string, size_t> notListed;
	for(const auto & [kind, list] : byKind)
		for(const auto & place : list)
			if(place.reach.empty())
			{
				blocked.emplace_back(distance((*place.object)["pos"]), place.object);
				++notListed[kind];
			}
	std::ranges::stable_sort(blocked, {}, [](const auto & entry){ return entry.first; });
	std::map<std::string, std::vector<std::string>> blockedByKind;
	for(size_t i = 0; i < std::min(blocked.size(), static_cast<size_t>(prompts.limit("maxBlockedPlaces", 40))) && blocked[i].first <= nearTiles; ++i)
	{
		const JsonNode & object = *blocked[i].second;
		const std::string kind = object["type"].String();
		const int64_t strength = object["owner"].String() == me ? 0 : object["strength"].Integer();
		blockedByKind[kind].push_back("#" + std::to_string(object["id"].Integer()) + objectWhat(object, me).substr(kind.size()) + visitedText(object, result.heroNames)
			+ " at " + tileText(object["pos"]) + (strength > 0 ? defendersText(object, "guarded", strength) : ""));
		--notListed[kind];
	}
	if(!blockedByKind.empty())
		placeLines.push_back("No hero of yours can reach these now (up to " + std::to_string(nearTiles) + " tiles from your heroes and towns):");
	for(const auto & [kind, list] : blockedByKind)
		placeLines.push_back("  " + kind + ": " + boost::algorithm::join(list, "; "));
	std::vector<std::string> counts;
	for(const auto & [kind, count] : notListed)
		if(count > 0)
			counts.push_back(std::to_string(count) + " " + kind);
	if(!counts.empty())
		placeLines.push_back("Other known places no hero of yours can reach now: " + boost::algorithm::join(counts, ", "));

	// Edges of the explored map, per hero and direction
	std::vector<std::string> frontierLines;
	const auto maxFrontier = static_cast<size_t>(prompts.limit("maxFrontierPerHero", 8));
	for(const auto & hero : state["heroes"].Vector())
	{
		size_t count = 0;
		for(const auto & spot : hero["frontier"].Vector())
		{
			if(count++ >= maxFrontier)
				break;
			const std::string tile = tileText(spot["pos"]);
			if(result.destinations.count(tile))
				continue;
			std::map<std::string, std::string> v;
			v["direction"] = spot["direction"].String();
			v["pos"] = tile;
			v["unexplored"] = std::to_string(spot["unexplored"].Integer());
			v["reach"] = hero["name"].String() + " " + reachText(spot, hero["movement"].Integer());
			frontierLines.push_back(PromptLibrary::fill(prompts.line("explore"), v));
			ChatDestination destination;
			destination.tile = tile;
			destination.type = "explore";
			destination.owner = "neutral";
			result.destinations[tile] = destination;
		}
	}
	values["known_towns"] = joinLines(townListLines);
	values["objects"] = joinLines(placeLines);
	values["frontier"] = joinLines(frontierLines, "none in reach");
	values["actions"] = possibleActionsText(possibleActions(state));
	values["threats"] = joinLines(threatLines, "none in sight");

	std::string mineText;
	for(const auto & [kind, count] : mines)
		mineText += (mineText.empty() ? "" : ", ") + std::to_string(count) + " " + kind;
	values["mines"] = mineText.empty() ? "none" : mineText;

	values["auto_maps"] = "";
	if(prompts.autoMaps() && !state["map"].isNull())
	{
		const std::string text = AICore::automaticMapText(AICore::mapRowsFromState(state),
			static_cast<int>(prompts.limit("mapRadius", 10)), static_cast<int>(prompts.limit("mapMergeMax", 31)));
		values["auto_maps"] = PromptLibrary::fill(prompts.line("autoMaps"), {{"maps", text}}) + "\n\n";
	}
	return result;
}

namespace
{
JsonNode integerEnum(const std::set<int64_t> & values)
{
	JsonNode result;
	result.Vector();
	for(auto value : values)
		result.Vector().emplace_back(value);
	return result;
}

JsonNode functionTool(const std::string & name, const std::string & description, const JsonNode & properties, const std::vector<std::string> & required)
{
	JsonNode tool;
	tool["type"].String() = "function";
	tool["function"]["name"].String() = name;
	tool["function"]["description"].String() = description;
	JsonNode & parameters = tool["function"]["parameters"];
	parameters["type"].String() = "object";
	parameters["properties"] = properties;
	if(properties.isNull())
		parameters["properties"].Struct();
	parameters["required"].Vector();
	for(const auto & name : required)
		parameters["required"].Vector().emplace_back(name);
	return tool;
}

int64_t parseInt(const JsonNode & value, bool & ok)
{
	if(value.isNumber() && value.Float() >= std::numeric_limits<int32_t>::min() && value.Float() <= std::numeric_limits<int32_t>::max()
		&& std::trunc(value.Float()) == value.Float())
		return value.Integer();
	if(value.getType() == JsonNode::JsonType::DATA_STRING)
	{
		try
		{
			size_t used = 0;
			const int parsed = std::stoi(value.String(), &used);
			if(used == value.String().size())
				return parsed;
		}
		catch(const std::exception &)
		{
		}
	}
	ok = false;
	return 0;
}
}

JsonNode possibleActions(const JsonNode & state)
{
	// The values each parameter may take now
	std::map<std::string, std::set<int64_t>> allowed;
	std::set<std::string> offered; // action types the state's options include
	for(const auto & hero : state["heroes"].Vector())
	{
		for(const auto & spell : hero["adventure_spells"].Vector())
		{
			offered.insert("cast_adventure_spell");
			allowed["cast_adventure_spell.hero"].insert(hero["id"].Integer());
			allowed["cast_adventure_spell.spell"].insert(spell["id"].Integer());
		}
		if(hero["movement"].Integer() > 0 && !hero["in_garrison"].Bool())
			allowed["move.hero"].insert(hero["id"].Integer());
	}
	for(const auto & option : state["options"].Vector())
	{
		const std::string & type = option["type"].String();
		if(type == "exchange")
			continue; // from the heroes below, not from the option list's selection
		offered.insert(type);
		if(type == "build")
		{
			allowed["build.town"].insert(option["town"].Integer());
			allowed["build.building"].insert(option["building"].Integer());
		}
		else if(type == "recruit")
		{
			allowed["recruit.town"].insert(option["town"].Integer());
			allowed["recruit.creature"].insert(option["creature"].Integer());
		}
		else if(type == "recruit_hero")
		{
			allowed["recruit_hero.town"].insert(option["town"].Integer());
			allowed["recruit_hero.hero_index"].insert(option["hero_index"].Integer());
		}
		else if(type == "transfer_army")
		{
			allowed["transfer_army.town"].insert(option["town"].Integer());
			allowed["transfer_army.hero"].insert(option["hero"].Integer());
		}
		else if(type == "build_boat")
			allowed["build_boat.object"].insert(option["object"].Integer());
		else if(type == "swap_garrison")
			allowed["swap_garrison.town"].insert(option["town"].Integer());
		else if(type == "leave_army")
		{
			allowed["leave_army.town"].insert(option["town"].Integer());
			allowed["leave_army.hero"].insert(option["hero"].Integer());
		}
	}
	if(!allowed["move.hero"].empty())
		offered.insert("move");

	// Actions the state's own fields allow
	std::map<std::string, std::set<std::string>> allowedText; // string values of "resource", "artifact" and "player" parameters
	auto allow = [&](const std::string & type, const std::string & parameter, int64_t value)
	{
		offered.insert(type);
		allowed[type + "." + parameter].insert(value);
	};
	for(const auto & hero : state["heroes"].Vector())
	{
		const int64_t heroID = hero["id"].Integer();
		for(const auto & other : state["heroes"].Vector())
		{
			if(AICore::canExchange(state, hero, other))
			{
				allow("exchange", "hero", heroID);
				allow("exchange", "other", other["id"].Integer());
			}
		}
		for(const auto & key : hero["equippable"].Vector())
		{
			allow("equip_artifact", "hero", heroID);
			allowedText["equip_artifact.artifact"].insert(key.String());
			for(const auto & slot : hero["equip_slots"][key.String()].Vector())
				allow("equip_artifact", "target_slot", slot.Integer());
		}
		for(const auto & key : hero["unequippable"].Vector())
		{
			allow("unequip_artifact", "hero", heroID);
			allowedText["unequip_artifact.artifact"].insert(key.String());
		}
		if(hero["can_dig"].Bool())
			allow("dig", "hero", heroID);
	}
	// Our armies: heroes and town garrisons, with what the stack actions can do with them
	std::map<int64_t, int64_t> armyTown; // army -> town it is in or is, for transfer_stack
	auto addArmy = [&](int64_t armyID, const JsonNode & army, const JsonNode & upgrades, bool keepsLastStack, int64_t town)
	{
		if(town >= 0)
			armyTown[armyID] = town;
		std::map<std::string, int> creatureStacks;
		for(const auto & stack : army.Vector())
			++creatureStacks[stack["creature"].String()];
		const bool freeSlot = army.Vector().size() < GameConstants::ARMY_SIZE;
		for(const auto & stack : army.Vector())
		{
			if(stack["count"].Integer() >= 2 && (freeSlot || creatureStacks[stack["creature"].String()] >= 2))
			{
				allow("split_stack", "army", armyID);
				allow("split_stack", "slot", stack["slot"].Integer());
			}
			if(!keepsLastStack || army.Vector().size() >= 2)
			{
				allow("dismiss_stack", "army", armyID);
				allow("dismiss_stack", "slot", stack["slot"].Integer());
			}
		}
		for(const auto & stack : upgrades.Vector())
		{
			allow("upgrade_creature", "army", armyID);
			allow("upgrade_creature", "slot", stack["slot"].Integer());
			for(const auto & option : stack["to"].Vector())
				allowed["upgrade_creature.creature"].insert(option["creature_id"].Integer());
		}
	};
	for(const auto & hero : state["heroes"].Vector())
		addArmy(hero["id"].Integer(), hero["army"], hero["upgrades"], true, hero["in_town"].Integer());
	for(const auto & town : state["towns"].Vector())
	{
		const int64_t townID = town["id"].Integer();
		if(town["garrison_hero"].isNull() || town["garrison_hero"].Integer() < 0)
			addArmy(townID, town["garrison"], town["upgrades"], false, townID);
		for(const auto & item : town["for_sale"].Vector())
		{
			allow("buy_artifact", "hero", item["hero"].Integer());
			allowedText["buy_artifact.artifact"].insert(item["artifact"].String());
		}
	}
	std::map<int64_t, int64_t> armiesInTown;
	for(const auto & [army, town] : armyTown)
		++armiesInTown[town];
	for(const auto & [army, town] : armyTown)
		if(armiesInTown[town] >= 2)
		{
			allow("transfer_stack", "from", army);
			allow("transfer_stack", "to", army);
			for(const auto & hero : state["heroes"].Vector())
				if(hero["id"].Integer() == army)
					for(const auto & stack : hero["army"].Vector())
						allowed["transfer_stack.slot"].insert(stack["slot"].Integer());
			for(const auto & townState : state["towns"].Vector())
				if(townState["id"].Integer() == army)
					for(const auto & stack : townState["garrison"].Vector())
						allowed["transfer_stack.slot"].insert(stack["slot"].Integer());
		}
	for(const auto & market : state["markets"].Vector())
	{
		allow("trade_resources", "market", market["id"].Integer());
		for(const auto & [resource, rates] : market["rates"].Struct())
		{
			allowedText["trade_resources.sell"].insert(resource);
			for(const auto & [bought, rate] : rates.Struct())
				allowedText["trade_resources.buy"].insert(bought);
		}
		for(const auto & player : market["send_to"].Vector())
			for(const auto & [resource, amount] : state["resources"].Struct())
				if(amount.Integer() > 0)
				{
					allow("send_resources", "market", market["id"].Integer());
					allowedText["send_resources.player"].insert(player.String());
					allowedText["send_resources.resource"].insert(resource);
				}
	}

	JsonNode result;
	result.Struct();
	for(const auto & definition : AICore::ActionExecutor::definitions())
	{
		if(!offered.count(definition.type) || definition.type == "end_turn")
			continue;
		JsonNode values;
		values.Struct();
		bool usable = true;
		for(const auto & parameter : definition.parameters)
		{
			const std::string key = definition.type + "." + parameter.name;
			if(auto found = allowed.find(key); found != allowed.end() && !found->second.empty())
				values[parameter.name] = integerEnum(found->second);
			else if(auto text = allowedText.find(key); text != allowedText.end() && !text->second.empty())
				for(const auto & value : text->second)
					values[parameter.name].Vector().emplace_back(value);
			else if(parameter.required && !vstd::contains(FREE_KINDS, parameter.kind))
				usable = false;
		}
		if(usable)
			result[definition.type] = values;
	}
	return result;
}

std::string possibleActionsText(const JsonNode & actions)
{
	std::vector<std::string> lines;
	for(const auto & definition : AICore::ActionExecutor::definitions())
	{
		if(!actions.Struct().count(definition.type))
			continue;
		std::vector<std::string> parameters;
		for(const auto & parameter : definition.parameters)
		{
			const auto & values = actions[definition.type][parameter.name].Vector();
			if(values.empty())
				continue;
			std::vector<std::string> texts;
			for(const auto & value : values)
				texts.push_back(value.isString() ? value.String() : std::to_string(value.Integer()));
			parameters.push_back(parameter.name + " " + boost::algorithm::join(texts, ", "));
		}
		lines.push_back("- " + definition.type + ": " + boost::algorithm::join(parameters, "; "));
	}
	return lines.empty() ? "- none" : boost::algorithm::join(lines, "\n");
}

JsonNode buildPlanTools(const PromptLibrary & prompts, bool messages)
{
	JsonNode tools;
	tools.Vector();
	auto addTile = [](JsonNode & properties)
	{
		for(const std::string name : {"x", "y", "z"})
			properties[name]["type"].String() = "integer";
	};
	auto addTiles = [&](JsonNode & property, int maxItems)
	{
		property["type"].String() = "array";
		property["minItems"].Integer() = 1;
		property["maxItems"].Integer() = maxItems;
		property["items"]["type"].String() = "object";
		addTile(property["items"]["properties"]);
		property["items"]["required"].Vector() = {JsonNode("x"), JsonNode("y")};
	};
	{
		JsonNode properties;
		properties["intent"]["type"].String() = "string";
		properties["intent"]["description"].String() = "one plain sentence: what this turn is for";
		properties["notes"]["type"].String() = "string";
		properties["notes"]["description"].String() = "memory for later turns (replaces the previous notes)";
		tools.Vector().push_back(functionTool("note", prompts.toolDescription("note"), properties, {"intent", "notes"}));
	}
	{
		JsonNode properties;
		properties["kind"]["type"].String() = "string";
		for(const auto & kind : AICore::GameReference::lookupKinds())
			properties["kind"]["enum"].Vector().emplace_back(kind);
		properties["kind"]["enum"].Vector().emplace_back(THIEVES_GUILD);
		properties["name"]["type"].String() = "string";
		properties["name"]["description"].String() = "its name, or its key as the summary writes it; for a building, \"all\" lists the town's unbuilt buildings; any text for thieves_guild";
		properties["town"]["type"].String() = "integer";
		properties["town"]["description"].String() = "for a building: id of the town of ours whose building it is";
		tools.Vector().push_back(functionTool("lookup", prompts.toolDescription("lookup"), properties, {"kind", "name"}));
	}
	{
		JsonNode properties;
		for(const std::string name : {"x0", "y0", "x1", "y1", "z"})
			properties[name]["type"].String() = "integer";
		tools.Vector().push_back(functionTool("get_map", prompts.toolDescription("get_map"), properties, {}));
	}
	{
		JsonNode properties;
		properties["hero"]["type"].String() = "integer";
		properties["hero"]["description"].String() = "id of one of our heroes";
		addTile(properties);
		addTiles(properties["targets"], 20);
		tools.Vector().push_back(functionTool("find_path", prompts.toolDescription("find_path"), properties, {"hero"}));
	}
	{
		JsonNode properties;
		addTile(properties);
		addTiles(properties["tiles"], 10);
		tools.Vector().push_back(functionTool("inspect_tile", prompts.toolDescription("inspect_tile"), properties, {}));
	}
	if(messages)
	{
		JsonNode properties;
		properties["to"]["type"].String() = "string";
		properties["to"]["description"].String() = "all, or a player colour";
		properties["text"]["type"].String() = "string";
		properties["text"]["description"].String() = "at most " + std::to_string(static_cast<int64_t>(prompts.limit("messageMaxChars", 400))) + " characters";
		tools.Vector().push_back(functionTool("message", prompts.toolDescription("message"), properties, {"to", "text"}));
	}
	if(messages)
	{
		JsonNode properties;
		properties["player"]["type"].String() = "string";
		properties["player"]["description"].String() = "a player colour";
		for(const std::string name : {"from_day", "to_day"})
			properties[name]["type"].String() = "integer";
		tools.Vector().push_back(functionTool("read_messages", prompts.toolDescription("read_messages"), properties, {}));
	}

	for(const auto & definition : AICore::ActionExecutor::definitions())
	{
		JsonNode properties;
		std::vector<std::string> required;
		for(const auto & parameter : definition.parameters)
		{
			JsonNode & property = properties[parameter.name];
			property["description"].String() = parameter.description;
			property["type"].String() = "integer";
			if(parameter.kind == "tile")
			{
				property["type"].String() = "string";
				if(definition.type != "cast_adventure_spell")
					property["description"].String() = "destination tile \"x,y,z\", any explored tile";
			}
			else if(parameter.kind == "count")
				property["minimum"].Integer() = 1;
			else if(parameter.kind == "direction")
			{
				property["type"].String() = "string";
				for(const std::string value : {"give", "take", "none"})
					property["enum"].Vector().emplace_back(value);
			}
			else if(parameter.kind == "resource" || parameter.kind == "artifact" || parameter.kind == "player")
				property["type"].String() = "string";
			else if(parameter.kind == "slot")
			{
				property["minimum"].Integer() = 0;
				property["maximum"].Integer() = GameConstants::ARMY_SIZE - 1;
			}
			if(parameter.required)
				required.push_back(parameter.name);
		}
		if(definition.type == "move")
		{
			properties["accept_battle"]["type"].String() = "boolean";
			properties["accept_battle"]["description"].String() = prompts.toolDescription("move_accept_battle");
		}
		tools.Vector().push_back(functionTool(definition.type, definition.description, properties, required));
	}
	return tools;
}

PlanStep toPlanStep(const AiRouter::ToolCall & call, const ChatObservation & observation)
{
	PlanStep step;
	step.tool = call.name;
	step.callId = call.id;
	const JsonNode & args = call.arguments;
	if(args.getType() != JsonNode::JsonType::DATA_STRUCT && !args.isNull())
	{
		step.error = "arguments are not a JSON object";
		return step;
	}
	if(call.name == "note")
	{
		step.intent = args["intent"].String();
		step.notes = args["notes"].String();
		step.label = "note";
		return step;
	}
	if(call.name == "lookup")
	{
		auto kinds = AICore::GameReference::lookupKinds();
		kinds.push_back(THIEVES_GUILD);
		if(!args["kind"].isString() || !vstd::contains(kinds, args["kind"].String()))
		{
			step.error = "'kind' must be one of " + boost::algorithm::join(kinds, ", ");
			return step;
		}
		if(args["kind"].String() == THIEVES_GUILD)
		{
			step.query["kind"] = args["kind"];
			step.query["name"].String() = "";
			step.label = "lookup " + THIEVES_GUILD;
			return step;
		}
		if(!args["name"].isString() || args["name"].String().empty())
		{
			step.error = "'lookup' without 'name'";
			return step;
		}
		step.query["kind"] = args["kind"];
		step.query["name"] = args["name"];
		if(args["kind"].String() == "building")
		{
			bool ok = !args["town"].isNull();
			const int64_t town = parseInt(args["town"], ok);
			if(!ok)
			{
				step.error = "a building lookup needs 'town', one of your towns";
				return step;
			}
			step.query["town"].Integer() = town;
		}
		step.label = "lookup " + args["kind"].String() + " " + args["name"].String();
		return step;
	}
	if(isMapQuery(call.name))
	{
		// Checked when the query runs, by the rules of map format 1
		step.query = args;
		step.label = call.name + queryArguments(args);
		return step;
	}
	if(call.name == "message" && observation.messageRecipients)
	{
		for(const std::string name : {"to", "text"})
		{
			if(!args[name].isString() || args[name].String().empty())
			{
				step.error = "'message' without '" + name + "'";
				return step;
			}
			step.query[name] = args[name];
		}
		// Recipient and length are checked when the message is sent
		step.label = "message to " + args["to"].String();
		return step;
	}
	if(call.name == "read_messages" && observation.messageRecipients)
	{
		if(const JsonNode & player = args["player"]; !player.isNull())
		{
			if(!player.isString() || !vstd::contains(GameConstants::PLAYER_COLOR_NAMES, player.String()))
			{
				step.error = "'player' must be a player colour";
				return step;
			}
			step.query["player"] = player;
		}
		for(const std::string name : {"from_day", "to_day"})
		{
			if(args[name].isNull())
				continue;
			bool ok = true;
			step.query[name].Integer() = parseInt(args[name], ok);
			if(!ok)
			{
				step.error = "'" + name + "' is not an integer";
				return step;
			}
		}
		step.label = call.name + queryArguments(step.query);
		return step;
	}
	const auto * definition = AICore::ActionExecutor::definition(call.name);
	if(!definition)
	{
		step.error = "unknown tool '" + call.name + "'";
		return step;
	}

	JsonNode action;
	action["type"].String() = call.name;
	for(const auto & parameter : definition->parameters)
	{
		const JsonNode & value = args[parameter.name];
		if(value.isNull())
		{
			if(parameter.required)
			{
				step.error = "'" + call.name + "' without '" + parameter.name + "'";
				return step;
			}
			continue;
		}
		if(parameter.kind == "tile")
		{
			std::vector<std::string> parts;
			const std::string text = value.String();
			boost::split(parts, text, boost::is_any_of(", "), boost::token_compress_on);
			JsonNode tile;
			bool ok = parts.size() == 3;
			for(const auto & part : parts)
			{
				try
				{
					size_t used = 0;
					// A move's tile is checked against the map when it runs; spell targets come from the caster's list
					const auto coordinate = std::stoll(part, &used);
					if(used != part.size() || (call.name != "move" && (coordinate < 0 || coordinate > std::numeric_limits<int16_t>::max())))
						ok = false;
					tile.Vector().emplace_back(static_cast<int64_t>(coordinate));
				}
				catch(const std::exception &)
				{
					ok = false;
				}
			}
			if(!ok)
			{
				step.error = "'" + parameter.name + "' is not a tile x,y,z: " + text;
				return step;
			}
			action[parameter.name] = tile;
		}
		else if(parameter.kind == "direction")
		{
			if(!value.isString() || (value.String() != "give" && value.String() != "take" && value.String() != "none"))
			{
				step.error = "'" + parameter.name + "' must be give, take or none";
				return step;
			}
			action[parameter.name].String() = value.String();
		}
		else if(parameter.kind == "resource" || parameter.kind == "artifact" || parameter.kind == "player")
		{
			if(!value.isString() || value.String().empty())
			{
				step.error = "'" + parameter.name + "' must be " + (parameter.kind == "resource" ? "a resource name" : parameter.kind == "artifact" ? "an artifact name" : "a player colour");
				return step;
			}
			action[parameter.name].String() = value.String();
		}
		else
		{
			bool ok = true;
			action[parameter.name].Integer() = parseInt(value, ok);
			if(!ok)
			{
				step.error = "'" + parameter.name + "' is not an integer";
				return step;
			}
			if(parameter.kind == "count" && action[parameter.name].Integer() < 1)
			{
				step.error = "'" + parameter.name + "' must be at least 1";
				return step;
			}
		}
	}
	step.acceptBattle = args["accept_battle"].Bool();
	step.action = action;

	// A short label for prompts and transcripts
	if(call.name == "move")
	{
		const int64_t hero = action["hero"].Integer();
		std::string tile = args["to"].String();
		auto destination = observation.destinations.find(tile);
		std::string what = destination == observation.destinations.end() ? "" : " (" + destination->second.type
			+ (destination->second.object >= 0 ? " #" + std::to_string(destination->second.object) : "") + ")";
		auto name = observation.heroNames.find(hero);
		step.label = "move " + (name == observation.heroNames.end() ? "#" + std::to_string(hero) : name->second) + " to " + tile + what;
	}
	else
	{
		step.label = call.name;
		for(const auto & parameter : definition->parameters)
			if(!action[parameter.name].isNull())
				step.label += " " + parameter.name + "=" + action[parameter.name].toCompactString();
	}
	return step;
}

bool isMapQuery(const std::string & tool)
{
	return tool == "get_map" || tool == "find_path" || tool == "inspect_tile";
}

bool isQueuedQuery(const std::string & tool)
{
	return isMapQuery(tool) || tool == "read_messages";
}

AcceptedReply acceptReply(const std::vector<AiRouter::ToolCall> & calls, const ChatObservation & observation, int & queriesUsed, int maxQueries)
{
	AcceptedReply reply;
	int accepted = 0;
	for(const auto & call : calls)
	{
		reply.openCalls.push_back(call.id);
		PlanStep step = toPlanStep(call, observation);
		if(!step.error.empty())
		{
			reply.rejected.push_back(call.name + ": " + step.error);
			reply.results[call.id] = "refused: " + step.error;
			continue;
		}
		if(step.tool == "note")
		{
			reply.note = step;
			reply.results[call.id] = "noted";
			continue;
		}
		if(step.tool == "lookup" || isQueuedQuery(step.tool))
		{
			// A queued query takes its share now and gives it back if it does not run
			if(queriesUsed >= maxQueries)
			{
				reply.results[call.id] = "refused: no lookups left today";
				continue;
			}
			++queriesUsed;
			++accepted;
			if(step.tool == "lookup")
			{
				reply.lookups.push_back(step);
				continue;
			}
		}
		reply.steps.push_back(step);
		if(step.tool == "end_turn")
			break;
	}
	const bool onlyQueries = std::ranges::all_of(reply.steps, [](const PlanStep & step){ return isQueuedQuery(step.tool); });
	reply.queriesOnly = onlyQueries && accepted > 0;
	return reply;
}

std::pair<std::string, std::string> keptNotes(const std::string & notes, size_t maxChars)
{
	const auto kept = AICore::GameReference::truncateText(notes, maxChars, "");
	if(kept.size() == notes.size())
		return {notes, "noted"};
	return {kept, "noted (truncated from " + std::to_string(TextOperations::getUnicodeCharactersCount(notes)) + " to " + std::to_string(maxChars) + " characters)"};
}

bool needsNewSummary(bool queriesOnly, bool noteOnly, const std::string & interruption)
{
	return !(queriesOnly || noteOnly) || !interruption.empty();
}

int dropSteps(std::deque<PlanStep> & steps)
{
	const auto reserved = std::ranges::count_if(steps, [](const PlanStep & step){ return isQueuedQuery(step.tool); });
	steps.clear();
	return static_cast<int>(reserved);
}

std::string callResult(const std::map<std::string, std::string> & results, const std::string & callId, const std::string & interruption)
{
	auto result = results.find(callId);
	if(result != results.end())
		return result->second;
	return "not run: " + (interruption.empty() ? std::string("the reply's other calls ran first") : "interrupted (" + interruption + ")");
}

std::string battleSkipReason(const JsonNode & state, const PlanStep & step, const std::set<int64_t> & attackers, double ratio)
{
	if(step.tool != "move" || step.acceptBattle)
		return {};
	const JsonNode * hero = nullptr;
	for(const auto & candidate : state["heroes"].Vector())
		if(candidate["id"].Integer() == step.action["hero"].Integer())
			hero = &candidate;
	if(!hero)
		return {};
	const int64_t heroStrength = (*hero)["strength"].Integer();
	auto tooStrong = [&](const JsonNode * army)
	{
		return army && static_cast<double>((*army)["strength"].Integer()) > ratio * static_cast<double>(heroStrength);
	};

	// The monster, hero, town or guarded object on the destination, if it is not ours; else the strongest attacker
	const std::string me = state["player"].String();
	const JsonNode * defender = nullptr;
	const JsonNode * guard = nullptr;
	for(const auto & object : state["objects"].Vector())
	{
		if(vstd::contains(state["game"]["allies"].Vector(), object["owner"]))
			continue;
		if(object["pos"] == step.action["to"] && object["owner"].String() != me && object["strength"].Integer() > 0
			&& (!defender || object["strength"].Integer() > (*defender)["strength"].Integer()))
			defender = &object;
		if(attackers.count(object["id"].Integer()) && (!guard || object["strength"].Integer() > (*guard)["strength"].Integer()))
			guard = &object;
	}
	std::string reason;
	if(tooStrong(defender))
		reason = "defended by strength " + std::to_string((*defender)["strength"].Integer());
	else if(tooStrong(guard))
		reason = "the monster at " + tileText((*guard)["pos"]) + " attacks the hero on the way, strength " + std::to_string((*guard)["strength"].Integer());
	else
		return {};
	return reason + " against the hero's " + std::to_string(heroStrength);
}

JsonNode compactConversation(const JsonNode & conversation)
{
	size_t lastUser = 0;
	const auto & messages = conversation.Vector();
	for(size_t i = 0; i < messages.size(); ++i)
		if(messages[i]["role"].String() == "user")
			lastUser = i;
	JsonNode result;
	result.Vector();
	for(size_t i = 0; i < messages.size(); ++i)
	{
		JsonNode message = messages[i];
		if(message["role"].String() == "user" && i != lastUser)
			message["content"].String() = "(a summary of the game at that point; the newest one is below)";
		result.Vector().push_back(message);
	}
	return result;
}

namespace
{
std::string lossesText(const JsonNode & losses)
{
	std::vector<std::string> stacks;
	for(const auto & stack : losses.Vector())
		stacks.push_back(std::to_string(stack["count"].Integer()) + " " + shortKey(stack["creature"].String()));
	return stacks.empty() ? "none" : boost::algorithm::join(stacks, ", ");
}

std::string battleText(const JsonNode & event)
{
	std::string text = "battle at " + tileText(event["pos"]);
	if(!event["town"].isNull())
		text += " (siege of " + event["town"].String() + ")";
	text += ": " + (event["hero"].isNull() ? std::string("your garrison") : "your hero " + event["hero"].String()) + " against ";
	const std::string & enemy = event["enemy_player"].String();
	if(!event["enemy_hero"].isNull())
		text += enemy + " hero " + event["enemy_hero"].String();
	else
		text += enemy == "neutral" ? "neutral creatures" : enemy + " troops";
	static const std::map<std::string, std::string> outcomes = {
		{"won", "won"}, {"lost", "lost"}, {"retreated", "you retreated"}, {"surrendered", "you surrendered"},
		{"enemy_retreated", "won, the enemy retreated"}, {"enemy_surrendered", "won, the enemy surrendered"}, {"draw", "draw"}};
	const auto outcome = outcomes.find(event["outcome"].String());
	text += ": " + (outcome == outcomes.end() ? event["outcome"].String() : outcome->second);
	text += "; your losses: " + lossesText(event["losses"]) + "; enemy losses: " + lossesText(event["enemy_losses"]);
	if(event["experience"].isNumber())
		text += "; +" + std::to_string(event["experience"].Integer()) + " experience";
	return text;
}

std::string heroMovedText(const JsonNode & event)
{
	const std::string from = tileText(event["from"]);
	const std::string to = tileText(event["to"]);
	std::string text = event["player"].String() + " hero " + event["hero"].String();
	if(event["from_fog"].Bool())
	{
		text += " came out of the fog at " + from;
		if(to != from)
			text += " and moved to " + to;
	}
	else
	{
		text += " moved from " + from;
		if(to != from || !event["into_fog"].Bool())
			text += " to " + to;
	}
	if(event["into_fog"].Bool())
		text += " and disappeared into the fog";
	if(event["strength"].isNumber())
		text += " (strength ~" + std::to_string(event["strength"].Integer()) + ")";
	return text;
}

}

std::string parameterName(const std::string & key)
{
	std::string name = shortKey(key);
	for(char & c : name)
		if(!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-')
			c = '_';
	return name;
}

std::string eventText(const JsonNode & event)
{
	const std::string & type = event["type"].String();
	if(type == "hero_moved")
		return heroMovedText(event);
	if(type == "owner_changed")
	{
		const std::string what = "your " + event["object"].String() + " #" + std::to_string(event["id"].Integer()) + " at " + tileText(event["pos"]);
		if(event["owner"].isNull())
			return what + " is no longer yours";
		if(event["owner"].String() == "neutral")
			return what + " became neutral";
		return what + " was taken by " + event["owner"].String();
	}
	if(type == "battle")
		return battleText(event);
	if(type == "message")
	{
		std::vector<std::string> components;
		for(const auto & component : event["components"].Vector())
			components.push_back(component.String());
		std::string text = "message: " + (event["text"].String().empty() ? std::string("(no text)") : event["text"].String());
		if(!components.empty())
			text += " [" + boost::algorithm::join(components, ", ") + "]";
		return text;
	}
	if(type == "player_left")
		return event["player"].String() + (event["victory"].Bool() ? " won the game" : " was defeated and left the game");
	if(type == "dropped")
		return std::to_string(event["count"].Integer()) + " more events not listed";
	return type;
}

std::string eventList(const std::vector<std::string> & events, const PromptLibrary & prompts, size_t maxLines, const std::string & empty)
{
	if(events.empty())
		return empty;
	std::vector<std::string> lines;
	const size_t first = events.size() > maxLines ? events.size() - maxLines : 0;
	if(first > 0)
		lines.push_back(PromptLibrary::fill(prompts.line("lastTurn"), {{"text", "(" + std::to_string(first) + " earlier events not shown)"}}));
	for(size_t i = first; i < events.size(); ++i)
		lines.push_back(PromptLibrary::fill(prompts.line("lastTurn"), {{"text", events[i]}}));
	return boost::algorithm::join(lines, "\n");
}

DialogPrompt dialogPrompt(const JsonNode & question, const PromptLibrary & prompts)
{
	DialogPrompt result;
	auto & values = result.values;
	const std::string & kind = question["kind"].String();
	const JsonNode & hero = question["hero_state"];

	std::string context;
	if(!question["resources"].isNull())
	{
		std::string resources;
		for(const auto & resource : RESOURCE_ORDER)
			resources += (resources.empty() ? "" : ", ") + resource + " " + std::to_string(question["resources"][resource].Integer());
		context += "Resources: " + resources + "\n";
	}
	if(!hero.isNull())
	{
		context += "Hero:\n" + joinLines(heroSummaryLines(hero, prompts, {})) + "\n";
		if(kind == "level_up" || kind == "university")
			context += "Secondary skills: " + std::to_string(hero["skills"].Vector().size()) + " of " + std::to_string(question["max_skills"].Integer()) + " slots used\n";
	}
	values["context"] = context.empty() ? "" : context + "\n";

	if(kind == "recruit")
	{
		std::vector<std::string> offers;
		JsonNode properties;
		for(const auto & offer : question["offers"].Vector())
		{
			if(offer["available"].Integer() <= 0)
				continue;
			const std::string name = parameterName(offer["creature"].String());
			std::string line = name + ": " + std::to_string(offer["available"].Integer()) + " available, " + costText(offer["cost"]) + " each";
			if(offer["war_machine"].Bool())
				line += ", war machine (no army slot)";
			else if(offer["speed"].isNumber())
				line += ", speed " + std::to_string(offer["speed"].Integer());
			offers.push_back(line);
			properties[name]["type"].String() = "integer";
			properties[name]["minimum"].Integer() = 0;
			properties[name]["maximum"].Integer() = offer["available"].Integer();
		}
		values["question"] = "A creature dwelling offers creatures to " + (hero.isNull() ? std::string("your hero") : hero["name"].String())
			+ ". How many of each do you recruit?";
		values["choices"] = joinLines(offers, "nothing is available");
		result.toolName = "recruit_creatures";
		result.tool = functionTool(result.toolName, prompts.toolDescription(result.toolName), properties, {});
		values["tool"] = result.toolName;
		return result;
	}

	if(kind == "level_up")
	{
		values["question"] = (hero.isNull() ? "Hero #" + std::to_string(question["hero"].Integer())
			: hero["name"].String() + " (" + shortKey(hero["hero_class"].String()) + ")")
			+ " reached level " + std::to_string(question["level"].Integer()) + " (+1 " + question["primary_skill"].String() + ") and can learn one secondary skill.";
	}
	else if(kind == "university")
	{
		values["question"] = (hero.isNull() ? std::string("Your hero") : hero["name"].String()) + " visits a university, which teaches secondary skills for "
			+ std::to_string(question["cost"].Integer()) + " gold each. Learn one of these skills, or close the window (0)?";
	}
	else
	{
		std::string text = AICore::GameReference::truncateText(AICore::GameReference::plainText(question["text"].String()), 600);
		std::vector<std::string> components;
		for(const auto & component : question["components"].Vector())
			components.push_back(component.String());
		if(!components.empty())
			text += " (" + boost::algorithm::join(components, ", ") + ")";
		values["question"] = text.empty() ? kind : text;
	}
	std::vector<std::string> choices;
	JsonNode allowed;
	static const std::map<std::string, std::string> nextLevel = {{"basic", "advanced"}, {"advanced", "expert"}};
	for(const auto & choice : question["choices"].Vector())
	{
		std::string line = std::to_string(choice["value"].Integer()) + ": " + (kind == "level_up" || kind == "university" ? shortKey(choice["label"].String()) : choice["label"].String());
		const std::string & current = choice["current_level"].String();
		if(current == "none")
			line += " (new skill)";
		else if(auto next = nextLevel.find(current); next != nextLevel.end())
			line += " (upgrades " + current + " to " + next->second + ")";
		choices.push_back(line);
		allowed.Vector().push_back(choice["value"]);
	}
	values["choices"] = joinLines(choices);
	JsonNode properties;
	properties["value"]["type"].String() = "integer";
	properties["value"]["enum"] = allowed;
	result.toolName = "answer";
	result.tool = functionTool(result.toolName, prompts.toolDescription(result.toolName), properties, {"value"});
	values["tool"] = result.toolName;
	return result;
}

JsonNode referenceLookupTool(const PromptLibrary & prompts)
{
	JsonNode properties;
	properties["kind"]["type"].String() = "string";
	for(const auto & kind : AICore::GameReference::lookupKinds())
		if(kind != "building")
			properties["kind"]["enum"].Vector().emplace_back(kind);
	properties["name"]["type"].String() = "string";
	properties["name"]["description"].String() = "name or key shown in the prompt";
	return functionTool("lookup", prompts.toolDescription("dialog_lookup"), properties, {"kind", "name"});
}

RecruitOrders recruitOrders(const JsonNode & question, const JsonNode & arguments)
{
	RecruitOrders result;
	result.orders.Vector();
	JsonNode left = question["resources"];
	std::set<std::string> armyCreatures;
	for(const auto & stack : question["hero_state"]["army"].Vector())
		armyCreatures.insert(stack["creature"].String());
	int64_t freeSlots = question["hero_state"].isNull() ? std::numeric_limits<int64_t>::max()
		: question["hero_state"]["slots"].Integer() - question["hero_state"]["slots_used"].Integer();

	std::vector<std::string> recruited;
	bool cut = false;
	for(const auto & offer : question["offers"].Vector())
	{
		const JsonNode & asked = arguments[parameterName(offer["creature"].String())];
		if(!asked.isNumber() || asked.Integer() <= 0)
			continue;
		int64_t amount = std::min(asked.Integer(), offer["available"].Integer());
		for(const auto & resource : RESOURCE_ORDER)
			if(const int64_t price = offer["cost"][resource].Integer(); price > 0)
				amount = std::min(amount, left[resource].Integer() / price);
		const bool newStack = !offer["war_machine"].Bool() && !armyCreatures.count(offer["creature"].String());
		if(newStack && freeSlots <= 0)
			amount = 0;
		cut = cut || amount < asked.Integer();
		if(amount <= 0)
			continue;
		for(const auto & resource : RESOURCE_ORDER)
			left[resource].Integer() -= amount * offer["cost"][resource].Integer();
		if(newStack)
		{
			--freeSlots;
			armyCreatures.insert(offer["creature"].String());
		}
		JsonNode order;
		order["creature"].Integer() = offer["creature_id"].Integer();
		order["amount"].Integer() = amount;
		result.orders.Vector().push_back(order);
		recruited.push_back(std::to_string(amount) + " " + shortKey(offer["creature"].String()));
	}
	result.text = "recruited " + (recruited.empty() ? std::string("nothing") : boost::algorithm::join(recruited, ", "));
	if(cut)
		result.text += " (amounts cut to what is available, what the resources pay for and the free army slots)";
	return result;
}
