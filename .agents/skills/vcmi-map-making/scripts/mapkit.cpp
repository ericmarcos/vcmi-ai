/*
 * mapkit.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */

// Works on map files with the engine's own code: lists object templates, fits terrain edges, starts a game on a map and draws it
#include "StdInc.h"
#include "client/CPlayerInterface.h"
#include "client/CServerHandler.h"
#include "client/Client.h"
#include "client/GameEngine.h"
#include "client/GameInstance.h"
#include "client/Translator.h"
#include "client/gui/CursorHandler.h"
#include "client/mapView/MapRenderer.h"
#include "client/mapView/MapRendererContext.h"
#include "client/mapView/MapRendererContextState.h"
#include "client/mapView/mapHandler.h"
#include "client/windows/CMessage.h"
#include "lib/CConfigHandler.h"
#include "lib/CConsoleHandler.h"
#include "lib/CCreatureHandler.h"
#include "lib/CPlayerState.h"
#include "lib/CRandomGenerator.h"
#include "lib/GameLibrary.h"
#include "lib/RiverHandler.h"
#include "lib/RoadHandler.h"
#include "lib/StartInfo.h"
#include "lib/TerrainHandler.h"
#include "lib/callback/CCallback.h"
#include "lib/callback/EditorCallback.h"
#include "lib/callback/GameRandomizer.h"
#include "lib/entities/artifact/CArtifact.h"
#include "lib/filesystem/Filesystem.h"
#include "lib/gameState/CGameState.h"
#include "lib/json/JsonNode.h"
#include "lib/logging/CBasicLogConfigurator.h"
#include "lib/mapObjectConstructors/AObjectTypeHandler.h"
#include "lib/mapObjectConstructors/CObjectClassesHandler.h"
#include "lib/mapObjects/CGHeroInstance.h"
#include "lib/mapObjects/CGTownInstance.h"
#include "lib/mapObjects/CRewardableObject.h"
#include "lib/mapObjects/ObjectTemplate.h"
#include "lib/mapObjects/army/CStackInstance.h"
#include "lib/mapping/CMap.h"
#include "lib/mapping/CMapEditManager.h"
#include "lib/mapping/CMapService.h"
#include "lib/modding/ModManager.h"
#include "lib/modding/ModSnapshot.h"
#include "lib/networkPacks/PacksForClient.h"
#include "lib/spells/CSpell.h"
#include "render/Canvas.h"
#include "render/Graphics.h"
#include "render/IRenderHandler.h"
#include <SDL.h>
using namespace std;

struct Whole : MapRendererAdventureContext
{
	using MapRendererAdventureContext::MapRendererAdventureContext;
	bool showSpellRange(const int3 &) const override { return false; }
	bool isActiveHero(const CGObjectInstance *) const override { return false; }
	const CGPath * currentPath() const override { return nullptr; }
	bool isVisible(const int3 & tile) const override { return isInMap(tile); }
};

vector<uint8_t> readFile(const string & path)
{
	ifstream f(path, ios::binary);
	if(!f)
		throw runtime_error("Cannot read " + path);
	return vector<uint8_t>(istreambuf_iterator<char>(f), {});
}

/// Serves one map from a path outside the game's data folders
struct FileMaps : CMapService
{
	string path;
	unique_ptr<CMap> loadMap(const ResourcePath &, IGameInfoCallback * cb) const override
	{
		auto data = readFile(path);
		return CMapService::loadMap(data.data(), data.size(), "handmade", "core", "UTF-8", cb);
	}
};

void catalog(const string & file)
{
	JsonNode out;
	for(auto id : LIBRARY->objtypeh->knownObjects())
		for(auto sub : LIBRARY->objtypeh->knownSubObjects(id))
		{
			auto & handler = LIBRARY->objtypeh->getHandlerFor(id, sub);
			for(auto & t : handler.getTemplates())
			{
				JsonNode n;
				n["type"].String() = LIBRARY->objtypeh->getJsonKey(id);
				n["subtype"].String() = handler.getSubTypeName();
				t->writeJson(n["template"], true);
				for(int i = 0; i < 10; i++)
					if(t->canBePlacedAt(TerrainId(i)))
					{
						JsonNode terrain;
						terrain.String() = TerrainId(i).toEntity(LIBRARY)->shortIdentifier;
						n["on"].Vector().push_back(terrain);
					}
				out.Vector().push_back(n);
			}
		}
	ofstream(file) << out.toCompactString();
}

/// Writes the strength and level of one creature of each kind
void values(const string & file)
{
	JsonNode out;
	for(auto & creature : LIBRARY->creh->objects)
		if(creature)
		{
			auto & n = out[creature->getJsonKey()];
			n["value"].Integer() = creature->getAIValue();
			n["level"].Integer() = creature->getLevel();
			n["special"].Bool() = creature->special;
		}
	ofstream(file) << out.toCompactString();
}

/// Replaces the plain tiles of a drafted map with edges, roads and rivers that fit together
void fit(const string & from, const string & to, int seed)
{
	auto cb = make_unique<EditorCallback>(nullptr);
	auto data = readFile(from);
	auto map = CMapService().loadMap(data.data(), data.size(), "handmade", "core", "UTF-8", cb.get());
	cb->setMap(map.get());
	CRandomGenerator rand(seed);
	auto edit = map->getEditManager();
	std::map<TerrainId, vector<int3>> ground;
	std::map<RoadId, vector<int3>> roads;
	std::map<RiverId, vector<int3>> rivers;
	std::map<int3, TerrainId> wanted;
	for(int z = 0; z < map->levels(); z++)
		for(int y = 0; y < map->height; y++)
			for(int x = 0; x < map->width; x++)
			{
				int3 p(x, y, z);
				auto & t = map->getTile(p);
				ground[t.terrainType].push_back(p);
				wanted[p] = t.terrainType;
				if(t.hasRoad())
					roads[t.roadType].push_back(p);
				if(t.hasRiver())
					rivers[t.riverType].push_back(p);
				t.roadType = Road::NO_ROAD;
				t.riverType = River::NO_RIVER;
			}
	auto select = [&](const vector<int3> & tiles)
	{
		edit->getTerrainSelection().clearSelection();
		for(auto & p : tiles)
			edit->getTerrainSelection().select(p);
	};
	for(auto & [type, tiles] : ground)
	{
		select(tiles);
		edit->drawTerrain(type, 12, &rand);
	}
	for(auto & [type, tiles] : rivers)
	{
		select(tiles);
		edit->drawRiver(type, &rand);
	}
	for(auto & [type, tiles] : roads)
	{
		select(tiles);
		edit->drawRoad(type, &rand);
	}
	for(auto & [p, type] : wanted)
		if(map->getTile(p).terrainType != type)
			cerr << "CHANGED " << p.x << " " << p.y << " " << p.z << " " << map->getTile(p).getTerrain()->shortIdentifier << endl;
	CMapService().saveMap(map, to);
}

/// A new game on a map file
struct Game
{
	FileMaps service;
	StartInfo info;
	shared_ptr<CGameState> gs;
	Game(const string & file, int seed)
	{
		service.path = file;
		auto data = readFile(file);
		auto header = service.loadMapHeader(data.data(), data.size(), "handmade", "core", "UTF-8");
		info.mode = EStartMode::NEW_GAME;
		info.mapname = "Maps/handmade";
		info.difficulty = 1;
		for(int i = 0; i < PlayerColor::PLAYER_LIMIT_I; i++)
		{
			if(!header->players[i].canAnyonePlay())
				continue;
			PlayerSettings p;
			p.color = PlayerColor(i);
			p.name = "Player";
			p.castle = header->players[i].defaultCastle();
			p.hero = header->players[i].defaultHero();
			info.playerInfos[p.color] = p;
		}
		gs = make_shared<CGameState>();
		GameRandomizer random(*gs);
		random.setSeed(seed);
		gs->preInit(LIBRARY);
		Load::ProgressAccumulator progress;
		gs->init(&service, &info, random, progress, false);
	}
};

/// Starts the map as a new game, then writes what the engine sees and a picture of each level
void draw(const string & file, const string & folder, int seed, unique_ptr<GameLibrary> & lib, unique_ptr<ModManager> & mods)
{
	{
		Settings v = settings.write["video"];
		v["targetfps"].Integer() = 60;
		v["vsync"].Bool() = false;
		v["upscalingFilter"].String() = "none";
	}
	ENGINE = make_unique<GameEngine>();
	GAME = make_unique<GameInstance>(std::move(mods));
	ENGINE->setEngineUser(GAME.get());
	lib->initializeLibrary();
	setGameLibrary(std::move(lib));
	ENGINE->initAudio();
	graphics = new Graphics();
	ENGINE->renderHandler().onLibraryLoadingFinished(LIBRARY);
	CMessage::init();
	ENGINE->cursor().init();

	Game game(file, seed);
	auto & gs = game.gs;
	auto & map = gs->getMap();
	TranslatorOverlay texts(map.texts);
	JsonNode out;
	for(int z = 0; z < map.levels(); z++)
	{
		JsonNode level;
		for(int y = 0; y < map.height; y++)
		{
			JsonNode row;
			for(int x = 0; x < map.width; x++)
			{
				auto & t = map.getTile(int3(x, y, z));
				// X cannot be entered, V holds something to visit, ~ is water
				row.String() += t.visitable() ? 'V' : t.blocked() || !t.getTerrain()->isPassable() ? 'X' : t.isWater() ? '~' : '.';
			}
			level.Vector().push_back(row);
		}
		out["grid"].Vector().push_back(level);
	}
	for(const auto & object : map.getObjects())
	{
		if(!object || !object->isVisitable())
			continue;
		JsonNode o;
		auto pos = object->visitablePos();
		o["what"].String() = object->getObjectName().toString(&GAME->translator());
		o["type"].String() = object->getTypeName();
		o["subtype"].String() = object->getSubtypeName();
		o["name"].String() = object->instanceName;
		o["owner"].Integer() = object->getOwner().getNum();
		o["blocks"].Bool() = object->isBlockedVisitable();
		o["x"].Integer() = pos.x;
		o["y"].Integer() = pos.y;
		o["z"].Integer() = pos.z;
		if(auto army = dynamic_cast<const CArmedInstance *>(object))
			o["strength"].Integer() = army->CCreatureSet::getArmyStrength();
		// What a visitor cannot see from outside, to compare both sides
		auto & inside = o["inside"].String();
		if(auto town = dynamic_cast<const CGTownInstance *>(object))
			for(int i = 0; i < town->spells.size(); i++)
				for(int k = 0; k < town->spells[i].size() && k < town->spellsAtLevel(i + 1, false); k++)
					inside += town->spells[i][k].toSpell()->getJsonKey() + " ";
		if(auto prize = dynamic_cast<const CRewardableObject *>(object))
			for(auto & r : prize->configuration.info)
			{
				inside += to_string(r.reward.resources[EGameResID::GOLD]) + "g" + to_string(r.reward.heroExperience) + "xp ";
				for(auto & c : r.reward.creatures)
					inside += "+" + to_string(c.getCount()) + " " + c.getType()->getJsonKey() + " ";
				for(auto & a : r.reward.grantedArtifacts)
					inside += "+" + a.toArtifact()->getJsonKey() + " ";
				if(r.reward.spells.size() == 1)
					inside += "+" + r.reward.spells.front().toSpell()->getJsonKey() + " ";
			}
		if(auto hero = dynamic_cast<const CGHeroInstance *>(object))
		{
			for(auto skill : {PrimarySkill::ATTACK, PrimarySkill::DEFENSE, PrimarySkill::SPELL_POWER, PrimarySkill::KNOWLEDGE})
				inside += to_string(hero->getPrimSkillLevel(skill)) + " ";
			for(auto & [skill, level] : hero->secSkills)
				inside += to_string(skill.getNum()) + ":" + to_string(level) + " ";
		}
		if(auto army = dynamic_cast<const CArmedInstance *>(object))
			for(auto & [slot, stack] : army->Slots())
				inside += to_string(stack->getCount()) + " " + stack->getCreature()->getJsonKey() + " ";
		out["objects"].Vector().push_back(o);
	}
	ofstream(folder + "/engine.json") << out.toCompactString();

	auto & cl = GAME->server().client;
	cl = make_unique<CClient>();
	ClientSession sess;
	sess.gamestate = gs;
	cl->swapSession(std::move(sess));
	cl->observerMode = true;
	GAME->swapMapInstance(make_unique<CMapHandler>(&map));
	cl->installObserverInterface(PlayerColor(0));
	MapRendererContextState context;
	Whole whole(context);
	MapRenderer renderer;
	renderer.prepareFrame(whole);
	auto * surface = SDL_CreateRGBSurfaceWithFormat(0, map.width * 32, map.height * 32, 32, SDL_PIXELFORMAT_BGRA32);
	auto canvas = Canvas::createFromSurface(surface, CanvasScalingPolicy::IGNORE);
	for(int z = 0; z < map.levels(); z++)
	{
		for(int y = 0; y < map.height; y++)
			for(int x = 0; x < map.width; x++)
			{
				Canvas tile(canvas, Rect(x * 32, y * 32, 32, 32));
				renderer.renderTile(whole, tile, int3(x, y, z), false);
			}
		ofstream picture(folder + "/level" + to_string(z), ios::binary);
		for(int y = 0; y < surface->h; y++)
			picture.write(static_cast<char *>(surface->pixels) + y * surface->pitch, surface->w * 4);
	}
}

int main(int argc, char ** argv)
{
	string mode = argv[1];
	CConsoleHandler console;
	CBasicLogConfigurator log(string(argv[2]) + "/engine.log", &console);
	log.configureDefault();
	initializeBaseFilesystem(false);
	auto lib = make_unique<GameLibrary>();
	auto mods = make_unique<ModManager>();
	lib->initializeFilesystem(mods->createSnapshot());
	if(mode == "draw")
		draw(argv[3], argv[4], argc > 5 ? stoi(argv[5]) : 1, lib, mods);
	else
	{
		lib->initializeLibrary();
		setGameLibrary(std::move(lib));
		if(mode == "catalog")
			catalog(argv[3]);
		else if(mode == "values")
			values(argv[3]);
		else
			fit(argv[3], argv[4], 7);
	}
	cerr << "DONE" << endl;
	_Exit(0);
}
void handleFatalError(const string & s, bool)
{
	cerr << "Fatal " << s << endl;
	_Exit(3);
}
