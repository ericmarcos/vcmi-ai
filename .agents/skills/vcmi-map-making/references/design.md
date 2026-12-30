# What makes a good map

## Land

- **No mirror images.** Players see a mirrored or rotated land at once and dislike it. Keep the chances equal and the land different: other terrains, shapes, creatures and mine types per player.
- **Do not put homes exactly in the corners** or areas on a grid. Turn the plan by 10 to 20 degrees and vary the sizes from .8 to 1.2.
- **Layers of danger.** Home (safe) → one or two wild areas and a heartland → shared ground → the prize. For M with four players: per player a home, two wilds and a heartland, one shared centre, and below ground a hall, a deep cave and a side cave around a shared pit.
- **One guarded way between two areas.** A second, forgotten opening makes a guard useless. `m.join` opens exactly one.
- **Neighbours.** Each player should border the same number of others, over similar distances.
- **Ways have cost.** Points per tile: grass, dirt, lava, subterranean 100; rough 125; sand, snow 150; swamp 175. Roads: dirt 75, gravel 65, cobblestone 50. Terrain that a faction calls home costs it less.
- A few lakes and patches of a second terrain break up flat colour. The program adds the patches.

## Content

Fill the land. The most common complaint is large ground with nothing on it, above and below. Aim for one thing per 25 to 35 open tiles, and vary the kinds: `kit.py objects` lists over a hundred.

| Where | What |
| --- | --- |
| Home | Sawmill and ore pit at 400 to 600 points, **without a guard**. Wood, ore and a little gold to pick up. A windmill or water wheel. One dwelling of level 1 or 2. Later in the week a guarded mine. |
| Wilds | Rare resource mines, a dwelling of level 2 or 3, a minor artifact, a small bank, a shrine, a place that raises a skill, chests. |
| Heartland | A dwelling of level 4 or 5, a strong artifact, a pile of 3,000 gold, stables, trading post, library, hill fort. |
| Underground | The big treasure: dragon utopia, Pandora's boxes, level 7 lairs, naga banks, a neutral town. An underground without a reason to go there is wasted. |
| Shared centre | The gold mine, Grail, arena, black market: what everybody wants, and one reason to meet. |

Weekly income (windmill, water wheel, mystical garden) and places to refresh (magic well, temple, fountain, stables) make a land feel alive. Give each kingdom some.

## Different factions

The same faction for all is the fairest and the dullest. With different ones:

- Give dwellings of the same level: `kit.py dwellings <faction>`.
- Make the starting armies equal in strength, not in number: sum the strengths of `kit.py creatures`.
- Choose heroes of the same kind: all might or all magic, and the same kind of speciality, for example all with a creature of level 1 to 3. Set `skills` and `primary` for all.
- Necromancy grows an army with every battle. A Necropolis gains more from many small guards than the others.
- Home terrain: a faction moves and fights better on its own. Give each its own at home, or none.
- Neutral rewards that only one alignment can use well, such as a dwelling of undead, are not equal.

## Guards

`strength` is the number the engine uses for armies. A starting army is about 3,000 to 4,000. With average play an army has about 6,000 to 10,000 on day 7, 12,000 to 16,000 on day 14, 25,000 to 30,000 on day 21 and 45,000 on day 28 on a rich M map; a small poor map stays far lower, so read the numbers of `play.py`.

| Guard of | Strength |
| --- | --- |
| Way out of the home | 1,200 to 2,200 |
| Rare mine, small dwelling, minor artifact | 2,200 to 3,000 |
| Gold mine near home | 3,700 |
| Way to a neighbour | 6,000 |
| Hill fort | 7,000 |
| Strong artifact | 8,000 |
| Library of Enlightenment | 10,000 |
| Way to the shared centre | 12,000 to 17,500 |
| Box or lair of level 7 | 14,000 to 20,000 |
| Shared gold mine, final prize | 30,000 and more |
| Garrison of a neutral town that wins the game | 50,000 to 60,000: the built-in AI took one in week 4 at the earliest |

- **Permanent gains need a guard:** library, hill fort, arena, schools, boxes, artifacts. A place without one is fine behind a strong pass; `check.py` lists such places.
- **A dwelling has no guard of its own.** Creature banks and the dragon utopia do. `check.py` prints the own army of shared places.
- **The back door.** Boxes, artifacts, resources and chests are taken from the tile beside them, and only a monster that touches *that* tile stops the hero. A guard beside the prize leaves the far side open. The program closes the far side with trees and rocks, and `check.py` tests every side. For buildings a guard on the tile below the entrance is enough.
- A guard of one place must not stand on the way to another, such as the gate of a neutral town.
- Guards the program places are hostile and never flee.

## What the game rolls when you do not say

Each of these made equal players unequal in earlier maps:

- The second dwelling of a starting town: list `dwellingLvl1` and `dwellingLvl2` in `buildings`.
- Spells of the mage guild: `spells`. The same list for all.
- The starting army: `stacks`.
- Chests: `chest(n)`. Banks: `bank(n)`. Shrines: `shrine(spell)`. Fix them for contested or early things at least.
- The hero: pick heroes with specialities of equal worth. The starting bonus of a new game is also random; `play.py` turns it off when the build can.

## Special goals

- A goal that ends the game at once decides the map. Ask how early it can be reached and how the others can see or stop it.
- Say in the map's description what players may know. Text about goals states rules, not advice on how to win.
- Prove each goal in a copy of the design where it comes true on day 1. [format.md](format.md) shows how.
