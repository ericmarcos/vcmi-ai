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
/// A game loaded from a save reopens the same file and cuts it back to the lines written before the save.
/// Thread safe. AI/python/tests/mock_router.py --replay reads these files to replay a game for free.
class Transcript
{
	std::mutex mx;
	std::ofstream out;
	boost::filesystem::path filePath;
	std::vector<std::string> secrets;
	uint64_t lines = 0;
	uint64_t dropped = 0;

public:
	/// Opens (appends to) <dir>/<file>, first keeping only its first keepLines lines if given; does nothing
	/// if the folder cannot be created
	bool open(const boost::filesystem::path & dir, const std::string & file, std::vector<std::string> secrets, std::optional<uint64_t> keepLines);
	bool isOpen() const { return out.is_open(); }
	const boost::filesystem::path & path() const { return filePath; }
	uint64_t lineCount();
	uint64_t droppedLines() const { return dropped; } ///< lines that open() cut off

	void write(const JsonNode & entry);

	/// Replaces every occurrence of each secret (8 characters or more) and of "Bearer <token>"
	static std::string redact(std::string text, const std::vector<std::string> & secrets);
};
