/*
 * GameReferenceTests.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"

#include "../mock/TinyMapGameTest.h"

#include "../../AI/AICore/GameReference.h"
#include "../../lib/CCreatureHandler.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/mapObjects/CGTownInstance.h"

#include <vcmi/CreatureService.h>

using namespace AICore;

TEST(GameReferenceTest, creatureByKeyOrName)
{
	const std::string byKey = GameReference::lookup("creature", "blackDragon", nullptr);
	EXPECT_EQ(byKey.rfind("creature blackDragon", 0), 0) << byKey;
	EXPECT_EQ(GameReference::lookup("creature", "core:blackDragon", nullptr), byKey);
	EXPECT_EQ(GameReference::lookup("creature", "Black Dragons", nullptr), byKey);
	EXPECT_EQ(GameReference::lookup("creature", "black dragon", nullptr), byKey);
	EXPECT_NE(byKey.find("level 7, faction dungeon"), std::string::npos) << byKey;
	EXPECT_NE(byKey.find("upgrade of: redDragon"), std::string::npos) << byKey;
	EXPECT_NE(byKey.find("\n- This unit is immune to spells of level 1-5."), std::string::npos) << byKey;
	EXPECT_EQ(byKey.find("${"), std::string::npos) << byKey;
}

TEST(GameReferenceTest, spellCostsAndEffectsByMastery)
{
	const std::string text = GameReference::lookup("spell", "implosion", nullptr);
	EXPECT_EQ(text.rfind("spell implosion", 0), 0) << text;
	EXPECT_NE(text.find("\nnone, basic: Inflicts massive damage to a single creature stack.\n"), std::string::npos) << text;
	EXPECT_NE(text.find("\nexpert: Inflicts massive damage to a single creature stack. Damage inflicted 200 points more"), std::string::npos) << text;
	EXPECT_EQ(text.find('{'), std::string::npos) << "no H3 markup";
	EXPECT_NE(text.find("mana cost by school mastery: none 30, basic 25, advanced 25, expert 25"), std::string::npos) << text;
}

TEST(GameReferenceTest, skillsAndArtifacts)
{
	const std::string skill = GameReference::lookup("skill", "Earth Magic", nullptr);
	EXPECT_EQ(skill.rfind("skill earthMagic", 0), 0) << skill;
	EXPECT_NE(skill.find("\nexpert: "), std::string::npos) << skill;

	const std::string artifact = GameReference::lookup("artifact", "angelicAlliance", nullptr);
	EXPECT_NE(artifact.find("combined from: "), std::string::npos) << artifact;
}

TEST(GameReferenceTest, unknownNamesSuggestSimilarOnes)
{
	const std::string text = GameReference::lookup("creature", "dragon", nullptr);
	EXPECT_EQ(text.rfind("unknown creature 'dragon'; similar: ", 0), 0) << text;
	EXPECT_NE(text.find("Dragon"), std::string::npos) << text;
	EXPECT_EQ(GameReference::lookup("spell", "", nullptr), "unknown spell ''");
	EXPECT_EQ(GameReference::lookup("hero", "Gelu", nullptr).rfind("unknown kind 'hero'", 0), 0);
	EXPECT_EQ(GameReference::lookup("building", "fort", nullptr), "a building lookup needs one of your towns");
}

TEST(GameReferenceTest, abilitiesAreReadableLines)
{
	const auto * blackDragon = LIBRARY->creatures()->getByName("blackDragon");
	ASSERT_TRUE(blackDragon);
	const auto abilities = GameReference::creatureAbilities(*blackDragon->getId().toCreature());
	ASSERT_FALSE(abilities.empty());
	for(const auto & ability : abilities)
	{
		EXPECT_FALSE(ability.empty());
		EXPECT_EQ(ability.find("${"), std::string::npos) << ability;
	}
}

TEST(GameReferenceTest, truncateTextHandlesMalformedUtf8)
{
	const std::string truncated = GameReference::truncateText(std::string("abcdefg") + "\xF0\x9F", 7, "...");
	EXPECT_EQ(truncated, "abcd...");
	// Malformed 4-byte UTF-8 lead byte at the end of a string that is truncated at the boundary
	const std::string trailing = GameReference::truncateText(std::string("ab") + "\xF0" + "cd", 3, "");
	EXPECT_EQ(trailing, std::string("ab") + "\xF0" + "cd");
	const std::string shortTrailing = GameReference::truncateText(std::string("a") + "\xF0", 1, "");
	EXPECT_EQ(shortTrailing, "a");
}

class GameReferenceTownTest : public TinyMapGameTest
{
protected:
	const Services * gameServices() override { return LIBRARY; }
};

TEST_F(GameReferenceTownTest, buildingsListTheirUnbuiltRequirements)
{
	const PlayerColor player(0);
	TinyH3M::TinyH3MBuilder builder(EMapFormat::SOD);
	builder
		.size(36, false)
		.playerActive(player)
		.town(int3(10, 10, 0), FactionID::CASTLE, player)
		.hero(int3(9, 11, 0), HeroTypeID(0), player);
	startWithMap(std::move(builder));
	auto towns = findAll<CGTownInstance>();
	ASSERT_EQ(towns.size(), 1);

	const std::string text = GameReference::lookup("building", "Portal of Glory", towns[0]);
	EXPECT_NE(text.find("dwelling of angel, growth 1 per week"), std::string::npos) << text;
	EXPECT_NE(text.find("not built yet among its requirements: dwellingLvl5 (#34), mageGuild1 (#0), dwellingLvl4 (#33), blacksmith (#16)"), std::string::npos) << text;
	EXPECT_NE(text.find("mageGuild1 5 wood 5 ore 2000 gold"), std::string::npos) << "the cost of each unbuilt requirement: " << text;
	EXPECT_NE(text.find("required by: dwellingUpLvl7 (#43)"), std::string::npos) << text;
	EXPECT_EQ(GameReference::lookup("building", "dwellingLvl7", towns[0]), text);
	EXPECT_EQ(GameReference::lookup("building", "#36", towns[0]), text);
}

TEST_F(GameReferenceTownTest, allListsTheTownHallWithCostsAndRequirements)
{
	const PlayerColor player(0);
	TinyH3M::TinyH3MBuilder builder(EMapFormat::SOD);
	builder
		.size(36, false)
		.playerActive(player)
		.town(int3(10, 10, 0), FactionID::CASTLE, player)
		.hero(int3(9, 11, 0), HeroTypeID(0), player);
	startWithMap(std::move(builder));
	auto towns = findAll<CGTownInstance>();
	ASSERT_EQ(towns.size(), 1);

	const std::string text = GameReference::lookup("building", "all", towns[0]);
	EXPECT_NE(text.find("\n#36 dwellingLvl7 10 mercury 10 sulfur 10 crystal 10 gems 20000 gold; needs dwellingLvl5"), std::string::npos) << text;
	EXPECT_NE(text.find("\n#0 mageGuild1 5 wood 5 ore 2000 gold\n"), std::string::npos) << text;
	EXPECT_EQ(text.find(" mageGuild2 "), std::string::npos) << "a box shows the next building of its chain: " << text;
	EXPECT_EQ(text.find(" villageHall "), std::string::npos) << "built buildings are not listed: " << text;
	EXPECT_LE(text.size(), 1500) << "fits a lookup result: " << text;
}
