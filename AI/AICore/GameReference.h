/*
 * GameReference.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/constants/EntityIdentifiers.h"

class CCreature;
class CSpell;
class CSkill;
class CArtifact;
class CGTownInstance;
class JsonNode;

/// Plain-text facts about game entities from the loaded game data (mods included), for model opponents:
/// the data a player reads in the game's help screens. Names are short JSON keys, as in the turn summary.
namespace AICore::GameReference
{
/// A game text without its H3 markup: a leading "{Title}" line is dropped, the other braces removed, and
/// line breaks and repeated spaces become single spaces
std::string plainText(std::string text);

/// Truncate at a UTF-8 character boundary, including the optional suffix in the limit.
std::string truncateText(const std::string & text, size_t maxChars, std::string_view suffix = "...");

/// The adventure event text of the game data that a dialog shows, with the dialog's numbers and "..." for its names;
/// empty if the dialog shows another text, such as one written in the map
std::string gameEventText(const std::string & dialogText);

/// Entity kinds lookup() takes
const std::vector<std::string> & lookupKinds();

/// The creature's abilities, one line each: its visible bonuses as the creature window describes them
std::vector<std::string> creatureAbilities(const CCreature & creature, std::set<std::string> * keys = nullptr);
/// The creature a dwelling building of the town recruits, or nullptr if the building is not a dwelling
const CCreature * dwellingCreature(const CGTownInstance & town, const BuildingID & building);

std::string describeCreature(const CCreature & creature);
std::string describeSpell(const CSpell & spell);
std::string describeSkill(const CSkill & skill);
std::string describeArtifact(const CArtifact & artifact);
/// Cost, effects and requirements of a building of the town, with which requirements are not built yet
std::string describeBuilding(const CGTownInstance & town, const BuildingID & building);
/// The town hall window: per box, the first unbuilt building of its chain, as {id, name, title, description, cost, needs};
/// title and description are game texts, needs = its unbuilt direct requirements
JsonNode unbuiltBuildings(const CGTownInstance & town);
/// The town hall window as text: per box, the first unbuilt building of its chain, with id, key, cost and its unbuilt direct requirements
std::string describeUnbuiltBuildings(const CGTownInstance & town);

/// Describes the entity of a kind (see lookupKinds) named by its JSON key (with or without mod scope) or its
/// name, in any case; buildings are looked up in the town, also as "#id", and "all" lists the next building of each box of its town hall.
/// Returns why nothing matched otherwise
std::string lookup(const std::string & kind, const std::string & name, const CGTownInstance * town);
}
