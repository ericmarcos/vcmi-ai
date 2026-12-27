/*
 * CoreAdventureAI.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "ServerStatus.h"

#include "../../lib/callback/CAdventureAI.h"
#include "../../lib/json/JsonNode.h"

class AsyncRunner;
class CCallback;
class PathfinderCache;

namespace AICore
{
class ActionExecutor;
class PlayerView;
class SeenEvents;
struct RouteStep;

/// Adventure AI that sees the game through PlayerView, acts through ActionExecutor and waits for
/// the server with ServerStatus. Front ends only decide: ExternalAI asks a process over a socket,
/// ModelAI asks AI models. All decisions use the protocol v2 JSON messages (see AI/python/README.md):
///   state -> action, question -> answer, battle -> battle action; notifications: battle_end, game_over.
/// Every "state" carries "options", the adventure-map actions the server would accept now.
class DLL_EXPORT CoreAdventureAI : public CAdventureAI
{
	std::unique_ptr<AsyncRunner> asyncTasks;
	std::unique_ptr<PathfinderCache> pathfinderCache;
	std::unique_ptr<PlayerView> view;
	std::unique_ptr<ActionExecutor> executor;
	std::unique_ptr<SeenEvents> seen;
	ObjectInstanceID visitingHero; ///< our hero visiting an object now, for the dialogs of the visit; network thread only
	ObjectInstanceID visitedObject; ///< the object visitingHero visits; network thread only
	JsonNode lastBattleResult;
	JsonNode spellView;

	void answerAsync(QuestionID questionID, int selection);
	/// Asks the front end (or uses the default) and answers the question. `question` must hold
	/// "kind" and "choices" ([{value, label}]); the reply's "value" must be one of the choices.
	void askQuestion(QuestionID questionID, JsonNode question, int defaultValue, std::function<void(const JsonNode &)> beforeAnswer = {});

	void playTurn();
	void finishTurn();
	void playBattleTurn(const BattleID & battleID, const CStack * stack);
	void stopTasks();

protected:
	std::shared_ptr<CCallback> cc;
	ServerStatus status;

	/// The game's fixed facts (PlayerView::describeGame); call from onGameStart or with the game-state lock held
	JsonNode describeGame(bool includeMapText = true) const;
	/// What the player sees of an explored tile (PlayerView::describeTile); call with the game-state lock held
	JsonNode describeTile(const int3 & tile) const;
	/// The battles of a route the player can foresee (PlayerView::routeBattles); call with the game-state lock held
	JsonNode routeBattles(const std::vector<RouteStep> & route) const;
	/// The Thieves' Guild rankings our taverns show (PlayerView::describeThievesGuild); call with the game-state lock held
	JsonNode describeThievesGuild() const;
	/// What the player saw happen since the last call (SeenEvents::take); every later "state" holds only newer events
	JsonNode takeSeenEvents();
	/// The events the next take returns, without taking them
	JsonNode pendingSeenEvents() const;
	/// Minimap cells of every later "state" (map format 1 default: 24)
	void setMinimapCells(int cells);
	/// Runs a request on a task thread: callbacks on the network thread must not wait for answers to their own requests
	void runRequestAsync(std::function<void()> request);

	/// Name used in logs and thread names, e.g. "ExternalAI"
	virtual std::string aiName() const = 0;

	/// Called once the callback is set, before the first turn (connect, load configuration, ...)
	virtual void onGameStart() {}
	/// Picks the next adventure-map action for a "state" message. Called on a worker thread with the
	/// game-state lock released. Returning a null node ends the turn ("no controller").
	virtual JsonNode chooseAction(const JsonNode & state) = 0;
	/// Called when a turn starts and after it ended (endTurn sent or turn aborted)
	virtual void onTurnStarted() {}
	virtual void onTurnFinished() {}
	/// Called right before the turn is ended, with the game-state lock held and the server idle
	/// (e.g. to store the AI's memory in the save with cc->saveLocalState)
	virtual void onTurnEnding() {}

	/// Whether dialogs go to answerQuestion; otherwise default answers are used
	virtual bool controlsDialogs() const = 0;
	/// Answers a "question" message ({"value": ...}). Worker thread, game-state lock released.
	virtual JsonNode answerQuestion(const JsonNode & question) { return {}; }

	/// Whether battles go to chooseBattleAction; otherwise the battle AI plays them
	virtual bool controlsBattles() const = 0;
	/// Picks an action for a "battle" message; {"type": "auto"} lets the battle AI play the unit turn.
	virtual JsonNode chooseBattleAction(const JsonNode & battle) { return {}; }

	/// Notifications without reply: battle_end (only when controlsBattles), game_over
	virtual void notify(const JsonNode & message) {}
	/// After every battle of this player, whoever fought it: {"won", "battle_id", "day", "enemy" (hero
	/// name or "neutral"), "tile"}. Called on the network thread; keep it short.
	virtual void onBattleResult(const JsonNode & summary) {}
	/// Unblocks anything the front end is waiting on (sockets, HTTP calls); called by finish()
	virtual void interrupt() {}

	ActionExecutor & actions();
	PathfinderCache & paths();

public:
	CoreAdventureAI();
	~CoreAdventureAI() override;

	std::string getBattleAIName() const override;

	void initGameInterface(std::shared_ptr<Environment> env, std::shared_ptr<CCallback> callback) override;
	void yourTurn(QuestionID questionID) override;
	void finish() override;

	void activeStack(const BattleID & battleID, const CStack * stack) override;

	void heroGotLevel(const CGHeroInstance * hero, PrimarySkill pskill, const std::vector<SecondarySkill> & skills, bool moreLevelsFollow, QuestionID questionID) override;
	void commanderGotLevel(const CCommanderInstance * commander, std::vector<ui32> skills, bool moreLevelsFollow, QuestionID questionID) override;
	void showInfoDialog(EInfoWindowMode type, const std::string & text, const std::vector<Component> & components, int soundID) override;
	void showBlockingDialog(const std::string & text, const std::vector<Component> & components, QuestionID questionID, const int soundID, bool selection, bool cancel, bool safeToAutoaccept) override;
	void showTeleportDialog(const CGHeroInstance * hero, TeleportChannelID channel, TTeleportExitsList exits, bool impassable, QuestionID questionID) override;
	void showGarrisonDialog(const CArmedInstance * up, const CGHeroInstance * down, QuestionID questionID, const MetaString & customTitle) override;
	void showWorldViewEx(const std::vector<ObjectPosInfo> & objects, bool showTerrain) override;
	void showMapObjectSelectDialog(QuestionID questionID, const Component & icon, const MetaString & title, const MetaString & description, const std::vector<ObjectInstanceID> & objects) override;
	void showRecruitmentDialog(const CGDwelling * dwelling, const CArmedInstance * dst, int level, QuestionID questionID) override;
	void showMarketWindow(const IMarket * market, const CGHeroInstance * visitor, QuestionID questionID) override;
	void showUniversityWindow(const IMarket * market, const CGHeroInstance * visitor, QuestionID questionID) override;
	void showTavernWindow(const CGObjectInstance * object, const CGHeroInstance * visitor, QuestionID questionID) override;
	void heroExchangeStarted(ObjectInstanceID hero1, ObjectInstanceID hero2, QuestionID questionID) override;
	std::optional<BattleAction> makeSurrenderRetreatDecision(const BattleID & battleID, const BattleStateInfoForRetreat & battleState) override;

	void requestSent(const CPackForServer * pack, int requestID) override;
	void requestRealized(PackageApplied * pa) override;
	void playerBlocked(int reason, bool start) override;
	void heroVisit(const CGHeroInstance * visitor, const CGObjectInstance * visitedObj, bool start) override;
	void heroMoved(const TryMoveHero & details, bool verbose) override;
	void beforeObjectPropertyChanged(const SetObjectProperty * sop) override;
	void battleStart(const BattleID & battleID, const CCreatureSet * army1, const CCreatureSet * army2, int3 tile, const CGHeroInstance * hero1, const CGHeroInstance * hero2, BattleSide side, bool replayAllowed) override;
	void battleEnd(const BattleID & battleID, const BattleResult * br, QuestionID questionID) override;
	void battleEnded() override;
	void gameOver(PlayerColor player, const EVictoryLossCheckResult & victoryLossCheckResult) override;
};
}
