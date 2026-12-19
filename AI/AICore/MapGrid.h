/*
 * MapGrid.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/int3.h"
#include "../../lib/json/JsonNode.h"

class CCallback;
class CGHeroInstance;
class CGObjectInstance;
struct CPathsInfo;
class CPathfinderHelper;
struct PathfinderOptions;

/// The text map of model players, "map format 1" (docs/ai/PLAN-ascii-map.md; the normative text is
/// heroes-bench's docs/map_format.md). A MapGrid holds what the player knows of each tile; the drawn rows
/// and minimap are computed from it, and everything after that works on the drawn rows alone, so the
/// shared conformance fixtures run against the same functions as the game.
namespace AICore
{
/// The symbol table of config/ai/map-symbols.json, a copy of heroes-bench's docs/map_symbols.json
class MapSymbols
{
	std::map<std::string, char> terrains; ///< by name, in the file: grass, dirt, ..., other, rock
	std::string terrainOrder; ///< terrain symbols in table order, for minimap ties
	std::map<std::string, char> objects; ///< by name: own_town, mine, ..., boat, map_market, passage, other_object
	std::string objectOrder; ///< object symbols in table order
	std::map<std::string, char> obstacles; ///< by fixture code: ^, o, #
	char roadSymbol = '=';
	char ownHeroSymbol = 'H';
	char otherHeroSymbol = 'E';
	char boatSymbol = 'b';
	std::string overlay; ///< symbols that take a minimap cell over its terrain, in priority order
	std::vector<std::string> legendLines;
	std::string otherTerrainLabel;

public:
	/// Throws std::runtime_error if the file is not "map format 1" or lacks a table
	static MapSymbols fromJson(const JsonNode & table);
	/// config/ai/map-symbols.json, loaded once
	static const MapSymbols & shipped();

	char terrain(const std::string & name) const;
	char object(const std::string & name) const;
	char obstacle(const std::string & fixtureCode) const;
	char road() const { return roadSymbol; }
	char ownHero() const { return ownHeroSymbol; }
	char otherHero() const { return otherHeroSymbol; }
	const std::string & terrainsInOrder() const { return terrainOrder; }
	const std::string & minimapOverlay() const { return overlay; }
	/// Of two objects on one tile, the one drawn: a boat, else the one earlier in the table
	char drawnObject(char current, char added) const;
	/// The legend lines joined with line feeds; otherTerrains are the names of the terrains drawn as `+`
	std::string legend(std::vector<std::string> otherTerrains) const;
};

/// What the player knows of one tile. The terrain stays separate from what covers it until the minimap is computed.
struct MapTile
{
	bool explored = false;
	char terrain = ' '; ///< terrain symbol, rock and other terrains included
	char road = ' '; ///< `=` or a space for none
	char obstacle = ' '; ///< `^`, `#` or a space for none
	char object = ' '; ///< the drawn object symbol, or a space for none
	char hero = ' '; ///< `H`, `E` or a space for none

	/// The symbol of the tile on the map (tile priority of map format 1)
	char drawn() const;
};

struct MapGrid
{
	int width = 0;
	int height = 0;
	int levels = 0;
	std::vector<MapTile> tiles; ///< level by level, row by row

	MapGrid(int width, int height, int levels);
	MapTile & at(const int3 & tile);
	const MapTile & at(const int3 & tile) const;
	bool contains(const int3 & tile) const;
	/// One string per row of each level, as drawn
	std::vector<std::vector<std::string>> drawnRows() const;
	/// Minimap cells of each level, one string per block row (blocks of step x step tiles)
	std::vector<std::vector<std::string>> minimapCells(int step, const MapSymbols & symbols) const;
};

/// The drawn map of a player: the input of every map text
struct MapRows
{
	int width = 0;
	int height = 0;
	std::vector<std::vector<std::string>> levels; ///< [z][y], one character per tile
	std::vector<int3> ownHeroes; ///< in the engine's order: centres of default windows and automatic windows
	std::vector<int3> ownTowns;
	int minimapStep = 1;
	std::vector<std::vector<std::string>> minimap; ///< cells of each level (MapGrid::minimapCells)

	int levelCount() const { return static_cast<int>(levels.size()); }
};

/// Inclusive bounds of a window on one level
struct MapWindow
{
	int z = 0;
	int x0 = 0;
	int y0 = 0;
	int x1 = 0;
	int y1 = 0;

	bool operator==(const MapWindow & other) const = default;
};

/// A tool reply: the text, or the message of a rejected or refused call
struct MapReply
{
	std::string text;
	bool error = false;
};

/// Blocks of every map text are separated by an empty line
std::string joinMapBlocks(const std::vector<std::string> & blocks);
/// Column header rows for columns starting at these x, each line starting with "   |"
std::vector<std::string> columnHeaderRows(const std::vector<int> & columns);
std::string windowBlock(const MapRows & rows, const MapWindow & window);
/// Blocks of max(width, height) / cells tiles, rounded up, at least 1
int minimapStep(int width, int height, int cells);
/// The minimap block of one level from its cells (MapGrid::minimapCells)
std::string minimapBlock(int width, int height, int z, int step, const std::vector<std::string> & cells);
/// Windows of radius tiles around each centre, merged while a merged box fits in mergeMax x mergeMax
std::vector<MapWindow> automaticWindows(const MapRows & rows, const std::vector<int3> & centres, int radius, int mergeMax);
/// The automatic windows around the player's heroes and towns, then the minimap of each level
std::string automaticMapText(const MapRows & rows, int radius, int mergeMax);
/// Every level as one window block
std::string wholeMapText(const MapRows & rows);
/// The map of decision models: the whole map up to maxTiles tiles on all levels, else the automatic map text
std::string decisionMapText(const MapRows & rows, int64_t maxTiles, int radius, int mergeMax);

/// The `get_map` tool: validates the arguments, picks the window and refuses a reply over maxChars
MapReply getMap(const MapRows & rows, const JsonNode & args, size_t maxChars);

/// One step of an engine route after the start
struct RouteStep
{
	bool teleport = false;
	int3 entrance; ///< teleport only
	int3 tile; ///< the tile stepped onto, or the exit of a teleport
	int charge = 0; ///< movement points
	int day = 0; ///< 0 is today
	bool battle = false; ///< the step starts a battle (the engine's route only)
	bool visit = false; ///< object visits can also offer combat with guards
};
using Route = std::optional<std::vector<RouteStep>>;

/// The `find_path` tool. heroTile: the tile of the player's hero named by `hero`, if it is one;
/// explored: whether the player explored a tile; route: the engine's route to a tile, called only for
/// explored tiles other than the hero's own. Nothing is looked up for a rejected request.
/// battles: if given, the battles of a found route as a JSON list; then each reachable target gets the envelope
/// fields "day_stops" (where the hero ends each day before the last) and "battles", when not empty: on the
/// result of a single target, or as {x, y, z, day_stops?, battles?} items of a top-level "details" list in a batch.
/// They are VCMI's additions outside map format 1 and count towards maxChars
MapReply findPath(int width, int height, int levels, const JsonNode & args, size_t maxChars,
	const std::function<std::optional<int3>(const JsonNode & hero)> & heroTile,
	const std::function<bool(const int3 &)> & explored,
	const std::function<Route(const int3 &)> & route,
	const std::function<JsonNode(const std::vector<RouteStep> &)> & battles = {});
/// The tile where a route's hero ends each day before the day of its last step, from day 0
std::vector<int3> dayStops(const int3 & start, const std::vector<RouteStep> & route);
/// The `inspect_tile` tool: one tile (x, y, and z on maps with more than one level) or `tiles`, a list of 1 to 10.
/// explored: whether the player explored a tile; describe: what the player sees of an explored tile.
/// A single unexplored tile is refused; in a list it gets an error entry
MapReply inspectTiles(int width, int height, int levels, const JsonNode & args, size_t maxChars,
	const std::function<bool(const int3 &)> & explored,
	const std::function<JsonNode(const int3 &)> & describe);
/// The result of one `find_path` target, fields in the order of the format
std::string pathResultJson(const int3 & start, const int3 & target, const Route & route);

/// The map of one player as its callback shows it; call with a shared lock on the game state held
MapGrid buildMapGrid(CCallback & cc, const MapSymbols & symbols);
/// The "map" of a state: width, height, drawn rows of each level and the minimap cells
JsonNode mapToJson(const MapGrid & grid, const MapSymbols & symbols, int minimapCells);
/// MapRows from a state's "map" (rows and minimap), "heroes" and "towns"
MapRows mapRowsFromState(const JsonNode & state);
/// The names of the terrains of the loaded rules that are drawn as `+`
std::vector<std::string> otherTerrainNames();

/// Routes of one hero from its computed paths, with each step's charge in movement points
class HeroRoutes
{
	const CGHeroInstance * hero;
	const CPathsInfo & paths;
	std::unique_ptr<PathfinderOptions> options;
	std::unique_ptr<CPathfinderHelper> helper;

public:
	HeroRoutes(CCallback & cc, const CGHeroInstance * hero, const CPathsInfo & paths);
	~HeroRoutes();
	/// The route to a tile, nullopt if the paths have none; empty for the hero's own tile
	Route to(const int3 & tile) const;
};

/// Total charge of a route
int routeMovement(const std::vector<RouteStep> & route);
}
