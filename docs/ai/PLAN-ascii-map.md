# Shared ASCII map for model players: VCMI and heroes-bench

Reviewed 2026-12-17. Implementation started 2026-12-17; decisions taken while implementing are at the end. Written 2026-12-16 against VCMI `develop` at `461a5db41` (template `chat-v13`) and heroes-bench-core `main` at `197fbf3` (heroes-bench 0.8.3, heroes-engine 0.45.2, protocol 30).

## Goal

Model players in VCMI and in heroes-bench read the adventure map in the same text format, through the same tools, so that:

- a model sees the same kind of map in both projects, and results can be compared;
- a game, a map or a transcript can be moved from one project to the other with a mechanical conversion of ids and nothing else in the map interface.

heroes-bench is the general case: its own design rule is that HoMM3 should be one sample of its generator's distribution (`docs/engine_gaps_for_homm3_transfer.md` in heroes-bench-core). So the shared format is specified in heroes-bench, covers everything VCMI can show, and VCMI implements it. Where VCMI has content heroes-bench does not generate yet, the format reserves a symbol for it.

The format is an interface described in words and in a symbol table. Neither project copies the other's code (VCMI is GPL-2.0; heroes-bench's own rule, in `docs/vcmi_research.md`, is not to copy VCMI code or data). heroes-bench-core has no licence file, so before VCMI ships a copy of `map_symbols.json` and the fixtures, heroes-bench releases `docs/map_format.md`, `map_symbols.json` and the fixtures under a permissive licence (MIT or CC0) stated in those files.

Out of scope: converting full game state between the engines (rules differ; see "Later").

## Where things stand

| | VCMI (ModelAI) | heroes-bench |
| --- | --- | --- |
| Map in each turn's prompt | none; a list of places with coordinates and travel days | none; observation JSON with objects and coordinates, no distances |
| Map on request | none | `get_map {x0?, y0?, x1?, y1?}`: whole map up to 60×60, else a 41×41 window around the first hero; refuses replies over 20,000 characters |
| Column numbers | — | `x_header` rows next to right-aligned row numbers followed by a vertical bar (since 0.8.3) |
| Routes | travel days per listed place | `find_path {hero, x, y}` or `{hero, targets}` (up to 20) |
| Objects with travel cost | in the summary | `get_objects {hero, only_new, reachable_only, max_results}` |
| Underground | coordinate `z` | to the right of a rock column: `x > level_width` |
| How the reply reaches the model | plain text, one row per line | compact JSON: the whole map on one line |
| Decision models | no map | `decision_menu` agent: no map, move options with costs |

## Part 1: the shared map format

The specification goes into heroes-bench as `docs/map_format.md` with a machine-readable `map_symbols.json` next to it, versioned as "map format 1". VCMI keeps a copy in `config/ai/map-symbols.json` with the same version string; a test in each project checks its copy against the conformance fixtures below.

### 1.1 Coordinates

- A tile is `(x, y, z)`. `x` grows to the right, `y` downwards, from `(0, 0)` at the top left. `z` is the level, from 0 to `levels - 1`: usually 0 the surface and 1 the underground. The format allows any number of levels, because VCMI maps can have more than two.
- Every shared map/path tool argument and result — and heroes-bench protocol 31 — uses integer `x`, `y` and `z`. In tool inputs, `z` may be omitted on single-level maps and defaults to 0, and a `null` argument counts as omitted. On maps with more than one level, `find_path` (every target) and explicit-bounds `get_map` require `z` and reject calls that omit it; bare `get_map {}` (no bounds, no `z`) remains valid and uses the default center's level (the player's first hero, else first town, else `z = 0`). In structured results (such as `find_path` tiles `[x, y, z]` and heroes-bench object/hero coordinates), `z` is always present so parsers do not branch on map depth. (VCMI's existing action tools `move` and `cast_adventure_spell` keep their `"x,y,z"` string parameter, and `hero` ids remain integers in VCMI and strings in heroes-bench.)
- heroes-bench change: protocol 31 moves the underground from `x > level_width` to `z = 1`. Drawing both levels side by side stays available as a rendering choice for people (CLI, web), not as a coordinate system.

Why not keep heroes-bench's offset: every VCMI action, spell target and save already uses `z`, and with an offset every coordinate in a ported game, transcript or tool argument would need converting. With `z` in both, coordinates are copied as they are.

### 1.2 Symbols

One printable ASCII character per tile. Space means unexplored. Characters `"` and `\` are never used, because replies may be JSON strings.

Terrain:

| Symbol | Terrain | Notes |
| --- | --- | --- |
| `.` | grass | |
| `:` | dirt | |
| `;` | rough | |
| `,` | sand | |
| `'` | snow | |
| `%` | swamp | |
| `~` | water | |
| `-` | subterranean | |
| `!` | lava | new; VCMI only for now |
| `+` | other terrain | new; a mod's terrain. The legend lists by English name the terrains the game's loaded rules draw as `+` |
| `^` | rock | VCMI's impassable rock terrain, mostly underground. Shares `^` with impassable obstacles |

Obstacles and roads: `^` mountain or any other impassable obstacle, including the non-visitable blocking footprint tiles of multi-tile objects such as towns, mines, banks and garrisons (the legend line for `^` says "impassable: mountain, rock or the body of an object"); `#` trees of any kind (`OAK_TREES`, `PINE_TREES`, `TREES`, `WILLOW_TREES`, `YUCCA_TREES`, etc.); `=` road of any type.

Objects, drawn on their visitable tile:

| Symbol | heroes-bench kind | VCMI objects |
| --- | --- | --- |
| `T` | town (yours) | your towns |
| `t` | town (other) | neutral or another player's towns |
| `M` | mine | mines, including abandoned mines |
| `$` | pile | resource piles |
| `&` | chest | treasure chest |
| `C` | cache | Pandora's Box (`PANDORAS_BOX`) |
| `F` | campfire | campfire |
| `L` | stone | learning stone |
| `S` | shrine | witch hut (teaches a secondary skill) |
| `W` | windmill | windmill, mystical garden (`MYSTICAL_GARDEN`) |
| `U` | water_wheel | water wheel |
| `A` | arena | arena |
| `K` | war_camp | mercenary camp (+1 attack) |
| `D` | watchtower | Marletto Tower (+1 defense) |
| `Y` | tree | tree of knowledge |
| `P` | temple | temple |
| `R` | luck_grove | faerie ring, swan pond, fountain of fortune |
| `Q` | rally_flag | rally flag |
| `*` | artifact | artifacts on the ground |
| `B` | bank | guarded once-only sites that reward resources, artifacts or spells: Cyclops Stockpile, Dwarven Treasury, Imp Cache, Medusa Stores, Naga Bank, Shipwreck, Derelict Ship, Crypt, Dragon Utopia, Pyramid |
| `k` | creature_bank | guarded once-only sites whose reward includes troops: Griffin Conservatory, Dragon Fly Hive |
| `O` | portal | two-way monolith |
| `>` `<` | one_way_portal, portal_exit | one-way monolith entrance and exit |
| `@` | sea_vortex | whirlpool |
| `Z` | gate | subterranean gate |
| `G` | guard | wandering monster |
| `V` | shipyard | shipyard |
| `J` `X` | flotsam, sea_chest | flotsam, sea chest |
| `m` | mana_spring | magic well, magic spring |
| `s` | stables | stables |
| `l` | lookout | redwood observatory, pillar of fire |
| `a` | spell_altar | shrines of magic (teach one spell) |
| `e` | dwelling | creature dwellings |
| `c` | rotating_camp | refugee camp (`REFUGEE_CAMP`) |
| `u` | upgrade_post | hill fort |
| `p` | prison | prison |
| `b` | boat | boats |
| `x` | (reserved: map_market) | new: trading post (`TRADING_POST`, `TRADING_POST_SNOW`) |
| `I` | (reserved) | new: a passage that a key, a quest or a battle opens: border gate (`BORDER_GATE`), border guard (`BORDERGUARD`), garrison (`GARRISON`, `GARRISON2`), quest guard (`QUEST_GUARD`). Paths depend on it |
| `?` | (reserved) | new: any other visitable object, such as a seer hut, keymaster's tent, university, school of war, star axis, garden of revelation, obelisk, cartographer or black market; its name and coordinates are in the object list |
| `H` | your hero | |
| `E` | another player's hero, while the player can see it | |

Rule for banks: a guarded once-only site whose configured reward table includes troops is `k`; any other (including Pyramid) is `B`. VCMI classifies banks from static object config (`creatureBanks.json`, `pyramid.json`), never from hidden rolled instance state. heroes-bench change: relabel `k` "troop bank" in the legend, because in HoMM3 and VCMI every guarded bank is called a creature bank.

Tile priority from highest to lowest is unexplored, `H`, `E`, `b`, object, obstacle, road, terrain. A visible hero hides the town symbol on both the map and minimap.

VCMI lists a visiting hero in `getVisitableObjs`. For a garrison hero, use `getTownInfo` with the same viewer and Visions checks as `PlayerView::describeOtherArmy`. Draw a garrison hero only when `InfoAboutTown::details` exposes `garrisonedHero`. An explored enemy town with no visible visitor and no detailed information stays `t`, even if the town instance has a garrison hero.

The legend is sent once per game so it is cached: either static in the system prompt (keeping `heroes-bench`'s `system.md` byte-identical across runs for prompt caching) or on the first map reply. If filtered, it is filtered only by public game/map options (such as water, underground, or active mod terrains) — never by hidden objects placed under fog.

### 1.3 Text layout

- Column numbers above, one row per digit, after three spaces and a `|` separator: units on every column, tens on every tenth column and on the first column of a window that starts at `x >= 10`, hundreds likewise from 100. This is heroes-bench's `_format_x_header` from 0.8.3. For minimaps (`step > 1`), tens and hundreds print on the first column with `x >= unit` and whenever `x // 10` changes from the previous column (which matches `_format_x_header` when `step == 1`).
- Each map row starts with its `y` right-aligned in three characters, followed by `|`. For example, row 9 starts with two spaces.

  ```text
    9|..#^^
  ```

- One row per line. A window on level `z >= 1` is headed `z=<z>`. `docs/map_format.md` fixes the exact header lines (window bounds, `z=1` placement, and separator between merged windows) so conformance fixtures match byte for byte.
- The heroes-bench CLI replaces the space after the row number with `|` to match the model output.

### 1.4 Map replies and decision states as text

- heroes-bench chat change: `get_map` returns its rows as a text block, one row per line, with the window bounds and any note on a line above it. Today the tool result is compact JSON (`_serialize_tool_payload`), so the model gets `"rows":["  0|....","  1|...."]` on a single line and loses the grid; the new column numbers only help it count. VCMI's summary is plain text already.
- Decision models in both projects receive the map as multiline text after the compact JSON state or as a separate `input_text` part. Keep the map out of the compact JSON produced by VCMI's `OpenAiDecisionsClient::buildBody` and heroes-bench's `decision_state`. Check the decoded request for actual line breaks. In heroes-bench, `agents/decision.py` already clears `map_cache` after each dispatched action. Reuse that cache for the menu and map within a decision and retain the existing invalidation.

### 1.5 What the map shows

Each project draws what its own rules let the player see: blank for unexplored tiles, and objects on explored tiles as the game shows them. The rules differ and the format does not hide that: in VCMI explored tiles stay visible, so enemy heroes show anywhere on explored land; in heroes-bench they show only within sight. A ported game keeps the rules of the engine it is played in.

### 1.6 Conformance fixtures

Both projects run the same fixtures from `docs/map_format.md`. The fixtures are written by hand, not exported from VCMI maps or code.

- Rendering fixtures give each tile's terrain, road, obstacle, object kind, visible hero mark and exploration status. Compare the exact text of a window, merged windows and the minimap. Include two blocks covered entirely by roads, one on grass and one on dirt. Both windows show `=` throughout. The minimap cells must be `.` and `:` respectively. Include an underground block that is mostly rock, whose minimap cell is `^`.
- Path fixtures supply the starting tile, targets, route steps, movement charges and arrival day. Compare the decoded single and batch results from Part 2. Include a stationary hero, unreachable and unexplored targets, a day boundary, paired and one-way portals, a gate between levels, boarding and landing. Use each engine's own tests for route selection and movement rules.

## Part 2: tools

Both projects offer the same two map tools, with the same names and arguments.

- `get_map {x0?, y0?, x1?, y1?, z?}`: returns a plain-text map block for the rectangle, clamped to the map. Without bounds, the whole level when it is at most 60×60, else a 41×41 window around the player's first hero, else its first town, else the map's centre. A reply that would pass the size limit (`20,000` chars) is refused with the limit and the requested size (as heroes-bench does since 0.8.3).
- `find_path {hero, x, y, z?}` or `{hero, targets: [{x, y, z?}, ...]}` accepts one target or a batch of 1–20. Return a JSON result for a single target or a `paths` array of the same results in request order for a batch. Refuse an oversized reply with the limit and requested size. Never truncate JSON.

### 2.1 Path results

Validate the hero's ownership and every target's integer coordinates and level against the map dimensions before indexing the grid or pathfinder; reject a missing `z` on a map with more than one level (§1.1). Reject malformed or out-of-bounds requests, including unknown arguments, integers outside the signed 32-bit range and a batch containing an invalid target. Batch items hold only the result fields; envelope fields such as `ok` or `hero` are allowed at the top level only. For an in-bounds unexplored target, return the same result as for an unreachable tile without looking up hidden objects.

Each result includes `x`, `y`, `z` and `reachable`. Routes use explored tiles and known portal connections.

| Target | `reachable` | `movement` | `days` | `tiles` |
| --- | --- | --- | --- | --- |
| Hero's current tile | `true` | 0 | 0 | `[]` |
| Reachable destination | `true` | Sum of step costs in movement points | Extra days until arrival, 0 for today | Ordered `[x, y, z]` triples after the start through the destination |
| Unreachable or unexplored | `false` | omitted | omitted | omitted |

- Include a portal's entrance and exit in traversal order. Omit the entrance if it is the starting tile. A route from `[0,0,0]` through a gate at `[1,0,0]` to its exit at `[8,0,1]`, then one step east, yields `[[1,0,0],[8,0,1],[9,0,1]]`. Expanding a portal step adds no movement charge. In heroes-bench, recover the entrance from the paired portal or the directed edge. Keep the internal portal marker separate from `z`.
- Include each boarding or landing tile once. Count each step's movement cost once under the engine's rules, including any boarding or landing penalty. A new day's allowance and conversions between land and sailing movement pools do not count as points spent. If the engine's rules end a move at a boarding or landing tile (heroes-bench today), its routes stop there: a destination beyond it is reported `reachable: false` until the hero has made the transition, and the engine's `find_path` description says so. VCMI routes through both.
- In VCMI, handle the current tile before calling `CPathsInfo::getPath`, which returns false for a node without a predecessor. Reverse `CGPath::nodes` and drop the start. Use the arrival node's `turns` for `days`. Path nodes store no per-step cost: treat `node.isTeleportAction()` steps as 0 cost without calling `getMovementCost`; otherwise take each step's cost from `CPathfinderHelper::getMovementCost`, or from the previous node's `moveRemains` minus this node's within one day and layer. Fractional `cost` measures turns. Simply subtracting `moveRemains` across a day or layer change gives the wrong total.

### 2.2 VCMI query execution

- Execute `get_map` and `find_path` in call order. `ModelAI::askForActions` currently answers `lookup` immediately and queues actions. Queue map queries behind preceding actions so `move → get_map → find_path` sees the actual stopping tile, remaining movement and newly revealed terrain. If an interruption cancels the rest of the plan, return the existing “not run” result for pending queries.
- Use the latest `PlayerView` snapshot for the map. Read live callbacks and `CPathsInfo` under the shared game-state lock, as `answerLookup` does for town data. Reuse paths for the current state and invalidate them when it changes. Release the lock before a model call.
- Queries consume no action steps. Replies containing only queries do not count against `maxRepliesPerDay`. Count `lookup`, `get_map` and `find_path` separately in stats and transcripts. Use a shared `maxLookupsPerDay` of 24 for the two new chat configurations in Part 5. Keep `lookupMaxChars` at 1,500 for reference lookups and apply `mapMaxChars` (20,000) to each map or path reply.

### 2.3 VCMI movement

- In `buildPlanTools` in `ChatObservation.cpp`, remove the `move.to` enum and the requirement that `observation.destinations` be nonempty. Keep the movement and garrison checks on eligible heroes. Retain the destination table for labels. Update the tool description and `chat-system.txt` to allow any explored `"x,y,z"` tile, including tiles seen only through `get_map`. Keep spell targeting rules unchanged.
- Enforce integer range, map bounds and exploration (`isVisible` for the player: explored and not hidden by Cover of Darkness) in `ActionExecutor` before pathfinding, including for ExternalAI. Reject invalid coordinates before narrowing them to `int3`. Return a normal action error for a hidden or out-of-bounds destination.
- Apply `accept_battle` to visible defenders on the target and to a stronger visible monster that would attack from an adjacent tile. Use the actual path action and guarding creature for the step that triggers combat. Check before sending the move, using the same player-visible strength estimate and `battleRatioToEngage` as today. Avoid revealing hidden guards or treating safe transit as combat.

### 2.4 Object reachability

VCMI's ExternalAI protocol v2 keeps `reach[hero_id]` sparse. Continue omitting unreachable heroes and heroes already on the object. Existing consumers use entry presence to select move targets. The zero-length route in §2.1 applies to an explicit `find_path` query.

Add `reachable: true`, `days` and `movement` to existing entries. Keep `turns` equal to `days` and retain `cost` and `movement_left`. The bundled `AI/python/vcmi_bridge/greedy.py`, `OptionEnumerator`, `ScriptedPolicy`, `ChatObservation` and `ModelAI` read `turns`. Document the additions in `AI/python/README.md`. Keep VCMI's player-level `visited` on the object and heroes-bench's hero-specific `used` in `get_objects {hero}`.

## Part 3: what is sent without asking

When automatic maps are enabled, include the following in each VCMI chat summary and heroes-bench turn message.

- A window of radius 10 (21×21 tiles, clamped to the map) around each of your heroes and each of your towns, on its own level. Sort windows by `(z, y0, x0, y1, x1)`. Scan pairs in index order and merge the first pair on the same level that overlaps or touches on both axes and fits in a 31×31 bounding box. For inclusive bounds the horizontal test is `max(x0, x0') <= min(x1, x1') + 1`, with the same test for `y`. Replace the pair with its bounding box, sort again and repeat until no pair qualifies.
- A minimap of the whole map, about 24 cells across: block size `step = max(1, ceil(max(width, height) / minimapCells))` (3×3 on a 72-tile map, 6×6 on a 144-tile map, 2×2 on a 36-tile map; edge blocks clamp to map bounds).
  - Use the first visible symbol present in the order `H > E > T > t`. Leave a block blank if every tile is unexplored. Otherwise use the most common underlying terrain among explored tiles, rock included, breaking ties by the terrain table's fixed order in 1.2.
  - Compute the minimap from the explored terrain and visible overlays before rendering rows. Roads, obstacles and objects hide terrain in the final ASCII grid. Both engines must keep the underlying terrain available until aggregation is complete.
  - Axes carry tile-scale coordinate labels (each block's starting `x` in the column header using the §1.3 `step > 1` rule, and starting `y` in the row prefix defined in §1.3) so models can translate minimap features directly into `get_map` bounds.
  - One minimap per level in `z` order; those for `z >= 1` are headed `z=<z>`.
  - Terrain is counted per symbol, so all `+` terrains count together.

heroes-bench change: the windows and minimap are a turn-message option, off by default until measured, so existing results stay comparable; turning it on bumps the bench version.

Decision models (VCMI's decision state, heroes-bench's `decision_menu` agent): the whole explored map, every level, when the map has at most 10,368 tiles (72×72 with an underground); larger maps get the chat models' windows and minimap. Sent as raw multiline text alongside the compact JSON state (1.4).

Size estimates made before implementation; the measured sizes are in the table after decision 37 under "Decisions during implementation". VCMI's "compact" JSON state is not one line: `JsonNode::toCompactString` keeps line breaks inside objects of more than one key.

- A 21×21 window with labels is about 600 characters and a minimap about 750, twice that with an underground. Three windows and a minimap are about 2,500 characters.
- A whole 72×72 level is about 5,700 characters, so the largest map in scope (72×72 with an underground, 10,368 tiles) is about 11,500.
- Grids of mixed symbols tokenize at about 2 characters per token, so three windows and a minimap add about 1,300 tokens to VCMI's summary of about 4,400, and a whole two-level 72×72 map adds about 5,700 tokens to a VCMI decision call of about 2,200 today (Jev: from about $0.0001 to about $0.0004 a call).

## Part 4: work items

### heroes-bench

1. Write `docs/map_format.md`, `map_symbols.json` and the shared rendering and path fixtures for map format 1. Include the window merge order, minimap rules and single and batch responses.
2. Return `get_map` as multiline text and use the row prefix from §1.3 in the CLI.
3. Move to protocol 31 and bump the save format. Add `z` to map and path tools, objects, heroes, towns, boats and rivals. Update `move`, `cast` (its optional `x`, `y`), `legal_actions`, `agents/fog_honest.py`, `agents/decision_menu.py`, `harbor/exporter.py`, `arena/extract.py`, `arena/export.py`, `heroes-web` and `apps/web`. Keep side-by-side drawing for people. Normalize portal steps and validate path requests and replies as in §2.1.
4. Split `T` (your town) and `t` (other town), relabel `k` “troop bank” and reserve `!`, `+`, `x`, `I` and `?`. Keep `system.md` static across runs.
5. Compute the minimap in the engine while explored terrain is available and provide it alongside the rows for the harness, accepting an optional `minimap_cells` parameter (default 24) on the `map` protocol query. Add optional windows and minimaps to the turn message, off by default until measured.
6. Append the full map or windows and minimaps to the `decision_menu` state as multiline text. Reuse the existing per-decision cache and verify refresh after actions.

### VCMI

1. Build `AI/AICore/MapGrid.{h,cpp}` from the player callback. Retain explored terrain separately from roads, blocking footprints, tree variants, objects and visible heroes. Apply the town visibility rule in §1.2. Compute the minimap before flattening. Include the minimap and the full-resolution `map.levels` rows in the same `PlayerView` snapshot for ModelAI and ExternalAI. Preserve protocol v2 reachability as in §2.4.
2. Update `ActionExecutor`, `ModelAI`, `ChatObservation` and `chat-system.txt` together for arbitrary explored destinations, bounds checks and guarded moves (§2.3).
3. Implement ordered map queries, path conversion, size refusals, budgets and transcript counters in `ModelAI` (§§2.1–2.2). Exercise both tools in `mock_router.py` play mode.
4. Update `config/ai/chat.json` and the prompts for `chat-v14`. Include both tools, the legend and one line describing each map without advice on using it. Set `mapRadius` to 10, `mapMergeMax` to 31, `minimapCells` to 24, `mapMaxChars` to 20,000, `maxLookupsPerDay` to 24 and `decisionMapMaxTiles` to 10,368. Add `autoMaps` (0 or 1, default 1) for the automatic windows and minimaps.
5. Add windows and minimaps to `ChatObservation`, sent when `autoMaps` is 1, and write the `autoMaps` value into every transcript entry next to the template version. Update `DecisionOptions` and `DecisionClients` to send multiline adventure maps alongside the compact decision state. Bump the decision template version.

### Implementation order

1. Agree on the shared fixtures and contracts in heroes-bench item 1.
2. Implement VCMI items 1–4 in parallel with heroes-bench items 2 and 4.
3. Complete heroes-bench item 3 and the engine rendering in item 5. Run the shared map and path fixtures in both projects.
4. Add automatic maps to the prompts in VCMI item 5 and heroes-bench items 5–6, then run the comparisons below.

## Part 5: tests and measurement

### Acceptance tests

- Both projects run the fixtures in §1.6. Check fog, clamping, deterministic merging, terrain ties, coordinate labels, both levels, reply limits and line breaks in decoded chat and decision requests. Verify that oversized paths return a complete error response.
- Test invalid coordinates on each axis, a missing level on a two-level map, a mixed valid/invalid batch and a hidden target. Confirm invalid requests never reach the pathfinder.
- In VCMI, move to an unlisted explored tile with no listed destinations. Reject hidden and out-of-bounds moves through chat and ExternalAI. Test a stronger adjacent guard with and without `accept_battle`, plus safe transit near a guard.
- Test a town with a visible visitor, an owned garrison hero and an enemy garrison hero with and without detailed town information. Check both map scales.
- In one reply, move partway toward a distant target, then call `get_map` and `find_path`. Check the actual position, revealed tiles and remaining movement. Test an interrupted plan, query-only replies and exhausted query budgets. In heroes-bench, verify that the next decision sees a changed map after a move.
- Exercise the bundled Python client and VCMI option generation with a reachable, unreachable and already occupied object. Check `days == turns`, sparse entries and unchanged move eligibility. Add C++ coverage in `test/ai/ModelAiTests.cpp` and run mock games on `s2p_seed1`.

### Same-seed comparisons

Run gpt-6.3-astra against Nullkiller2 in VCMI with the same seeds, opponents and game settings. Record the template, automatic map setting and query cap in every run. `config/ai/chat.json` holds one template at a time, so the baseline runs from a build of `461a5db41`; the two `chat-v14` runs differ only by `autoMaps`.

| VCMI chat run | Template | Map tools and arbitrary explored moves | Automatic windows and minimaps | Daily query cap |
| --- | --- | --- | --- | --- |
| Baseline | `chat-v13` | Off | Off | 12 |
| Tools only | `chat-v14` | On | Off | 24 |
| Full | `chat-v14` | On | On | 24 |

Compare tools only with full to isolate the effect of automatic maps. The baseline comparison also includes the change in query budget. For Jev, compare the same decision setup with and without the adventure map. In heroes-bench, toggle the turn-message option for chat and the decision map for Jev independently, keeping the tool and query settings fixed.

The commands for these batches are in [`ascii-map-batches.md`](ascii-map-batches.md).

Compare days acted, tiles explored, towns and mines taken, buildings, hero levels, calls per query type and cost per game. Existing heroes-bench logs recorded 1,453 `find_path` calls and 288 `get_map` calls across three models.

## Later

Moving whole games between the projects needs more than the map: a converter from a VCMI map to a heroes-bench world (terrain, objects, guards), id mapping in transcripts (VCMI ids are numbers, heroes-bench ids are `kind_N`), and the rule gaps listed in heroes-bench's `docs/engine_gaps_for_homm3_transfer.md`. With the shared format and `z` coordinates, the map part of that converter is a symbol and id mapping. Terrain movement costs already match (both use HoMM3's), but `movement` values in path results are comparable only if heroes' daily allowances match too.

## Decisions from review

1. **`z` in heroes-bench (protocol 31):** chosen over a porting-layer offset; full coordinate touchpoints (actions, agents, arena export, web UI) are scoped into heroes-bench item 3.
2. **Town ownership:** split into `T` (your town) and `t` (neutral or enemy town), matching `H`/`E` for heroes.
3. **VCMI objects vs `?`:** anchored on `docs/engine_gaps_for_homm3_transfer.md` Gap 13 — mapped Refugee Camp → `c`, Pandora's Box → `C`, Border Guard & Anti-Magic Garrison → `I` (not `|`, which separates the row number from the row), Mystical Garden → `W`, Pyramid → `B`; reserved `x` for map markets (Trading Post; Black Market sells artifacts instead of trading resources, so it stays `?`); kept out-of-scope or rarer sites (Seer Hut, Keymaster's Tent, University, School of War, Star Axis, Garden of Revelation, Obelisk, Cartographer) as `?` to keep the symbol table compact.
4. **VCMI protocol v2** keeps sparse `reach` entries and the `turns` alias for existing clients. Section 2.4 defines the additive fields.
5. **Automatic maps** remain off by default in heroes-bench until the same-seed comparisons in Part 5. VCMI measures tools alone and tools with automatic maps at the same query cap.

## Decisions during implementation

Phase 1 (format, 2026-12-17). The exact strings are in heroes-bench `docs/map_format.md`, which is normative; these are the choices the plan left open or had wrong.

1. **Any number of levels.** VCMI keeps map layers in a vector, so the format uses `z=<z>` headers for every `z >= 1`, "more than one level" in errors and one minimap per level. Reason: the plan's "two levels" could not describe every VCMI map.
2. **Headers.** A window is headed `[z=<z> ]x=X0..X1 y=Y0..Y1 of WxH`, a minimap `minimap [z=<z> ]step=S of WxH`. Blocks are separated by one empty line, text has no trailing newline and no line is right-trimmed. A fully unexplored window or level is its header plus `: all unexplored`, with no rows. Reason: the map size tells the model the bounds for later requests, and blank grids cost tokens.
3. **Column header at x = 0.** The tens row prints `0` above `x = 0` at both scales, as `_format_x_header` does today. Reason: §1.3's minimap wording ("first column with x >= unit") contradicted its own claim to match `_format_x_header` at step 1.
4. **Clamping.** Automatic windows are intersected with the map; the default 41x41 `get_map` window is shifted to fit, as today. Reason: the plan used "clamped" for both.
5. **Arguments.** `null` means absent, because strict tool schemas send unused optional parameters as `null`. Unknown arguments are rejected (`unexpected argument <name>`), as heroes-bench does today. Integers outside the signed 32-bit range are rejected without echoing the value, so C++ and Python print the same error. Booleans and numbers with a fraction are not integers.
6. **Refusals** state the reply size and the 20000 limit, measured on the block text without the legend (maps) or on the compact JSON result (paths).
7. **Path results** hold exactly `x, y, z, reachable, movement, days, tiles`, in batch items too. A tile equal to the last listed tile is never appended again, which covers a portal entrance on the start tile and a boarding tile reported twice. A portal step's charge is counted once, on the step.
8. **Boarding and landing.** heroes-bench ends a move there and keeps doing so; targets beyond are `reachable: false` until the transition is made. Reason: continuing the search through transitions would change engine behaviour and benchmark results, which the plan does not ask for.
9. **Legend.** One line per symbol, fixed for a whole game and filtered only by the game's rules and public options. `+` lists the English names of the terrains the loaded rules draw as `+`. `#` says trees are impassable. `?` is "other visitable object" with no promise of an object list, because VCMI's summary does not list every object.
10. **Minimap.** Cells are read from drawn hero and town marks, so a town under a visible hero does not count. Terrain is counted per symbol. An engine without rock underground shows `-` where VCMI shows `^`.
11. **Footprints.** Only blocking non-visitable tiles draw `^`; VCMI objects also have passable non-visitable tiles.
12. **Two objects on a tile.** A boat wins; otherwise the object earlier in the symbol table.
13. **Licence.** MIT. Each JSON file carries the full permission notice in `license_text`, so VCMI's copy of `map_symbols.json` is compliant alone.
14. **Fixtures** live in heroes-bench `docs/map_fixtures/*.json` and are copied to VCMI `test/ai/mapFixtures/` unchanged. Worlds are layers of character rows plus object lists; path cases supply the route the pathfinder is assumed to have found, so they test conversion and validation, not route selection.

Phase 2 (2026-12-17).

15. **Legend placement.** Both projects put the legend in the static system prompt (heroes-bench `system.md`, VCMI `chat-system.txt` through `{{map_legend}}`), not in map replies. Reason: it is cached and survives context compaction. heroes-bench `system.md` grew from about 8,000 to 9,953 characters.
16. **No note line above a map reply.** The window header carries the bounds and the map size, so the old "Showing window ..." note is dropped.
17. **heroes-bench renderer.** `heroes.mapformat` in heroes-engine is the one implementation; the live `get_map`, the CLI, protocol rows and arena drawings all go through one terrain-keeping grid. The in-code symbol table is tested equal to `docs/map_symbols.json`.
18. **heroes-bench `get_map` accounting.** Arguments are validated once, before the engine query, so a rejected call costs no query. `get_map` `format_errors` are not comparable with 0.8.3 (null is absent, 32-bit range, no `format error:` prefix); the README says so. The schema's `minimum: 0` is dropped because negative bounds are clamped.
19. **No protocol bump in Phase 2.** heroes-bench `map` rows now draw `t` and carry the format legend, with `PROTOCOL_VERSION` 30, following the precedent of c7f8796. heroes-engine 0.45.3, heroes-bench 0.8.4.
20. **VCMI query budget.** A queued `get_map` or `find_path` takes its budget when queued and gets it back if it never runs. `lookup` is still answered at once.
21. **VCMI JSON integers.** `JsonParser` saturated nothing before and overflow was undefined behaviour; integers beyond int64 now saturate at the int64 limits of their sign, so out-of-range tool arguments are detected. Tool arguments from models go through this parser.
22. **`+` names** in VCMI are the terrain identifiers (for example `highlands`), not translated names. Reason: the system prompt must not depend on the game language, and VCMI does not keep base-language text once a translation loads; identifiers are English.
23. **`find_path` for a garrisoned hero** returns the route from the town tile, with no extra error. Reason: the route is correct once the hero leaves the garrison, and the format has no such error.

Phase 3 (2026-12-18).

24. **No VCMI work in Phase 3.** VCMI already computed the minimap in the engine snapshot and ran the path fixtures in Phase 2.
25. **heroes-bench keeps its internal layout.** The engine still stores the underground at `x > level_width` with a rock column, and converts at every external boundary (protocol, tools, agents, exports, web, saves) through `WorldMap.to_public`/`to_internal`. Reason: internal coordinates feed RNG keys (battle dice, guard split, field seed); converting them would change games. Same-seed games are identical before and after.
26. **heroes-bench versions.** Protocol 31, save format 18 (formats 14–17 load through `savelayout.upgrade_layout`), heroes-engine 0.46.0, heroes-bench 0.9.0. Each `find_path` target still costs one query; a batch that hits the cap returns the cap error with no partial paths.
27. **Suite baselines.** Protocol 31 changes every task revision, so the committed filter reports and pre-flight reports were regenerated offline with scripted bots (approved by the owner). FogHonestBot days in them differ from the 0.45.1 reports because of engine changes made before this work, not Phase 3. The suite TOMLs and `dev_single_v2.candidate_manifest.json` are unchanged: the manifest records how the frozen suite was selected, and regenerating it would select different probes. Its test now requires the installed protocol to be no older than the recorded one, instead of equal.
28. **Web and arena** keep side-by-side board coordinates for display and stored intents, converting at the server and export boundary; arena `world_hash` digests the internal layout, so locked hashes still hold.
29. **Explored counts unchanged.** heroes-bench still explores its internal rock column, so `explored_tiles` and related metrics match 0.8.x; save format 18 stores those tiles as `rock_explored`, and public outputs leave the column blank.
30. **Path queries cost one query per target in every interface**, charged in `PlayerView.query`, so Harbor raw `path` batches pay the same as the bench tool. A batch that would pass the cap is refused whole and charged nothing.
31. **Small heroes-bench behaviour changes kept.** FogHonestBot's fog frontier scan now runs per level, so its frontier order can differ on two-level maps (outcomes were identical in every sampled game; the approved baselines use this version). A route containing a step that costs more than a whole day is now unreachable instead of reachable with `days: null`, because §2.1 requires `days` on reachable results. Casting at a target on the other level reports the level before the distance.
32. **Calibration test exposed by regenerated pre-flight.** `test_ladder_tasks.py::test_l1_deadlines_and_replay_evidence_match_calibration` fails: FogHonestBot wins `lad_geo_l1` on day 31 on clean `main` as well, so the frozen suite's 40-day deadline no longer matches its 1.3x rule. It is engine drift from before this work; the frozen experiment suite is left unchanged.

Phase 4 (2026-12-18).

33. **One `autoMaps` switch for chat and decisions.** `limits.autoMaps` 0 removes the automatic maps from chat summaries and the adventure map from adventure decision requests, so the Jev comparison of Part 5 needs no second setting. Battle decisions never get a map.
34. **Prompt text is data.** The rule lines for the automatic maps (`auto-maps.txt`, in the chat system prompt) and for the decision map with its legend (`decision-map.txt`, in the decision context) are separate prompt files, inserted only when `autoMaps` is 1, so both prompts are correct for both values. The summary section is `{{auto_maps}}` in `chat-turn.txt` and `chat-continue.txt`, with its heading line, and empty when off.
35. **No version bump beyond `chat-v14`.** Decision requests use the same `version` as chat prompts; `chat-v14` is not shipped yet, so it covers the decision map and the prompt texts added here.
36. **Decision transport.** OpenAI's Decisions API (and LiteLLM's route, which Jev uses here) gets the map as a third `input_text` part after the state; the direct OpenRouter client, whose alpha API takes one JSON state, gets it as the string `state.map` next to `state.situation`. There the map is a JSON string with escaped line breaks, so the model sees them as line breaks only if the API decodes strings before showing them to it. Decision transcript entries record `map_chars`, not the map.
37. **Limits validation.** `minimapCells`, `mapMaxChars`, `autoMaps` (0..1), `mapRadius` (0..32767), `mapMergeMax` (1..32767) and `decisionMapMaxTiles` (0..2147483647) must be integers in range; another value is logged with the file and field and the default is used.
38. **`: all unexplored` line in `chat-system.txt`.** The window rule now says that a window with no explored tile is only its first line followed by `: all unexplored`. It is not part of the `autoMaps` rule, so the tools-only and full `chat-v14` conditions share it.
39. **Summary heading is prompt data.** The heading before the automatic maps is `lines.autoMaps` in `chat.json`, with `{maps}` for the map text.
40. **Every transcript entry is stamped.** `ModelAI::writeTranscript` writes `template_version` and `auto_maps` on every entry kind (`start`, `load`, `models_stopped`, `turn`, `plan`, `call`, `decision`, `credits_wait`, `credits_back`); saved memory and `results.json` carry both too.

Measured sizes (mock router `--request-log`, 10-day mock games, `chat-v14`, `autoMaps` 1; tokens with tiktoken `o200k_base`; median / max):

| | s2p_seed1 (36x36, one level) | Dwarven Tunnels (72x72, two levels) |
| --- | --- | --- |
| 21x21 window with labels | none: windows are clamped or merged on this map | 623 chars, 199 tokens |
| Minimap per level | 483 chars, 123 to 130 tokens | 777 chars, 154 to 159 tokens; level 1 never explored: 43 chars |
| Automatic map text per summary | 951 / 1,030 chars; 309 / 422 tokens | 1,549 / 1,773 chars; 387 / 459 tokens |
| Summary without the maps (median / max) | 2,304 / 3,603 chars; 802 / 1,293 tokens | 2,541 / 2,901 chars; 925 / 1,049 tokens |
| Summary with the maps (median / max) | 3,370 / 4,697 chars; 1,135 / 1,723 tokens | 4,148 / 4,549 chars; 1,343 / 1,502 tokens |
| Decision state (compact JSON, with line breaks inside objects) | 1,295 / 1,985 chars; 567 / 785 tokens | 806 / 1,138 chars; 369 / 494 tokens |
| Decision map (whole map) | 1,582 chars; 272 / 277 tokens | 5,768 chars (level 1 unexplored); 527 tokens |

A whole 72x72 two-level map has a fixed size once both levels hold an explored tile: 11,450 chars. Fully explored rows measured 2.9 chars per token, which puts it at about 4,300 tokens; few fully explored rows were seen, so that figure is rough.
41. **heroes-bench map options.** `[harness] auto_maps` (turn messages) and `[harness] decision_map` (decision_menu states) are separate options, both off by default, so the Jev map can be compared on its own. Both feed `harness_revision`, are recorded as `harness_maps` in run.json, game.json and reports, and fetch the map through `harness_query`, so they cost no model query. With both off, prompts and states are byte-identical to 0.9.0. heroes-bench is 0.9.1. Turning an option on changes `harness_revision` instead of needing its own version bump.
42. **Legend with the decision map.** Decision models have no system prompt, so the legend follows the map in each heroes-bench decision state, as it is in VCMI's decision context. Decision call logs keep the JSON state and `map_chars`, not the map.
43. **heroes-bench measured sizes** (FogHonestBot capture-towns games, tiktoken `o200k_base`, median / max): automatic map text added to a turn message 2,069 / 3,038 chars and 790 / 1,317 tokens on 36x36, 2,828 / 3,670 chars and 976 / 1,570 tokens on 72x72 with an underground, about 10–12% of a turn message. The whole decision map is 3,053 chars (954 / 1,303 tokens) on 36x36 and 7,239 chars (1,263 / 1,814 tokens) on 72x72x2, legend included; it roughly triples a Jev decision input. The prepared batches are in heroes-bench `docs/ascii_map_batches.md`.
