# Python bots for ExternalAI

Drive a VCMI player from Python over a local socket. The C++ side is `AI/ExternalAI`, a thin socket front end over the shared AI core in `AI/AICore`. This folder was the separate `vcmi-bridge` repository until it moved into the fork (its history is kept). The plan for model opponents is `docs/ai/PLAN-ai-opponents.md`.

Licence: GPL-2.0-or-later, like the rest of the fork.

Paths: `run_match.py` starts `vcmiclient` from `build/bin` of this checkout (override with `VCMI_BIN`) and writes run folders to `build/ai-runs` (override with `VCMI_RUNS_DIR`). Maps are looked up in VCMI's data folder, e.g. `Maps/bench/s2p_seed1` for `~/Library/Application Support/vcmi/Maps/bench/s2p_seed1.vmap` on macOS.

## Run a match

From `AI/python`:

```sh
python3 run_match.py --map Maps/bench/s2p_seed1 --external red --max-days 60
```

Use `--external ""` for an all-Nullkiller2 game.

`run_match.py` opens a TCP server on 127.0.0.1, then starts `vcmiclient --headless --testmap ...` with:

- `--opponent red=external:7777`: the colour the Python bot plays (the others stay on Nullkiller2). More `--opponent` values pass through, e.g. `--opponent blue=litellm:mock/chat-large`; `--vcmi-arg` passes any other client flag.
- `--max-days 60`: after that many days the game ends with no winner for everyone still playing.
- `--results <run dir>/results.json`: written once every player's game has ended.

The same game without `run_match.py`: start `python3 serve_bot.py --port 7777`, then
`vcmiclient --headless --testmap Maps/bench/s2p_seed1 --opponent red=external:7777 --opponent blue=builtin:Nullkiller2 --max-days 60 --results out.json`.
The older env vars still work for a release: `VCMI_EXTERNAL_AI_PLAYERS=red` with `VCMI_EXTERNAL_AI_PORT`, `VCMI_MAX_DAYS` and `VCMI_RESULTS_FILE`.

`results.json` holds:

- `end_reason`: `victory`, `day_cap` or `all_lost`.
- `day`: the last day played.
- Per player: `color`, `controller` (`ExternalAI`, `ModelAI`, `Nullkiller2`, ...), `opponent` (the id, when one was chosen), `outcome` (`won`, `lost`, `draw`), `ended_day`, and for model players `ai`: calls, tokens, cost, actions the model picked, fallback actions and why calls were skipped.
- `ai_budget` (when a model played): the game's cap, spend, calls and refusals; the subscription call cap and calls; the 50/80/100 % `warnings` given; per player tokens, cost (split into `reported_usd` and `estimated_usd`), calls, failed calls and average latency. `ai_config`: the AI settings with their sources (keys only as set or missing).
- Per player `stats`, taken from VCMI's own statistics: towns, heroes, army strength, income, mines, battles, map explored, score, resources; and `strength_by_day`: army strength, income, towns, heroes, score and map explored on days 7, 14, 21, 28, 42, 56 and 84, while the player was alive.

`summary.json` in the same folder adds the bot's side: action counts, dialog and battle counts, and failed actions.

Flags `--auto-battles` and `--auto-dialogs` hand battles or dialogs back to VCMI.

## Evaluation batches

`eval_batch.py` plays headless games of one opponent against another and reports how it did:

```text
python3 eval_batch.py --model litellm:global.anthropic.claude-haiku-5-5 --versus builtin:Nullkiller2 \
    --maps Maps/bench/s2p_seed1 --seeds 1,2,3,4 --both-colours --max-days 60 --parallel 4
```

- Each (map, seed, colour) game gets `vcmiclient --game-seed <seed>`, so every opponent starts from the same towns, heroes, monsters and treasure; later turns differ with the players' choices.
- On 2-player maps the model plays red, the other opponent blue, and the reverse with `--both-colours` (the bench maps are not symmetric). On larger maps every other colour gets `--versus`.
- The report (`<runs>/<name>/eval.md` and `eval.json`): wins, losses, draws, days survived, army strength, income and map explored against the strongest other player on days 7, 14 and 28 (from the results file's `strength_by_day`), and cost, calls and fallback turns per game.
- Against the mock router: add `--vcmi-arg=--ai-env-file=<an empty file> --vcmi-arg=--ai-router-url=http://127.0.0.1:<port>`.

`tests/regression_batch.py` runs the regression batch the AI pull requests are checked with: 8 bot games, 4 all-Nullkiller2 games, the teleport and boat probes, the exchange and garrison probe (`tests/probe_exchange_garrison.py`) and the random-options bot.

## Writing a bot

Subclass `vcmi_bridge.controller.BaseBot` and override what you want to control:

| method | called for | return |
| --- | --- | --- |
| `config()` | `hello` | `{"type": "config", "battles": "external" or "auto", "dialogs": "external" or "auto"}` |
| `act(state)` | `state` | an adventure-map action |
| `answer(question)` | `question` (only with `dialogs: external`) | `{"value": ...}`, one of `question["choices"]` |
| `battle(battle)` | `battle` (only with `battles: external`) | a battle action, or `{"type": "auto"}` |
| `notify(message)` | `game_over`, `battle_end` | nothing |

`vcmi_bridge/greedy.py` is a worked example that controls all four.

## Protocol v2 (one JSON object per line)

Every VCMI message that needs a reply gets exactly one, in order. Only what the player can see is sent (VCMI's fog-of-war callbacks).

| VCMI sends | reply | contents |
| --- | --- | --- |
| `hello` | `config` | `player`, `protocol`, `map_size` |
| `state` | adventure action | `day`, `day_of_week`, `week`, `resources`, `income`, `days_without_town`, `game`, `heroes`, `towns`, `objects`, `options`, `last_result`, `events` |
| `question` | `{"value": ...}` | `kind`, `choices: [{value, label}]`, `default`, plus kind-specific fields |
| `battle` | battle action | the battlefield and the active unit's legal options |
| `battle_end` | none | `battle_id`, `won`, `server_rejected_actions` (battle actions the server refused this game so far; should stay 0) |
| `game_over` | none | `player`, `victory`, `me`, `day` |

### Adventure map

- **Game:** facts that hold for the whole game: `map_size`, `description` (the map's description, when it has one), `victory` and `defeat` (the map's text), `targets` (the map's special victory and defeat conditions that apply to this player, each `{effect, text}` with the towns, heroes and places the player can see named), `days_without_town_limit` (when the map's defeat condition has one), `enemies` and `allies` (colours still playing), `defeated`, `day_limit` (when `--max-days` is set), `hero_cap`, `hero_cost`, `buildings_per_day`, `movement` (`land` and `sea` movement points by the speed of the slowest creature, `base_cost`, `terrain_cost` and `road_cost` of a step), `mana_per_day`, `boat_cost`, and `puzzle` once the player has visited an obelisk (`revealed_percent` of the puzzle map, and `grail`, the Grail's tile, when it is fully revealed; the game's puzzle window shows no tile before that).
- **Income and days without a town:** `income` is what the player's towns, mines and other owned objects produce per day; `days_without_town` counts days in a row without a town.
- **Thieves' Guild:** `thieves_guild` (left out without a tavern) holds the rankings the player's taverns show: `taverns`, `rankings` (per row, the colours of each place), `best_hero` and `best_creature`.
- **Heroes:** `id`, `name`, `hero_class`, `pos`, `movement` and `max_movement`, `mana` and `max_mana`, `morale`, `luck`, `level`, `experience`, `experience_to_next_level` (left out at the level limit), `specialty`, `effects` (the game's texts for the `specialty`, skills and artifacts, by key), `has_spellbook`, `max_spell_level` (the highest it can learn), `army` (each stack with its `slot`, 0 to 6), `slots_used` of `slots`, `strength` (sum of the creatures' AI values), `in_town`, `in_boat`, `artifacts`, `worn_slots` (same order), `backpack`, `equip_slots` (legal target slots per backpack artifact, free slots first), `equippable` (backpack artifacts that fit a free or swappable slot), `unequippable` (worn artifacts that can go to the backpack), `upgrades` (stacks the hero can upgrade where it stands: `slot`, `creature`, `count`, `to: [{creature, creature_id, cost}]` with the cost of the whole stack), `can_dig`, `buffs` (temporary bonuses from map objects, buildings and spells: `source` and `until`: `today`, `this week`, `N days`, `next battle`), and `frontier`: per compass direction (and level), the cheapest tile within 3 days that borders unexplored fog, with `turns`, `cost`, `movement_left`, `direction`, `unexplored` (fog tiles within 3 tiles of it) and `guarded_by` (see Objects).
- **Towns:** `built`, `unbuilt` (the next building of each town hall box: `id`, `name`, `title`, `description`, `cost`, and `needs`, the unbuilt buildings it needs directly), `can_build` (every building whose requirements are built, affordable or not, with `cost`, `income_change` per day when it changes the town's income, and `dwelling: {creature, growth, upgrade}` for creature dwellings), `recruit` (with availability, weekly `growth`, cost and destination army `into` (-1 if no slot is free)), `garrison`, `upgrades` (garrison stacks the town can upgrade, as for heroes), `for_sale` (the spellbook at the mage guild and the war machines of the town's buildings, for its heroes that may buy them: `hero`, `artifact`, `cost`), `garrison_hero`, `garrison_strength`, `built_today`, `has_shipyard`, `hire_hero` (`possible` or why not), `hire_hero_cost`, `tavern_heroes` with a tavern (the heroes the tavern offers, as their hero windows show them: `name`, `hero_class`, `level`, `specialty`, `primary`, `skills`, `army`, `strength`), and `mage_guild_spells` (the spells of each built level, as the mage guild window shows them) or `mage_guild_all_spells` with the Aurora Borealis.
- **Objects:** every visible visitable object, with `reach` keyed by hero id for the heroes that can get there: `{reachable: true, days, movement, turns, cost, movement_left}` (`days` and `turns` are the same number, 0 for today; `movement`: points the route charges, as `find_path` counts them; `movement_left`: points the hero has on arrival), `strength` (and `army`) for monsters, heroes and towns, rough guards of mines, and guards of banks the player has scouted (other guarded objects show none, as in the game's windows), `visited: true` for objects the player has visited, `visited_by` (ids of the player's heroes) for objects each hero visits once, and `dwelling` (`creature`, and `available` where the game shows it) for creature dwellings. Places say what a visit does, from the game data and never from texts of the map: `about` (the right-click description), `shows` (what a scouted place offers), `produces` (of a mine that is not the player's), `reveals` (`radius` and how many tiles in it are `unexplored`), `restores_mana`, `visit_limit` (`once`, `once per hero`, `until its bonus ends`, `once per player`, `once per player and type`), `next_reset_day`, `teaches_spell_level` (of shrines) and `visit_changes_nothing` (the player's own mines and lighthouses). A `reach` entry whose route starts a battle on an explored tile has `guarded_by`: the visible monsters, heroes and towns fought on the way, other than the object itself (`id`, `type`, `pos`, `strength`). `forecast`, in a `reach` entry for the object itself and in `guarded_by`, estimates the battle with the army left after the battles before it: one entry when the counts are known, else one against the fewest and one against the most creatures shown, each with `result` (`win`, `close` or `loss`), `losses` per creature, and `experience` or `enemy_left_percent`. Armies that are not shown have none. A hero standing in a town fights together with its garrison: both entries then hold the same forecast and name each other in `same_battle_as`. Other players' heroes add `name`, and `mana`, `morale` and `luck` when their details are shown; towns add `faction`, numeric `fort_level` (0–3) and `fort` (`none`, `fort`, `citadel`, `castle`), and `hall_level`, `gold_income` and `garrisoned_hero` when their details are shown.
- **Markets:** `markets` lists where the player can trade resources now: each of its towns with a marketplace (`type: town`, `marketplaces`: how many the player owns, which sets the rates) and each market a hero stands on (`hero`). `rates.sell.buy` is `[give, get]`: selling `give` of `sell` buys `get` of `buy`. `send_to` lists the players the market can send resources to.
- **Events:** `events` (left out when empty) lists what the player saw happen since the last state besides its own results, oldest first; in the first state of a day that includes the other players' turns. `hero_moved`: an enemy hero moving over explored tiles, one entry per hero (`id`, `player`, `hero`, `from`, `to`, `from_fog` when it came out of the fog, `into_fog` when it walked into it, `strength` when the game shows its army). `owner_changed`: an object of the player taken by another (`id`, `object`, `pos`, `owner` when the tile is explored). `battle`: a battle of the player (`pos`, `hero`, `town`, `enemy_player`, `enemy_hero`, `outcome`: `won`, `enemy_retreated`, `enemy_surrendered`, `lost`, `retreated`, `surrendered` or `draw`, `losses` and `enemy_losses` as `[{creature, count}]`, and `experience` gained). `message`: an information window (`text` without markup, `components`). `player_left`: another player won or was defeated (`player`, `victory`). `dropped`: how many events after the first 60 were left out (`count`).
- **Map:** `map` holds the player's map in the shared ASCII format of heroes-bench (map format 1, symbols in `config/ai/map-symbols.json`): `width`, `height`, `levels` (per level, one string per row, one character per tile, unexplored tiles blank) and `minimap` (`cells`, `step` and per level the rows of cells, each the most common terrain of its block with `H`, `E`, `T`, `t` drawn over it).
- **Options** are executable actions with a stable `id` and a one-line `desc`. Moves have `target`, `target_type`, `turns` and `cost` hints. The list includes affordable builds, recruits (all, half or one), stack upgrades, hero hiring, boats (at towns and at shipyards on the map), garrison transfers, hero exchanges (troops, artifacts or both, given or taken), single stacks to move, split or dismiss, artifacts to buy, put on or take off, digging, adventure spells, market trades (1, 2, 5, 10 or as many lots as the player can pay for), resources to send to another player (all, half or one), moves and `end_turn`. Each hero gets up to 60 object destinations within seven days, rotating between kinds of object, plus frontier tiles. A longer move walks today's part of the path.
- **Calendar** values start at 1. The game's configured week length determines `day_of_week` and `week` counts from the beginning of the game.
- **Decision models** get identifiers and numbers for armies, skills, spells, garrisons and visible enemy fortifications, the results of their steps today and last turn, and what they saw happen. The second question of a two-step pick keeps the details of the heroes and towns it is about and only a summary of the others. Texts come from the game data only (building names and descriptions, event texts with `...` for names), never from the map. The state gives counts of spell targets by kind. The two-step menu groups actual destinations by caster and spell and splits long lists across pages. Trades are grouped by market and resource sold, upgrades by army. Rules use objective conditions and visible coordinates without map-authored names or descriptions.

Actions are checked against `ActionExecutor::definitions()` (types and parameters) before anything else; chat models get their tools from the same list.

| action | fields |
| --- | --- |
| `move` | `hero`, `to: [x, y, z]`, any explored tile on the map (whole numbers; tiles outside the map or not explored are refused before any path is looked up). Walks today's part of the path, including boarding and leaving boats and going through monoliths and subterranean gates (the exit the path planned is taken). The result says `steps` and `arrived` |
| `cast_adventure_spell` | `hero`, `spell` (numeric id in that hero's `adventure_spells`), optional `to: [x,y,z]`. Use `targets`, `guarded` (may trigger battle) or `blind` (unknown landing). Omit `to` for untargeted spells or automatic nearest town. Each entry gives mana `cost`, plus `movement` and daily casts `remaining` when applicable. View spells return `view.objects` grouped by type and owner. |
| `build` | `town`, `building` (id from `can_build`) |
| `recruit` | `town`, `creature` (`creature_id`), `amount` (clamped to what is available and affordable). Into the garrison, or into the visiting hero when the garrison has no slot for them; result `into` |
| `transfer_army` | `town`, `hero`. Moves the town garrison into a hero visiting the town |
| `recruit_hero` | `town`, optional `hero_index` |
| `build_boat` | `object`: a town with a shipyard, or a shipyard you own |
| `exchange` | `hero`, `other`, optional `army` and `artifacts` (`give`, `take` or `none`; default `give`). `hero` walks onto `other` (or both are in one town) and troops and artifacts move in the exchange window; a hero that gives everything keeps one creature. Result: `stacks_moved`, `artifacts_moved` |
| `swap_garrison` | `town`. Swaps the visiting and garrison heroes; with one of them, it moves into or out of the garrison |
| `leave_army` | `town`, `hero`. The visiting hero leaves all but its strongest stack in the garrison |
| `trade_resources` | `market` (an entry of `markets`), `sell`, `buy` (resource names such as `wood`, `gold`), `amount` of `buy` to get; whole lots at the listed rate, as many as `sell` pays for. Result: `sold`, `bought` |
| `send_resources` | `market` (an entry of `markets`), `player` (a colour of its `send_to`), `resource`, `amount` (at most what the player has). The recipient gets an information window. Result: `sent` |
| `upgrade_creature` | `army` (hero or town id), `slot`, `creature` (needed when the stack has more than one upgrade). Upgrades the whole stack; result `cost` |
| `split_stack` | `army`, `slot`, `count` (fewer than the stack has), optional `to_slot` (an empty slot or one with the same creature) |
| `transfer_stack` | `from`, `to` (a town and its visiting or garrison hero, or two heroes in one town), `slot`, optional `count` (default the whole stack) and `to_slot`. A hero keeps at least one creature |
| `dismiss_stack` | `army`, `slot`. A hero keeps its last stack |
| `equip_artifact` | `hero`, `artifact` (from `equippable`), optional `target_slot` (defaults to the first in `equip_slots`, result `to_slot`). An artifact in the slot goes to the backpack (result `to_backpack`) |
| `unequip_artifact` | `hero`, `artifact` (from `unequippable`) |
| `buy_artifact` | `hero`, `artifact` (from the town's `for_sale`); result `cost` |
| `dig` | `hero`. Needs the hero's full movement and a tile that can be dug; result `found_grail` |
| `end_turn` | |

### Questions (`dialogs: external`)

| kind | when | choices |
| --- | --- | --- |
| `level_up` | a hero levels up | one per offered secondary skill (`label` is the skill, `current_level` the hero's level in it: `none`, `basic` or `advanced`); the question adds `hero_state` (the hero as in `heroes`) and `max_skills` |
| `commander_level_up` | a commander levels up | one per option |
| `yes_no` | e.g. "fight the guards?" | `1` yes, `0` no |
| `choose` | e.g. treasure chest: gold or experience | the `components`, numbered from 1; `0` declines when allowed |
| `acknowledge` | an information message | `0` |
| `teleport` | a hero steps onto a teleport without a planned exit | `-1` random, or an exit index (each with `pos`) |
| `recruit` | a hero visits a creature dwelling | `0` closes it. The reply may add `"recruit": [{"creature", "amount"}]` to hire first; `offers` lists the available creatures, cost and `speed` or `war_machine` |
| `university` | a hero visits a university and the player can pay for a skill it can learn | `0` closes it; each other choice learns one skill (`label`, `current_level: none`) for `cost` gold. The question adds `hero`, `hero_state`, `max_skills` and `resources` |

`yes_no`, `choose`, `acknowledge` and `recruit` questions add `resources`, and `hero_state` for the player's hero that visits the object. All but `recruit` also add `object` (`id`, `type`, `subtype`, `pos`, and `army` and `strength` when the player can see them) and `game_text`: the game's own event text that the dialog shows, with `...` for names, or empty when the text is the map's.

Decision models answer `level_up`, `university`, `choose`, `yes_no` and `recruit` (one question per creature offered: all, half, one or none). A `yes_no` with no game text, object or component to go by takes the default.

An answer that isn't one of the choices falls back to `default`. Market, tavern and hero-exchange windows (their trades are actions), universities where the hero can learn nothing the player can pay for, garrison dialogs and map-object selection are still closed automatically.

### Battles (`battles: external`)

One `battle` message per turn of each of your units:

- `my_side`, `active` (the unit to act), `round` and `turn_order` (remaining unit IDs this round).
- `terrain` lists visible hex IDs by kind (`blocked`, `moat`, `spell`, `wall`, `damaged`, `open`). Hex ID is `17*y+x` with playable columns 1–15 and rows 0–10.
- `hero` and `enemy_hero` when present include primary skills, mana and whether they cast this round. Your hero also shows school levels and `can_cast_this_round`.
- `units`: id, creature, side, `mine`, count, `ai_value` (per creature), health, `pos` (hex), attack, defense, damage, speed, `shooter`, `waited`, `moved`, `turret`. A wide unit also gives `back_hex`, a turret gives `tower_hex`. Health fields are `available_health` now, `total_health` at the start, `hp_per_creature` and `first_hp_left`. `effects` maps active spell keys to remaining rounds. `shots_left` and `retaliations_left` use -1 for unlimited. Shooters also give `melee_blocked`.
- `moves`: reachable hexes.
- `melee`: `[{target, from, preview}]`. The preview estimates damage, kills and retaliation damage as min/max pairs.
- `ranged`: targets the unit can shoot. `shot_previews` maps target IDs to damage and kill ranges and a range/wall penalty flag.
- `corpses` lists fallen stacks by ID, creature, side, ownership and hex.
- `spells` and `unit_spells` list hero and active creature spells with `id`, `name` and `targets`. Hero spells include mana `cost`. The random beneficial creature spell uses ID -1.
- Each target has a `hex` (-1 for automatic targeting). A stack target has a `unit` ID. Two-step spells also have a `source_unit` ID for the first selection. Direct damage estimates give total `damage` and `kills`. Area damage includes the IDs of affected stacks in `hits`.
- `ability_keys` gives identifiers for visible creature abilities. Decision requests use these keys for `abilities`. The `retaliated` flag records use of a limited retaliation this round.
- `can_wait`, `can_retreat`, `can_surrender`, `hero_mana`. The `surrender_cost` in gold is shown when surrender can be negotiated. The action requires enough gold.
- `last_result`: the outcome of your previous battle action.

Every listed option passes the check the server itself makes (`BattleActionType::validate`), and a reply is checked again before it is sent, so the server never refuses one (a refused action would cost the unit its turn). An invalid reply is reported in the next `last_result` and the battle AI plays that unit turn.

| action | fields |
| --- | --- |
| `move` | `hex` (from `moves`) |
| `melee` | `target`, `from` (a pair from `melee`) |
| `shoot` | `target` (from `ranged`) |
| `cast` | `spell`, `target_hex` and `source_unit` if listed in the chosen target. The same unit is asked again for its own action |
| `unit_cast` | Same fields as `cast`, taken from `unit_spells`. Uses the active creature's ability |
| `surrender` | Only when `can_surrender` is true. Pay `surrender_cost` and keep the surviving army |
| `wait`, `defend`, `retreat` | |
| `auto` | VCMI's BattleAI acts for this unit |

Every reply is checked against the listed options before it reaches the server. An invalid one is reported in the next `last_result` and that unit's turn goes to BattleAI, so a bad reply can't stall the game. Tactics phases, catapults and first aid tents always use BattleAI.

## Tests

Each test starts a headless game and prints a summary; all should report 0 failed actions.

```sh
python3 tests/probe_teleports_boats.py Maps/bench/l4p_seed2 7790 40 probe-l4p
python3 tests/probe_teleports_boats.py Maps/bench/w2p_islands 7791 90 probe-islands
python3 tests/random_options_bot.py Maps/bench/s2p_seed1 7792 30 random-options
```

`probe_teleports_boats.py` walks through monoliths and back, builds shipyards and boats and boards them. Boats are only boarded once the bot's island is explored, so use 90 days on `w2p_islands`.

### Mock AI router

`tests/mock_router.py` imitates the AI router endpoints that model opponents call (LiteLLM model list, model info and chat completions; OpenAI's `/v1/decisions`; Jev's `/api/alpha/decisions`), so tests cost nothing:

```sh
python3 tests/mock_router.py --port 4000          # then VCMI_AI_ROUTER_URL=http://127.0.0.1:4000
tests/run_cpp_tests.sh                            # C++ HttpClient and router tests (needs -DENABLE_TEST=ON)
```

Model names steer it: `error/...` fails with HTTP 500, `slow/...` waits, `refuse/...` refuses decisions, `refuseorder/...` refuses a `/v1/decisions` question until its options come in another order, `cached/...` reports prompt cache reads and writes on `/v1/decisions`, `nobreakpoints/...` refuses explicit cache breakpoints on `/openai/v1/responses`, `nocost/...` omits the cost header (`error/chat` and `slow/chat` are listed, so a model opponent starts with them). See the docstring.

For model opponents (ModelAI) it answers like a model would, so whole games run for free:

- a turn plan is a `note`, one call of every offered action tool with values taken in turn from the tool's enums, and `end_turn`; a day's first reply looks up a creature and calls `get_map` and `inspect_tile` (on up to three tiles named in the summary), and the acting reply moves each hero to a tile named in the newest summary, with `get_map` and `find_path` queued after the first move; with `--ai-messages=on` it also writes to every player it can and calls `read_messages`; dialog and battle calls pick an allowed value, and a dwelling's `recruit_creatures` asks for all it has;
- `--replay <transcript.jsonl>` plays back the replies recorded in a ModelAI transcript, in order, separately for plans, dialogs and battles (a re-run of the same map usually diverges, because the map seed differs; ModelAI then re-plans around actions that no longer fit);
- `--chat-mode note-first` answers a day's first plan call with the `note` alone, as models that send one call per reply often do, and then plays as usual;
- `--chat-mode single` sends one action per reply and never `end_turn`, so each day runs to the action limit (`maxPlanSteps`);
- on `/openai/v1/responses` it reports cached and written tokens by OpenAI's cache rules for GPT-5.6 and later, so a transcript shows how much of the prompts repeats;
- `--fail-plans` fails only turn plans, so the scripted fallback walks around while dialog and battle calls still reach the model;
- `--request-log FILE` appends every POST request (path and decoded body) to `FILE` as JSON lines, for measuring what model opponents send;
- `--decision-mode play` varies decision models' picks (ending the turn now and then, and answering with low confidence every seventh call), so decision-model and composite games run too, e.g. `--opponent red=litellm-decisions:openrouter/typesafe/jev-1.14` or `--opponent "red=composite:litellm:mock/chat-large+litellm-decisions:openrouter/typesafe/jev-1.14"`.

```sh
python3 tests/mock_router.py --port 4310 &
python3 run_match.py --external "" --max-days 30 --opponent red=litellm:mock/chat-large --opponent blue=builtin:Nullkiller2 \
  --vcmi-arg=--ai-env-file=/dev/null --vcmi-arg=--ai-router-url=http://127.0.0.1:4310
```

To test save and load headless, `vcmiclient --save-at-day 6 --save-name Saves/my-test` saves when that day's first turn starts, and `vcmiclient --headless --testsave Saves/my-test` loads it (and closes at the end, like `--testmap`).

Use `--max-days` to limit the game and `--max-seconds` to stop a stalled process.
