/*
 * BattleOptions.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "BattleOptions.h"
#include "DecisionOptions.h"

#include "../../lib/battle/BattleHex.h"

namespace
{
std::string shortKey(const std::string & key)
{
	auto pos = key.rfind(':');
	return pos == std::string::npos ? key : key.substr(pos + 1);
}

std::string unitName(const JsonNode & unit)
{
	const auto key = decisionKey(unit["creature"].String());
	if(unit["count"].isNull())
		return "dead " + key;
	return key + " x" + std::to_string(unit["count"].Integer());
}

std::string location(int64_t id)
{
	const BattleHex hex(static_cast<si16>(id));
	if(!hex.isValid())
		return "off grid";
	return "hex " + std::to_string(id) + " (" + std::to_string(hex.getX()) + "," + std::to_string(hex.getY()) + ")";
}

std::string unitPosition(const JsonNode & unit)
{
	if(unit["turret"].Bool())
		return "turret at " + location(unit["tower_hex"].Integer()) + " (not a melee target)";
	return location(unit["pos"].Integer());
}

std::string interval(const JsonNode & preview, const std::string & key)
{
	const auto low = preview[key + "_min"].Integer();
	const auto high = preview[key + "_max"].Integer();
	return std::to_string(low) + (high == low ? "" : "-" + std::to_string(high));
}

std::string previewText(const JsonNode & preview)
{
	if(preview.isNull())
		return {};
	std::string text = ", est. " + interval(preview, "damage") + " dmg, " + interval(preview, "kills") + " kills";
	if(!preview["penalty"].isNull())
		return text + (preview["penalty"].Bool() ? ", range/wall penalty" : ", full range");
	if(preview["retaliation_max"].Integer() == 0)
		return text + ", no retaliation";
	return text + ", retaliation " + interval(preview, "retaliation") + " dmg";
}

std::string heroLine(const JsonNode & hero, bool mine)
{
	if(hero.isNull())
		return {};
	std::string text = (mine ? "Your hero " : "Enemy hero ") + hero["name"].String();
	for(const std::string key : {"attack", "defence", "spellpower", "knowledge"})
		text += ", " + key + " " + std::to_string(hero["primary"][key].Integer());
	text += ", mana " + std::to_string(hero["mana"].Integer());
	for(const auto & [school, level] : hero["schools"].Struct())
		if(level.Integer() > 0)
			text += ", " + shortKey(school) + " " + std::to_string(level.Integer());
	if(hero["cast_this_round"].Bool())
		text += ", cast this round";
	if(mine)
		text += hero["can_cast_this_round"].Bool() ? ", can cast now" : ", cannot cast now";
	return text + "\n";
}

int distance(int a, int b)
{
	return BattleHex::getDistance(BattleHex(static_cast<si16>(a)), BattleHex(static_cast<si16>(b)));
}

int separation(int hex, int backOffset, const JsonNode & unit)
{
	const int front = static_cast<int>(unit["pos"].Integer());
	const int back = unit["back_hex"].isNull() ? front : static_cast<int>(unit["back_hex"].Integer());
	return std::min({distance(hex, front), distance(hex, back), distance(hex + backOffset, front), distance(hex + backOffset, back)});
}

using UnitMap = std::map<int64_t, const JsonNode *>;

std::string label(const UnitMap & units, int64_t id)
{
	auto it = units.find(id);
	if(it == units.end())
		return "unit " + std::to_string(id);
	const auto & unit = *it->second;
	return "#" + std::to_string(id) + " " + unitName(unit) + " " + unitPosition(unit);
}

std::vector<BattleChoice> spellChoices(const JsonNode & battle, const UnitMap & units, size_t limit)
{
	struct Aim
	{
		const JsonNode * spell;
		const JsonNode * target;
		int score;
		int friendly;
		bool creature;
	};
	std::vector<std::vector<Aim>> pools;
	for(bool creature : {true, false})
	{
		for(const auto & spell : battle[creature ? "unit_spells" : "spells"].Vector())
		{
			// Give each first selection of Teleport or Sacrifice a turn.
			std::map<int64_t, std::vector<Aim>> bySource;
			for(const auto & target : spell["targets"].Vector())
			{
				int score = 0;
				int friendly = 0;
				for(const auto & id : target["hits"].Vector())
				{
					const auto hit = units.find(id.Integer());
					if(hit == units.end())
						continue;
					if((*hit->second)["mine"].Bool())
						++friendly;
					else
						++score;
				}
				if(!target["hits"].isNull() && target["hits"].Vector().empty() && target["hex"].Integer() >= 0)
					continue;
				if(!target["unit"].isNull() && !target["damage"].isNull())
				{
					// Chain damage is highest on the first target.
					if(const auto hit = units.find(target["unit"].Integer()); hit != units.end())
						score += (*hit->second)["mine"].Bool() ? -1 : 1;
				}
				if(target["unit"].isNull() && target["hits"].isNull() && target["hex"].Integer() >= 0)
				{
					// Prefer location spells near the fighting over empty corners.
					const int hex = static_cast<int>(target["hex"].Integer());
					score = -GameConstants::BFIELD_SIZE;
					for(const auto & unit : battle["units"].Vector())
						if(!unit["mine"].Bool() && !unit["turret"].Bool())
							score = std::max(score, -separation(hex, 0, unit));
				}
				const int64_t sourceID = target["source_unit"].isNull() ? -1 : target["source_unit"].Integer();
				bySource[sourceID].push_back({&spell, &target, score - friendly, friendly, creature});
			}
			for(auto & [source, pool] : bySource)
			{
				std::stable_sort(pool.begin(), pool.end(), [](const Aim & a, const Aim & b)
				{
					if(a.score != b.score)
						return a.score > b.score;
					if(a.friendly != b.friendly)
						return a.friendly < b.friendly;
					return (*a.target)["damage"].Integer() > (*b.target)["damage"].Integer();
				});
				std::set<std::string> seen;
				std::erase_if(pool, [&](const Aim & aim)
				{
					const auto & hits = (*aim.target)["hits"];
					return (*aim.target)["unit"].isNull() && !hits.isNull() && !seen.insert(hits.toCompactString()).second;
				});
				pools.push_back(std::move(pool));
			}
		}
	}

	std::vector<BattleChoice> choices;
	for(size_t i = 0; choices.size() < limit; ++i)
	{
		const auto before = choices.size();
		for(const auto & pool : pools)
		{
			if(i >= pool.size())
				continue;
			const auto & aim = pool[i];
			const auto & spell = *aim.spell;
			const auto & target = *aim.target;
			const std::string type = aim.creature ? "unit_cast" : "cast";
			BattleChoice choice;
			choice.id = type + ":" + std::to_string(spell["id"].Integer()) + ":" + std::to_string(target["hex"].Integer());
			const auto name = aim.creature && spell["id"].Integer() == -1 ? "random beneficial spell" : decisionKey(spell["name"].String());
			choice.description = (aim.creature ? "unit casts " : "hero casts ") + name;
			if(!aim.creature)
				choice.description += " (" + std::to_string(spell["cost"].Integer()) + " mana)";
			if(!target["source_unit"].isNull())
			{
				choice.id += ":" + std::to_string(target["source_unit"].Integer());
				choice.description += " on " + label(units, target["source_unit"].Integer()) + " then";
				choice.reply["source_unit"] = target["source_unit"];
			}
			if(!target["unit"].isNull())
				choice.description += " on " + label(units, target["unit"].Integer());
			else if(target["hex"].Integer() >= 0)
				choice.description += " at " + location(target["hex"].Integer());
			std::string allies, enemies;
			for(const auto & id : target["hits"].Vector())
			{
				const auto hit = units.find(id.Integer());
				if(hit == units.end())
					continue;
				auto & group = (*hit->second)["mine"].Bool() ? allies : enemies;
				group += " #" + std::to_string(id.Integer());
			}
			if(!enemies.empty())
				choice.description += ", enemy" + enemies;
			if(!allies.empty())
				choice.description += ", ally" + allies;
			if(!target["damage"].isNull())
				choice.description += ", est. " + std::to_string(target["damage"].Integer()) + " dmg, " + std::to_string(target["kills"].Integer()) + " kills total";
			choice.reply["type"].String() = type;
			choice.reply["spell"] = spell["id"];
			choice.reply["target_hex"] = target["hex"];
			choices.push_back(std::move(choice));
			if(choices.size() == limit)
				break;
		}
		if(choices.size() == before)
			break;
	}
	return choices;
}

}

namespace
{
/// The units of a battle message, and the choices the lists of that message stand for
struct BattleView
{
	const JsonNode & battle;
	UnitMap units; ///< corpses included
	const JsonNode * active = nullptr;
	std::vector<const JsonNode *> enemies; ///< without turrets
	int myPos = -1;
	int backOffset = 0;

	explicit BattleView(const JsonNode & message)
		: battle(message)
	{
		for(const auto & unit : battle["units"].Vector())
		{
			units[unit["id"].Integer()] = &unit;
			if(unit["id"].Integer() == battle["active"].Integer())
				active = &unit;
			if(!unit["mine"].Bool() && !unit["turret"].Bool())
				enemies.push_back(&unit);
		}
		for(const auto & corpse : battle["corpses"].Vector())
			units[corpse["id"].Integer()] = &corpse;
		if(active)
		{
			myPos = static_cast<int>((*active)["pos"].Integer());
			if(!(*active)["back_hex"].isNull())
				backOffset = static_cast<int>((*active)["back_hex"].Integer()) - myPos;
		}
	}

	int nearestEnemy(int hex) const
	{
		int best = 1000;
		for(const auto * enemy : enemies)
			best = std::min(best, separation(hex, backOffset, *enemy));
		return best;
	}

	BattleChoice shot(int64_t target) const
	{
		BattleChoice choice;
		choice.id = "shoot:" + std::to_string(target);
		choice.description = "shoot " + label(units, target) + previewText(battle["shot_previews"][std::to_string(target)]);
		choice.reply["type"].String() = "shoot";
		choice.reply["target"].Integer() = target;
		return choice;
	}

	BattleChoice melee(int64_t target, int from, const JsonNode & preview) const
	{
		BattleChoice choice;
		choice.id = "melee:" + std::to_string(target) + ":" + std::to_string(from);
		choice.description = "attack " + label(units, target) + (from == myPos ? " without moving" : " from " + location(from)) + previewText(preview);
		choice.reply["type"].String() = "melee";
		choice.reply["target"].Integer() = target;
		choice.reply["from"].Integer() = from;
		return choice;
	}

	BattleChoice move(int hex) const
	{
		BattleChoice choice;
		choice.id = "move:" + std::to_string(hex);
		choice.description = "move to " + location(hex) + ", nearest enemy " + std::to_string(nearestEnemy(hex)) + " hexes";
		choice.reply["type"].String() = "move";
		choice.reply["hex"].Integer() = hex;
		return choice;
	}

	/// Wait, defend, retreat and surrender, as far as the battle allows them
	std::vector<BattleChoice> others() const
	{
		std::vector<BattleChoice> result;
		auto add = [&](const std::string & type, const std::string & description)
		{
			BattleChoice choice;
			choice.id = type;
			choice.description = description;
			choice.reply["type"].String() = type;
			result.push_back(choice);
		};
		if(battle["can_wait"].Bool())
			add("wait", "wait (act later this round)");
		add("defend", "defend (stay, +defense this round)");
		if(battle["can_retreat"].Bool())
			add("retreat", "retreat (the hero flees and loses this army)");
		if(battle["can_surrender"].Bool())
			add("surrender", "surrender for " + std::to_string(battle["surrender_cost"].Integer()) + " gold (keep the army)");
		return result;
	}

	/// Enemies, without the one just killed, whose speed covers the distance to an attack on the active unit at this hex; obstacles not counted
	std::string enemiesInRange(int hex, int64_t killed = -1) const
	{
		std::string ids;
		for(const auto * enemy : enemies)
			if((*enemy)["id"].Integer() != killed && separation(hex, backOffset, *enemy) - 1 <= (*enemy)["speed"].Integer())
				ids += " #" + std::to_string((*enemy)["id"].Integer());
		return ids.empty() ? "; beyond every enemy's speed" : "; within the speed of enemy" + ids;
	}

	bool surelyKills(int64_t target, const JsonNode & preview) const
	{
		const auto unit = units.find(target);
		return !preview.isNull() && unit != units.end() && (*unit->second)["count"].isNumber() && preview["kills_min"].Integer() >= (*unit->second)["count"].Integer();
	}

	/// Whether an attack with this preview kills every creature of the target
	std::string killsAll(int64_t target, const JsonNode & preview) const
	{
		const auto unit = units.find(target);
		if(preview.isNull() || unit == units.end() || !(*unit->second)["count"].isNumber())
			return {};
		return surelyKills(target, preview) ? "; kills the whole stack" : preview["kills_max"].Integer() >= (*unit->second)["count"].Integer() ? "; can kill the whole stack" : "";
	}
};
}

BattleMenu buildBattleMenu(const JsonNode & battle, size_t maxOptions)
{
	const BattleView view(battle);
	const size_t pageSize = std::max<size_t>(maxOptions, 2);
	BattleMenu menu;
	struct Group
	{
		std::string id;
		std::string description;
		std::vector<BattleChoice> choices;
	};
	std::vector<Group> groups;

	for(const auto & target : battle["ranged"].Vector())
	{
		BattleChoice choice = view.shot(target.Integer());
		choice.description += view.killsAll(target.Integer(), battle["shot_previews"][std::to_string(target.Integer())]);
		groups.push_back({choice.id, choice.description, {choice}});
	}

	std::map<int64_t, std::vector<const JsonNode *>> attacks;
	for(const auto & entry : battle["melee"].Vector())
		attacks[entry["target"].Integer()].push_back(&entry);
	for(auto & [target, entries] : attacks)
	{
		std::ranges::sort(entries, {}, [](const JsonNode * entry){ return (*entry)["from"].Integer(); });
		Group group;
		group.id = "attack:" + std::to_string(target);
		JsonNode range = (*entries.front())["preview"];
		for(const auto * entry : entries)
		{
			const int from = static_cast<int>((*entry)["from"].Integer());
			const JsonNode & preview = (*entry)["preview"];
			for(const std::string field : {"damage", "kills", "retaliation"})
			{
				range[field + "_min"].Integer() = std::min(range[field + "_min"].Integer(), preview[field + "_min"].Integer());
				range[field + "_max"].Integer() = std::max(range[field + "_max"].Integer(), preview[field + "_max"].Integer());
			}
			BattleChoice choice = view.melee(target, from, preview);
			choice.description += view.killsAll(target, preview) + view.enemiesInRange(from, view.surelyKills(target, preview) ? target : -1);
			group.choices.push_back(std::move(choice));
		}
		group.description = "attack " + label(view.units, target) + " from one of " + std::to_string(entries.size()) + " hexes" + previewText(range);
		groups.push_back(std::move(group));
	}

	for(const bool creature : {false, true})
	{
		for(const auto & spell : battle[creature ? "unit_spells" : "spells"].Vector())
		{
			JsonNode single = battle;
			single["spells"].Vector().clear();
			single["unit_spells"].Vector().clear();
			single[creature ? "unit_spells" : "spells"].Vector().push_back(spell);
			Group group;
			group.id = (creature ? "unit_cast:" : "cast:") + std::to_string(spell["id"].Integer());
			group.choices = spellChoices(single, view.units, pageSize);
			if(group.choices.empty())
				continue;
			const auto name = creature && spell["id"].Integer() == -1 ? "random beneficial spell" : decisionKey(spell["name"].String());
			group.description = (creature ? "unit casts " + name : "hero casts " + name + " (" + std::to_string(spell["cost"].Integer()) + " mana)")
				+ ", " + std::to_string(group.choices.size()) + " targets";
			int64_t damage = 0;
			int64_t kills = 0;
			for(const auto & target : spell["targets"].Vector())
			{
				damage = std::max(damage, target["damage"].Integer());
				kills = std::max(kills, target["kills"].Integer());
			}
			if(damage > 0)
				group.description += ", est. up to " + std::to_string(damage) + " dmg, " + std::to_string(kills) + " kills";
			groups.push_back(std::move(group));
		}
	}

	std::vector<int> hexes;
	for(const auto & hex : battle["moves"].Vector())
		hexes.push_back(static_cast<int>(hex.Integer()));
	std::ranges::sort(hexes);
	for(size_t start = 0; start < hexes.size(); start += pageSize)
	{
		const size_t end = std::min(start + pageSize, hexes.size());
		Group group;
		group.id = "moves:p" + std::to_string(start / pageSize + 1);
		group.description = "move without attacking to one of " + std::to_string(end - start) + " hexes, " + location(hexes[start]) + " through " + location(hexes[end - 1]);
		for(size_t i = start; i < end; ++i)
		{
			BattleChoice choice = view.move(hexes[i]);
			choice.description += view.enemiesInRange(hexes[i]);
			group.choices.push_back(std::move(choice));
		}
		groups.push_back(std::move(group));
	}

	for(const auto & choice : view.others())
		groups.push_back({choice.id, choice.description, {choice}});

	for(const auto & group : groups)
	{
		std::vector<AiRouter::DecisionOption> options;
		for(const auto & choice : group.choices)
		{
			options.push_back({choice.id, choice.description});
			menu.choices.emplace(choice.id, choice);
		}
		menu.options.insert(menu.options.end(), options.begin(), options.end());
		if(options.size() == 1)
			menu.groups.push_back(options.front()); // the second question is skipped
		else
		{
			menu.groups.push_back({group.id, group.description});
			menu.groupOptions[group.id] = std::move(options);
		}
	}
	if(menu.options.size() <= pageSize)
	{
		menu.groups.clear();
		menu.groupOptions.clear();
	}
	else
		menu.options.clear();
	return menu;
}

std::vector<BattleChoice> pruneBattleOptions(const JsonNode & battle, size_t maxChoices)
{
	const BattleView view(battle);
	const auto & units = view.units;
	const auto & enemies = view.enemies;
	const auto * active = view.active;
	const int myPos = view.myPos;
	const int backOffset = view.backOffset;
	auto nearestEnemy = [&](int hex){ return view.nearestEnemy(hex); };

	std::vector<BattleChoice> shots;
	for(const auto & target : battle["ranged"].Vector())
		shots.push_back(view.shot(target.Integer()));

	// Melee: per target, the unit's own hex if it can attack from there, and the two nearest other hexes
	std::vector<BattleChoice> melee;
	std::map<int64_t, std::vector<int>> meleeFrom;
	std::map<std::pair<int64_t, int>, const JsonNode *> previews;
	for(const auto & entry : battle["melee"].Vector())
	{
		const auto target = entry["target"].Integer();
		const int from = static_cast<int>(entry["from"].Integer());
		meleeFrom[target].push_back(from);
		previews[{target, from}] = &entry["preview"];
	}
	for(auto & [target, hexes] : meleeFrom)
	{
		std::sort(hexes.begin(), hexes.end(), [&](int a, int b)
		{
			if((a == myPos) != (b == myPos))
				return a == myPos;
			return distance(myPos, a) < distance(myPos, b) || (distance(myPos, a) == distance(myPos, b) && a < b);
		});
		const size_t keep = hexes.front() == myPos ? 3 : 2;
		for(size_t i = 0; i < hexes.size() && i < keep; ++i)
			melee.push_back(view.melee(target, hexes[i], *previews.at({target, hexes[i]})));
	}

	auto spells = spellChoices(battle, units, maxChoices);

	std::vector<BattleChoice> others = view.others();

	std::vector<int> moves;
	for(const auto & hex : battle["moves"].Vector())
		moves.push_back(static_cast<int>(hex.Integer()));
	std::sort(moves.begin(), moves.end(), [&](int a, int b){ return nearestEnemy(a) < nearestEnemy(b) || (nearestEnemy(a) == nearestEnemy(b) && a < b); });
	const size_t movesWanted = 6;
	std::vector<int> movesKept;
	auto keep = [&](int hex)
	{
		if(movesKept.size() < movesWanted && !vstd::contains(movesKept, hex))
			movesKept.push_back(hex);
	};
	if(moves.size() <= movesWanted)
		movesKept = moves;
	else
	{
		// A melee attacker can move its speed and then hit an adjacent hex.
		for(int hex : moves)
		{
			int margin = 1000;
			for(const auto * enemy : enemies)
				margin = std::min(margin, separation(hex, backOffset, *enemy) - static_cast<int>((*enemy)["speed"].Integer()) - 1);
			if(margin == 1)
			{
				keep(hex);
				break;
			}
		}
		auto protectsShooter = [&](int hex)
		{
			for(const auto & unit : battle["units"].Vector())
				if(unit["mine"].Bool() && unit["shooter"].Bool() && !unit["turret"].Bool() && &unit != active && separation(hex, backOffset, unit) == 1)
					return true;
			return false;
		};
		auto shield = std::find_if(moves.begin(), moves.end(), protectsShooter);
		if(shield != moves.end())
			keep(*shield);
		for(const auto & opening : battle["terrain"]["open"].Vector())
		{
			const int gap = static_cast<int>(opening.Integer());
			const int gapX = BattleHex(gap).getX();
			const int fromSide = BattleHex(myPos).getX() - gapX;
			auto through = std::find_if(moves.begin(), moves.end(), [&](int hex)
			{
				return distance(hex, gap) == 1 && (BattleHex(hex).getX() - gapX) * fromSide < 0;
			});
			if(through != moves.end())
			{
				keep(*through);
				break;
			}
			if(vstd::contains(moves, gap))
			{
				keep(gap);
				break;
			}
		}
		const size_t remaining = movesWanted - movesKept.size();
		for(size_t i = 0; i < remaining; ++i)
			keep(moves[remaining > 1 ? i * (moves.size() - 1) / (remaining - 1) : 0]);
		for(int hex : moves)
			keep(hex);
	}
	std::vector<BattleChoice> moveChoices;
	for(int hex : movesKept)
		moveChoices.push_back(view.move(hex));

	// When they do not fit, the kinds take turns; the result is listed kind by kind
	const std::array<std::vector<BattleChoice> *, 5> kinds = {&shots, &melee, &spells, &others, &moveChoices};
	std::array<size_t, 5> taken = {0, 0, 0, 0, 0};
	const size_t room = std::max<size_t>(maxChoices, 1);
	size_t total = 0;
	for(bool any = true; any && total < room;)
	{
		any = false;
		for(size_t k = 0; k < kinds.size() && total < room; ++k)
		{
			if(taken[k] < kinds[k]->size())
			{
				++taken[k];
				++total;
				any = true;
			}
		}
	}
	std::vector<BattleChoice> result;
	for(size_t k = 0; k < kinds.size(); ++k)
		for(size_t i = 0; i < taken[k]; ++i)
			result.push_back(std::move((*kinds[k])[i]));
	return result;
}

bool isBattleOneSided(const JsonNode & battle, double ratio)
{
	if(!battle["enemy_hero"].isNull())
		return false;
	int64_t ours = 0;
	int64_t theirs = 0;
	for(const auto & unit : battle["units"].Vector())
		(unit["mine"].Bool() ? ours : theirs) += unit["count"].Integer() * unit["ai_value"].Integer();
	return static_cast<double>(ours) >= ratio * static_cast<double>(theirs);
}

std::string describeBattleField(const JsonNode & battle, std::map<int64_t, char> * symbols)
{
	std::array<char, GameConstants::BFIELD_SIZE> grid;
	grid.fill('-');
	auto mark = [&](int64_t id, char symbol)
	{
		if(id >= 0 && id < GameConstants::BFIELD_SIZE)
			grid[id] = symbol;
	};
	const std::map<std::string, char> terrain = {{"blocked", '#'}, {"moat", '~'}, {"wall", '='}, {"damaged", ':'}, {"open", '.'}, {"spell", '*'}};
	for(const auto & [kind, symbol] : terrain)
		for(const auto & hex : battle["terrain"][kind].Vector())
			mark(hex.Integer(), symbol);

	const std::string friendly = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
	const std::string hostile = "1234567890abcdefghijklmnopqrstuvwxyz";
	size_t own = 0, enemy = 0;
	std::map<int, char> sideTowers;
	for(const auto & unit : battle["units"].Vector())
	{
		const bool mine = unit["mine"].Bool();
		const auto & letters = mine ? friendly : hostile;
		const size_t index = mine ? own++ : enemy++;
		const char symbol = index < letters.size() ? letters[index] : '?';
		if(symbols)
			(*symbols)[unit["id"].Integer()] = symbol;
		if(unit["turret"].Bool())
		{
			const BattleHex hex(static_cast<si16>(unit["tower_hex"].Integer()));
			if(hex.isAvailable())
				mark(hex.toInt(), symbol);
			else if(hex.isValid())
				sideTowers[hex.getY()] = symbol;
		}
		else
			mark(unit["pos"].Integer(), symbol);
		if(unit["double_wide"].Bool())
			mark(unit["back_hex"].Integer(), symbol);
	}

	std::string text = " y   1       5         10        15 x\n";
	for(int y = 0; y < GameConstants::BFIELD_HEIGHT; ++y)
	{
		text += (y < 10 ? " " : "") + std::to_string(y) + (y % 2 ? " " : "  ");
		for(int x = 1; x < GameConstants::BFIELD_WIDTH - 1; ++x)
		{
			text += ' ';
			text += grid[BattleHex(x, y).toInt()];
		}
		if(auto tower = sideTowers.find(y); tower != sideTowers.end())
			text += std::string(" | ") + tower->second;
		text += "\n";
	}
	return text;
}

std::string describeBattleUnits(const JsonNode & battle)
{
	std::map<int64_t, char> symbols;
	const std::string field = describeBattleField(battle, &symbols);
	std::string units;
	auto ammo = [](int64_t left) { return left < 0 ? std::string("unlimited") : std::to_string(left); };
	for(const auto & unit : battle["units"].Vector())
	{
		const bool mine = unit["mine"].Bool();
		const char symbol = symbols.at(unit["id"].Integer());
		units += std::string(1, symbol) + (mine ? " mine #" : " enemy #") + std::to_string(unit["id"].Integer()) + " " + unitName(unit)
			+ ", " + unitPosition(unit);
		if(unit["double_wide"].Bool())
			units += " + " + location(unit["back_hex"].Integer());
		const auto & health = unit["available_health"].isNull() ? unit["total_health"] : unit["available_health"];
		units += ", HP " + std::to_string(health.Integer())
			+ " (first " + std::to_string(unit["first_hp_left"].Integer()) + "/" + std::to_string(unit["hp_per_creature"].Integer()) + ")"
			+ ", A/D " + std::to_string(unit["attack"].Integer()) + "/" + std::to_string(unit["defense"].Integer())
			+ ", dmg " + std::to_string(unit["min_damage"].Integer()) + "-" + std::to_string(unit["max_damage"].Integer())
			+ ", speed " + std::to_string(unit["speed"].Integer())
			+ ", retaliations " + ammo(unit["retaliations_left"].Integer());
		if(unit["shooter"].Bool())
			units += ", shots " + ammo(unit["shots_left"].Integer()) + (unit["melee_blocked"].Bool() ? " (melee blocked)" : "");
		if(unit["moved"].Bool())
			units += ", acted";
		else if(unit["waited"].Bool())
			units += ", waiting";
		for(const auto & [effect, duration] : unit["effects"].Struct())
			units += ", " + shortKey(effect) + (duration.Integer() > 0 ? " (" + std::to_string(duration.Integer()) + " rounds)" : "");
		units += "\n";
	}

	std::string text = "Round " + std::to_string(battle["round"].Integer()) + ", remaining order:";
	for(const auto & id : battle["turn_order"].Vector())
		text += " #" + std::to_string(id.Integer());
	text += "\n" + heroLine(battle["hero"], true) + heroLine(battle["enemy_hero"], false);
	text += field;
	std::string corpses;
	for(const auto & corpse : battle["corpses"].Vector())
		corpses += (corpse["mine"].Bool() ? "mine #" : "enemy #") + std::to_string(corpse["id"].Integer()) + " "
			+ unitName(corpse) + ", " + location(corpse["pos"].Integer()) + "\n";
	if(!corpses.empty())
		corpses = "Corpses:\n" + corpses;
	return text + units + corpses;
}

std::string describeBattleAbilities(const JsonNode & battle)
{
	std::string text;
	for(const auto & [creature, abilities] : battle["abilities"].Struct())
	{
		if(abilities.Vector().empty())
			continue;
		text += shortKey(creature) + ":\n";
		for(const auto & ability : abilities.Vector())
			text += "- " + ability.String() + "\n";
	}
	return text.empty() ? "none\n" : text;
}

std::string describeActiveUnit(const JsonNode & battle)
{
	for(const auto & unit : battle["units"].Vector())
		if(unit["id"].Integer() == battle["active"].Integer())
			return "#" + std::to_string(unit["id"].Integer()) + " " + unitName(unit) + " at " + unitPosition(unit);
	return "unit #" + std::to_string(battle["active"].Integer());
}
