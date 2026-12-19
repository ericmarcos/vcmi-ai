/*
 * SeenEvents.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/json/JsonNode.h"
#include "../../lib/constants/EntityIdentifiers.h"
#include "../../lib/int3.h"

class CCallback;
class CGHeroInstance;
class CPlayerBattleCallback;
struct BattleResult;
struct Component;
struct SetObjectProperty;
struct TryMoveHero;

namespace AICore
{
class PlayerView;

/// What the player sees happen besides the results of its own requests, as protocol v2 events (see
/// AI/python/README.md): enemy heroes moving over explored tiles (one entry per hero between two take() calls),
/// objects of the player taken by others, the player's battles, game messages and players leaving the game.
/// The hooks are called on the network thread with the game-state lock held; take() and pending() read no game state.
class SeenEvents
{
public:
	/// Events kept between two take() calls; later ones are only counted
	static constexpr size_t MAX_EVENTS = 60;
	/// Characters kept of a message's text
	static constexpr size_t MAX_MESSAGE_CHARS = 400;

	SeenEvents(CCallback & cc, const PlayerView & view);

	/// After the move is applied; the client calls it when the start or the end of the move is visible
	void heroMoved(const TryMoveHero & move);
	/// Before the property is applied, while the object still has its old owner
	void ownerChanging(const SetObjectProperty & property);
	/// A battle of this player, before its result is applied
	void battleEnded(const CPlayerBattleCallback & battle, const BattleResult & result);
	/// A message window; its markup is removed, and a message without text and components is skipped
	void message(const std::string & text, const std::vector<Component> & components);
	void playerLeft(PlayerColor player, bool victory);
	/// Name, owner and strength of the enemy heroes of a protocol v2 state's "objects", for moves seen later from a
	/// tile they leave into the fog
	void rememberHeroes(const JsonNode & objects);

	/// The events since the last take(), oldest first; forgets them
	JsonNode take();
	/// The events since the last take(), without forgetting them
	JsonNode pending() const;

private:
	struct KnownHero
	{
		std::string name;
		PlayerColor owner;
		int64_t strength = -1; ///< -1 when the game shows no army
		int3 offset; ///< anchor position minus visitable position
	};

	CCallback & cc;
	const PlayerView & view;

	mutable std::mutex mutex;
	std::vector<JsonNode> events;
	size_t dropped = 0;
	std::map<ObjectInstanceID, size_t> movedHeroes; ///< index in events of each enemy hero's movement
	std::map<ObjectInstanceID, KnownHero> knownHeroes; ///< enemy heroes as last seen

	void remember(const CGHeroInstance & hero);
	void add(JsonNode event);
	JsonNode collect() const;
};
}
