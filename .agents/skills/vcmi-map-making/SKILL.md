---
name: vcmi-map-making
description: >
  Make a playable VCMI (Heroes III) map from a short design: irregular land,
  caves, towns, guards and treasure, with every player equally well off. Use
  when asked to create, design, change or check an adventure map (.vmap) with
  hand-picked content, instead of a random map from a template.
---

# VCMI Map Making

You write a design: which areas exist, what they border, and what stands in each. The scripts find the places, draw the land, and measure the result in the engine. Do not write tiles or coordinates of objects by hand: overlaps, blocked entrances and uneven distances are found by search, not by eye.

For a random map from a template, use `vcmieditor --generate` instead ([docs/modders/Map_Editor.md](../../../docs/modders/Map_Editor.md)).

## Setup

- The game must be built with Ninja in `build/` (`vcmiclient`), and the Heroes III data installed. `VCMI_BUILD` and `VCMI_DATA` point elsewhere.
- `play.py` needs the VCMI AI fork: original VCMI has no `--game-seed`, `--max-days` and `--results`.
- Tested on macOS only. The Linux paths are written but untested; Windows is not supported.
- Python 3.9 or later with two packages. From the root of the repository:

```sh
python3 -m venv build/mapkit/venv && build/mapkit/venv/bin/pip install numpy pillow
```

The commands below write `python` for `build/mapkit/venv/bin/python` and `$S` for `.agents/skills/vcmi-map-making/scripts`. The first one compiles a helper into `build/mapkit/`; nothing else in the game's build changes.

Put the design in a folder of its own outside the tracked files, for example `build/maps/<name>/`. Results and a `.work` folder appear next to it.

## Workflow

1. **Agree on the map.** Size (S 36, M 72, L 108, XL 144), underground or not, players, factions, theme, anything special such as goals. Ask only for what you cannot sensibly choose.
2. **Read [references/design.md](references/design.md)** before you decide on content. It has strengths, distances and the mistakes players notice.
3. **Copy the nearest example** and change it:
   - [examples/two_vales.py](examples/two_vales.py): S, two players, no caves.
   - [examples/fallen_city.py](examples/fallen_city.py): M, three players with different factions, caves, a city that wins the game.
   - [examples/four_crowns.py](examples/four_crowns.py): M, four players with the same faction, caves, prizes for all.
4. **Search:** `python $S/craft.py design.py search 45`. Repeat it: each run starts from the best map so far. Stop when nothing is missing, the gaps are in the range below and two runs gain little. The score itself only compares maps of one design.
5. **Build:** `python $S/craft.py design.py build` writes the `.vmap` and a picture of each level.
6. **Look at every picture.** Read the files it names. `craft.py design.py look <x> <y> <z>` cuts out a piece at full size.
7. **Check:** `python $S/check.py design.py` measures what the engine loaded. It must end with `OK`; also read the lines that are not problems.
8. **Play:** `python $S/play.py "Name.vmap" 18 21` lets the built-in AI play 18 games of 21 days and compares the seats. With different factions or a special goal, also play 40 games of 56 days in the background (`play.py "Name.vmap" 40 56 9 300`) and compare who wins. See "Is it fair?" below.
9. **Deliver.** Copy the `.vmap` to the `Maps` folder of the player's data only if they want it there. If a map with that name exists, keep a copy first. Say what you did not test.

After any change to the design, repeat from step 4. The search keeps its best result in `.work/<design>/best.json`; delete that file when the areas change a lot.

## The design file

A design has `NAME`, `SIZE`, `PLAYERS`, `DESCRIPTION` and `make(m)`. With a special goal it also has `VICTORY`, the line that the lobby shows, and `finished(m)`, which runs once when the map is built. `make` calls these in order:

| Call | What it does |
| --- | --- |
| `m.land(areas, lakes=[(x, y, r)])` | `areas`: name → `(x, y, relative size, terrain)`. `"red.home"` belongs to red and has red's town; a name without a player is shared ground. The program bends and roughens the borders. |
| `m.town(player, faction, hero class, hero, stacks=, skills=, primary=, buildings=, spells=)` | The town and hero of a player. Give all of them, or the game rolls some. |
| `m.join([(area, area, road, guard), …])` | The only ways between areas, one guarded tile each. The areas must border each other. `road`: `dirt`, `gravel`, `cobblestone` or `None`. |
| `m.caves({name: dict(under=area, at=, guard=, r=)})` | A cave below a gate in that surface area. `dict(x=, y=, r=, ground=)` is a cave without a gate. Follow it with `m.join([…], level=1)`. |
| `m.each(part, kind, sub, at=, guard=, options=, **options)` | One thing in `<player>.<part>` of every player, about equally far from each town. |
| `m.shared(name, area, kind, sub, guard=, …)` | One thing for the whole map, as evenly far from all towns as the area allows. |
| `m.grail(area)` | The Grail. Place obelisks too. |
| `m.goals[name] = {…}` | In `finished`, not in `make`: another way to win or lose. See [references/format.md](references/format.md). |

- `at=500`: movement points from the town. `at="+500"`: counted from where the area begins. Left out: the emptiest spot, for buildings that fill a gap.
- `guard=3000`: a strength; the creature is chosen and differs by player. `guard=(3000, "ogre", "medusa")` names them.
- `sub` and `options` can be a dict by player, for equal things that look different: `dict(red="gemPond", blue="crystalCavern")`.
- Fixed contents: `chest(0..2)`, `bank(n)`, `shrine("haste")`, `army(pikeman=24)` from `craft`.
- `python $S/kit.py objects [word]` lists every kind, its subtypes and the terrains it can stand on. `python $S/kit.py creatures` lists strengths, `kit.py dwellings [faction]` which building gives which creature, `kit.py heroes [faction]` skills and specialities.

The search prints why tries failed. Some failures are normal; act when nothing is found or when one reason stands out:

- *no place*, *no gap*, *does not fit*: give the area more size, ask for less there, use another terrain, or move it away from the edge.
- *no way between*: the areas do not border each other. Move them closer.
- *does not cross the border exactly once*: the way between two areas runs back and forth over a crooked border, or cuts through a third area. Give them a longer common border, or move the third one away.
- *a gate does not fit below*, *a gate is walled in*: the caves crowd each other. Make `r` smaller or move the surface areas apart.

## Is it fair?

Players accept different land, not different chances. Four measures, from `check.py` and `play.py`:

- **Distances.** The same thing is about equally far for everyone. On 72x72, an average gap of 200 to 280 points and 1,100 at most is a good result; on 36x36, under 80 and 250. A day is about 1,500 points.
- **Fights.** The strongest fight on the easiest way to each shared prize is the same for all.
- **Contents.** Banks, chests, shrines, spells and starting armies are fixed, not rolled.
- **Games.** Compare average army strength with the ± beside it. A difference below twice the ± is chance. If a seat looks weak, play 40 more games before you change anything.
- **Wins.** Equal armies do not mean equal wins. With different factions, or a goal that ends the game, count wins in long games. Of 40 games, 13 wins each is even for three players; 7 against 20 is not.

If a seat stays weak:

1. Exchange the factions of two seats in a copy of the design and play it again. If the weakness moves along, it is the faction; if it stays, it is the land.
2. Land: look in the output of `check.py` for what is far away for that seat, then search again.
3. Faction: change its starting army, hero or home dwelling by about 10%, and measure again. Never add something only one player gets without saying so to the user.
4. If two rounds do not settle it, report the numbers. Factions are not equal in the hands of the built-in AI, and a person plays them differently.

The built-in AI is a proxy. It does not chase special goals or judge how a map feels, so say that people or other players have not tried it.

## Before you call it done

- Every picture was looked at after the last build.
- `check.py` ends with `OK`, and its list of prizes without a guard holds only what you meant.
- No large empty ground, on either level.
- Nothing strong can be taken in the first week without a fight.
- All games of `play.py` finished.
