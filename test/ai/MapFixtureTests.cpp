/*
 * MapFixtureTests.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"

#include "../../AI/AICore/MapGrid.h"
#include "../../AI/ModelAI/ChatObservation.h"
#include "../../AI/ModelAI/PromptLibrary.h"
#include "../../lib/ai/AiTypes.h"
#ifdef ENABLE_LIBCURL
#include "../../lib/ai/DecisionClients.h"
#endif

// The conformance fixtures of map format 1 (test/ai/mapFixtures, copied unchanged from heroes-bench) run
// against the functions the game uses, from a MapGrid filled from each fixture's world
using namespace AICore;

namespace
{
std::string readFile(const std::string & path)
{
	std::ifstream file(path, std::ios::binary);
	if(!file)
		throw std::runtime_error("cannot read " + path);
	std::stringstream text;
	text << file.rdbuf();
	return text.str();
}

JsonNode parseStrict(const std::string & text, const std::string & name)
{
	JsonParsingSettings settings;
	settings.mode = JsonParsingSettings::JsonFormatMode::JSON;
	settings.strict = true;
	return JsonNode(text.data(), text.size(), settings, name);
}

JsonNode fixture(const std::string & name)
{
	return parseStrict(readFile(std::string(VCMI_AI_MAP_FIXTURES) + "/" + name), name);
}

const MapSymbols & symbols()
{
	static const MapSymbols table = MapSymbols::fromJson(parseStrict(readFile(VCMI_AI_MAP_SYMBOLS), "map-symbols.json"));
	return table;
}

std::string joinedLines(const JsonNode & lines)
{
	std::vector<std::string> result;
	for(const auto & line : lines.Vector())
		result.push_back(line.String());
	return boost::algorithm::join(result, "\n");
}

int3 tileOf(const JsonNode & node)
{
	return int3(static_cast<int>(node[0].Integer()), static_cast<int>(node[1].Integer()), static_cast<int>(node[2].Integer()));
}

/// A rendering fixture's world as the game would have built it
struct FixtureWorld
{
	MapGrid grid{0, 0, 0};
	MapRows rows;
	std::vector<std::string> otherTerrains;
};

FixtureWorld worldOf(const JsonNode & world)
{
	const int width = static_cast<int>(world["width"].Integer());
	const int height = static_cast<int>(world["height"].Integer());
	const int levels = static_cast<int>(world["levels"].Vector().size());
	FixtureWorld result;
	result.grid = MapGrid(width, height, levels);
	for(const auto & [code, name] : world["other_terrains"].Struct())
		result.otherTerrains.push_back(name.String());

	for(int z = 0; z < levels; ++z)
	{
		const JsonNode & level = world["levels"].Vector().at(z);
		std::map<std::string, std::vector<std::string>> layers;
		for(const std::string name : {"terrain", "roads", "obstacles", "explored"})
		{
			const JsonNode & layer = level[name];
			const std::string fill = name == "explored" ? "1" : ".";
			if(layer.isVector())
				for(const auto & row : layer.Vector())
					layers[name].push_back(row.String());
			else
				layers[name].assign(height, std::string(width, (layer.isString() ? layer.String() : fill).at(0)));
		}
		for(const auto & patch : level["patches"].Vector())
			for(int y = static_cast<int>(patch["y0"].Integer()); y <= patch["y1"].Integer(); ++y)
				for(int x = static_cast<int>(patch["x0"].Integer()); x <= patch["x1"].Integer(); ++x)
					layers.at(patch["layer"].String()).at(y).at(x) = patch["value"].String().at(0);

		for(int y = 0; y < height; ++y)
			for(int x = 0; x < width; ++x)
			{
				MapTile & tile = result.grid.at(int3(x, y, z));
				const char terrain = layers.at("terrain").at(y).at(x);
				tile.terrain = world["other_terrains"][std::string(1, terrain)].isNull() ? terrain : symbols().terrain("other");
				tile.explored = layers.at("explored").at(y).at(x) == '1';
				if(layers.at("roads").at(y).at(x) == '=')
					tile.road = symbols().road();
				const char obstacle = layers.at("obstacles").at(y).at(x);
				if(obstacle != '.')
					tile.obstacle = symbols().obstacle(std::string(1, obstacle));
			}
	}
	for(const auto & object : world["objects"].Vector())
	{
		const int3 pos(static_cast<int>(object["x"].Integer()), static_cast<int>(object["y"].Integer()), static_cast<int>(object["z"].Integer()));
		MapTile & tile = result.grid.at(pos);
		tile.object = symbols().drawnObject(tile.object, symbols().object(object["name"].String()));
		if(object["name"].String() == "own_town")
			result.rows.ownTowns.push_back(pos);
	}
	for(const auto & hero : world["heroes"].Vector())
	{
		const int3 pos(static_cast<int>(hero["x"].Integer()), static_cast<int>(hero["y"].Integer()), static_cast<int>(hero["z"].Integer()));
		MapTile & tile = result.grid.at(pos);
		if(hero["owner"].String() == "own")
		{
			tile.hero = symbols().ownHero();
			result.rows.ownHeroes.push_back(pos);
		}
		else if(tile.hero == ' ')
			tile.hero = symbols().otherHero();
	}
	result.rows.width = width;
	result.rows.height = height;
	result.rows.levels = result.grid.drawnRows();
	result.rows.minimapStep = minimapStep(width, height, 24);
	result.rows.minimap = result.grid.minimapCells(result.rows.minimapStep, symbols());
	return result;
}

std::string minimapText(const FixtureWorld & world, int cells)
{
	const int step = minimapStep(world.rows.width, world.rows.height, cells);
	const auto levels = world.grid.minimapCells(step, symbols());
	std::vector<std::string> blocks;
	for(size_t z = 0; z < levels.size(); ++z)
		blocks.push_back(minimapBlock(world.rows.width, world.rows.height, static_cast<int>(z), step, levels[z]));
	return joinMapBlocks(blocks);
}

/// Runs every case of a rendering fixture; returns the number of cases
size_t runRenderingFixture(const std::string & name)
{
	const JsonNode file = fixture(name);
	EXPECT_EQ(file["format"].String(), "map format 1");
	const FixtureWorld world = worldOf(file["world"]);
	for(const auto & testCase : file["cases"].Vector())
	{
		SCOPED_TRACE(name + ": " + testCase["name"].String());
		const std::string & kind = testCase["kind"].String();
		const std::string expected = joinedLines(testCase["expected_lines"]);
		if(kind == "get_map")
		{
			const MapReply reply = getMap(world.rows, testCase["args"], 20000);
			if(testCase["expected_error"].isNull())
			{
				EXPECT_FALSE(reply.error) << reply.text;
				EXPECT_EQ(reply.text, expected);
			}
			else
			{
				EXPECT_TRUE(reply.error);
				EXPECT_EQ(reply.text, testCase["expected_error"].String());
			}
		}
		else if(kind == "auto_windows")
		{
			std::vector<int3> centres;
			if(testCase["centers"].isNull())
			{
				centres = world.rows.ownHeroes;
				centres.insert(centres.end(), world.rows.ownTowns.begin(), world.rows.ownTowns.end());
			}
			else
				for(const auto & centre : testCase["centers"].Vector())
					centres.push_back(tileOf(centre));
			const auto windows = automaticWindows(world.rows, centres, 10, 31);
			std::vector<MapWindow> expectedWindows;
			for(const auto & window : testCase["expected_windows"].Vector())
				expectedWindows.push_back({static_cast<int>(window["z"].Integer()), static_cast<int>(window["x0"].Integer()), static_cast<int>(window["y0"].Integer()),
					static_cast<int>(window["x1"].Integer()), static_cast<int>(window["y1"].Integer())});
			EXPECT_TRUE(windows == expectedWindows);
			std::vector<std::string> blocks;
			for(const auto & window : windows)
				blocks.push_back(windowBlock(world.rows, window));
			EXPECT_EQ(joinMapBlocks(blocks), expected);
		}
		else if(kind == "minimap")
			EXPECT_EQ(minimapText(world, testCase["cells"].isNull() ? 24 : static_cast<int>(testCase["cells"].Integer())), expected);
		else if(kind == "auto_maps")
			EXPECT_EQ(automaticMapText(world.rows, 10, 31), expected);
		else if(kind == "legend")
			EXPECT_EQ(symbols().legend(world.otherTerrains), expected);
		else
			ADD_FAILURE() << "unknown case kind " << kind;
	}
	return file["cases"].Vector().size();
}

/// A protocol v2 state holding a fixture world's map, own heroes and own towns
JsonNode stateOf(const FixtureWorld & world)
{
	JsonNode state;
	state["player"].String() = "red";
	JsonNode & map = state["map"];
	map["width"].Integer() = world.rows.width;
	map["height"].Integer() = world.rows.height;
	map["minimap"]["step"].Integer() = world.rows.minimapStep;
	for(const auto & [target, levels] : {std::pair(&map["levels"], &world.rows.levels), std::pair(&map["minimap"]["levels"], &world.rows.minimap)})
		for(const auto & level : *levels)
		{
			JsonNode rows;
			for(const auto & row : level)
				rows.Vector().emplace_back(row);
			target->Vector().push_back(rows);
		}
	int64_t id = 1;
	for(const auto & [list, tiles] : {std::pair("heroes", &world.rows.ownHeroes), std::pair("towns", &world.rows.ownTowns)})
		for(const auto & tile : *tiles)
		{
			JsonNode entry;
			entry["id"].Integer() = id++;
			for(int value : {tile.x, tile.y, tile.z})
				entry["pos"].Vector().emplace_back(static_cast<int64_t>(value));
			state[list].Vector().push_back(entry);
		}
	return state;
}

PromptLibrary promptsWith(const std::string & limits)
{
	return PromptLibrary::fromData(parseStrict(R"({"version": "test", "lines": {"autoMaps": "Map:\n{maps}"}, "limits": )" + limits + "}", "chat.json"),
		{{"turn", "{{frontier}}\n\n{{auto_maps}}Yesterday:"}});
}

/// The expected text of a rendering fixture's case
std::string expectedText(const std::string & file, const std::string & caseName)
{
	const JsonNode cases = fixture(file)["cases"];
	for(const auto & testCase : cases.Vector())
		if(testCase["name"].String() == caseName)
			return joinedLines(testCase["expected_lines"]);
	throw std::runtime_error(file + " has no case " + caseName);
}

Route routeOf(const JsonNode & route, const int3 & start)
{
	if(route.isNull())
		return std::nullopt;
	std::vector<RouteStep> steps;
	int3 last = start;
	for(const auto & step : route.Vector())
	{
		const std::string & kind = step["kind"].String();
		RouteStep converted;
		converted.charge = static_cast<int>(step["cost"].Integer());
		converted.day = static_cast<int>(step["day"].Integer());
		if(kind == "walk_run")
		{
			for(int64_t i = 0; i < step["count"].Integer(); ++i)
			{
				converted.tile = last + int3(static_cast<int>(step["dx"].Integer()), static_cast<int>(step["dy"].Integer()), 0);
				last = converted.tile;
				steps.push_back(converted);
			}
			continue;
		}
		if(kind == "teleport")
		{
			converted.teleport = true;
			converted.entrance = tileOf(step["entrance"]);
			converted.tile = tileOf(step["exit"]);
		}
		else
			converted.tile = tileOf(step["to"]);
		last = converted.tile;
		steps.push_back(converted);
	}
	return steps;
}
}

TEST(MapFixtureTest, symbolTableIsTheSharedOne)
{
	EXPECT_EQ(symbols().legend({}).size(), joinedLines(parseStrict(readFile(VCMI_AI_MAP_SYMBOLS), "")["legend"]).size());
	EXPECT_THROW(MapSymbols::fromJson(parseStrict(R"({"format": "map format 2"})", "")), std::runtime_error);
}

TEST(MapFixtureTest, renderingFixtures)
{
	const std::map<std::string, size_t> counts = {
		{"rendering_corner.json", 2}, {"rendering_large.json", 11}, {"rendering_merge.json", 5}, {"rendering_no_heroes.json", 4},
		{"rendering_one_level.json", 7}, {"rendering_other_terrain.json", 3}, {"rendering_symbols.json", 26},
		{"rendering_three_levels.json", 8}, {"rendering_windows.json", 6}};
	for(const auto & [name, count] : counts)
		EXPECT_EQ(runRenderingFixture(name), count) << name;
}

TEST(MapFixtureTest, summariesCarryTheAutomaticMapsOfTheFixtures)
{
	const PromptLibrary on = promptsWith(R"({"autoMaps": 1})");
	const PromptLibrary off = promptsWith(R"({"autoMaps": 0})");
	for(const std::string name : {"rendering_no_heroes.json", "rendering_one_level.json", "rendering_symbols.json", "rendering_three_levels.json"})
	{
		SCOPED_TRACE(name);
		const JsonNode state = stateOf(worldOf(fixture(name)["world"]));
		const std::string expected = expectedText(name, name == "rendering_no_heroes.json" ? "auto_maps_without_windows" : "auto_maps");
		const ChatObservation observation = ChatObservation::build(state, on);
		EXPECT_EQ(observation.values.at("auto_maps"), "Map:\n" + expected + "\n\n");
		const std::string summary = PromptLibrary::render(on.prompt("turn"), observation.values);
		EXPECT_NE(summary.find("\n" + expected + "\n\nYesterday:"), std::string::npos) << summary;

		const ChatObservation without = ChatObservation::build(state, off);
		EXPECT_EQ(without.values.at("auto_maps"), "");
		EXPECT_EQ(PromptLibrary::render(off.prompt("turn"), without.values).find("minimap"), std::string::npos);

		// What the chat client sends: the messages as compact JSON, whose decoded text keeps the line breaks
		JsonNode message;
		message["role"].String() = "user";
		message["content"].String() = summary;
		const std::string body = message.toCompactString();
		EXPECT_NE(body.find(boost::algorithm::replace_all_copy(expected, "\n", "\\n")), std::string::npos);
		EXPECT_EQ(parseStrict(body, "body")["content"].String(), summary);
	}
}

TEST(MapFixtureTest, decisionModelsGetTheWholeMapUpToTheTileLimit)
{
	// rendering_symbols: 20x12 on two levels, 480 tiles
	const MapRows rows = mapRowsFromState(stateOf(worldOf(fixture("rendering_symbols.json")["world"])));
	const std::string whole = expectedText("rendering_symbols.json", "default_whole_level") + "\n\n" + expectedText("rendering_symbols.json", "default_level_1");
	EXPECT_EQ(wholeMapText(rows), whole);
	EXPECT_EQ(decisionMapText(rows, 10368, 10, 31), whole);
	EXPECT_EQ(decisionMapText(rows, 480, 10, 31), whole);
	EXPECT_EQ(decisionMapText(rows, 479, 10, 31), expectedText("rendering_symbols.json", "auto_maps"));

#ifdef ENABLE_LIBCURL
	AiRouter::DecisionRequest request;
	request.model = "decider";
	request.context = "rules";
	request.state = parseStrict(R"({"day": 3, "heroes": [{"id": 1, "pos": [0, 5, 0]}]})", "state");
	request.map = whole;
	request.question = "Which action?";
	request.options = {{"a", "one"}, {"end_turn", "End the turn"}};

	const std::string sent = AiRouter::OpenAiDecisionsClient::buildBody(request).toCompactString();
	const JsonNode body = parseStrict(sent, "body");
	const JsonNode & parts = body["input"].Vector().at(0)["content"];
	ASSERT_EQ(parts.Vector().size(), 3);
	EXPECT_EQ(parseStrict(parts.Vector()[1]["text"].String(), "state"), request.state);
	EXPECT_EQ(parts.Vector()[1]["text"].String().find("  0|"), std::string::npos);
	EXPECT_EQ(parts.Vector()[2]["type"].String(), "input_text");
	EXPECT_EQ(parts.Vector()[2]["text"].String(), whole);
	EXPECT_NE(parts.Vector()[2]["text"].String().find("\n  0|"), std::string::npos);

	const JsonNode jev = parseStrict(AiRouter::OpenRouterDecisionsClient::buildBody(request).toCompactString(), "body");
	EXPECT_EQ(jev["state"]["situation"], request.state);
	EXPECT_EQ(jev["state"]["map"].String(), whole);

	request.map.clear();
	EXPECT_EQ(parseStrict(AiRouter::OpenAiDecisionsClient::buildBody(request).toCompactString(), "body")["input"].Vector().at(0)["content"].Vector().size(), 2);
	EXPECT_TRUE(parseStrict(AiRouter::OpenRouterDecisionsClient::buildBody(request).toCompactString(), "body")["state"]["map"].isNull());
#endif
}

TEST(MapFixtureTest, pathFixtures)
{
	const JsonNode file = fixture("paths.json");
	ASSERT_EQ(file["cases"].Vector().size(), 57);
	for(const auto & testCase : file["cases"].Vector())
	{
		SCOPED_TRACE(testCase["name"].String());
		const JsonNode & map = testCase["map"];
		const int3 start = tileOf(testCase["start"]);
		std::set<int3> unexplored;
		for(const auto & tile : testCase["unexplored"].Vector())
			unexplored.insert(tileOf(tile));

		JsonNode request = testCase["request"];
		request["hero"].Integer() = 7;

		// Routes are given in request order; the targets of the request say which tile each one is for
		std::vector<int3> targets;
		const JsonNode & given = testCase["request"];
		auto targetOf = [](const JsonNode & item)
		{
			// some rejected requests carry non-numeric coordinates
			if(!item.isStruct() || !item["x"].isNumber() || !item["y"].isNumber() || (!item["z"].isNull() && !item["z"].isNumber()))
				return int3(-1, -1, -1);
			return int3(static_cast<int>(item["x"].Integer()), static_cast<int>(item["y"].Integer()), static_cast<int>(item["z"].Integer()));
		};
		if(given["targets"].isVector())
		{
			for(const auto & item : given["targets"].Vector())
				targets.push_back(targetOf(item));
		}
		else
			targets.push_back(targetOf(given));

		std::vector<int3> lookedUp;
		const MapReply reply = findPath(static_cast<int>(map["width"].Integer()), static_cast<int>(map["height"].Integer()), static_cast<int>(map["levels"].Integer()),
			request, 20000,
			[&](const JsonNode & hero) -> std::optional<int3>
			{
				if(hero.getType() == JsonNode::JsonType::DATA_INTEGER && hero.Integer() == 7)
					return start;
				return std::nullopt;
			},
			[&](const int3 & tile) { return !unexplored.count(tile); },
			[&](const int3 & tile) -> Route
			{
				lookedUp.push_back(tile);
				for(size_t i = 0; i < targets.size(); ++i)
					if(targets[i] == tile)
						return routeOf(testCase["routes"][i], start);
				ADD_FAILURE() << "route looked up for a tile that is no target: " << tile.toString();
				return std::nullopt;
			});

		if(!testCase["expected_error"].isNull())
		{
			EXPECT_TRUE(reply.error);
			EXPECT_EQ(reply.text, testCase["expected_error"].String());
			// a reply refused for its size was computed first; any other error rejects the request before a lookup
			if(reply.text.rfind("refused:", 0) != 0)
			{
				EXPECT_TRUE(lookedUp.empty()) << "a route was looked up for a rejected request";
			}
			continue;
		}
		ASSERT_FALSE(reply.error) << reply.text;
		EXPECT_EQ(parseStrict(reply.text, "reply"), testCase["expected"]) << reply.text;
		EXPECT_EQ(reply.text.find_first_of(" \n"), std::string::npos) << reply.text;
		EXPECT_TRUE(reply.text.rfind("{\"x\":", 0) == 0 || reply.text.rfind("{\"paths\":[", 0) == 0) << reply.text;
		for(const auto & tile : lookedUp)
			EXPECT_TRUE(tile != start && !unexplored.count(tile)) << "route read for " << tile.toString();
	}
}
