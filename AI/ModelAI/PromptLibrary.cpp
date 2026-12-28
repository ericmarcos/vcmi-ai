/*
 * PromptLibrary.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "PromptLibrary.h"
#include "../AICore/GameReference.h"

#include "../../lib/filesystem/Filesystem.h"

namespace
{
std::string replaceMarkers(const std::string & text, const std::string & open, const std::string & close, const std::map<std::string, std::string> & values)
{
	std::string result;
	result.reserve(text.size());
	size_t pos = 0;
	while(pos < text.size())
	{
		size_t start = text.find(open, pos);
		if(start == std::string::npos)
		{
			result.append(text, pos, std::string::npos);
			break;
		}
		size_t end = text.find(close, start + open.size());
		if(end == std::string::npos)
		{
			result.append(text, pos, std::string::npos);
			break;
		}
		const std::string name = text.substr(start + open.size(), end - start - open.size());
		// only plain names are markers; anything else (JSON in a prompt, say) is kept as is
		const bool plain = !name.empty() && std::all_of(name.begin(), name.end(), [](char c){ return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
		result.append(text, pos, start - pos);
		if(plain)
		{
			auto it = values.find(name);
			if(it != values.end())
				result += it->second;
		}
		else
			result.append(text, start, end + close.size() - start);
		pos = end + close.size();
	}
	return result;
}
}

PromptLibrary PromptLibrary::load(std::vector<std::string> & problems)
{
	PromptLibrary result;
	const JsonPath settingsPath = JsonPath::builtin("config/ai/chat");
	if(!CResourceHandler::get()->existsResource(settingsPath))
	{
		problems.push_back("config/ai/chat.json is missing");
		return result;
	}
	result.settings = JsonNode(settingsPath);
	checkLimits(result.settings, problems);
	for(const auto & [name, file] : result.settings["prompts"].Struct())
	{
		const TextPath path = TextPath::builtin(file.String());
		if(!CResourceHandler::get()->existsResource(path))
		{
			problems.push_back("prompt file " + file.String() + " is missing");
			continue;
		}
		auto [data, size] = CResourceHandler::get()->load(path)->readAll();
		result.prompts[name] = std::string(reinterpret_cast<const char *>(data.get()), size);
	}
	return result;
}

void PromptLibrary::checkLimits(JsonNode & settings, std::vector<std::string> & problems)
{
	// Limits with a range: name, smallest and largest value; a bad value falls back to the default of its reader
	const std::vector<std::tuple<std::string, int64_t, int64_t>> ranges = {
		{"maxEventLines", 1, std::numeric_limits<int32_t>::max()},
		{"battleLookups", 0, std::numeric_limits<int16_t>::max()},
		{"dialogLookups", 0, std::numeric_limits<int16_t>::max()},
		{"minimapCells", 1, std::numeric_limits<int32_t>::max()},
		{"mapMaxChars", 1, std::numeric_limits<int32_t>::max()},
		{"inspectMaxChars", 1, std::numeric_limits<int32_t>::max()},
		{"messageMaxChars", 1, std::numeric_limits<int32_t>::max()},
		{"messagesInPrompt", 0, std::numeric_limits<int32_t>::max()},
		{"messagesReadMaxChars", 1, std::numeric_limits<int32_t>::max()},
		{"autoMaps", 0, 1},
		{"mapRadius", 0, std::numeric_limits<int16_t>::max()},
		{"mapMergeMax", 1, std::numeric_limits<int16_t>::max()},
		{"decisionMapMaxTiles", 0, std::numeric_limits<int32_t>::max()}};
	for(const auto & [name, lowest, highest] : ranges)
	{
		const JsonNode & value = settings["limits"][name];
		if(value.isNull())
			continue;
		if(value.getType() != JsonNode::JsonType::DATA_INTEGER || value.Integer() < lowest || value.Integer() > highest)
		{
			problems.push_back("config/ai/chat.json: limits." + name + " is " + value.toCompactString() + ", not an integer from "
				+ std::to_string(lowest) + " to " + std::to_string(highest) + "; the default is used");
			settings["limits"].Struct().erase(name);
		}
	}
}

PromptLibrary PromptLibrary::fromData(const JsonNode & settings, const std::map<std::string, std::string> & prompts)
{
	PromptLibrary result;
	result.settings = settings;
	result.prompts = prompts;
	return result;
}

std::string PromptLibrary::version() const
{
	return settings["version"].String().empty() ? "unversioned" : settings["version"].String();
}

const std::string & PromptLibrary::prompt(const std::string & name) const
{
	static const std::string empty;
	auto it = prompts.find(name);
	return it == prompts.end() ? empty : it->second;
}

double PromptLibrary::limit(const std::string & name, double fallback) const
{
	const JsonNode & value = settings["limits"][name];
	return value.isNumber() ? value.Float() : fallback;
}

std::string PromptLibrary::line(const std::string & name) const
{
	return settings["lines"][name].String();
}

std::string PromptLibrary::toolDescription(const std::string & name) const
{
	return settings["tools"][name].String();
}

bool PromptLibrary::autoMaps() const
{
	return limit("autoMaps", 1) != 0;
}

void PromptLibrary::stampSettings(JsonNode & entry) const
{
	entry["template_version"].String() = version();
	entry["auto_maps"].Integer() = autoMaps() ? 1 : 0;
}

bool PromptLibrary::chatMessages() const
{
	const JsonNode & value = settings["chatMessages"];
	return value.isNull() || value.Bool();
}

std::string PromptLibrary::render(const std::string & text, const std::map<std::string, std::string> & values)
{
	return replaceMarkers(text, "{{", "}}", values);
}

std::string PromptLibrary::fill(const std::string & format, const std::map<std::string, std::string> & values)
{
	return replaceMarkers(format, "{", "}", values);
}

std::map<std::string, std::string> PromptLibrary::gameValues(const JsonNode & game, const std::string & player)
{
	auto joined = [](const JsonNode & list)
	{
		std::string text;
		for(const auto & entry : list.Vector())
			text += (text.empty() ? "" : ", ") + entry.String();
		return text;
	};
	auto sentence = [](std::string text)
	{
		while(!text.empty() && (text.back() == '.' || text.back() == ' '))
			text.pop_back();
		return text.empty() ? std::string("not stated") : text;
	};

	std::map<std::string, std::string> values;
	values["player"] = player;
	std::string opponents = "Enemies: " + (game["enemies"].Vector().empty() ? std::string("none") : joined(game["enemies"])) + ".";
	if(!game["allies"].Vector().empty())
		opponents += " Allies: " + joined(game["allies"]) + ".";
	values["opponents"] = opponents;
	values["map_size"] = game["map_size"].String().empty() ? "of unknown size" : game["map_size"].String() + " tiles";
	values["victory"] = sentence(game["victory"].String());
	values["defeat"] = sentence(game["defeat"].String());
	const int64_t daysWithoutTown = game["days_without_town_limit"].Integer();
	values["days_without_town_rule"] = game["days_without_town_limit"].isNull() ? ""
		: " A player who has no town for " + std::to_string(daysWithoutTown) + " days in a row also loses.";
	const int64_t dayLimit = game["day_limit"].Integer();
	values["day_limit"] = dayLimit > 0 ? "If nobody has won by the end of day " + std::to_string(dayLimit) + ", the game ends with no winner."
		: "There is no day limit.";
	values["hero_cap"] = std::to_string(game["hero_cap"].Integer());
	values["hero_cost"] = std::to_string(game["hero_cost"].Integer());
	const int64_t buildings = game["buildings_per_day"].Integer();
	values["buildings_per_day"] = std::to_string(buildings) + (buildings == 1 ? " structure" : " structures");

	const std::string description = AICore::GameReference::truncateText(game["description"].String(), 600);
	values["map_description"] = description.empty() ? "none" : description;

	// Movement points by the speed of the slowest creature: "speed 0: 1300, 1: 1360, ..., 11 or more: 2000"
	auto pointsBySpeed = [](const JsonNode & points)
	{
		const auto & list = points.Vector();
		if(list.size() == 1)
			return std::to_string(list.front().Integer());
		std::string text;
		for(size_t speed = 0; speed < list.size(); ++speed)
			text += (speed == 0 ? "speed " : ", ") + std::to_string(speed) + (speed + 1 == list.size() ? " or more" : "") + ": " + std::to_string(list[speed].Integer());
		return text;
	};
	const JsonNode & movement = game["movement"];
	values["movement_points"] = movement["land"].Vector().empty() ? "not stated" : pointsBySpeed(movement["land"]);
	values["sea_movement_points"] = movement["sea"].Vector().empty() ? "not stated" : pointsBySpeed(movement["sea"]);
	values["base_cost"] = std::to_string(movement["base_cost"].Integer());
	auto shortKey = [](const std::string & key)
	{
		const size_t colon = key.rfind(':');
		return colon == std::string::npos ? key : key.substr(colon + 1);
	};
	std::map<int64_t, std::vector<std::string>> terrainsByCost;
	for(const auto & [terrain, cost] : movement["terrain_cost"].Struct())
		terrainsByCost[cost.Integer()].push_back(shortKey(terrain));
	std::string terrains;
	for(const auto & [cost, names] : terrainsByCost)
		terrains += (terrains.empty() ? "" : "; ") + boost::algorithm::join(names, ", ") + " " + std::to_string(cost);
	values["terrain_costs"] = terrains.empty() ? "not stated" : terrains;
	std::string roads;
	for(const auto & [road, cost] : movement["road_cost"].Struct())
		roads += (roads.empty() ? "" : ", ") + shortKey(road) + " " + std::to_string(cost.Integer());
	values["road_costs"] = roads.empty() ? "not stated" : roads;
	values["mana_per_day"] = game["mana_per_day"].isNull() ? "some" : std::to_string(game["mana_per_day"].Integer());
	std::string boat;
	for(const auto & [resource, amount] : game["boat_cost"].Struct())
		if(amount.Integer() > 0)
			boat += (boat.empty() ? "" : " and ") + std::to_string(amount.Integer()) + " " + resource;
	values["boat_cost"] = boat.empty() ? "the price the shipyard shows" : boat;
	return values;
}
