/*
 * MapGrid.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "MapGrid.h"

#include "AICoreJson.h"
#include "PlayerView.h"

#include "../../lib/GameLibrary.h"
#include "../../lib/TerrainHandler.h"
#include "../../lib/callback/CCallback.h"
#include "../../lib/filesystem/Filesystem.h"
#include "../../lib/gameState/InfoAboutArmy.h"
#include "../../lib/mapObjectConstructors/AObjectTypeHandler.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/mapping/TerrainTile.h"
#include "../../lib/pathfinder/CGPathNode.h"
#include "../../lib/pathfinder/CPathfinder.h"
#include "../../lib/pathfinder/PathfinderOptions.h"
#include "../../lib/rewardable/Info.h"

namespace AICore
{
namespace
{
constexpr auto MAP_FORMAT = "map format 1";

char symbolOf(const JsonNode & entry, const std::string & table)
{
	const std::string & symbol = entry["symbol"].String();
	if(symbol.size() != 1)
		throw std::runtime_error("map symbols: an entry of '" + table + "' has no one-character symbol");
	return symbol[0];
}

std::string number(int64_t value)
{
	return std::to_string(value);
}

std::string rowLabel(int y)
{
	std::string label = number(y);
	return std::string(label.size() < 3 ? 3 - label.size() : 0, ' ') + label + "|";
}

std::string windowName(const MapWindow & window)
{
	return (window.z >= 1 ? "z=" + number(window.z) + " " : "") + "x=" + number(window.x0) + ".." + number(window.x1)
		+ " y=" + number(window.y0) + ".." + number(window.y1);
}

/// Copy of a tool's arguments without the ones whose value is null; arguments that are not an object count as none
JsonNode withoutNulls(const JsonNode & args)
{
	JsonNode result;
	result.Struct();
	if(!args.isStruct())
		return result;
	for(const auto & [name, value] : args.Struct())
		if(!value.isNull())
			result[name] = value;
	return result;
}

/// The first argument, in code-point order, that is not one of the names
std::optional<std::string> unexpectedArgument(const JsonNode & args, const std::set<std::string> & names)
{
	// JsonMap keys are ordered by std::string, which compares bytes as unsigned: code-point order for UTF-8
	for(const auto & [name, value] : args.Struct())
		if(!names.count(name))
			return name;
	return std::nullopt;
}

bool isInt32(const JsonNode & value)
{
	return value.Integer() >= std::numeric_limits<int32_t>::min() && value.Integer() <= std::numeric_limits<int32_t>::max();
}

/// Reads the x, y and z of a tile argument; returns the problem with it, prefixed, if any
std::optional<std::string> readTile(const JsonNode & item, const std::string & prefix, int width, int height, int levels, int3 & tile)
{
	std::map<std::string, int> values;
	for(const std::string field : {"x", "y", "z"})
	{
		const JsonNode & value = item[field];
		const int max = field == "x" ? width - 1 : field == "y" ? height - 1 : levels - 1;
		const std::string range = " is outside the map (0.." + number(max) + ")";
		if(value.isNull())
		{
			if(field != "z")
				return prefix + field + " is required";
			if(levels > 1)
				return prefix + "z is required on a map with more than one level";
			values[field] = 0;
			continue;
		}
		if(value.getType() != JsonNode::JsonType::DATA_INTEGER)
			return prefix + field + " must be an integer";
		if(!isInt32(value))
			return prefix + field + range;
		if(value.Integer() < 0 || value.Integer() > max)
			return prefix + field + "=" + number(value.Integer()) + range;
		values[field] = static_cast<int>(value.Integer());
	}
	tile = int3(values.at("x"), values.at("y"), values.at("z"));
	return std::nullopt;
}

std::string heroText(const JsonNode & hero)
{
	if(hero.isString())
		return hero.String();
	if(hero.getType() == JsonNode::JsonType::DATA_INTEGER)
		return number(hero.Integer());
	return hero.toCompactString();
}

std::string tileJson(const int3 & tile)
{
	return "[" + number(tile.x) + "," + number(tile.y) + "," + number(tile.z) + "]";
}

std::string terrainName(const TerrainId & terrain)
{
	switch(terrain.toEnum())
	{
		case ETerrainId::GRASS: return "grass";
		case ETerrainId::DIRT: return "dirt";
		case ETerrainId::ROUGH: return "rough";
		case ETerrainId::SAND: return "sand";
		case ETerrainId::SNOW: return "snow";
		case ETerrainId::SWAMP: return "swamp";
		case ETerrainId::WATER: return "water";
		case ETerrainId::SUBTERRANEAN: return "subterranean";
		case ETerrainId::LAVA: return "lava";
		case ETerrainId::ROCK: return "rock";
		default: return "other";
	}
}

bool isTree(const CGObjectInstance * obj)
{
	static const std::set<MapObjectID> trees = {Obj::OAK_TREES, Obj::PINE_TREES, Obj::TREES, Obj::WILLOW_TREES, Obj::YUCCA_TREES};
	return trees.count(obj->ID) > 0;
}

/// "bank" or "creature_bank" for a guarded once-only rewardable object, from its type's configuration
std::string bankName(const CGObjectInstance * obj)
{
	const auto info = obj->getObjectHandler().getObjectInfo();
	const auto * rewardable = dynamic_cast<const Rewardable::Info *>(info.get());
	if(!rewardable)
		return {};
	const JsonNode & parameters = rewardable->getParameters();
	if(!parameters["visitMode"].isString() || parameters["visitMode"].String() != "once" || !parameters["rewards"].isVector())
		return {};
	bool guarded = false;
	bool troops = false;
	for(const auto & reward : parameters["rewards"].Vector())
	{
		if(!reward.isStruct())
			continue;
		guarded = guarded || (reward["guards"].isVector() && !reward["guards"].Vector().empty());
		troops = troops || (reward["creatures"].isVector() && !reward["creatures"].Vector().empty());
	}
	if(!guarded)
		return {};
	return troops ? "creature_bank" : "bank";
}

std::string objectName(const CGObjectInstance * obj, const PlayerColor & me, std::map<std::pair<int, int>, std::string> & banks)
{
	switch(obj->ID.toEnum())
	{
		case Obj::TOWN: return obj->getOwner() == me ? "own_town" : "other_town";
		case Obj::MINE:
		case Obj::ABANDONED_MINE: return "mine";
		case Obj::RESOURCE: return "pile";
		case Obj::TREASURE_CHEST: return "chest";
		case Obj::PANDORAS_BOX: return "cache";
		case Obj::CAMPFIRE: return "campfire";
		case Obj::LEARNING_STONE: return "stone";
		case Obj::WITCH_HUT: return "shrine";
		case Obj::WINDMILL:
		case Obj::MYSTICAL_GARDEN: return "windmill";
		case Obj::WATER_WHEEL: return "water_wheel";
		case Obj::ARENA: return "arena";
		case Obj::MERCENARY_CAMP: return "war_camp";
		case Obj::MARLETTO_TOWER: return "watchtower";
		case Obj::TREE_OF_KNOWLEDGE: return "tree";
		case Obj::TEMPLE: return "temple";
		case Obj::FAERIE_RING:
		case Obj::SWAN_POND:
		case Obj::FOUNTAIN_OF_FORTUNE: return "luck_grove";
		case Obj::RALLY_FLAG: return "rally_flag";
		case Obj::ARTIFACT:
		case Obj::SPELL_SCROLL: return "artifact";
		case Obj::MONOLITH_TWO_WAY: return "portal";
		case Obj::MONOLITH_ONE_WAY_ENTRANCE: return "one_way_portal";
		case Obj::MONOLITH_ONE_WAY_EXIT: return "portal_exit";
		case Obj::WHIRLPOOL: return "sea_vortex";
		case Obj::SUBTERRANEAN_GATE: return "gate";
		case Obj::MONSTER: return "guard";
		case Obj::SHIPYARD: return "shipyard";
		case Obj::FLOTSAM: return "flotsam";
		case Obj::SEA_CHEST: return "sea_chest";
		case Obj::MAGIC_WELL:
		case Obj::MAGIC_SPRING: return "mana_spring";
		case Obj::STABLES: return "stables";
		case Obj::REDWOOD_OBSERVATORY:
		case Obj::PILLAR_OF_FIRE: return "lookout";
		case Obj::SHRINE_OF_MAGIC_INCANTATION:
		case Obj::SHRINE_OF_MAGIC_GESTURE:
		case Obj::SHRINE_OF_MAGIC_THOUGHT: return "spell_altar";
		case Obj::CREATURE_GENERATOR1:
		case Obj::CREATURE_GENERATOR2:
		case Obj::CREATURE_GENERATOR3:
		case Obj::CREATURE_GENERATOR4: return "dwelling";
		case Obj::REFUGEE_CAMP: return "rotating_camp";
		case Obj::HILL_FORT: return "upgrade_post";
		case Obj::PRISON: return "prison";
		case Obj::BOAT: return "boat";
		case Obj::TRADING_POST:
		case Obj::TRADING_POST_SNOW: return "map_market";
		case Obj::BORDER_GATE:
		case Obj::BORDERGUARD:
		case Obj::GARRISON:
		case Obj::GARRISON2:
		case Obj::QUEST_GUARD: return "passage";
		default:
			break;
	}
	const auto key = std::make_pair(obj->ID.getNum(), obj->getObjTypeIndex().getNum());
	auto known = banks.find(key);
	if(known == banks.end())
		known = banks.emplace(key, bankName(obj)).first;
	return known->second.empty() ? "other_object" : known->second;
}
}

// ---------------------------------------------------------------------------
// Symbols

MapSymbols MapSymbols::fromJson(const JsonNode & table)
{
	if(!table["format"].isString() || table["format"].String() != MAP_FORMAT)
		throw std::runtime_error(std::string("map symbols: the table is not \"") + MAP_FORMAT + "\"");
	for(const std::string key : {"terrain", "obstacles", "objects", "heroes", "legend", "minimap_overlay"})
		if(!table[key].isVector() || table[key].Vector().empty())
			throw std::runtime_error("map symbols: '" + key + "' is missing");

	MapSymbols result;
	for(const auto & entry : table["terrain"].Vector())
	{
		const char symbol = symbolOf(entry, "terrain");
		result.terrains[entry["name"].String()] = symbol;
		result.terrainOrder += symbol;
		if(entry["name"].String() == "other")
			result.otherTerrainLabel = entry["label"].String();
	}
	for(const auto & entry : table["objects"].Vector())
	{
		const char symbol = symbolOf(entry, "objects");
		result.objects[entry["name"].String()] = symbol;
		result.objectOrder += symbol;
	}
	for(const auto & entry : table["obstacles"].Vector())
		result.obstacles[entry["fixture_code"].String()] = symbolOf(entry, "obstacles");
	for(const auto & entry : table["heroes"].Vector())
	{
		if(entry["name"].String() == "own_hero")
			result.ownHeroSymbol = symbolOf(entry, "heroes");
		else if(entry["name"].String() == "other_hero")
			result.otherHeroSymbol = symbolOf(entry, "heroes");
	}
	for(const auto & entry : table["minimap_overlay"].Vector())
		result.overlay += entry.String();
	result.roadSymbol = symbolOf(table["road"], "road");
	result.boatSymbol = result.object("boat");
	for(const auto & line : table["legend"].Vector())
		result.legendLines.push_back(line.String());
	for(const std::string name : {"grass", "dirt", "rough", "sand", "snow", "swamp", "water", "subterranean", "lava", "other", "rock"})
		result.terrain(name);
	return result;
}

const MapSymbols & MapSymbols::shipped()
{
	static const MapSymbols symbols = []()
	{
		const JsonPath path = JsonPath::builtin("config/ai/map-symbols");
		if(!CResourceHandler::get()->existsResource(path))
			throw std::runtime_error("config/ai/map-symbols.json is missing");
		return fromJson(JsonNode(path));
	}();
	return symbols;
}

char MapSymbols::terrain(const std::string & name) const
{
	auto it = terrains.find(name);
	if(it == terrains.end())
		throw std::runtime_error("map symbols: no terrain '" + name + "'");
	return it->second;
}

char MapSymbols::object(const std::string & name) const
{
	auto it = objects.find(name);
	if(it == objects.end())
		throw std::runtime_error("map symbols: no object '" + name + "'");
	return it->second;
}

char MapSymbols::obstacle(const std::string & fixtureCode) const
{
	auto it = obstacles.find(fixtureCode);
	if(it == obstacles.end())
		throw std::runtime_error("map symbols: no obstacle '" + fixtureCode + "'");
	return it->second;
}

char MapSymbols::drawnObject(char current, char added) const
{
	if(current == ' ' || added == boatSymbol)
		return added;
	if(current == boatSymbol)
		return current;
	return objectOrder.find(added) < objectOrder.find(current) ? added : current;
}

std::string MapSymbols::legend(std::vector<std::string> otherTerrains) const
{
	std::sort(otherTerrains.begin(), otherTerrains.end());
	const std::string otherLine = std::string(1, terrain("other")) + " " + otherTerrainLabel;
	std::vector<std::string> lines = legendLines;
	for(auto & line : lines)
		if(line == otherLine && !otherTerrains.empty())
			line += ": " + boost::algorithm::join(otherTerrains, ", ");
	return boost::algorithm::join(lines, "\n");
}

// ---------------------------------------------------------------------------
// The grid

char MapTile::drawn() const
{
	if(!explored)
		return ' ';
	for(char symbol : {hero, object, obstacle, road})
		if(symbol != ' ')
			return symbol;
	return terrain;
}

MapGrid::MapGrid(int width, int height, int levels)
	: width(width)
	, height(height)
	, levels(levels)
	, tiles(static_cast<size_t>(width) * height * levels)
{
}

bool MapGrid::contains(const int3 & tile) const
{
	return tile.x >= 0 && tile.y >= 0 && tile.z >= 0 && tile.x < width && tile.y < height && tile.z < levels;
}

MapTile & MapGrid::at(const int3 & tile)
{
	if(!contains(tile))
		throw std::out_of_range("map grid: no tile " + tile.toString());
	return tiles[(static_cast<size_t>(tile.z) * height + tile.y) * width + tile.x];
}

const MapTile & MapGrid::at(const int3 & tile) const
{
	return const_cast<MapGrid *>(this)->at(tile);
}

std::vector<std::vector<std::string>> MapGrid::drawnRows() const
{
	std::vector<std::vector<std::string>> result(levels);
	for(int z = 0; z < levels; ++z)
		for(int y = 0; y < height; ++y)
		{
			std::string row;
			for(int x = 0; x < width; ++x)
				row += at(int3(x, y, z)).drawn();
			result[z].push_back(row);
		}
	return result;
}

std::vector<std::vector<std::string>> MapGrid::minimapCells(int step, const MapSymbols & symbols) const
{
	std::vector<std::vector<std::string>> result(levels);
	for(int z = 0; z < levels; ++z)
		for(int by = 0; by < height; by += step)
		{
			std::string row;
			for(int bx = 0; bx < width; bx += step)
			{
				std::set<char> drawn;
				std::map<char, int> terrainCounts;
				for(int y = by; y < std::min(by + step, height); ++y)
					for(int x = bx; x < std::min(bx + step, width); ++x)
					{
						const MapTile & tile = at(int3(x, y, z));
						if(!tile.explored)
							continue;
						drawn.insert(tile.drawn());
						++terrainCounts[tile.terrain];
					}
				char cell = ' ';
				for(char symbol : symbols.minimapOverlay())
					if(drawn.count(symbol))
					{
						cell = symbol;
						break;
					}
				if(cell == ' ' && !terrainCounts.empty())
				{
					int best = 0;
					for(char symbol : symbols.terrainsInOrder())
					{
						auto it = terrainCounts.find(symbol);
						if(it != terrainCounts.end() && it->second > best)
						{
							best = it->second;
							cell = symbol;
						}
					}
				}
				row += cell;
			}
			result[z].push_back(row);
		}
	return result;
}

// ---------------------------------------------------------------------------
// Map texts

std::string joinMapBlocks(const std::vector<std::string> & blocks)
{
	return boost::algorithm::join(blocks, "\n\n");
}

std::vector<std::string> columnHeaderRows(const std::vector<int> & columns)
{
	if(columns.empty())
		return {};
	const int digits = static_cast<int>(number(columns.back()).size());
	std::vector<std::string> result;
	for(int digit = digits - 1; digit >= 0; --digit)
	{
		int unit = 1;
		for(int i = 0; i < digit; ++i)
			unit *= 10;
		std::string row = "   |";
		for(size_t i = 0; i < columns.size(); ++i)
		{
			const int column = columns[i];
			const bool shown = digit == 0
				|| (column >= unit && (i == 0 || column / 10 != columns[i - 1] / 10))
				|| (digit == 1 && column == 0);
			row += shown ? static_cast<char>('0' + column / unit % 10) : ' ';
		}
		result.push_back(row);
	}
	return result;
}

std::string windowBlock(const MapRows & rows, const MapWindow & window)
{
	const std::string title = windowName(window) + " of " + number(rows.width) + "x" + number(rows.height);
	bool explored = false;
	for(int y = window.y0; y <= window.y1 && !explored; ++y)
		explored = rows.levels.at(window.z).at(y).find_first_not_of(' ', window.x0) <= static_cast<size_t>(window.x1);
	if(!explored)
		return title + ": all unexplored";

	std::vector<int> columns;
	for(int x = window.x0; x <= window.x1; ++x)
		columns.push_back(x);
	std::vector<std::string> lines = {title};
	for(const auto & header : columnHeaderRows(columns))
		lines.push_back(header);
	for(int y = window.y0; y <= window.y1; ++y)
		lines.push_back(rowLabel(y) + rows.levels.at(window.z).at(y).substr(window.x0, window.x1 - window.x0 + 1));
	return boost::algorithm::join(lines, "\n");
}

int minimapStep(int width, int height, int cells)
{
	const int longest = std::max(width, height);
	return std::max(1, (longest + cells - 1) / cells);
}

std::string minimapBlock(int width, int height, int z, int step, const std::vector<std::string> & cells)
{
	const std::string title = std::string("minimap ") + (z >= 1 ? "z=" + number(z) + " " : "") + "step=" + number(step) + " of " + number(width) + "x" + number(height);
	if(std::ranges::all_of(cells, [](const std::string & row){ return row.find_first_not_of(' ') == std::string::npos; }))
		return title + ": all unexplored";
	std::vector<int> columns;
	for(int x = 0; x < width; x += step)
		columns.push_back(x);
	std::vector<std::string> lines = {title};
	for(const auto & header : columnHeaderRows(columns))
		lines.push_back(header);
	for(size_t i = 0; i < cells.size(); ++i)
		lines.push_back(rowLabel(static_cast<int>(i) * step) + cells[i]);
	return boost::algorithm::join(lines, "\n");
}

std::vector<MapWindow> automaticWindows(const MapRows & rows, const std::vector<int3> & centres, int radius, int mergeMax)
{
	auto key = [](const MapWindow & w){ return std::make_tuple(w.z, w.y0, w.x0, w.y1, w.x1); };
	auto sortWindows = [&](std::vector<MapWindow> & windows)
	{
		std::sort(windows.begin(), windows.end(), [&](const MapWindow & a, const MapWindow & b){ return key(a) < key(b); });
	};

	std::vector<MapWindow> windows;
	for(const auto & centre : centres)
		windows.push_back({centre.z, std::max(0, centre.x - radius), std::max(0, centre.y - radius),
			std::min(rows.width - 1, centre.x + radius), std::min(rows.height - 1, centre.y + radius)});
	sortWindows(windows);

	bool merged = true;
	while(merged)
	{
		merged = false;
		for(size_t i = 0; i < windows.size() && !merged; ++i)
			for(size_t j = i + 1; j < windows.size() && !merged; ++j)
			{
				const MapWindow & a = windows[i];
				const MapWindow & b = windows[j];
				const MapWindow box{a.z, std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)};
				if(a.z != b.z
					|| std::max(a.x0, b.x0) > std::min(a.x1, b.x1) + 1
					|| std::max(a.y0, b.y0) > std::min(a.y1, b.y1) + 1
					|| box.x1 - box.x0 + 1 > mergeMax
					|| box.y1 - box.y0 + 1 > mergeMax)
					continue;
				windows.erase(windows.begin() + static_cast<std::ptrdiff_t>(j));
				windows[i] = box;
				sortWindows(windows);
				merged = true;
			}
	}
	return windows;
}

std::string automaticMapText(const MapRows & rows, int radius, int mergeMax)
{
	std::vector<int3> centres = rows.ownHeroes;
	centres.insert(centres.end(), rows.ownTowns.begin(), rows.ownTowns.end());
	std::vector<std::string> blocks;
	for(const auto & window : automaticWindows(rows, centres, radius, mergeMax))
		blocks.push_back(windowBlock(rows, window));
	for(size_t z = 0; z < rows.minimap.size(); ++z)
		blocks.push_back(minimapBlock(rows.width, rows.height, static_cast<int>(z), rows.minimapStep, rows.minimap[z]));
	return joinMapBlocks(blocks);
}

std::string wholeMapText(const MapRows & rows)
{
	std::vector<std::string> blocks;
	for(int z = 0; z < rows.levelCount(); ++z)
		blocks.push_back(windowBlock(rows, {z, 0, 0, rows.width - 1, rows.height - 1}));
	return joinMapBlocks(blocks);
}

std::string decisionMapText(const MapRows & rows, int64_t maxTiles, int radius, int mergeMax)
{
	const int64_t tiles = static_cast<int64_t>(rows.width) * rows.height * rows.levelCount();
	return tiles <= maxTiles ? wholeMapText(rows) : automaticMapText(rows, radius, mergeMax);
}

// ---------------------------------------------------------------------------
// Tools

MapReply getMap(const MapRows & rows, const JsonNode & rawArgs, size_t maxChars)
{
	const JsonNode args = withoutNulls(rawArgs);
	const int levels = rows.levelCount();
	if(auto unknown = unexpectedArgument(args, {"x0", "y0", "x1", "y1", "z"}))
		return {"unexpected argument " + *unknown, true};

	std::map<std::string, int> values;
	for(const std::string name : {"x0", "y0", "x1", "y1", "z"})
	{
		const JsonNode & value = args[name];
		if(value.isNull())
			continue;
		if(value.getType() != JsonNode::JsonType::DATA_INTEGER)
			return {name + " must be an integer", true};
		if(!isInt32(value))
		{
			const int max = name == "z" ? levels - 1 : name[0] == 'x' ? rows.width - 1 : rows.height - 1;
			return {name + " is outside the map (0.." + number(max) + ")", true};
		}
		values[name] = static_cast<int>(value.Integer());
	}
	const bool hasZ = values.count("z") > 0;
	if(hasZ && (values.at("z") < 0 || values.at("z") >= levels))
		return {"z=" + number(values.at("z")) + " is outside the map (0.." + number(levels - 1) + ")", true};
	const bool bounded = values.count("x0") || values.count("y0") || values.count("x1") || values.count("y1");
	if(bounded && levels > 1 && !hasZ)
		return {"z is required with x0, y0, x1 or y1 on a map with more than one level", true};

	MapWindow window;
	if(bounded)
	{
		window.z = hasZ ? values.at("z") : 0;
		window.x0 = std::max(0, values.count("x0") ? values.at("x0") : 0);
		window.y0 = std::max(0, values.count("y0") ? values.at("y0") : 0);
		window.x1 = std::min(rows.width - 1, values.count("x1") ? values.at("x1") : rows.width - 1);
		window.y1 = std::min(rows.height - 1, values.count("y1") ? values.at("y1") : rows.height - 1);
		if(window.x1 < window.x0 || window.y1 < window.y0)
			return {"empty map window x=" + number(window.x0) + ".." + number(window.x1) + " y=" + number(window.y0) + ".." + number(window.y1) + " after clamping", true};
	}
	else
	{
		std::optional<int3> centre;
		for(const auto * list : {&rows.ownHeroes, &rows.ownTowns})
			for(const auto & tile : *list)
				if(!centre && (!hasZ || tile.z == values.at("z")))
					centre = tile;
		if(!centre)
			centre = int3(rows.width / 2, rows.height / 2, hasZ ? values.at("z") : 0);
		window.z = centre->z;
		if(rows.width <= 60 && rows.height <= 60)
		{
			window.x1 = rows.width - 1;
			window.y1 = rows.height - 1;
		}
		else
		{
			window.x0 = std::max(0, std::min(centre->x - 20, rows.width - 41));
			window.x1 = std::min(rows.width - 1, window.x0 + 40);
			window.y0 = std::max(0, std::min(centre->y - 20, rows.height - 41));
			window.y1 = std::min(rows.height - 1, window.y0 + 40);
		}
	}

	std::string text = windowBlock(rows, window);
	if(text.size() > maxChars)
		return {"refused: the map reply for " + windowName(window) + " (" + number(window.x1 - window.x0 + 1) + "x" + number(window.y1 - window.y0 + 1)
			+ " tiles) is " + number(static_cast<int64_t>(text.size())) + " characters, over the limit of " + number(static_cast<int64_t>(maxChars)) + " characters", true};
	return {text, false};
}

namespace
{
/// JSON on one line, without the spaces JsonWriter adds between tokens
std::string compactJson(const JsonNode & node)
{
	std::vector<std::string> parts;
	switch(node.getType())
	{
		case JsonNode::JsonType::DATA_VECTOR:
			for(const auto & item : node.Vector())
				parts.push_back(compactJson(item));
			return "[" + boost::algorithm::join(parts, ",") + "]";
		case JsonNode::JsonType::DATA_STRUCT:
			for(const auto & [key, value] : node.Struct())
				parts.push_back(JsonNode(key).toCompactString() + ":" + compactJson(value));
			return "{" + boost::algorithm::join(parts, ",") + "}";
		default:
			return node.toCompactString();
	}
}
}

std::string pathResultJson(const int3 & start, const int3 & target, const Route & route)
{
	std::string result = "{\"x\":" + number(target.x) + ",\"y\":" + number(target.y) + ",\"z\":" + number(target.z) + ",\"reachable\":";
	if(!route)
		return result + "false}";
	std::vector<int3> tiles = {start};
	auto append = [&](const int3 & tile)
	{
		if(tile != tiles.back())
			tiles.push_back(tile);
	};
	int days = 0;
	for(const auto & step : *route)
	{
		if(step.teleport)
			append(step.entrance);
		append(step.tile);
		days = step.day;
	}
	std::vector<std::string> listed;
	for(size_t i = 1; i < tiles.size(); ++i)
		listed.push_back(tileJson(tiles[i]));
	return result + "true,\"movement\":" + number(routeMovement(*route)) + ",\"days\":" + number(days) + ",\"tiles\":[" + boost::algorithm::join(listed, ",") + "]}";
}

int routeMovement(const std::vector<RouteStep> & route)
{
	int movement = 0;
	for(const auto & step : route)
		movement += step.charge;
	return movement;
}

std::vector<int3> dayStops(const int3 & start, const std::vector<RouteStep> & route)
{
	std::vector<int3> stops;
	int3 current = start;
	int day = 0;
	for(const auto & step : route)
	{
		for(; day < step.day; ++day)
			stops.push_back(current);
		current = step.tile;
	}
	return stops;
}

MapReply findPath(int width, int height, int levels, const JsonNode & rawArgs, size_t maxChars,
	const std::function<std::optional<int3>(const JsonNode & hero)> & heroTile,
	const std::function<bool(const int3 &)> & explored,
	const std::function<Route(const int3 &)> & route,
	const std::function<JsonNode(const std::vector<RouteStep> &)> & battles)
{
	const JsonNode args = withoutNulls(rawArgs);
	if(auto unknown = unexpectedArgument(args, {"hero", "x", "y", "z", "targets"}))
		return {"unexpected argument " + *unknown, true};
	if(args["hero"].isNull())
		return {"hero is required", true};
	const auto start = heroTile(args["hero"]);
	if(!start)
		return {"you have no hero " + heroText(args["hero"]), true};

	const bool single = !args["x"].isNull() || !args["y"].isNull() || !args["z"].isNull();
	const bool batch = !args["targets"].isNull();
	if(single == batch)
		return {"pass either x and y, or targets", true};
	if(batch && (!args["targets"].isVector() || args["targets"].Vector().empty() || args["targets"].Vector().size() > 20))
		return {"targets must be a list of 1 to 20 targets", true};

	std::vector<int3> targets;
	auto readTarget = [&](const JsonNode & item, const std::string & prefix) -> std::optional<std::string>
	{
		int3 tile;
		if(auto problem = readTile(item, prefix, width, height, levels, tile))
			return problem;
		targets.push_back(tile);
		return std::nullopt;
	};
	if(single)
	{
		if(auto problem = readTarget(args, ""))
			return {*problem, true};
	}
	else
	{
		const auto & items = args["targets"].Vector();
		for(size_t i = 0; i < items.size(); ++i)
		{
			const std::string prefix = "targets[" + number(static_cast<int64_t>(i)) + "]";
			if(!items[i].isStruct())
				return {prefix + " must be an object", true};
			const JsonNode item = withoutNulls(items[i]);
			if(auto unknown = unexpectedArgument(item, {"x", "y", "z"}))
				return {"unexpected argument " + prefix + "." + *unknown, true};
			if(auto problem = readTarget(item, prefix + "."))
				return {*problem, true};
		}
	}

	std::vector<std::string> results;
	std::vector<std::string> details; // envelope fields of each target, in the order of the format's fields
	for(const auto & target : targets)
	{
		Route found;
		if(target == *start)
			found = std::vector<RouteStep>{};
		else if(explored(target))
			found = route(target);
		results.push_back(pathResultJson(*start, target, found));

		std::string extra;
		if(battles && found)
		{
			std::vector<std::string> stops;
			for(const auto & stop : dayStops(*start, *found))
				stops.push_back(tileJson(stop));
			if(!stops.empty())
				extra += ",\"day_stops\":[" + boost::algorithm::join(stops, ",") + "]";
			const JsonNode fought = battles(*found);
			if(!fought.Vector().empty())
				extra += ",\"battles\":" + compactJson(fought);
		}
		details.push_back(extra);
	}
	const std::string text = single ? results.front() : "{\"paths\":[" + boost::algorithm::join(results, ",") + "]}";
	if(text.size() > maxChars)
		return {"refused: the path reply is " + number(static_cast<int64_t>(text.size())) + " characters, over the limit of " + number(static_cast<int64_t>(maxChars)) + " characters", true};
	if(single)
		return {text.substr(0, text.size() - 1) + details.front() + "}", false};
	std::vector<std::string> listed;
	for(size_t i = 0; i < targets.size(); ++i)
		if(!details[i].empty())
			listed.push_back("{\"x\":" + number(targets[i].x) + ",\"y\":" + number(targets[i].y) + ",\"z\":" + number(targets[i].z) + details[i] + "}");
	if(listed.empty())
		return {text, false};
	return {text.substr(0, text.size() - 1) + ",\"details\":[" + boost::algorithm::join(listed, ",") + "]}", false};
}

MapReply inspectTiles(int width, int height, int levels, const JsonNode & rawArgs, size_t maxChars,
	const std::function<bool(const int3 &)> & explored,
	const std::function<JsonNode(const int3 &)> & describe)
{
	constexpr size_t MAX_TILES = 10;
	const JsonNode args = withoutNulls(rawArgs);
	if(auto unknown = unexpectedArgument(args, {"x", "y", "z", "tiles"}))
		return {"unexpected argument " + *unknown, true};
	const bool single = !args["x"].isNull() || !args["y"].isNull() || !args["z"].isNull();
	const bool batch = !args["tiles"].isNull();
	if(single == batch)
		return {"pass either x and y, or tiles", true};
	if(batch && (!args["tiles"].isVector() || args["tiles"].Vector().empty() || args["tiles"].Vector().size() > MAX_TILES))
		return {"tiles must be a list of 1 to " + number(MAX_TILES) + " tiles", true};

	std::vector<int3> tiles;
	if(single)
	{
		int3 tile;
		if(auto problem = readTile(args, "", width, height, levels, tile))
			return {*problem, true};
		if(!explored(tile))
			return {"tile " + number(tile.x) + "," + number(tile.y) + "," + number(tile.z) + " is not explored", true};
		tiles.push_back(tile);
	}
	else
	{
		const auto & items = args["tiles"].Vector();
		for(size_t i = 0; i < items.size(); ++i)
		{
			const std::string prefix = "tiles[" + number(static_cast<int64_t>(i)) + "]";
			if(!items[i].isStruct())
				return {prefix + " must be an object", true};
			const JsonNode item = withoutNulls(items[i]);
			if(auto unknown = unexpectedArgument(item, {"x", "y", "z"}))
				return {"unexpected argument " + prefix + "." + *unknown, true};
			int3 tile;
			if(auto problem = readTile(item, prefix + ".", width, height, levels, tile))
				return {*problem, true};
			tiles.push_back(tile);
		}
	}

	std::vector<std::string> results;
	for(const auto & tile : tiles)
	{
		if(explored(tile))
			results.push_back(compactJson(describe(tile)));
		else
			results.push_back("{\"tile\":" + tileJson(tile) + ",\"error\":\"not explored\"}");
	}
	const std::string text = single ? results.front() : "{\"tiles\":[" + boost::algorithm::join(results, ",") + "]}";
	if(text.size() > maxChars)
		return {"refused: the reply is " + number(static_cast<int64_t>(text.size())) + " characters, over the limit of " + number(static_cast<int64_t>(maxChars)) + " characters", true};
	return {text, false};
}

// ---------------------------------------------------------------------------
// The player's map in the game

MapGrid buildMapGrid(CCallback & cc, const MapSymbols & symbols)
{
	const int3 size = cc.getMapSize();
	const PlayerColor me = *cc.getPlayerID();
	const auto heroes = cc.getHeroesInfo();
	MapGrid grid(size.x, size.y, size.z);
	std::map<std::pair<int, int>, std::string> banks;

	for(int z = 0; z < size.z; ++z)
		for(int y = 0; y < size.y; ++y)
			for(int x = 0; x < size.x; ++x)
			{
				const int3 pos(x, y, z);
				if(!cc.isVisible(pos))
					continue;
				const TerrainTile * terrainTile = cc.getTile(pos);
				MapTile & tile = grid.at(pos);
				tile.explored = true;
				tile.terrain = symbols.terrain(terrainName(terrainTile->getTerrainID()));
				if(terrainTile->hasRoad())
					tile.road = symbols.road();

				for(const auto * obj : cc.getBlockingObjs(pos))
				{
					if(!obj || obj->visitableAt(pos))
						continue;
					if(isTree(obj))
						tile.obstacle = symbols.obstacle("#");
					else if(tile.obstacle == ' ')
						tile.obstacle = symbols.obstacle("o");
				}

				for(const auto * obj : cc.getVisitableObjs(pos))
				{
					if(!obj || obj->visitablePos() != pos)
						continue;
					if(obj->ID == Obj::HERO)
					{
						if(obj->getOwner() == me)
							tile.hero = symbols.ownHero();
						else if(tile.hero == ' ')
							tile.hero = symbols.otherHero();
						continue;
					}
					tile.object = symbols.drawnObject(tile.object, symbols.object(objectName(obj, me, banks)));

					// A garrison hero of another player's town shows only when the town's details are visible to the player
					if(obj->ID == Obj::TOWN && obj->getOwner() != me && tile.hero == ' ')
					{
						InfoAboutTown info;
						if(cc.getTownInfo(obj, info, PlayerView::visionsViewer(obj, BonusCustomSubtype::visionsTowns, heroes)) && info.details && info.details->garrisonedHero)
							tile.hero = symbols.otherHero();
					}
				}
			}

	// Own heroes in a garrison are on no tile's object list
	for(const auto * hero : heroes)
		if(grid.contains(hero->visitablePos()))
			grid.at(hero->visitablePos()).hero = symbols.ownHero();
	return grid;
}

JsonNode mapToJson(const MapGrid & grid, const MapSymbols & symbols, int minimapCells)
{
	JsonNode result;
	result["width"].Integer() = grid.width;
	result["height"].Integer() = grid.height;
	result["levels"].Vector();
	for(const auto & level : grid.drawnRows())
	{
		JsonNode rows;
		rows.Vector();
		for(const auto & row : level)
			rows.Vector().emplace_back(row);
		result["levels"].Vector().push_back(rows);
	}
	const int step = minimapStep(grid.width, grid.height, minimapCells);
	result["minimap"]["cells"].Integer() = minimapCells;
	result["minimap"]["step"].Integer() = step;
	result["minimap"]["levels"].Vector();
	for(const auto & level : grid.minimapCells(step, symbols))
	{
		JsonNode rows;
		rows.Vector();
		for(const auto & row : level)
			rows.Vector().emplace_back(row);
		result["minimap"]["levels"].Vector().push_back(rows);
	}
	return result;
}

MapRows mapRowsFromState(const JsonNode & state)
{
	MapRows rows;
	const JsonNode & map = state["map"];
	rows.width = static_cast<int>(map["width"].Integer());
	rows.height = static_cast<int>(map["height"].Integer());
	for(const auto & level : map["levels"].Vector())
	{
		rows.levels.emplace_back();
		for(const auto & row : level.Vector())
			rows.levels.back().push_back(row.String());
	}
	rows.minimapStep = static_cast<int>(map["minimap"]["step"].Integer());
	for(const auto & level : map["minimap"]["levels"].Vector())
	{
		rows.minimap.emplace_back();
		for(const auto & row : level.Vector())
			rows.minimap.back().push_back(row.String());
	}
	int3 tile;
	for(const auto & hero : state["heroes"].Vector())
		if(tileFromJson(hero["pos"], tile))
			rows.ownHeroes.push_back(tile);
	for(const auto & town : state["towns"].Vector())
		if(tileFromJson(town["pos"], tile))
			rows.ownTowns.push_back(tile);
	return rows;
}

std::vector<std::string> otherTerrainNames()
{
	std::vector<std::string> result;
	// The identifier is the English name and stays the same in every game language; the loaded
	// display name is already translated
	for(const auto * terrain : LIBRARY->terrainTypeHandler->getObjects())
		if(terrain && terrainName(terrain->getId()) == "other")
		{
			std::string name = terrain->getJsonKey().substr(terrain->getJsonKey().rfind(':') + 1);
			std::replace(name.begin(), name.end(), '_', ' ');
			result.push_back(name);
		}
	return result;
}

// ---------------------------------------------------------------------------
// Routes

HeroRoutes::HeroRoutes(CCallback & cc, const CGHeroInstance * hero, const CPathsInfo & paths)
	: hero(hero)
	, paths(paths)
	, options(std::make_unique<PathfinderOptions>(cc))
	, helper(std::make_unique<CPathfinderHelper>(cc, hero, *options))
{
}

HeroRoutes::~HeroRoutes() = default;

Route HeroRoutes::to(const int3 & tile) const
{
	if(tile == hero->visitablePos())
		return std::vector<RouteStep>{};
	CGPath path;
	if(!paths.getPath(path, tile))
		return std::nullopt;

	auto useTurn = [&](int turn)
	{
		// the helper keeps one turn info per day and adds them in order, so earlier days come first
		for(int t = 0; t <= turn; ++t)
			helper->updateTurnInfo(t);
	};

	// path.nodes runs from the destination (index 0) back to the hero (last index)
	std::vector<RouteStep> steps;
	for(size_t i = path.nodes.size() - 1; i > 0; --i)
	{
		const CGPathNode & previous = path.nodes.at(i);
		const CGPathNode & node = path.nodes.at(i - 1);
		RouteStep step;
		step.tile = node.coord;
		step.day = node.turns;
		step.battle = node.action == EPathNodeAction::BATTLE || node.action == EPathNodeAction::TELEPORT_BATTLE;
		if(node.isTeleportAction())
		{
			step.teleport = true;
			step.entrance = previous.coord;
		}
		else
		{
			// moveRemains is what the hero has after each node. A step that starts a new day starts from a
			// full allowance: of the next day after a node with no points left, else of the node's own day
			// (CPathfinder::calculatePaths and MovementCostRule)
			int before = previous.moveRemains;
			useTurn(previous.turns);
			if(previous.moveRemains == 0 || node.turns > previous.turns)
			{
				const int allowanceTurn = previous.moveRemains == 0 ? previous.turns + 1 : previous.turns;
				useTurn(allowanceTurn);
				before = helper->getMaxMovePoints(previous.layer);
			}
			if(node.action == EPathNodeAction::EMBARK || node.action == EPathNodeAction::DISEMBARK)
			{
				// boarding or landing takes all points, or with free boarding the move's cost before the
				// remaining points are converted to the other movement pool
				step.charge = node.moveRemains == 0 ? before : helper->getMovementCost(previous.coord, node.coord, node.layer, before);
			}
			else
				step.charge = before - node.moveRemains;
		}
		steps.push_back(step);
	}
	return steps;
}
}
