/*
 * GameRecordTest.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"

#include "GameRecord.h"

#include "mock/TinyMapGameTest.h"

#include "lib/ai/AiConfig.h"
#include "lib/gameState/CGameState.h"
#include "lib/json/JsonNode.h"
#include "lib/networkPacks/PacksForServer.h"
#include "lib/serializer/CMemorySerializer.h"

class GameRecordTest : public TinyMapGameTest
{
protected:
	boost::filesystem::path directory;

	void SetUp() override
	{
		TinyMapGameTest::SetUp();
		directory = boost::filesystem::current_path() / boost::filesystem::unique_path("vcmi-gamerecord-%%%%-%%%%-%%%%-%%%%");
		ASSERT_TRUE(boost::filesystem::create_directory(directory));
		AiRouter::AiConfig::setLogFolder(directory);

		TinyH3M::TinyH3MBuilder builder(EMapFormat::SOD);
		builder.size(36, false).playerActive(PlayerColor(0));
		startWithMap(std::move(builder));
	}

	void TearDown() override
	{
		AiRouter::AiConfig::setLogFolder({});
		boost::filesystem::remove_all(directory);
		TinyMapGameTest::TearDown();
	}

	void say(GameRecord & record, const std::string & text)
	{
		PlayerMessage message(text, ObjectInstanceID());
		message.player = PlayerColor(0);
		record.recordRequest(message, *gameState(), true);
	}

	std::vector<std::byte> save(GameRecord & record, const std::string & name)
	{
		record.recordSave(name, *gameState());
		CMemorySerializer serializer;
		serializer.oser & record;
		return serializer.extractBuffer();
	}

	std::unique_ptr<GameRecord> load(const std::vector<std::byte> & data)
	{
		auto record = std::make_unique<GameRecord>();
		CMemorySerializer serializer(data);
		serializer.iser & *record;
		record->open(*gameState(), true);
		return record;
	}

	/// Returns chat texts, save names and types of other lines in the file
	std::vector<std::string> contents() const
	{
		std::vector<std::string> result;
		std::ifstream in((directory / ("game-record-" + std::to_string(gameState()->getStartInfo()->startTime) + ".jsonl")).string());
		std::string line;
		while(std::getline(in, line))
		{
			const JsonNode entry(line.data(), line.size(), "record");
			const auto type = entry["type"].String();
			result.push_back(type == "request" ? entry["fields"]["text"].String() : type == "save" ? entry["save"].String() : type);
		}
		return result;
	}
};

TEST_F(GameRecordTest, savesCanBeLoadedInAnyOrder)
{
	auto record = std::make_unique<GameRecord>();
	record->open(*gameState(), false);
	say(*record, "first");
	const auto older = save(*record, "older");
	say(*record, "second");
	const auto newer = save(*record, "newer");
	say(*record, "third");

	record = load(older);
	EXPECT_EQ(contents(), (std::vector<std::string>{"start", "first", "older", "load"}));
	say(*record, "abandoned");

	record = load(newer);
	EXPECT_EQ(contents(), (std::vector<std::string>{"start", "first", "older", "second", "newer", "load"}));
}
