/*
 * GameReference.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "GameReference.h"

#include "AICoreJson.h"

#include "../../lib/CBonusTypeHandler.h"
#include "../../lib/CCreatureHandler.h"
#include "../../lib/CSkillHandler.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/bonuses/Bonus.h"
#include "../../lib/bonuses/BonusList.h"
#include "../../lib/constants/StringConstants.h"
#include "../../lib/entities/artifact/CArtifact.h"
#include "../../lib/entities/building/CBuilding.h"
#include "../../lib/entities/faction/CTown.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/spells/CSpellHandler.h"
#include "../../lib/spells/SpellSchoolHandler.h"
#include "../../lib/texts/CGeneralTextHandler.h"
#include "../../lib/texts/MetaString.h"
#include "../../lib/texts/TextOperations.h"

#include <vcmi/ArtifactService.h>
#include <vcmi/CreatureService.h>
#include <vcmi/SkillService.h>
#include <vcmi/spells/Service.h>

namespace AICore::GameReference
{
namespace
{
const std::array<std::string, 4> MASTERY = {"none", "basic", "advanced", "expert"};
constexpr size_t MAX_SUGGESTIONS = 8;

std::string shortKey(const std::string & key)
{
	auto pos = key.rfind(':');
	return pos == std::string::npos ? key : key.substr(pos + 1);
}

/// Lower case letters and digits only, so "Black Dragons", "black_dragons" and "blackDragons" compare equal
std::string normalized(const std::string & text)
{
	std::string result;
	for(char c : text)
		if(std::isalnum(static_cast<unsigned char>(c)))
			result += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return result;
}
}

/// A game text without its H3 markup: a leading "{Title}" line is dropped, the other braces removed, and
/// line breaks and repeated spaces become single spaces
std::string plainText(std::string text)
{
	boost::algorithm::trim(text);
	if(!text.empty() && text.front() == '{')
		if(auto end = text.find('}'); end != std::string::npos && end + 1 < text.size() && text[end + 1] == '\n')
			text = text.substr(end + 1);
	std::erase_if(text, [](char c){ return c == '{' || c == '}'; });
	std::string result;
	for(char c : text)
	{
		const bool space = std::isspace(static_cast<unsigned char>(c));
		if(space && (result.empty() || result.back() == ' '))
			continue;
		result += space ? ' ' : c;
	}
	boost::algorithm::trim(result);
	return result;
}

namespace
{
/// Fills a text's placeholders (%s, %d) from a dialog that shows it: numbers are kept, other values become "...".
/// letters = how many characters of the text itself the dialog matched
std::optional<std::string> matchTemplate(const std::string & pattern, const std::string & text, size_t & letters)
{
	std::vector<std::string> pieces(1);
	for(size_t i = 0; i < pattern.size(); ++i)
	{
		if(pattern[i] == '%' && i + 1 < pattern.size() && (pattern[i + 1] == 's' || pattern[i + 1] == 'd'))
		{
			pieces.emplace_back();
			++i;
		}
		else
			pieces.back() += pattern[i];
	}

	letters = pieces.front().size();
	if(!boost::algorithm::starts_with(text, pieces.front()))
		return std::nullopt;
	std::string result = pieces.front();
	size_t position = pieces.front().size();
	for(size_t i = 1; i < pieces.size(); ++i)
	{
		const std::string & piece = pieces[i];
		const bool last = i + 1 == pieces.size();
		if(last && text.size() < position + piece.size())
			return std::nullopt;
		const size_t end = last ? text.size() - piece.size() : text.find(piece, position);
		if(end == std::string::npos || text.compare(end, piece.size(), piece) != 0)
			return std::nullopt;
		const std::string value = text.substr(position, end - position);
		const bool number = !value.empty() && std::ranges::all_of(value, [](unsigned char c){ return std::isdigit(c); });
		result += (number ? value : "...") + piece;
		position = end + piece.size();
		letters += piece.size();
	}
	if(position != text.size())
		return std::nullopt;
	return result;
}
}

std::string gameEventText(const std::string & dialogText)
{
	constexpr size_t MIN_LETTERS = 12; // a shorter text, such as "%s", would match anything
	std::vector<std::string> patterns = {
		LIBRARY->generaltexth->translate("vcmi.adventureMap.monsterJoinPartial"),
		LIBRARY->generaltexth->translate("vcmi.adventureMap.monsterJoinPartialForGold"),
		LIBRARY->generaltexth->translate("core.genrltxt.358")}; // resources sent by another player
	for(size_t i = 0; LIBRARY->generaltexth->identifierExists(TextIdentifier("core.advevent", i)); ++i)
		patterns.push_back(LIBRARY->generaltexth->translate("core.advevent", i));

	std::string best;
	size_t bestLetters = MIN_LETTERS - 1;
	for(const auto & pattern : patterns)
	{
		size_t letters = 0;
		if(const auto match = matchTemplate(pattern, dialogText, letters); match && letters > bestLetters)
		{
			best = *match;
			bestLetters = letters;
		}
	}
	return plainText(best);
}

std::string truncateText(const std::string & text, size_t maxChars, std::string_view suffix)
{
	if(text.size() <= maxChars || TextOperations::getUnicodeCharactersCount(text) <= maxChars)
		return text;
	const size_t suffixLength = TextOperations::getUnicodeCharactersCount(suffix);
	if(suffixLength > maxChars)
		return truncateText(std::string(suffix), maxChars, "");
	size_t bytes = 0;
	for(size_t i = 0; i < maxChars - suffixLength && bytes < text.size(); ++i)
		bytes += TextOperations::getUnicodeCharacterSize(text[bytes]);
	return text.substr(0, std::min(bytes, text.size())) + std::string(suffix);
}

namespace
{
std::string resourcesText(const TResources & resources)
{
	std::string text;
	for(size_t i = 0; i < GameConstants::RESOURCE_NAMES.size(); ++i)
		if(resources[GameResID(static_cast<int>(i))] != 0)
			text += (text.empty() ? "" : " ") + std::to_string(resources[GameResID(static_cast<int>(i))]) + " " + GameConstants::RESOURCE_NAMES[i];
	return text.empty() ? "free" : text;
}

std::string joined(const std::vector<std::string> & items, const std::string & empty = "none")
{
	return items.empty() ? empty : boost::algorithm::join(items, ", ");
}

/// Candidates for one lookup: each entity's names, matched exactly (normalized) first, then as substrings for suggestions
struct Matcher
{
	std::string wanted;
	std::string found; ///< the description of the first exact match
	std::vector<std::string> similar;

	explicit Matcher(const std::string & name)
		: wanted(normalized(name))
	{
	}

	bool offer(const std::string & key, const std::vector<std::string> & names, const std::function<std::string()> & describe)
	{
		if(wanted.empty())
			return false;
		std::vector<std::string> candidates = names;
		candidates.push_back(key);
		candidates.push_back(shortKey(key));
		for(const auto & candidate : candidates)
		{
			if(normalized(candidate) == wanted)
			{
				found = describe();
				return true;
			}
		}
		if(similar.size() < MAX_SUGGESTIONS)
			for(const auto & candidate : candidates)
				if(normalized(candidate).find(wanted) != std::string::npos)
				{
					similar.push_back(shortKey(key));
					break;
				}
		return false;
	}

	std::string result(const std::string & kind, const std::string & name) const
	{
		if(!found.empty())
			return found;
		return "unknown " + kind + " '" + name + "'" + (similar.empty() ? "" : "; similar: " + boost::algorithm::join(similar, ", "));
	}
};
}

const std::vector<std::string> & lookupKinds()
{
	static const std::vector<std::string> kinds = {"creature", "spell", "skill", "artifact", "building"};
	return kinds;
}

std::vector<std::string> creatureAbilities(const CCreature & creature, std::set<std::string> * keys)
{
	std::vector<std::string> result;
	std::set<std::tuple<int, int, std::string>> seen;
	// A creature's abilities are exported to its stacks, so they are not among the creature node's own bonuses
	for(const auto & bonus : creature.getExportedBonusList())
	{
		if(bonus->hidden)
			continue;
		const std::string text = plainText(!bonus->description.empty() ? bonus->description.toString(LIBRARY->staticTexts())
			: LIBRARY->bth->bonusToString(bonus));
		if(text.empty())
			continue;
		if(keys)
		{
			if(bonus->type == BonusType::BATTLE_EVENT_TRIGGER)
				keys->insert(ScriptID::encode(bonus->subtype.getNum()));
			else
				keys->insert(LIBRARY->bth->bonusToString(bonus->type));
		}
		if(seen.insert(std::make_tuple(static_cast<int>(bonus->type), bonus->subtype.getNum(), text)).second)
			result.push_back(text);
	}
	return result;
}

const CCreature * dwellingCreature(const CGTownInstance & town, const BuildingID & building)
{
	if(!building.isDwelling())
		return nullptr;
	const auto level = static_cast<size_t>(BuildingID::getLevelIndexFromDwelling(building));
	const auto upgrade = static_cast<size_t>(BuildingID::getUpgradeNoFromDwelling(building));
	const auto & tiers = town.getTown()->creatures;
	if(level >= tiers.size() || upgrade >= tiers[level].size())
		return nullptr;
	return tiers[level][upgrade].toCreature();
}

std::string describeCreature(const CCreature & creature)
{
	std::string text = "creature " + shortKey(creature.getJsonKey()) + " (" + creature.getNamePluralTranslated() + "): ";
	text += "level " + std::to_string(creature.getLevel());
	if(creature.getFactionID().hasValue())
		text += ", faction " + shortKey(creature.getFactionID().toEntity(LIBRARY)->getJsonKey());
	text += "\nattack " + std::to_string(creature.getBaseAttack()) + ", defense " + std::to_string(creature.getBaseDefense())
		+ ", damage " + std::to_string(creature.getBaseDamageMin()) + "-" + std::to_string(creature.getBaseDamageMax())
		+ ", health " + std::to_string(creature.getBaseHitPoints()) + ", speed " + std::to_string(creature.getBaseSpeed());
	if(creature.getBaseShots() > 0)
		text += ", shots " + std::to_string(creature.getBaseShots());
	text += "\ncost " + resourcesText(creature.getFullRecruitCost()) + " each, growth " + std::to_string(creature.getGrowth())
		+ " per week, AI value " + std::to_string(creature.getAIValue());

	std::vector<std::string> upgradesTo;
	for(const auto & upgrade : creature.upgrades)
		upgradesTo.push_back(shortKey(upgrade.toCreature()->getJsonKey()));
	std::vector<std::string> upgradeOf;
	LIBRARY->creatures()->forEach([&](const Creature * other, bool &)
	{
		const auto * base = other->getId().toCreature();
		if(vstd::contains(base->upgrades, creature.getId()))
			upgradeOf.push_back(shortKey(base->getJsonKey()));
	});
	if(!upgradesTo.empty())
		text += "\nupgrades to: " + joined(upgradesTo);
	if(!upgradeOf.empty())
		text += "\nupgrade of: " + joined(upgradeOf);

	const auto abilities = creatureAbilities(creature);
	text += "\nabilities:" + std::string(abilities.empty() ? " none" : "");
	for(const auto & ability : abilities)
		text += "\n- " + ability;
	return text;
}

std::string describeSpell(const CSpell & spell)
{
	std::vector<std::string> schools;
	for(const auto & school : spell.schools)
		schools.push_back(school.toEntity(LIBRARY)->getJsonKey());
	std::string text = "spell " + shortKey(spell.getJsonKey()) + " (" + spell.getNameTranslated() + "): level " + std::to_string(spell.getLevel())
		+ ", school " + joined(schools) + ", " + (spell.isCombat() ? "combat" : "adventure")
		+ (spell.isPositive() ? ", positive" : spell.isNegative() ? ", negative" : "");

	std::string costs;
	for(int mastery = 0; mastery < 4; ++mastery)
		costs += (costs.empty() ? "" : ", ") + MASTERY[mastery] + " " + std::to_string(spell.getCost(mastery));
	text += "\nmana cost by school mastery: " + costs;

	// Effect per mastery; masteries in a row with the same text share a line
	std::vector<std::pair<std::string, std::string>> effects; // masteries, text
	for(int mastery = 0; mastery < 4; ++mastery)
	{
		const std::string description = plainText(spell.getDescriptionTranslated(mastery));
		if(!effects.empty() && effects.back().second == description)
			effects.back().first += ", " + MASTERY[mastery];
		else
			effects.emplace_back(MASTERY[mastery], description);
	}
	for(const auto & [masteries, description] : effects)
		if(!description.empty())
			text += "\n" + masteries + ": " + description;
	return text;
}

std::string describeSkill(const CSkill & skill)
{
	std::string text = "skill " + shortKey(skill.getJsonKey()) + " (" + skill.getNameTranslated() + ")";
	for(int level = 1; level <= 3; ++level)
		text += "\n" + std::string(NSecondarySkill::levels[level]) + ": " + plainText(skill.getDescriptionTranslated(level));
	return text;
}

std::string describeArtifact(const CArtifact & artifact)
{
	std::string text = "artifact " + shortKey(artifact.getJsonKey()) + " (" + artifact.getNameTranslated() + "): price "
		+ std::to_string(artifact.getPrice()) + " gold";
	if(artifact.isCombined())
	{
		std::vector<std::string> parts;
		for(const auto * part : artifact.getConstituents())
			parts.push_back(shortKey(part->getJsonKey()));
		text += "\ncombined from: " + joined(parts);
	}
	text += "\n" + plainText(artifact.getDescriptionTranslated());
	return text;
}

std::string describeBuilding(const CGTownInstance & town, const BuildingID & buildingID)
{
	const auto & buildings = town.getTown()->buildings;
	const auto & building = buildings.at(buildingID);
	auto nameOf = [&](const BuildingID & id)
	{
		auto it = buildings.find(id);
		return it == buildings.end() ? "#" + std::to_string(id.getNum()) : shortKey(it->second->getJsonKey()) + " (#" + std::to_string(id.getNum()) + ")";
	};

	std::string text = "building " + nameOf(buildingID) + " in " + town.getObjectName().toString(LIBRARY->staticTexts()) + ": "
		+ (town.hasBuilt(buildingID) ? "built" : "not built") + ", cost " + resourcesText(building->resources);
	TResources income = building->produce;
	if(building->upgrade != BuildingID::NONE)
	{
		text += "\nupgrade of " + nameOf(building->upgrade);
		if(auto upgraded = buildings.find(building->upgrade); upgraded != buildings.end())
			income -= upgraded->second->produce;
	}
	if(income.nonZero())
		text += "\ndaily income +" + resourcesText(income);
	if(const auto * creature = dwellingCreature(town, buildingID))
		text += "\ndwelling of " + shortKey(creature->getJsonKey()) + ", growth " + std::to_string(creature->getGrowth()) + " per week";

	if(!town.hasBuilt(buildingID))
	{
		const auto missing = town.genBuildingRequirements(buildingID, true);
		const auto hasBuilt = [&](const BuildingID & id){ return town.hasBuilt(id); };
		const std::string missingText = missing.toString(nameOf);
		text += "\nnot built yet among its requirements: " + (missingText.empty() ? std::string("none") : missingText);
		std::vector<std::string> costs;
		std::set<BuildingID> listed;
		for(const auto & id : missing.getFulfillmentCandidates(hasBuilt))
			if(listed.insert(id).second && buildings.count(id))
				costs.push_back(shortKey(buildings.at(id)->getJsonKey()) + " " + resourcesText(buildings.at(id)->resources));
		if(!costs.empty())
			text += "\ntheir costs: " + boost::algorithm::join(costs, "; ");
	}

	std::vector<std::string> neededBy;
	for(const auto & [id, other] : buildings)
	{
		const auto direct = other->requirements.getFulfillmentCandidates([](const BuildingID &){ return false; });
		if(other->upgrade == buildingID || vstd::contains(direct, buildingID))
			neededBy.push_back(nameOf(id));
	}
	if(!neededBy.empty())
		text += "\nrequired by: " + joined(neededBy);

	const std::string description = plainText(building->getDescriptionTranslated());
	if(!description.empty())
		text += "\n" + description;
	return text;
}

JsonNode unbuiltBuildings(const CGTownInstance & town)
{
	const auto & buildings = town.getTown()->buildings;
	JsonNode result;
	result.Vector();
	// The boxes of the town hall window: in each, the first building of its chain that is not built yet
	for(const auto & row : town.getTown()->clientInfo.hallSlots)
	{
		for(const auto & box : row)
		{
			for(const auto & id : box)
			{
				if(!id.hasValue() || !buildings.count(id) || town.hasBuilt(id))
					continue;
				const auto & building = buildings.at(id);
				if(building->mode != CBuilding::BUILD_NORMAL)
					continue;
				if(town.forbiddenBuildings.count(id))
					break;
				JsonNode entry;
				entry["id"].Integer() = id.getNum();
				entry["name"].String() = building->getJsonKey();
				entry["title"].String() = plainText(building->getNameTranslated());
				entry["description"].String() = plainText(building->getDescriptionTranslated());
				entry["cost"] = resourcesToJson(building->resources);
				// Direct requirements only: the entry of each requirement lists its own
				std::vector<BuildingID> required = building->requirements.getFulfillmentCandidates([&](const BuildingID & other){ return town.hasBuilt(other); });
				if(building->upgrade != BuildingID::NONE && !town.hasBuilt(building->upgrade))
					required.insert(required.begin(), building->upgrade);
				auto & needs = entry["needs"].Vector();
				for(const auto & other : required)
					if(buildings.count(other) && !vstd::contains(needs, JsonNode(buildings.at(other)->getJsonKey())))
						needs.emplace_back(buildings.at(other)->getJsonKey());
				result.Vector().push_back(entry);
				break;
			}
		}
	}
	return result;
}

std::string describeUnbuiltBuildings(const CGTownInstance & town)
{
	std::vector<std::string> lines;
	const JsonNode unbuilt = unbuiltBuildings(town);
	for(const auto & building : unbuilt.Vector())
	{
		const BuildingID id(static_cast<int32_t>(building["id"].Integer()));
		std::string line = "#" + std::to_string(id.getNum()) + " " + shortKey(building["name"].String()) + " " + resourcesText(town.getTown()->buildings.at(id)->resources);
		std::vector<std::string> needs;
		for(const auto & other : building["needs"].Vector())
			needs.push_back(shortKey(other.String()));
		if(!needs.empty())
			line += "; needs " + joined(needs);
		lines.push_back(line);
	}
	return "next buildings of " + town.getObjectName().toString(LIBRARY->staticTexts()) + " as its town hall shows them (id, key, cost; the unbuilt buildings each needs directly):\n"
		+ (lines.empty() ? std::string("none") : boost::algorithm::join(lines, "\n"));
}

std::string lookup(const std::string & kind, const std::string & name, const CGTownInstance * town)
{
	Matcher matcher(name);
	if(kind == "creature")
	{
		LIBRARY->creatures()->forEach([&](const Creature * entity, bool & stop)
		{
			const auto * creature = entity->getId().toCreature();
			stop = matcher.offer(creature->getJsonKey(), {creature->getNameSingularTranslated(), creature->getNamePluralTranslated()},
				[&](){ return describeCreature(*creature); });
		});
	}
	else if(kind == "spell")
	{
		LIBRARY->spells()->forEach([&](const spells::Spell * entity, bool & stop)
		{
			const auto * spell = entity->getId().toSpell();
			stop = matcher.offer(spell->getJsonKey(), {spell->getNameTranslated()}, [&](){ return describeSpell(*spell); });
		});
	}
	else if(kind == "skill")
	{
		LIBRARY->skills()->forEach([&](const Skill * entity, bool & stop)
		{
			const auto * skill = entity->getId().toSkill();
			stop = matcher.offer(skill->getJsonKey(), {skill->getNameTranslated()}, [&](){ return describeSkill(*skill); });
		});
	}
	else if(kind == "artifact")
	{
		LIBRARY->artifacts()->forEach([&](const Artifact * entity, bool & stop)
		{
			const auto * artifact = entity->getId().toArtifact();
			stop = matcher.offer(artifact->getJsonKey(), {artifact->getNameTranslated()}, [&](){ return describeArtifact(*artifact); });
		});
	}
	else if(kind == "building")
	{
		if(!town)
			return "a building lookup needs one of your towns";
		if(boost::algorithm::iequals(name, "all"))
			return describeUnbuiltBuildings(*town);
		for(const auto & [id, building] : town->getTown()->buildings)
			if(matcher.offer(building->getJsonKey(), {building->getNameTranslated(), std::to_string(id.getNum())},
				[&](){ return describeBuilding(*town, id); }))
				break;
	}
	else
		return "unknown kind '" + kind + "'; kinds: " + joined(lookupKinds());
	return matcher.result(kind, name);
}
}
