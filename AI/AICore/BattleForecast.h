/*
 * BattleForecast.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/constants/EntityIdentifiers.h"

class ACreature;
class CGHeroInstance;
class CTown;
class IGameSettings;

namespace AICore
{
/// A creature stack of a forecast with the stats it fights with. Pairs hold the values for melee and for shooting
struct ForecastStack
{
	CreatureID creature;
	int32_t count = 0;
	double health = 1; ///< of one creature
	double value = 0; ///< AI value of one creature
	int32_t speed = 0;
	std::array<double, 2> attack{};
	std::array<double, 2> defence{};
	std::array<double, 2> damage{}; ///< average of one creature
	std::array<double, 2> boost{}; ///< share added to the damage dealt
	std::array<double, 2> armour{}; ///< share taken off the damage received
	double ignoredDefence = 0; ///< share of the target's defence
	int32_t shots = 0; ///< 0 for creatures that do not shoot
	int32_t attacks = 1;
	int32_t retaliations = 1; ///< per round
	bool preventsRetaliation = false;
	bool meleePenalty = false;
	bool flying = false;
	bool ignoresWalls = false; ///< shoots over walls without a penalty
	int32_t morale = 0;
	int32_t luck = 0;

	/// Stats of a creature type, or of a stack with the bonuses of its hero
	ForecastStack(const ACreature & unit, CreatureID creature, int32_t count, TerrainId terrain);
};

/// The attacking hero's spells that damage enemies, cast once a round while the mana lasts
struct ForecastSpells
{
	std::vector<std::pair<double, int32_t>> spells; ///< damage and mana cost
	int32_t mana = 0;

	ForecastSpells() = default;
	explicit ForecastSpells(const CGHeroInstance & hero);
};

/// The fortifications of an attacked town, as far as its faction and fort level tell them
struct ForecastWalls
{
	int32_t health = 0; ///< hits a wall section takes; 0 without walls
	bool moat = false;
	std::vector<double> towers; ///< average damage of one shot of each tower
	double catapult = 0; ///< average hits on the weakest wall section per round

	ForecastWalls() = default;
	ForecastWalls(const CTown & town, int32_t fortLevel, const CGHeroInstance & attacker);
};

struct ForecastOutcome
{
	bool won = false; ///< by the attackers
	bool close = false; ///< the margin is too small to rely on
	std::vector<int32_t> attackersLeft; ///< per attacking stack
	int64_t healthKilled = 0; ///< total health of the defenders killed, the base of the experience
	double defendersLeft = 0; ///< share of the defenders' AI value
	int32_t manaLeft = 0; ///< of the attacking hero
};

/// Plays a battle with average rolls: stacks act by speed, walk or shoot along one line, strike back and attack the target with
/// the best trade of AI value. In a siege, walkers wait outside until the catapult opens a wall, and the towers shoot every round.
/// Other spells, war machines other than the catapult, obstacles and special abilities are left out
ForecastOutcome forecastBattle(const std::vector<ForecastStack> & attackers, const ForecastSpells & spells, const std::vector<ForecastStack> & defenders, const ForecastWalls & walls, const IGameSettings & settings);

/// The stacks a group of monsters splits into against an army of the given strength, as CGCreature does by default
std::vector<ForecastStack> splitMonsters(const ForecastStack & monsters, double attackerStrength);
}
