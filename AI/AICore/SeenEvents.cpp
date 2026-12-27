/*
 * SeenEvents.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "SeenEvents.h"

#include "AICoreJson.h"
#include "GameReference.h"
#include "PlayerView.h"

#include "../../lib/CCreatureHandler.h"
#include "../../lib/battle/CPlayerBattleCallback.h"
#include "../../lib/battle/IBattleState.h"
#include "../../lib/callback/CCallback.h"
#include "../../lib/gameState/InfoAboutArmy.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/networkPacks/Component.h"
#include "../../lib/networkPacks/PacksForClient.h"
#include "../../lib/networkPacks/PacksForClientBattle.h"
#include "../../lib/texts/MetaString.h"

namespace AICore
{
namespace
{
std::string colourName(PlayerColor player)
{
	return player.isValidPlayer() ? player.toString() : "neutral";
}

JsonNode losses(const std::map<CreatureID, si32> & casualties)
{
	JsonNode result;
	result.Vector();
	for(const auto & [creature, count] : casualties)
	{
		if(count <= 0)
			continue;
		JsonNode entry;
		entry["creature"].String() = creature.toCreature()->getJsonKey();
		entry["count"].Integer() = count;
		result.Vector().push_back(entry);
	}
	return result;
}
}

SeenEvents::SeenEvents(CCallback & cc, const PlayerView & view)
	: cc(cc)
	, view(view)
{
}

void SeenEvents::add(JsonNode event)
{
	if(events.size() >= MAX_EVENTS)
	{
		++dropped;
		return;
	}
	events.push_back(std::move(event));
}

void SeenEvents::remember(const CGHeroInstance & hero)
{
	// The callback may return a hero whose other tiles are visible; the hero window needs its entrance tile
	if(!cc.isVisible(hero.visitablePos()))
		return;
	JsonNode seen;
	view.describeOtherArmy(&hero, seen, cc.getHeroesInfo());
	KnownHero & known = knownHeroes[hero.id];
	known.name = seen["name"].String();
	known.owner = hero.getOwner();
	known.strength = seen["strength"].isNumber() ? seen["strength"].Integer() : -1;
	known.offset = hero.pos - hero.visitablePos();
}

void SeenEvents::rememberHeroes(const JsonNode & objects)
{
	const PlayerColor me = *cc.getPlayerID();
	std::lock_guard lock(mutex);
	for(const auto & object : objects.Vector())
	{
		if(object["type"].String() != "hero")
			continue;
		const auto * hero = dynamic_cast<const CGHeroInstance *>(cc.tryGetObj(ObjectInstanceID(static_cast<int32_t>(object["id"].Integer()))));
		if(hero && cc.getPlayerRelations(me, hero->getOwner()) == PlayerRelations::ENEMIES)
			remember(*hero);
	}
}

void SeenEvents::heroMoved(const TryMoveHero & move)
{
	if(move.result == TryMoveHero::FAILED || move.result == TryMoveHero::BLOCKING_VISIT || move.start == move.end)
		return;
	const PlayerColor me = *cc.getPlayerID();
	std::lock_guard lock(mutex);

	// The hero object is readable only while the player sees it; a hero walking into the fog is known from earlier sightings
	const auto * hero = dynamic_cast<const CGHeroInstance *>(cc.tryGetObj(move.id));
	if(hero && cc.getPlayerRelations(me, hero->getOwner()) != PlayerRelations::ENEMIES)
		return;
	if(hero)
		remember(*hero);
	const auto known = knownHeroes.find(move.id);
	if(known == knownHeroes.end() || cc.getPlayerRelations(me, known->second.owner) != PlayerRelations::ENEMIES)
		return;

	const int3 from = move.start - known->second.offset;
	const int3 to = move.end - known->second.offset;
	const bool fromSeen = cc.isVisible(from);
	const bool toSeen = hero != nullptr && cc.isVisible(to);
	if(!fromSeen && !toSeen)
		return;

	auto index = movedHeroes.find(move.id);
	if(index == movedHeroes.end())
	{
		JsonNode event;
		event["type"].String() = "hero_moved";
		event["id"].Integer() = move.id.getNum();
		event["player"].String() = colourName(known->second.owner);
		event["hero"].String() = known->second.name;
		event["from"] = tileToJson(fromSeen ? from : to);
		event["from_fog"].Bool() = !fromSeen;
		event["to"] = tileToJson(fromSeen ? from : to);
		if(events.size() >= MAX_EVENTS)
		{
			++dropped;
			return;
		}
		index = movedHeroes.emplace(move.id, events.size()).first;
		events.push_back(event);
	}
	JsonNode & event = events.at(index->second);
	if(toSeen)
		event["to"] = tileToJson(to);
	event["into_fog"].Bool() = !toSeen;
	if(known->second.strength >= 0)
		event["strength"].Integer() = known->second.strength;
}

void SeenEvents::ownerChanging(const SetObjectProperty & property)
{
	if(property.what != ObjProperty::OWNER)
		return;
	const PlayerColor me = *cc.getPlayerID();
	const auto * object = cc.tryGetObj(property.id);
	const auto newOwner = property.identifier.as<PlayerColor>();
	if(!object || object->getOwner() != me || newOwner == me)
		return;

	JsonNode event;
	event["type"].String() = "owner_changed";
	event["id"].Integer() = object->id.getNum();
	event["object"].String() = object->getObjectName().toString(&view.texts());
	event["object_type"].String() = object->getTypeName();
	event["object_subtype"].String() = object->getSubtypeName();
	event["pos"] = tileToJson(object->visitablePos());
	// The new flag shows only where the player sees the object
	if(cc.isVisible(object->visitablePos()))
		event["owner"].String() = colourName(newOwner);
	std::lock_guard lock(mutex);
	add(event);
}

void SeenEvents::battleEnded(const CPlayerBattleCallback & battle, const BattleResult & result)
{
	const BattleSide mine = battle.battleGetMySide();
	const BattleSide other = CBattleInfoEssentials::otherSide(mine);

	JsonNode event;
	event["type"].String() = "battle";
	event["pos"] = tileToJson(battle.getBattle()->getLocation());
	if(const auto * hero = battle.battleGetMyHero())
	{
		event["hero"].String() = view.texts().translate(hero->getNameTextID());
		event["hero_id"].Integer() = hero->id.getNum();
	}
	if(const auto * town = battle.battleGetDefendedTown())
	{
		event["town"].String() = town->getObjectName().toString(&view.texts());
		event["town_id"].Integer() = town->id.getNum();
	}
	event["enemy_player"].String() = colourName(battle.sideToPlayer(other));
	if(battle.battleHasHero(other))
		event["enemy_hero"].String() = battle.battleGetEnemyHero().name.toString(&view.texts());

	std::string outcome = "draw";
	if(result.winner == mine)
		outcome = result.result == EBattleResult::ESCAPE ? "enemy_retreated" : result.result == EBattleResult::SURRENDER ? "enemy_surrendered" : "won";
	else if(result.winner == other)
		outcome = result.result == EBattleResult::ESCAPE ? "retreated" : result.result == EBattleResult::SURRENDER ? "surrendered" : "lost";
	event["outcome"].String() = outcome;
	event["losses"] = losses(result.casualties[mine]);
	event["enemy_losses"] = losses(result.casualties[other]);
	if(result.winner == mine && battle.battleGetMyHero() && result.exp[mine] > 0)
		event["experience"].Integer() = result.exp[mine];

	std::lock_guard lock(mutex);
	add(event);
}

void SeenEvents::message(const std::string & text, const std::vector<Component> & components)
{
	const std::string plain = GameReference::truncateText(GameReference::plainText(text), MAX_MESSAGE_CHARS);
	if(plain.empty() && components.empty())
		return;

	JsonNode event;
	event["type"].String() = "message";
	event["text"].String() = plain;
	event["game_text"].String() = GameReference::gameEventText(text);
	event["components"].Vector();
	for(const auto & component : components)
		event["components"].Vector().emplace_back(componentLabel(component));
	std::lock_guard lock(mutex);
	add(event);
}

void SeenEvents::playerLeft(PlayerColor player, bool victory)
{
	JsonNode event;
	event["type"].String() = "player_left";
	event["player"].String() = colourName(player);
	event["victory"].Bool() = victory;
	std::lock_guard lock(mutex);
	add(event);
}

JsonNode SeenEvents::collect() const
{
	JsonNode result;
	result.Vector() = events;
	if(dropped > 0)
	{
		JsonNode event;
		event["type"].String() = "dropped";
		event["count"].Integer() = static_cast<int64_t>(dropped);
		result.Vector().push_back(event);
	}
	return result;
}

JsonNode SeenEvents::take()
{
	std::lock_guard lock(mutex);
	JsonNode result = collect();
	events.clear();
	movedHeroes.clear();
	dropped = 0;
	return result;
}

JsonNode SeenEvents::pending() const
{
	std::lock_guard lock(mutex);
	return collect();
}
}
