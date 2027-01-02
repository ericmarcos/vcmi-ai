/*
 * GameRecord.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../lib/json/JsonNode.h"
#include "../lib/constants/EntityIdentifiers.h"

struct CPackForServer;
class CGameState;
struct StatisticDataSetEntry;

/// JSON lines file of every request the server receives from the players of one game, humans and AIs,
/// in the order they are applied: day, player, whether a human controls it, request type, main fields
/// of the common requests and the whole request, serialized and base64-encoded, for replays. Next to
/// the model players' transcripts (VCMI_AI_TRANSCRIPTS_DIR, default the log folder), as
/// game-record-<start time>.jsonl. Every save holds a copy of the record, and loading a save rewrites the
/// file from it. The file holds only the history of the loaded game, whatever the order saves are loaded in.
class GameRecord
{
	std::mutex mx;
	std::ofstream out;
	boost::filesystem::path filePath;
	std::vector<std::string> lines; ///< contents of the file
	std::optional<uint64_t> linesInSave; ///< line count of the record in the loaded save; empty for saves without one

	std::vector<JsonNode> unsent; ///< lines for the next telemetry event, without chat, names of saves and towns
	int64_t gameId = 0; ///< start time of the game
	size_t firstUnsent = 0; ///< index of the first one in `lines`
	bool telemetryAllowed = true; ///< false once a human on another computer has played

	void write(const JsonNode & entry);
	/// entry: the line without text written by a player
	void addToTelemetry(JsonNode entry);
	void sendTurnLocked(const std::string & player, const JsonNode & statistics);

public:
	~GameRecord();

	/// Opens the game's record. For a loaded game, first restores the file from the save, or cuts it back
	/// to the save's line count if the save is older than GAME_RECORD_LINES
	/// seed: random seed of a new game, to recreate its start
	void open(const CGameState & gs, bool loaded, std::optional<int> seed = std::nullopt);
	void recordRequest(const CPackForServer & pack, const CGameState & gs, bool applied);
	/// Sends the lines since the last call as a "turn" telemetry event, at the end of a player's turn
	void sendTurn(const StatisticDataSetEntry & statistics);
	/// Other people did not agree to this computer's telemetry, so their games are never sent
	void disableTelemetry();
	/// Written before the game state is serialized, so that the record in the save includes it
	void recordSave(const std::string & filename, const CGameState & gs);

	template <typename Handler> void serialize(Handler & h)
	{
		std::lock_guard lock(mx);
		if(h.version >= Handler::Version::GAME_RECORD_LINES)
			h & lines;
		auto count = static_cast<int64_t>(lines.size());
		if(h.version < Handler::Version::GAME_RECORD_LINES)
			h & count;
		// 0 means the record could not be written, and a file that exists now is not cut away
		if(!h.saving && count > 0)
			linesInSave = static_cast<uint64_t>(count);
	}
};
