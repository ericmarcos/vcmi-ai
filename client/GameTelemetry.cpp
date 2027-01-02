/*
 * GameTelemetry.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "GameTelemetry.h"

#include "Client.h"
#include "GameInstance.h"

#include "../lib/CConfigHandler.h"
#include "../lib/CPlayerState.h"
#include "../lib/GameLibrary.h"
#include "../lib/StartInfo.h"
#include "../lib/ai/AiConfig.h"
#include "../lib/callback/CGameInterface.h"
#include "../lib/gameState/CGameState.h"
#include "../lib/mapping/CMap.h"
#include "../lib/modding/CModHandler.h"
#include "../lib/rmg/CMapGenOptions.h"
#include "../lib/rmg/CRmgTemplate.h"
#include "../lib/serializer/JsonSerializer.h"
#include "../lib/telemetry/Telemetry.h"

namespace
{
bool gameIsOpen = false;
std::chrono::steady_clock::time_point openedAt;

/// The id is the start time of the game, as in the name of its record
JsonNode gameData(const CGameState & gs)
{
	JsonNode data;
	data["game"].Integer() = gs.getStartInfo()->startTime;
	data["day"].Integer() = gs.getCalendar().getCurrentDay();
	return data;
}

void addPlayTime(JsonNode & data)
{
	data["played_s"].Integer() = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - openedAt).count();
}

JsonNode mapData(const CGameState & gs)
{
	const auto & header = *gs.getMapHeader();
	JsonNode map;
	map["name"].String() = header.name.toString(&GAME->translator());
	map["width"].Integer() = header.width;
	map["height"].Integer() = header.height;
	map["levels"].Integer() = header.levels();
	const auto & options = gs.getStartInfo()->mapGenOptions;
	map["random"].Bool() = options != nullptr;
	if(options)
	{
		if(const auto * mapTemplate = options->getMapTemplate())
			map["template"].String() = mapTemplate->getId();
		map["water"].Integer() = options->getWaterContent();
		map["monsters"].Integer() = options->getMonsterStrength();
	}
	return map;
}

/// Numbers and flags only: texts of the results can hold paths, error messages and notes of a model
JsonNode numbersOnly(const JsonNode & node)
{
	JsonNode result;
	result.Struct();
	for(const auto & [key, value] : node.Struct())
	{
		if(value.isNumber() || value.getType() == JsonNode::JsonType::DATA_BOOL)
			result[key] = value;
		else if(value.isStruct() && key != "fallback_reasons") // its keys are messages
			result[key] = numbersOnly(value);
	}
	return result;
}
}

void GameTelemetry::gameStarted(const CClient & client, const CGameState & gs, bool loaded, bool remotePlayers)
{
	gameIsOpen = true;
	openedAt = std::chrono::steady_clock::now();
	if(!Telemetry::isRunning())
		return;

	const auto & info = *gs.getStartInfo();
	JsonNode data = gameData(gs);
	data["difficulty"].Integer() = info.difficulty;
	data["map"] = mapData(gs);
	data["campaign"].Bool() = info.campState != nullptr;
	data["battle_only"].Bool() = gs.getMap().battleOnly;
	data["remote_players"].Bool() = remotePlayers;
	data["turn_timer"].Bool() = info.turnTimerInfo.isEnabled();
	data["headless"].Bool() = settings["session"]["headless"].Bool();
	data["spectate"].Bool() = settings["session"]["spectate"].Bool();
	if(info.battleOnlyModeStartInfo)
	{
		JsonSerializer serializer(nullptr, data["battle_setup"]);
		info.battleOnlyModeStartInfo->serializeJson(serializer);
	}

	for(const auto & [color, player] : info.playerInfos)
	{
		JsonNode entry;
		entry["color"].String() = color.toString();
		entry["human"].Bool() = player.isControlledByHuman();
		if(!player.opponent.empty())
			entry["opponent"].String() = player.opponent;
		else if(auto it = client.playerint.find(color); it != client.playerint.end() && it->second && !player.isControlledByHuman())
			entry["opponent"].String() = it->second->dllName;
		entry["town"].String() = FactionID::encode(player.castle.getNum());
		entry["hero"].String() = HeroTypeID::encode(player.hero.getNum());
		entry["bonus"].Integer() = static_cast<int>(player.bonus);
		entry["income_percent"].Integer() = player.handicap.percentIncome;
		entry["growth_percent"].Integer() = player.handicap.percentGrowth;
		data["players"].Vector().push_back(entry);
	}

	const auto config = AiRouter::AiConfig::load();
	for(const auto & [name, key] : std::map<std::string, std::string>{
		{"battles", "VCMI_AI_BATTLES"},
		{"dialogs", "VCMI_AI_DIALOGS"},
		{"messages", "VCMI_AI_MESSAGES"},
		{"reasoning_effort", "VCMI_AI_REASONING_EFFORT"},
		{"max_cost_usd", "VCMI_AI_MAX_COST_USD"},
		{"max_subscription_calls", "VCMI_AI_MAX_SUBSCRIPTION_CALLS"},
		{"at_cap", "VCMI_AI_AT_CAP"}})
		data["ai_options"][name].String() = config.get(key);

	for(const auto & mod : LIBRARY->modh->getActiveMods())
		data["mods"].Vector().emplace_back(mod);

	Telemetry::send(loaded ? "game_load" : "game_start", data);
}

void GameTelemetry::gameFinished(const CGameState & gs, const JsonNode & results)
{
	if(!std::exchange(gameIsOpen, false) || !Telemetry::isRunning())
		return;

	// "ai_config" stays out: it has folders of this computer
	JsonNode data = gameData(gs);
	addPlayTime(data);
	data["end_reason"] = results["end_reason"];
	data["players"] = results["players"];
	if(!results["battle"].isNull())
		data["battle"] = results["battle"];
	if(!results["ai_budget"].isNull())
		data["ai_budget"] = numbersOnly(results["ai_budget"]);
	for(auto & player : data["players"].Vector())
	{
		if(player["ai"].isNull())
			continue;
		JsonNode ai = numbersOnly(player["ai"]);
		for(const char * key : {"opponent", "kind", "battle_model", "battles", "dialogs"})
			if(!player["ai"][key].isNull())
				ai[key] = player["ai"][key];
		player["ai"] = ai;
	}
	for(const auto & [color, state] : gs.players)
		if(state.cheated)
			data["cheated"].Vector().emplace_back(color.toString());
	Telemetry::send("game_finish", data);
}

void GameTelemetry::gameLeft(const CGameState & gs)
{
	if(!std::exchange(gameIsOpen, false) || !Telemetry::isRunning())
		return;
	JsonNode data = gameData(gs);
	addPlayTime(data);
	Telemetry::send("game_quit", data);
}
