/*
 * MessageBoard.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "MessageBoard.h"

#include "PromptLibrary.h"

#include "../../lib/texts/TextOperations.h"

const std::string MessageBoard::ALL = "all";

namespace
{
std::mutex currentMutex;
std::string currentKey;
std::weak_ptr<MessageBoard> currentBoard;

/// One line of text that can't end the double quotes it is shown in
std::string cleanText(std::string text)
{
	for(const std::string separator : {"\u0085", "\u2028", "\u2029"})
		boost::algorithm::replace_all(text, separator, " ");
	for(char & c : text)
	{
		const auto u = static_cast<unsigned char>(c);
		if(u < 32 || u == 127)
			c = ' ';
		else if(c == '"')
			c = '\'';
	}
	boost::algorithm::trim(text);
	return text;
}

std::string messageLine(const PlayerMessage & message, const std::string & player, bool isNew)
{
	auto name = [&](const std::string & who) { return who == player ? std::string("you") : who; };
	return "- day " + std::to_string(message.day) + ", " + name(message.from) + " to " + name(message.to) + (isNew ? " (new)" : "") + ": \"" + message.text + "\"";
}
}

std::shared_ptr<MessageBoard> MessageBoard::forGame(const std::string & gameKey)
{
	std::lock_guard lock(currentMutex);
	auto board = currentBoard.lock();
	if(!board || currentKey != gameKey)
	{
		board = std::make_shared<MessageBoard>();
		currentBoard = board;
		currentKey = gameKey;
	}
	return board;
}

void MessageBoard::join(const std::string & player)
{
	std::lock_guard lock(mx);
	readers.insert(player);
}

void MessageBoard::merge(const JsonNode & saved)
{
	std::lock_guard lock(mx);
	for(const auto & entry : saved.Vector())
	{
		const int64_t id = entry["id"].Integer();
		const auto position = std::ranges::lower_bound(messages, id, {}, &PlayerMessage::id);
		if(position == messages.end() || position->id != id)
			messages.insert(position, {id, entry["day"].Integer(), entry["from"].String(), entry["to"].String(), entry["text"].String()});
	}
}

std::vector<std::string> MessageBoard::openRecipientsLocked(const std::string & player, int64_t day, const std::vector<std::string> & othersInGame) const
{
	std::vector<std::string> result;
	for(const auto & other : othersInGame)
		if(other != player && readers.count(other))
			result.push_back(other);
	if(!result.empty())
		result.insert(result.begin(), ALL);
	std::erase_if(result, [&](const std::string & to)
	{
		return std::ranges::any_of(messages, [&](const PlayerMessage & message) { return message.day == day && message.from == player && message.to == to; });
	});
	return result;
}

std::vector<std::string> MessageBoard::openRecipients(const std::string & player, int64_t day, const std::vector<std::string> & othersInGame) const
{
	std::lock_guard lock(mx);
	return openRecipientsLocked(player, day, othersInGame);
}

MessageBoard::SendResult MessageBoard::send(const std::string & from, const std::string & to, const std::string & text, int64_t day,
	const std::vector<std::string> & othersInGame, size_t maxChars)
{
	const std::string cleaned = cleanText(text);
	if(cleaned.empty())
		return {std::nullopt, "the text is empty"};
	if(const size_t length = TextOperations::getUnicodeCharactersCount(cleaned); length > maxChars)
		return {std::nullopt, "the text has " + std::to_string(length) + " characters; the limit is " + std::to_string(maxChars)};

	std::lock_guard lock(mx);
	const auto open = openRecipientsLocked(from, day, othersInGame);
	if(!vstd::contains(open, to))
	{
		const bool used = std::ranges::any_of(messages, [&](const PlayerMessage & message) { return message.day == day && message.from == from && message.to == to; });
		return {std::nullopt, (used ? "you already sent your message to " + to + " this turn" : "'to' is not a player that can get messages")
			+ "; you can still write to: " + (open.empty() ? "nobody" : boost::algorithm::join(open, ", "))};
	}
	messages.push_back({messages.empty() ? 1 : messages.back().id + 1, day, from, to, cleaned});
	return {messages.back(), ""};
}

std::vector<PlayerMessage> MessageBoard::visibleTo(const std::string & player) const
{
	std::lock_guard lock(mx);
	std::vector<PlayerMessage> result;
	std::ranges::copy_if(messages, std::back_inserter(result), [&](const PlayerMessage & message)
	{
		return message.to == ALL || message.to == player || message.from == player;
	});
	return result;
}

bool isNewMessage(const PlayerMessage & message, const std::string & player, int64_t lastRead)
{
	return message.id > lastRead && message.from != player;
}

JsonNode messagesToJson(const std::vector<PlayerMessage> & messages)
{
	JsonNode result;
	result.Vector();
	for(const auto & message : messages)
	{
		JsonNode entry;
		entry["id"].Integer() = message.id;
		entry["day"].Integer() = message.day;
		entry["from"].String() = message.from;
		entry["to"].String() = message.to;
		entry["text"].String() = message.text;
		result.Vector().push_back(entry);
	}
	return result;
}

std::string messageSection(const std::vector<PlayerMessage> & visible, const std::string & player, int64_t lastRead,
	const std::vector<std::string> & openRecipients, const PromptLibrary & prompts)
{
	const auto latest = static_cast<size_t>(prompts.limit("messagesInPrompt", 20));
	std::vector<std::string> lines;
	for(size_t i = 0; i < visible.size(); ++i)
	{
		const bool isNew = isNewMessage(visible[i], player, lastRead);
		if(isNew || i + latest >= visible.size())
			lines.push_back(messageLine(visible[i], player, isNew));
	}
	return PromptLibrary::fill(prompts.line("messages"), {
		{"shown", std::to_string(lines.size())},
		{"total", std::to_string(visible.size())},
		{"messages", lines.empty() ? "- none yet" : boost::algorithm::join(lines, "\n")},
		{"recipients", openRecipients.empty() ? "nobody" : boost::algorithm::join(openRecipients, ", ")}});
}

std::string readMessagesText(const std::vector<PlayerMessage> & visible, const std::string & player, const JsonNode & query, size_t maxChars)
{
	std::vector<PlayerMessage> found;
	std::ranges::copy_if(visible, std::back_inserter(found), [&](const PlayerMessage & message)
	{
		const std::string & other = query["player"].String();
		return (other.empty() || message.from == other || message.to == other)
			&& (query["from_day"].isNull() || message.day >= query["from_day"].Integer())
			&& (query["to_day"].isNull() || message.day <= query["to_day"].Integer());
	});
	if(found.empty())
		return "no messages";

	std::string result = std::to_string(found.size()) + (found.size() == 1 ? " message:" : " messages:");
	size_t length = result.size();
	for(size_t begin = 0; begin < found.size();)
	{
		size_t end = begin;
		std::string day;
		for(; end < found.size() && found[end].day == found[begin].day; ++end)
			day += "\n" + messageLine(found[end], player, false);
		length += TextOperations::getUnicodeCharactersCount(day);
		if(begin > 0 && length > maxChars)
			return result + "\n" + std::to_string(found.size() - begin) + " more; go on with from_day " + std::to_string(found[begin].day);
		result += day;
		begin = end;
	}
	return result;
}
