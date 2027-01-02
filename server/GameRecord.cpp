/*
 * GameRecord.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "GameRecord.h"

#include "../lib/StartInfo.h"
#include "../lib/ai/AiConfig.h"
#include "../lib/gameState/CGameState.h"
#include "../lib/gameState/GameStatistics.h"
#include "../lib/json/JsonNode.h"
#include "../lib/networkPacks/PacksForServer.h"
#include "../lib/networkPacks/SaveLocalState.h"
#include "../lib/serializer/CMemorySerializer.h"
#include "../lib/telemetry/Telemetry.h"

#include <boost/core/demangle.hpp>

namespace
{
std::string base64(const std::vector<std::byte> & data)
{
	static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string result;
	result.reserve((data.size() + 2) / 3 * 4);
	for(size_t i = 0; i < data.size(); i += 3)
	{
		uint32_t chunk = std::to_integer<uint32_t>(data[i]) << 16;
		if(i + 1 < data.size())
			chunk |= std::to_integer<uint32_t>(data[i + 1]) << 8;
		if(i + 2 < data.size())
			chunk |= std::to_integer<uint32_t>(data[i + 2]);
		result += alphabet[(chunk >> 18) & 63];
		result += alphabet[(chunk >> 12) & 63];
		result += i + 1 < data.size() ? alphabet[(chunk >> 6) & 63] : '=';
		result += i + 2 < data.size() ? alphabet[chunk & 63] : '=';
	}
	return result;
}

JsonNode tile(const int3 & pos)
{
	JsonNode node;
	node.Vector().emplace_back(pos.x);
	node.Vector().emplace_back(pos.y);
	node.Vector().emplace_back(pos.z);
	return node;
}

/// Main fields of the requests players send most, with the numeric ids that model transcripts use
JsonNode describe(const CPackForServer & pack)
{
	JsonNode fields;
	fields.Struct();
	if(const auto * move = dynamic_cast<const MoveHero *>(&pack))
	{
		fields["hero"].Integer() = move->hid.getNum();
		for(const auto & pos : move->path)
			fields["path"].Vector().push_back(tile(pos));
		fields["transit"].Bool() = move->transit;
	}
	else if(const auto * build = dynamic_cast<const BuildStructure *>(&pack)) // RazeStructure too
	{
		fields["town"].Integer() = build->tid.getNum();
		fields["building"].Integer() = build->bid.getNum();
	}
	else if(const auto * recruit = dynamic_cast<const RecruitCreatures *>(&pack))
	{
		fields["from"].Integer() = recruit->tid.getNum();
		fields["to"].Integer() = recruit->dst.getNum();
		fields["creature"].Integer() = recruit->crid.getNum();
		fields["amount"].Integer() = recruit->amount;
		fields["level"].Integer() = recruit->level;
	}
	else if(const auto * upgrade = dynamic_cast<const UpgradeCreature *>(&pack))
	{
		fields["army"].Integer() = upgrade->id.getNum();
		fields["slot"].Integer() = upgrade->pos.getNum();
		fields["creature"].Integer() = upgrade->cid.getNum();
	}
	else if(const auto * hire = dynamic_cast<const HireHero *>(&pack))
	{
		fields["hero_type"].Integer() = hire->hid.getNum();
		fields["town"].Integer() = hire->tid.getNum();
	}
	else if(const auto * dismiss = dynamic_cast<const DismissHero *>(&pack))
		fields["hero"].Integer() = dismiss->hid.getNum();
	else if(const auto * swap = dynamic_cast<const GarrisonHeroSwap *>(&pack))
		fields["town"].Integer() = swap->tid.getNum();
	else if(const auto * teleport = dynamic_cast<const CastleTeleportHero *>(&pack))
	{
		fields["hero"].Integer() = teleport->hid.getNum();
		fields["to"].Integer() = teleport->dest.getNum();
	}
	else if(const auto * spell = dynamic_cast<const CastAdvSpell *>(&pack))
	{
		fields["hero"].Integer() = spell->hid.getNum();
		fields["spell"].Integer() = spell->sid.getNum();
		fields["tile"] = tile(spell->pos);
	}
	else if(const auto * dig = dynamic_cast<const DigWithHero *>(&pack))
		fields["hero"].Integer() = dig->id.getNum();
	else if(const auto * boat = dynamic_cast<const BuildBoat *>(&pack))
		fields["object"].Integer() = boat->objid.getNum();
	else if(const auto * buy = dynamic_cast<const BuyArtifact *>(&pack))
	{
		fields["hero"].Integer() = buy->hid.getNum();
		fields["artifact"].Integer() = buy->aid.getNum();
	}
	else if(const auto * trade = dynamic_cast<const TradeOnMarketplace *>(&pack))
	{
		fields["market"].Integer() = trade->marketId.getNum();
		fields["hero"].Integer() = trade->heroId.getNum();
		fields["mode"].Integer() = static_cast<int64_t>(trade->mode);
	}
	else if(const auto * answer = dynamic_cast<const QuestionAnswer *>(&pack))
	{
		fields["question"].Integer() = answer->questionID.getNum();
		if(answer->reply)
			fields["reply"].Integer() = *answer->reply;
	}
	else if(const auto * action = dynamic_cast<const MakeAction *>(&pack))
	{
		fields["battle"].Integer() = action->battleID.getNum();
		fields["action"].String() = action->ba.toString();
	}
	else if(const auto * message = dynamic_cast<const PlayerMessage *>(&pack))
		fields["text"].String() = message->text;
	return fields;
}
}

GameRecord::~GameRecord()
{
	std::lock_guard lock(mx);
	if(!unsent.empty())
		sendTurnLocked(unsent.back()["player"].String(), JsonNode());
}

void GameRecord::open(const CGameState & gs, bool loaded, std::optional<int> seed)
{
	std::lock_guard lock(mx);
	const StartInfo * startInfo = gs.getStartInfo();
	const auto folder = AiRouter::AiConfig::load().transcriptsFolder();
	boost::system::error_code error;
	boost::filesystem::create_directories(folder, error);
	gameId = startInfo->startTime;
	filePath = folder / ("game-record-" + std::to_string(startInfo->startTime) + ".jsonl");

	std::vector<std::string> inFile;
	{
		std::ifstream in(filePath.string());
		std::string line;
		while(std::getline(in, line))
			inFile.push_back(line);
	}
	if(lines.empty())
	{
		lines = inFile;
		if(loaded && linesInSave && lines.size() > *linesInSave)
			lines.resize(*linesInSave);
	}
	const bool restored = lines != inFile;
	if(restored)
	{
		std::ofstream rewrite(filePath.string(), std::ios::trunc);
		for(const auto & line : lines)
			rewrite << line << '\n';
	}

	out.open(filePath.string(), std::ios::app);
	if(!out.is_open())
	{
		logGlobal->warn("Cannot write the game record to %s", filePath.string());
		return;
	}
	logGlobal->info("Game record: %s%s", filePath.string(), restored ? " (restored to the state of the save)" : "");

	JsonNode entry;
	entry["type"].String() = loaded ? "load" : "start";
	entry["day"].Integer() = gs.getCalendar().getCurrentDay();
	entry["map"].String() = startInfo->mapname;
	if(seed)
		entry["seed"].Integer() = *seed;
	for(const auto & [color, settings] : startInfo->playerInfos)
	{
		JsonNode player;
		player["player"].String() = color.toString();
		player["human"].Bool() = settings.isControlledByHuman();
		if(!settings.opponent.empty())
			player["opponent"].String() = settings.opponent;
		entry["players"].Vector().push_back(player);
	}
	write(entry);
	if(loaded)
		entry.Struct().erase("map"); // the name of the save
	addToTelemetry(entry);
}

void GameRecord::recordRequest(const CPackForServer & pack, const CGameState & gs, bool applied)
{
	// local UI and AI memory; SaveGame is recorded by recordSave
	if(dynamic_cast<const SaveLocalState *>(&pack) || dynamic_cast<const SaveGame *>(&pack))
		return;
	std::lock_guard lock(mx);
	if(!out.is_open())
		return;

	std::string type = boost::core::demangle(typeid(pack).name());
	if(auto pos = type.rfind("::"); pos != std::string::npos)
		type = type.substr(pos + 2);

	CMemorySerializer serializer;
	serializer.oser & &pack;

	JsonNode entry;
	entry["type"].String() = "request";
	entry["day"].Integer() = gs.getCalendar().getCurrentDay();
	entry["player"].String() = pack.player.toString();
	const auto & players = gs.getStartInfo()->playerInfos;
	const auto settings = players.find(pack.player);
	entry["human"].Bool() = settings != players.end() && settings->second.isControlledByHuman();
	entry["request"].String() = type;
	entry["applied"].Bool() = applied;
	entry["fields"] = describe(pack);
	entry["pack"].String() = base64(serializer.extractBuffer());
	write(entry);
	if(dynamic_cast<const PlayerMessage *>(&pack) || dynamic_cast<const SetTownName *>(&pack))
	{
		entry["fields"].Struct().clear();
		entry.Struct().erase("pack");
	}
	addToTelemetry(entry);
}

void GameRecord::recordSave(const std::string & filename, const CGameState & gs)
{
	JsonNode entry;
	entry["type"].String() = "save";
	entry["day"].Integer() = gs.getCalendar().getCurrentDay();
	entry["save"].String() = filename;
	std::lock_guard lock(mx);
	write(entry);
	entry.Struct().erase("save");
	addToTelemetry(entry);
}

void GameRecord::addToTelemetry(JsonNode entry)
{
	if(!out.is_open() || !telemetryAllowed || !Telemetry::isRunning())
		return;
	if(unsent.empty())
		firstUnsent = lines.size() - 1;
	unsent.push_back(std::move(entry));
}

void GameRecord::sendTurn(const StatisticDataSetEntry & statistics)
{
	std::lock_guard lock(mx);
	if(!unsent.empty())
		sendTurnLocked(statistics.player.toString(), statistics.summary());
}

void GameRecord::sendTurnLocked(const std::string & player, const JsonNode & statistics)
{
	JsonNode data;
	data["game"].Integer() = gameId;
	data["day"] = statistics.isNull() ? unsent.back()["day"] : statistics["day"];
	data["player"].String() = player;
	data["first_line"].Integer() = firstUnsent;
	data["stats"] = statistics;
	data["log"].Vector() = std::exchange(unsent, {});
	Telemetry::send("turn", data);
}

void GameRecord::disableTelemetry()
{
	std::lock_guard lock(mx);
	telemetryAllowed = false;
	unsent.clear();
}

void GameRecord::write(const JsonNode & entry)
{
	if(!out.is_open())
		return;
	std::string line = entry.toCompactString();
	line.erase(std::remove_if(line.begin(), line.end(), [](char c){ return c == '\n' || c == '\r' || c == '\t'; }), line.end());
	out << line << '\n';
	out.flush();
	lines.push_back(std::move(line));
}
