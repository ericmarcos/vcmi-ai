/*
 * Transcript.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/json/JsonNode.h"

/// JSON lines file of one model player's calls and turns (VCMI_AI_TRANSCRIPTS_DIR, default the log
/// folder): prompts, replies, chosen actions and their results, latency, tokens and cost. Every line
/// is checked for the configured secrets, which are replaced by "[redacted]" before it is written.
/// A game loaded from a save reopens the same file and restores the lines written before the save, whatever
/// the order saves are loaded in. They come from .<file>.archive, which gets every line and is never cut:
/// a line "resume N" there means that the lines after it continue from the first N lines of the archive.
/// Thread safe. AI/python/tests/mock_router.py --replay reads these files to replay a game for free.
class Transcript
{
public:
	/// Line counts at the time of a save
	struct Position
	{
		uint64_t lines = 0; ///< of the transcript
		uint64_t archived = 0; ///< of the archive; 0 in saves made before it existed
	};

private:
	std::mutex mx;
	std::ofstream out;
	std::ofstream archive;
	boost::filesystem::path filePath;
	std::vector<std::string> secrets;
	Position written;

public:
	/// Opens (appends to) <dir>/<file>, first restoring it to the position of the loaded save if given. If the
	/// archive does not hold that position, only cuts the file back to it. Returns false if it cannot be written
	bool open(const boost::filesystem::path & dir, const std::string & file, std::vector<std::string> secrets, std::optional<Position> saved);
	bool isOpen() const { return out.is_open(); }
	const boost::filesystem::path & path() const { return filePath; }
	Position position();

	void write(const JsonNode & entry);

	/// Replaces every occurrence of each secret (8 characters or more) and of "Bearer <token>"
	static std::string redact(std::string text, const std::vector<std::string> & secrets);
};
