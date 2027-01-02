/*
 * GameTelemetry.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

class CGameState;
class CClient;
class JsonNode;

/// Telemetry events about one game. A game keeps its id when it is saved and loaded
namespace GameTelemetry
{
/// "game_start" or "game_load": map, players, opponents and AI options
void gameStarted(const CClient & client, const CGameState & gs, bool loaded, bool remotePlayers);
/// "game_finish". results: content of the results file
void gameFinished(const CGameState & gs, const JsonNode & results);
/// "game_quit", unless the game has finished
void gameLeft(const CGameState & gs);
}
