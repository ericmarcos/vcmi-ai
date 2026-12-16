# ASCII maps for model opponents

Status: proposal, not built. Follows the map discussion of 2026-12-16; see `PLAN-ai-opponents.md` for the model AI as a whole.

## Goal

Model opponents get the explored map as text, so they can plan routes past several places and see terrain, obstacles and guards between them. All models get the same text; no images. The summary keeps its object list with coordinates and travel days.

## Symbols

The symbols are those of heroes-bench-core (`heroes-engine/src/heroes/render.py`, `MAP_LEGEND`, and `world/map.py`, `OBJECT_CHARS`), so a model sees the same map in both engines. Additions are marked *new*.

Terrain:

- `.` grass, `:` dirt, `;` rough, `,` sand, `'` snow, `%` swamp, `~` water, `-` subterranean
- `!` lava *new*, `^` rock (impassable terrain, drawn as a mountain)
- `+` any other terrain, such as a mod's *new*; the legend names the terrains of the map in use
- `=` road (any road type), drawn over terrain

Obstacles (blocking objects without a visit): `#` trees of any kind, `^` every other obstacle (mountains, rocks, craters, lakes).

Objects (one character per tile; for objects that cover several tiles, the visitable tile):

- `T` town of any owner, `M` mine, `$` resource pile, `&` treasure chest, `*` artifact, `G` wandering monster
- `B` creature bank (Dragon Utopia and other banks included), `e` creature dwelling, `p` prison, `V` shipyard, `b` boat
- `Z` subterranean gate, `O` two-way monolith, `>` one-way monolith entrance, `<` one-way monolith exit, `@` whirlpool
- `F` campfire, `L` learning stone, `S` shrine, `W` windmill, `U` water wheel, `A` arena, `K` war camp (school of war, mercenary camp)
- `D` watchtower (redwood observatory, pillar of fire), `Y` tree of knowledge, `P` temple, `R` luck grove (fountain of fortune, faerie ring)
- `Q` rally flag, `J` flotsam, `X` sea chest, `m` mana spring (magic well), `s` stables, `l` lookout (eye of the magi), `a` spell altar (shrine of magic)
- `H` your hero, `E` another player's hero (heroes-bench lists `E` but never draws it; here it is drawn)
- `?` any other visitable object *new*; the summary lists it with its coordinates
- blank: unexplored

Priority on a tile, highest first: unexplored, `H`/`E`, object, obstacle, road, terrain. A hero standing in a town hides the `T`, as in heroes-bench. The legend goes in the system prompt once, so it is cached.

Unlike heroes-bench, every map shows column numbers above (one row per digit, as `render_map` builds them before heroes-bench's protocol strips them) and row numbers on the left. Coordinates are VCMI's, so they match the summary's object list.

## What each model gets

Chat models, in every summary:

- A window of radius 10 (21×21 tiles) around each hero and each town, on its own level. Windows that overlap merge into one when the merged box is at most 31×31; otherwise they stay separate.
- A minimap of the whole map, about 24 cells across: one cell per block of tiles (3×3 on a 72-tile map, 6×6 on a 144-tile map). A cell shows `H`, `E` or `T` if one is in the block, blank if the block is unexplored, otherwise the most common terrain or `~`. With an underground, the two levels sit side by side.
- A `view_map {x, y, z, radius}` tool for any other area, radius up to 15. It takes no action and is counted like `lookup`: a reply with only map views does not count against `maxRepliesPerDay`, and they share the daily lookup budget.
- A `route {hero, x, y}` tool: whether the hero can reach the tile through explored land, the movement points and days it takes, and the path as a list of turning points. heroes-bench models used `find_path` five times as often as `get_map`, so this is likely the more used of the two.

Decision models, in the decision state:

- The whole explored map, every level, as rows of text, when the map has at most `decisionMapMaxTiles` tiles (default 10,368: a 72×72 map with an underground). Larger maps get the chat models' windows and minimap.
- The map goes first in the state and changes little within a day, so prompt caching covers most of it.

## Size and cost

- A 21×21 window with labels is about 575 characters; the minimap about 650. Three windows and a minimap add roughly 1,000 tokens to a summary of about 4,400 (Astra: about $0.03 a call today).
- A whole 72×72 map is about 5,500 characters, roughly 2,000 to 4,000 tokens depending on the tokenizer, against about 2,200 tokens for a decision call today. Jev's cost goes from about $0.0001 to about $0.0003 a call.

## Where the code goes

- `AI/AICore/MapGrid.{h,cpp}` (new): builds the explored grid of one player from the callback (terrain, roads, obstacles, objects, heroes, fog) with the symbol table above, and renders windows, merged windows and the minimap from it. Rendering works on a plain grid, so tests do not need a game.
- `AI/AICore/PlayerView.cpp`: puts the grid into the state as `map.levels`, a list of row strings per level. ExternalAI clients get it too.
- `AI/ModelAI/ChatObservation.cpp`: adds the windows and minimap to the summary.
- `AI/ModelAI/DecisionOptions.cpp`: adds the whole map, or the windows and minimap, to `adventureDecisionState`.
- `AI/ModelAI/ModelAI.cpp`: handles `view_map` and `route` like `lookup`. `route` uses the pathfinder data the view already builds per hero.
- `config/ai/chat.json`: the two tools, the legend, template `chat-v13`, and limits `mapRadius` (10), `mapMergeMax` (31), `minimapCells` (24), `viewMapMaxRadius` (15), `decisionMapMaxTiles` (10,368). Decision template version bumped.
- `config/ai/prompts/chat-system.txt` and the decision context: the legend and one line on what each map shows, with no advice on how to use it.
- `AI/python/tests/mock_router.py`: calls `view_map` and `route` now and then in `play` mode, so the loop and budgets are exercised.

## Tests

- C++ (`test/ai/ModelAiTests.cpp`): on a small hand-made grid, check symbol priority, blank fog, column and row labels, clamping at the map edge, window merging, minimap cells and both levels.
- Mock games on s2p_seed1: the existing checks still pass, and `view_map` and `route` results come back.
- Real batches against Nullkiller2, before and after, same seeds: gpt-6.3-astra (chat-v12 against chat-v13) and Jev (decision state with and without the map). Compare days acted, tiles explored, towns and mines taken, buildings, hero levels, and cost a game.

## Open questions

- `B` and `k` are both "creature bank" in heroes-bench. This plan uses only `B`.
- Should `T` show the owner, for example a lowercase `t` for towns that are not yours? heroes-bench has one symbol, so this plan keeps one and leaves owners to the summary.

## Before starting

`AI/AICore/PlayerView.cpp`, `AI/ModelAI/ChatObservation.cpp`, `ModelAI.cpp` and `test/ai/ModelAiTests.cpp` have uncommitted changes from other work (the game record and adventure spell changes), plus the uncommitted note-only and chat-v12 changes. Those should be committed or set aside on their own branches first, so this feature lands as its own change.
