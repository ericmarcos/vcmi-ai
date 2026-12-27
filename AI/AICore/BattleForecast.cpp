/*
 * BattleForecast.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "BattleForecast.h"

#include "../../lib/CCreatureHandler.h"
#include "../../lib/IGameSettings.h"
#include "../../lib/bonuses/BonusSelector.h"
#include "../../lib/bonuses/IBonusBearer.h"
#include "../../lib/constants/NumericConstants.h"
#include "../../lib/entities/building/CBuilding.h"
#include "../../lib/entities/faction/CTown.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/spells/CSpellHandler.h"

namespace AICore
{
namespace
{
constexpr int32_t FIELD_LENGTH = 14; ///< hexes between the lines of both armies
constexpr int32_t FULL_DAMAGE_RANGE = GameConstants::BATTLE_SHOOTING_PENALTY_DISTANCE;
constexpr int32_t MAX_ROUNDS = 100;
constexpr int32_t WALL = 10; ///< first position inside the walls
constexpr int32_t MOAT = WALL - 1;
constexpr double MOAT_DAMAGE = 160; ///< of a crossing, fitted to real sieges; one hit deals 70 to 150, and some moats hit more than once
constexpr int32_t TOWN_LEVEL = 8; ///< buildings that raise the damage of towers; the player does not see those of other players

struct Fighter
{
	const ForecastStack * stats;
	bool attacker;
	double health;
	int32_t position;
	int32_t shots;
	int32_t retaliations = 0;
	const Fighter * engaged = nullptr; ///< the enemy it stands next to since its last melee attack

	Fighter(const ForecastStack & stack, bool attacker)
		: stats(&stack), attacker(attacker), health(stack.count * stack.health), position(attacker ? 0 : FIELD_LENGTH), shots(stack.shots)
	{
	}

	bool alive() const { return health > 0; }
	double count() const { return std::ceil(health / stats->health - 1e-6); }
	int32_t distance(const Fighter & other) const { return std::abs(position - other.position); }
};

double chance(const IGameSettings & settings, EGameSettings list, EGameSettings dice, int32_t value)
{
	const auto chances = settings.getVector(list);
	if(value <= 0 || chances.empty())
		return 0;
	return static_cast<double>(chances[std::min<size_t>(value, chances.size()) - 1]) / settings.getInteger(dice);
}

class Battle
{
	const IGameSettings & settings;
	const ForecastWalls & walls;
	std::vector<Fighter> fighters;
	ForecastSpells magic;
	double wallHealth;

	double damage(const Fighter & by, const Fighter & to, bool shooting) const
	{
		const double advantage = by.stats->attack[shooting] - to.stats->defence[shooting] * (1 - by.stats->ignoredDefence);
		double raising = 1 + by.stats->boost[shooting];
		double lowering = 1 - to.stats->armour[shooting];
		if(advantage > 0)
			raising += std::min(advantage * settings.getDouble(EGameSettings::COMBAT_ATTACK_POINT_DAMAGE_FACTOR), settings.getDouble(EGameSettings::COMBAT_ATTACK_POINT_DAMAGE_FACTOR_CAP));
		else
			lowering *= 1 - std::min(-advantage * settings.getDouble(EGameSettings::COMBAT_DEFENSE_POINT_DAMAGE_FACTOR), settings.getDouble(EGameSettings::COMBAT_DEFENSE_POINT_DAMAGE_FACTOR_CAP));
		raising += chance(settings, EGameSettings::COMBAT_GOOD_LUCK_CHANCE, EGameSettings::COMBAT_LUCK_DICE_SIZE, by.stats->luck);
		lowering *= 1 - chance(settings, EGameSettings::COMBAT_BAD_LUCK_CHANCE, EGameSettings::COMBAT_LUCK_DICE_SIZE, -by.stats->luck) / 2;
		if(shooting ? by.distance(to) > FULL_DAMAGE_RANGE : by.stats->meleePenalty)
			lowering /= 2;
		if(shooting && walls.health > 0 && !inside(by) && inside(to) && !by.stats->ignoresWalls)
			lowering /= 2;
		return by.count() * by.stats->damage[shooting] * raising * lowering;
	}

	static bool inside(const Fighter & unit) { return unit.position >= WALL; }
	bool wallStands() const { return wallHealth > 0.5; }

	/// Defenders that do not shoot stay behind the walls while towers shoot and enemies that do not shoot are left, as BattleAI plays it
	bool staysInside(const Fighter & unit) const
	{
		return !unit.attacker && walls.health > 0 && !walls.towers.empty() && inside(unit)
			&& std::ranges::any_of(fighters, [&](const Fighter & other){ return other.attacker && other.alive() && !canShoot(other); });
	}

	bool canReach(const Fighter & unit, const Fighter & target) const
	{
		if(unit.distance(target) > unit.stats->speed + 1)
			return false;
		if(walls.health <= 0 || inside(unit) == inside(target))
			return true;
		if(!unit.attacker)
			return !staysInside(unit) || (!wallStands() && target.position == MOAT);
		return unit.stats->flying || (!wallStands() && (!walls.moat || unit.position == MOAT));
	}

	void approach(Fighter & unit, const Fighter & target)
	{
		const int32_t from = unit.position;
		const int32_t step = std::min(unit.stats->speed, unit.distance(target));
		unit.position += from < target.position ? step : -step;
		if(walls.health <= 0 || unit.stats->flying)
			return;
		if(staysInside(unit) || (!unit.attacker && from >= WALL))
			unit.position = std::max(unit.position, WALL);
		if(!unit.attacker || from >= WALL)
			return;
		if(wallStands())
			unit.position = std::min(unit.position, MOAT - 1);
		else if(walls.moat && from < MOAT && unit.position >= MOAT)
		{
			unit.position = MOAT;
			unit.health -= MOAT_DAMAGE;
		}
	}

	static double valueLost(const Fighter & of, double damage)
	{
		return std::min(damage, of.health) / of.stats->health * of.stats->value;
	}

	bool canShoot(const Fighter & unit) const
	{
		return unit.shots > 0 && std::ranges::none_of(fighters, [&](const Fighter & other){ return other.alive() && other.engaged == &unit; });
	}

	void strike(Fighter & unit, Fighter & target, double share)
	{
		for(int32_t i = 0; i < unit.stats->attacks && unit.alive() && target.alive(); ++i)
		{
			target.health -= damage(unit, target, false) * share;
			if(i > 0 || !target.alive() || target.retaliations <= 0 || unit.stats->preventsRetaliation)
				continue;
			--target.retaliations;
			unit.health -= damage(target, unit, false);
		}
	}

	/// share: the actions of the turn on average, with good or bad morale
	void act(Fighter & unit, double share)
	{
		const bool shooting = canShoot(unit);
		Fighter * best = nullptr;
		double bestTrade = 0;
		Fighter * nearest = nullptr;
		for(auto & other : fighters)
		{
			if(other.attacker == unit.attacker || !other.alive())
				continue;
			if(!nearest || unit.distance(other) < unit.distance(*nearest))
				nearest = &other;
			if(!shooting && !canReach(unit, other))
				continue;
			double trade = valueLost(other, damage(unit, other, shooting) * unit.stats->attacks);
			if(!shooting && other.retaliations > 0 && !unit.stats->preventsRetaliation)
			{
				Fighter hit = other;
				hit.health -= damage(unit, other, false);
				if(hit.alive())
					trade -= valueLost(unit, damage(hit, unit, false));
			}
			if(!best || trade > bestTrade)
			{
				best = &other;
				bestTrade = trade;
			}
		}
		if(shooting && best)
		{
			for(int32_t i = 0; i < unit.stats->attacks && unit.shots > 0 && best->alive(); ++i, --unit.shots)
				best->health -= damage(unit, *best, true) * share;
		}
		else if(best)
		{
			unit.position = best->position;
			unit.engaged = best;
			strike(unit, *best, share);
		}
		else if(nearest)
			approach(unit, *nearest);
	}

	void castSpell()
	{
		double damage = 0;
		int32_t cost = 0;
		for(const auto & [spellDamage, spellCost] : magic.spells)
			if(spellCost <= magic.mana && spellDamage > damage)
				std::tie(damage, cost) = std::pair(spellDamage, spellCost);
		Fighter * target = nullptr;
		for(auto & unit : fighters)
			if(!unit.attacker && unit.alive() && (!target || valueLost(unit, damage) > valueLost(*target, damage)))
				target = &unit;
		if(damage <= 0 || !target)
			return;
		target->health -= damage;
		magic.mana -= cost;
	}

	void shootTowers()
	{
		for(const double damage : walls.towers)
		{
			auto dealt = [&](const Fighter & unit){ return damage * (1 - unit.stats->armour[true]); };
			Fighter * target = nullptr;
			for(auto & unit : fighters)
				if(unit.attacker && unit.alive() && (!target || valueLost(unit, dealt(unit)) > valueLost(*target, dealt(*target))))
					target = &unit;
			if(target)
				target->health -= dealt(*target);
		}
	}

	bool alive(bool attacker) const
	{
		return std::ranges::any_of(fighters, [&](const Fighter & unit){ return unit.attacker == attacker && unit.alive(); });
	}

public:
	Battle(const std::vector<ForecastStack> & attackers, const ForecastSpells & spells, const std::vector<ForecastStack> & defenders, const ForecastWalls & walls, const IGameSettings & settings)
		: settings(settings), walls(walls), magic(spells), wallHealth(walls.health)
	{
		for(const auto & stack : attackers)
			fighters.emplace_back(stack, true);
		for(const auto & stack : defenders)
			fighters.emplace_back(stack, false);
	}

	void play()
	{
		std::vector<Fighter *> order;
		for(auto & unit : fighters)
			order.push_back(&unit);
		std::ranges::stable_sort(order, std::greater(), [](const Fighter * unit){ return unit->stats->speed; });

		for(int32_t round = 0; round < MAX_ROUNDS && alive(true) && alive(false); ++round)
		{
			for(auto * unit : order)
				unit->retaliations = unit->stats->retaliations;
			shootTowers();
			wallHealth -= walls.catapult;
			castSpell();
			for(auto * unit : order)
				if(unit->alive())
					act(*unit, 1 + chance(settings, EGameSettings::COMBAT_GOOD_MORALE_CHANCE, EGameSettings::COMBAT_MORALE_DICE_SIZE, unit->stats->morale)
						- chance(settings, EGameSettings::COMBAT_BAD_MORALE_CHANCE, EGameSettings::COMBAT_MORALE_DICE_SIZE, -unit->stats->morale));
		}
	}

	ForecastOutcome outcome() const
	{
		ForecastOutcome result;
		result.won = alive(true) && !alive(false);
		result.manaLeft = magic.mana;
		double attackers = 0;
		double attackersLeft = 0;
		double defenders = 0;
		for(const auto & unit : fighters)
		{
			const auto left = unit.alive() ? static_cast<int32_t>(unit.count()) : 0;
			if(unit.attacker)
			{
				result.attackersLeft.push_back(left);
				attackersLeft += left * unit.stats->value;
				attackers += unit.stats->count * unit.stats->value;
				continue;
			}
			result.healthKilled += static_cast<int64_t>((unit.stats->count - left) * unit.stats->health);
			result.defendersLeft += left * unit.stats->value;
			defenders += unit.stats->count * unit.stats->value;
		}
		if(defenders > 0)
			result.defendersLeft /= defenders;
		// The margins within which about half of the battles are won in the game
		if(walls.health > 0)
			result.close = result.won ? attackersLeft < attackers * 0.5 : result.defendersLeft < 0.1;
		else
			result.close = !result.won && result.defendersLeft < 0.5;
		return result;
	}
};
}

ForecastStack::ForecastStack(const ACreature & unit, CreatureID creature, int32_t count, TerrainId terrain)
	: creature(creature), count(count), health(std::max<double>(1, unit.getMaxHealth())), value(creature.toCreature()->getAIValue())
{
	const IBonusBearer & bonuses = *unit.getBonusBearer();
	const int32_t native = unit.isNativeTerrain(terrain) ? 1 : 0; // the bonus of BattleInfo::setupBattle
	speed = static_cast<int32_t>(unit.getMovementRange()) + native;
	for(const bool shooting : {false, true})
	{
		const BonusSubtypeID kind = shooting ? BonusCustomSubtype::damageTypeRanged : BonusCustomSubtype::damageTypeMelee;
		attack[shooting] = unit.getAttack(shooting) + native;
		defence[shooting] = unit.getDefense(shooting) + native;
		damage[shooting] = (unit.getMinDamage(shooting) + unit.getMaxDamage(shooting)) / 2.0;
		boost[shooting] = bonuses.valOfBonuses(BonusType::PERCENTAGE_DAMAGE_BOOST, kind) / 100.0;
		armour[shooting] = std::min(1.0, (bonuses.valOfBonuses(BonusType::GENERAL_DAMAGE_REDUCTION, kind)
			+ bonuses.valOfBonuses(BonusType::GENERAL_DAMAGE_REDUCTION, BonusCustomSubtype::damageTypeAll)) / 100.0);
	}
	ignoredDefence = std::min(1.0, bonuses.valOfBonuses(BonusType::ENEMY_DEFENCE_REDUCTION) / 100.0);
	if(bonuses.hasBonusOfType(BonusType::SHOOTER))
	{
		shots = bonuses.valOfBonuses(BonusType::SHOTS);
		meleePenalty = !bonuses.hasBonusOfType(BonusType::NO_MELEE_PENALTY);
	}
	flying = bonuses.hasBonusOfType(BonusType::FLYING);
	ignoresWalls = bonuses.hasBonusOfType(BonusType::NO_WALL_PENALTY);
	attacks = 1 + std::max(0, bonuses.valOfBonuses(BonusType::ADDITIONAL_ATTACK));
	retaliations = bonuses.hasBonusOfType(BonusType::UNLIMITED_RETALIATIONS) ? std::numeric_limits<int32_t>::max()
		: 1 + bonuses.valOfBonuses(BonusType::ADDITIONAL_RETALIATION);
	preventsRetaliation = bonuses.hasBonusOfType(BonusType::BLOCKS_RETALIATION);
	morale = unit.moraleVal();
	luck = unit.luckVal();
}

ForecastSpells::ForecastSpells(const CGHeroInstance & hero)
	: mana(hero.mana)
{
	for(const auto & id : hero.getSpellsInSpellbook())
	{
		const auto * spell = id.toSpell();
		if(hero.hasSpellbook() && spell->isCombat() && spell->isOffensive() && spell->isDamage())
			spells.emplace_back(spell->calculateDamage(&hero), hero.getSpellCost(spell));
	}
}

ForecastWalls::ForecastWalls(const CTown & town, int32_t fortLevel, const CGHeroInstance & attacker)
{
	TownFortifications all = town.fortifications;
	for(const auto & [level, building] : {std::pair(1, BuildingID::FORT), std::pair(2, BuildingID::CITADEL), std::pair(3, BuildingID::CASTLE)})
		if(fortLevel >= level && town.buildings.contains(building))
			all += town.buildings.at(building)->fortifications;
	if(all.wallsHealth <= 0)
		return;
	health = all.wallsHealth;
	moat = all.hasMoat;
	// the damage of the script arrowTowerDamage: from the base to twice the base
	if(all.citadelHealth > 0)
		towers.push_back(1.5 * (10 + 2 * TOWN_LEVEL));
	for(const auto tower : {all.upperTowerHealth, all.lowerTowerHealth})
		if(tower > 0)
			towers.push_back(1.5 * (6 + TOWN_LEVEL));
	// averages of the script catapult, by the level of Ballistics
	static const std::array<double, 4> HITS = {0.9, 1.15, 1.85, 2.5};
	catapult = HITS[std::clamp(attacker.valOfBonuses(BonusType::CATAPULT_EXTRA_SHOTS), 0, 3)];
}

ForecastOutcome forecastBattle(const std::vector<ForecastStack> & attackers, const ForecastSpells & spells, const std::vector<ForecastStack> & defenders, const ForecastWalls & walls, const IGameSettings & settings)
{
	Battle battle(attackers, spells, defenders, walls, settings);
	battle.play();
	return battle.outcome();
}

std::vector<ForecastStack> splitMonsters(const ForecastStack & monsters, double attackerStrength)
{
	static const std::array<std::pair<double, int32_t>, 6> SPLITS = {{{0.5, 7}, {0.67, 6}, {1, 5}, {1.5, 4}, {2, 3}, {std::numeric_limits<double>::infinity(), 2}}};
	const double ratio = attackerStrength / std::max(1.0, monsters.count * monsters.value);
	int32_t parts = std::ranges::find_if(SPLITS, [&](const auto & split){ return ratio < split.first; })->second;
	parts = std::clamp(parts, 1, std::max(1, monsters.count));
	std::vector<ForecastStack> result(parts, monsters);
	for(int32_t i = 0; i < parts; ++i)
		result[i].count = monsters.count / parts + (i < monsters.count % parts ? 1 : 0);
	return result;
}
}
