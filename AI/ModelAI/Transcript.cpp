/*
 * Transcript.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "Transcript.h"

#include <boost/lexical_cast/try_lexical_convert.hpp>

namespace
{
const std::string RESUME = "resume "; // transcript lines start with '{'

std::vector<std::string> readLines(const boost::filesystem::path & path)
{
	std::vector<std::string> result;
	std::ifstream in(path.string());
	std::string line;
	while(std::getline(in, line))
		result.push_back(line);
	return result;
}

/// Transcript lines that lead to the first `end` lines of the archive; empty if the archive is too short or damaged
std::vector<std::string> historyOf(const std::vector<std::string> & archive, uint64_t end)
{
	std::vector<std::string> result;
	if(end > archive.size())
		return result;
	while(end > 0)
	{
		const std::string & line = archive[--end];
		if(!boost::starts_with(line, RESUME))
		{
			result.push_back(line);
			continue;
		}
		uint64_t from = 0;
		if(!boost::conversion::try_lexical_convert(line.substr(RESUME.size()), from) || from > end)
			return {};
		end = from;
	}
	std::reverse(result.begin(), result.end());
	return result;
}
}

bool Transcript::open(const boost::filesystem::path & dir, const std::string & file, std::vector<std::string> secretValues, std::optional<Position> saved)
{
	std::lock_guard lock(mx);
	secrets.clear();
	for(auto & secret : secretValues)
		if(secret.size() >= 8)
			secrets.push_back(std::move(secret));

	boost::system::error_code error;
	boost::filesystem::create_directories(dir, error);
	filePath = dir / file;

	const auto archivePath = dir / ("." + file + ".archive");
	const auto inFile = readLines(filePath);
	const auto inArchive = readLines(archivePath);

	auto kept = inFile;
	bool fromArchive = false;
	if(saved)
	{
		auto history = historyOf(inArchive, saved->archived);
		fromArchive = !history.empty() && history.size() == saved->lines;
		if(fromArchive)
			kept = std::move(history);
		else if(kept.size() > saved->lines)
			kept.resize(saved->lines);
	}
	if(kept != inFile)
	{
		std::ofstream rewrite(filePath.string(), std::ios::trunc);
		for(const auto & line : kept)
			rewrite << line << '\n';
	}
	out.open(filePath.string(), std::ios::app);
	written = {kept.size(), inArchive.size()};
	if(!out.is_open())
		return false;

	archive.open(archivePath.string(), std::ios::app);
	if(!archive.is_open())
		logAi->warn("ModelAI: cannot write %s; loading an older save and then a newer one will lose transcript lines", archivePath.string());
	else if(historyOf(inArchive, inArchive.size()) != kept)
	{
		archive << RESUME << (fromArchive ? saved->archived : 0) << '\n';
		++written.archived;
		if(!fromArchive)
		{
			for(const auto & line : kept)
				archive << line << '\n';
			written.archived += kept.size();
		}
		archive.flush();
	}
	return true;
}

Transcript::Position Transcript::position()
{
	std::lock_guard lock(mx);
	return {written.lines, archive.is_open() ? written.archived : 0};
}

void Transcript::write(const JsonNode & entry)
{
	std::lock_guard lock(mx);
	if(!out.is_open())
		return;
	// JsonWriter still breaks structs over lines; strings escape their own newlines and tabs, so
	// the raw ones are layout only and can go
	std::string line = entry.toCompactString();
	line.erase(std::remove_if(line.begin(), line.end(), [](char c){ return c == '\n' || c == '\r' || c == '\t'; }), line.end());
	line = redact(line, secrets);
	out << line << '\n';
	out.flush();
	++written.lines;
	if(archive.is_open())
	{
		archive << line << '\n';
		archive.flush();
		++written.archived;
	}
}

std::string Transcript::redact(std::string text, const std::vector<std::string> & secrets)
{
	for(const auto & secret : secrets)
	{
		if(secret.size() < 8)
			continue;
		size_t pos = 0;
		while((pos = text.find(secret, pos)) != std::string::npos)
		{
			text.replace(pos, secret.size(), "[redacted]");
			pos += 10;
		}
	}
	// Authorization headers should never be here, but if one is, its token goes
	static const std::string bearer = "Bearer ";
	size_t pos = 0;
	while((pos = text.find(bearer, pos)) != std::string::npos)
	{
		size_t start = pos + bearer.size();
		size_t end = start;
		while(end < text.size() && (std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '-' || text[end] == '_' || text[end] == '.'))
			++end;
		if(end > start)
			text.replace(start, end - start, "[redacted]");
		pos = start + 1;
	}
	return text;
}
