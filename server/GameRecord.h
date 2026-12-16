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

struct CPackForServer;
class CGameState;
class JsonNode;

/// JSON lines file of every request the server receives from the players of one game, humans and AIs,
/// in the order they are applied: day, player, whether a human controls it, request type, main fields
/// of the common requests and the whole request, serialized and base64-encoded, for replays. Next to
/// the model players' transcripts (VCMI_AI_TRANSCRIPTS_DIR, default the log folder), as
/// game-record-<start time>.jsonl. Its line count is part of every save, and loading a save cuts the
/// file back to it, so the file never holds days from a future that the loaded game discards.
class GameRecord
{
	std::mutex mx;
	std::ofstream out;
	boost::filesystem::path filePath;
	uint64_t lines = 0;
	std::optional<uint64_t> linesInSave; ///< line count read from the loaded save; empty for saves without one

	void write(const JsonNode & entry);

public:
	/// Opens the game's record, first cutting it back to the save's line count if the game was loaded
	void open(const CGameState & gs, bool loaded);
	void recordRequest(const CPackForServer & pack, const CGameState & gs, bool applied);
	/// Written before the game state is serialized, so that the save's line count includes it
	void recordSave(const std::string & filename, const CGameState & gs);

	template <typename Handler> void serialize(Handler & h)
	{
		std::lock_guard lock(mx);
		auto count = static_cast<int64_t>(lines);
		h & count;
		// 0 means the record could not be written, and a file that exists now is not cut away
		if(!h.saving && count > 0)
			linesInSave = static_cast<uint64_t>(count);
	}
};
