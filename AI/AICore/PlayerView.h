/*
 * PlayerView.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/json/JsonNode.h"
#include "../../lib/bonuses/BonusCustomTypes.h"
#include "../../lib/int3.h"
#include "../../lib/texts/CompositeTranslator.h"

#include "MapGrid.h"

class CCallback;
class PathfinderCache;

class CGHeroInstance;
class CGObjectInstance;
class CGTownInstance;

namespace AICore
{
/// The adventure-map state one player can see (fog of war applies), as the protocol v2
/// "state" message: day, resources, heroes (with exploration frontier), towns (with what can be
/// built and recruited) and every visible visitable object with each hero's reach.
/// Call with a shared lock on the game state held.
class PlayerView
{
	CCallback & cc;
	PathfinderCache & paths;
	CompositeTranslator translator;
	int minimapCells = 24; ///< minimap cells across the longer side of the map, as map format 1 defaults it

public:
	PlayerView(CCallback & cc, PathfinderCache & paths);

	const ITranslator & texts() const { return translator; }
	void setMinimapCells(int cells) { minimapCells = cells; }

	/// lastResult: outcome of the previous action, added as "last_result" when not null
	JsonNode describeState(const JsonNode & lastResult) const;
	/// Facts of the game that hold for the whole game: map, victory and defeat conditions, players, day limit and rule numbers
	JsonNode describeGame(bool includeMapText = true) const;
	JsonNode describeHero(const CGHeroInstance * hero) const;
	JsonNode describeTown(const CGTownInstance * town) const;
	/// What the adventure map and its right-click windows show of one explored tile: terrain, road,
	/// the objects on it and the monsters that guard it. The tile must be visible to the player
	JsonNode describeTile(const int3 & tile) const;
	/// Adds "army" (and "strength" from it) of an object we don't own, as far as the game's windows show it:
	/// heroes, towns, garrisons and monsters, the rough guards of a mine and the guards of a scouted bank
	void describeOtherArmy(const CGObjectInstance * obj, JsonNode & entry, const std::vector<const CGHeroInstance *> & heroes) const;
	/// The first of the heroes whose Visions show the object's details, as the game's windows choose it
	static const CGHeroInstance * visionsViewer(const CGObjectInstance * obj, BonusSubtypeID subtype, const std::vector<const CGHeroInstance *> & heroes);
	/// The battles a route starts that the player can foresee: per battle step on an explored tile, its tile, day and the
	/// visible monsters, heroes and towns it is fought against, each fought once, with id, type, pos and strength as seen
	JsonNode routeBattles(const std::vector<RouteStep> & route) const;
	/// Adds "forecast" to the battles of a route, in the order they are fought and with the army left after each: one entry when
	/// the counts are known, else one against the fewest and one against the most creatures shown. Stops at an army that is
	/// not visible, at a town with walls and after a battle that may be lost
	void forecastBattles(const CGHeroInstance * hero, JsonNode & foes) const;
	/// The rankings of the Thieves' Guild window of our towns' taverns, as far as the number of taverns we own opens it
	JsonNode describeThievesGuild() const;
};
}
