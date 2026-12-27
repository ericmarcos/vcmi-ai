/*
 * MessageBoard.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/json/JsonNode.h"

class PromptLibrary;

struct PlayerMessage
{
	int64_t id = 0; ///< increases with every message of the game
	int64_t day = 0;
	std::string from; ///< player colour
	std::string to; ///< player colour, or MessageBoard::ALL
	std::string text; ///< one line without double quotes
};

/// Messages between the chat models of one game (VCMI_AI_MESSAGES, docs/ai/PLAN-ai-messages.md).
/// Thread safe: players of simultaneous turns use it at the same time.
class MessageBoard
{
	mutable std::mutex mx;
	std::set<std::string> readers;
	std::vector<PlayerMessage> messages; ///< by id

	std::vector<std::string> openRecipientsLocked(const std::string & player, int64_t day, const std::vector<std::string> & othersInGame) const;

public:
	/// Recipient of a public message
	static const std::string ALL;

	struct SendResult
	{
		std::optional<PlayerMessage> message; ///< empty if refused
		std::string error;
	};

	/// The board of the game identified by gameKey (GameBudget::keyOf). It lasts as long as a player holds it,
	/// so a game loaded in the same process starts with the messages of the save only
	static std::shared_ptr<MessageBoard> forGame(const std::string & gameKey);

	/// Adds a player that can read messages
	void join(const std::string & player);
	/// Adds saved messages that the board does not hold yet
	void merge(const JsonNode & saved);

	/// The recipients a player can still write to on this day: ALL and colours of othersInGame that can read messages.
	/// A player sends one message a day to each
	std::vector<std::string> openRecipients(const std::string & player, int64_t day, const std::vector<std::string> & othersInGame) const;
	SendResult send(const std::string & from, const std::string & to, const std::string & text, int64_t day,
		const std::vector<std::string> & othersInGame, size_t maxChars);

	/// The messages a player may read, oldest first: public ones and those it sent or received
	std::vector<PlayerMessage> visibleTo(const std::string & player) const;
};

/// Whether a message was sent to the player after the last one it has read
bool isNewMessage(const PlayerMessage & message, const std::string & player, int64_t lastRead);

JsonNode messagesToJson(const std::vector<PlayerMessage> & messages);

/// The section of a turn summary: the latest messagesInPrompt messages and all new ones, and who can still be written to.
/// visible: MessageBoard::visibleTo(player)
std::string messageSection(const std::vector<PlayerMessage> & visible, const std::string & player, int64_t lastRead,
	const std::vector<std::string> & openRecipients, const PromptLibrary & prompts);

/// The reply to read_messages {player, from_day, to_day}. After messagesReadMaxChars it stops at the end of a day
/// and names the day to go on from; the first day is always whole
std::string readMessagesText(const std::vector<PlayerMessage> & visible, const std::string & player, const JsonNode & query, size_t maxChars);
