# The .vmap file

Read this for something `craft.py` has no call for. A `.vmap` is a zip archive:

- `header.json`: name, description, players, ways to win and lose.
- `english.json`: texts of the map. The `name` of a town is a key into it; `craft.py` writes both.
- `surface_terrain.json`, `underground_terrain.json`: rows of tile codes, `m[y][x]`.
- `objects.json`: a list of objects.

The reader is `lib/mapping/MapFormatJson.cpp`. `craft.py` writes a draft with plain tiles, and the engine then draws the terrain edges and saves the final file.

## Tiles

- Code: terrain, picture number, then the road: `gr0_`, `gr0_pd0_`.
- Terrains: `dt` dirt, `sa` sand, `gr` grass, `sn` snow, `sw` swamp, `rg` rough, `sb` subterranean, `lv` lava, `wt` water, `rc` rock.
- Roads: `pd` dirt, `pg` gravel, `pc` cobblestone. They join along rows and columns only.
- Each tile needs a 2x2 block of its own terrain, or the engine changes it to fit the edges. `craft.py` lays the map out again until nothing changes.

## Objects

- `type`, `subtype`, `instanceName`, `x`, `y`, `l` (level), `template`, `options`.
- `x`, `y` is the bottom right tile of the picture, not the entrance.
- `template.mask`: rows of `V` drawn, `B` drawn and blocked, `H` blocked, `A` entrance, `T` entrance without a picture, `0` nothing. A building is entered from below or from the side, so the tile below the entrance must stay free.
- Take templates from the engine (`build/mapkit/catalog.json`). An object looks right only on the terrains its template lists. Kinds that end in `DUPLICATE` are other pictures of the same kind for other terrains; `craft.py` switches to them.

## Options

Pass them to `each` or `shared` as `options=dict(…)` or as named arguments.

- Any owner: `owner="red"`.
- `monster`: `amount`, `character="hostile"`, `neverFlees=True`.
- `resource`: `amount`.
- `town`: `hasFort`, `name`, `buildings=dict(allOf=[…])`, `obligatorySpells=["core:haste"]`, `army=army(…)`. A neutral town with an army guards itself.
- `pandoraBox`: `experience`, `artifacts=["core:titansGladius"]`, `creatures=[dict(type="core:goldDragon", amount=2)]`, `resources`, `spells`.
- Chests, banks, shrines and other places in `config/objects/rewardable*.json`, `creatureBanks.json`, `shrine.json`: `rewardable=dict(preset={…})` fixes a variable of the place. `{"dice@map": n}` picks the row of its table, `{"spell@gainedSpell": "core:haste"}` the spell. See [docs/modders/Map_Objects/Rewardable.md](../../../../docs/modders/Map_Objects/Rewardable.md).
- Without `preset`, a bank can still differ a little: one of its five stacks may be upgraded.

## Ways to win and lose

`m.goals["name"]` adds an entry to `triggeredEvents`. The usual victory and defeat stay.

```text
m.goals["grail"] = dict(
    condition=["haveArtifact", dict(type="core:grail", value=-1)],
    description=text("a hero carries the Grail"), message=text("You have found the Grail."),
    effect=dict(type="victory", messageToSend=text("Another player has found the Grail.")))
```

- `text` comes from `craft`.
- Conditions: `haveArtifact`, `haveCreatures`, `haveResources` (`type="core:gold", value=75000`), `haveBuilding`, `control`, `controlCurrent`, `destroy`, `transport`, `daysPassed`, `daysWithoutTown`, `standardWin`, `isHuman`. `conditionNames` in `MapFormatJson.cpp` is the full list, `CGameState::checkForVictory` says what each means.
- **To win by capturing a place use `controlCurrent`.** `control` with a position is also true for a player who never held the place. It is meant for "do not lose this", and as a victory it would end the game at once. Without a position both mean every object of that type.
- `position=[x, y, level]` names one object by its `x`, `y` in the saved file. It is known only after placing, so set goals in `finished(m)`, from `m.objects`. [examples/fallen_city.py](../examples/fallen_city.py) does this.
- Combine with `["allOf", a, b]`, `["anyOf", a, b]`, `["noneOf", a]`.
- A goal counts for every player. A goal of one player needs a condition on who the player is; use it only if `conditionNames` has one.

### Prove a goal

Copy the design to a second file beside it, which makes the goal come true on day 1. This one puts red's hero with a huge army in front of the city of `fallen_city.py`:

```text
from craft import army, footprint
from fallen_city import *
import fallen_city
NAME = "Proof"


def finished(m):
    fallen_city.finished(m)
    x, y, z = m.middle[CITY]["at"]                 # the tile below the entrance
    hero = next(o for o in m.objects if o["type"] == "hero" and o["options"]["owner"] == "red")
    i, j = footprint(hero["template"]["mask"])[0]
    hero.update(x=x - i, y=y - j, l=z)
    hero["options"]["army"] = army(archangel=500)
```

Copy `.work/fallen_city/best.json` to `.work/proof/`, run `build` with `PYTHONPATH` set to the folder of the designs, then `play.py Proof.vmap 3 3`. All games must be won by red on day 1. Then clear `m.goals` at the end of `finished` and play again: nobody may win.

## The engine helper

`scripts/mapkit.cpp` links against the game's own objects. `catalog` and `values` list templates and creature strengths, `fit` draws terrain edges, `draw` starts a game on the map and writes what the engine sees to `.work/<design>/engine.json`: the grid (`.` free, `V` something to visit, `X` blocked, `~` water) and every object with position, strength and contents. Read that file for a question `check.py` does not answer. All runs use a home folder of their own and leave the player's settings and saves alone.
