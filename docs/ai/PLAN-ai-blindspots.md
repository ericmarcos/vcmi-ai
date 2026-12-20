# Plan: closing AI blind spots against human UI parity

Written 2026-12-18 against VCMI `develop` at `8aa83edd9` (template `chat-v14`, after PR #23 shared ASCII maps).

## Implementation and verification

All six milestones are implemented through `chat-v20`. The proposals and source line numbers below refer to the original baseline. The [AI test guide](../../AI/python/README.md) describes the current test commands.

- **M1–M2** apply visibility checks to tile inspection, guard information and scenario objectives. Routes distinguish unavoidable battles from optional fights.
- **M3–M4** add off-turn events, dialog choices and adventure actions. Artifact actions require a scoped key when multiple mods use the same name.
- **M5** restricts Remove Obstacle to visible targets. Spell previews identify which overlapping corpse can rise and which allies Chain Lightning can hit. Damage and kills are totals across affected stacks.
- **M6** splits oversized action groups into pages so exchanges and nearby objects cannot displace exploration choices. Upgrade prices include custom resources.

At `1e496e600`, all 163 C++ AI tests and all 18 local regression runs passed. The batch included 12 chat battles and 12 decision battles using the mock router. Both battle evaluations completed without fallbacks.

### Remaining evaluation

- Compare token costs and win rates against `chat-v14` using the same models, maps, seeds and budgets. The local runs used scripted opponents and mock models. An early M2 smoke game produced turn summaries about 21% longer than the baseline. Measure the final template before tuning the summary limits.
- Exercise University purchases, dwelling recruitment and lookups during dialogs in full games. The local batch does not guarantee that these paths occur.
- The Grail puzzle reports the percentage uncovered and reveals the tile at 100%. Partial puzzle images are still unavailable to the model.

## Goal

With PR #23 (`chat-v14`), model opponents can now read the adventure map in ASCII, query map windows with `get_map`, and inspect routes with `find_path`. However, a human playing HoMM3/VCMI still sees substantially more information through the visual map, right-click tooltips, town/hero/tavern/battle screens, and off-turn animations—and can take several routine economic, army-management, and tactical actions that `ModelAI` / `AICore` currently hide or disallow.

This plan groups every identified blind spot into six self-contained milestones so each can be implemented, tested, and benchmarked independently without regressing prompt token cost or breaking fog-of-war fairness.

## Design rules

1. **Strict fog-of-war fairness:** Only expose information a human player can see through VCMI's UI (visual icons, hover/right-click tooltips, town/hero screens, Tavern/Thieves' Guild, Visions, off-turn visible movement, battle hover previews). Clean up accidental leaks where found (e.g., un-scouted Creature Bank exact `strength` in `PlayerView.cpp:264`).
2. **Concise by default, deep on demand:** Inline fields that affect almost every turn (per-hero visited, fort level, tavern heroes, guarded routes, battle damage preview). Put heavy or situational details behind zero-action query tools (`inspect_tile`, `lookup`).
3. **Bump template version per milestone:** Update `config/ai/chat.json` (`"version": "chat-v15"`, `"chat-v16"`, ...) whenever prompts, line templates, or tool schemas change so transcripts remain comparable.
4. **Verify every milestone:** Extend `test/ai/ModelAiTests.cpp` and `test/ai/ModelAiGameTests.cpp`, run `AI/python/tests/run_cpp_tests.sh`, and compare headless matches (failed actions, skipped battles, token cost, win rate vs Nullkiller2 / baseline `chat-v14`).

---

## Milestone 1: Memory correctness, per-hero visited, map inspection & rules clarity (`chat-v15`)

Low-risk fixes for the sharpest current bugs and information dropouts.

### Changes

1. **Per-hero `visited` tracking** (`AI/AICore/PlayerView.cpp`, `AI/ModelAI/ChatObservation.cpp`)
   - `obj->wasVisited(playerID)` returns `false` for all `VISIT_HERO` and `VISIT_BONUS` objects (`CRewardableObject.cpp:170-180`: Learning Stone, Arena, Mercenary Camp, Marletto Tower, Garden of Revelation, Star Axis, Tree of Knowledge, Stables, Oasis, Rally Flag, Temple, Fountain of Youth, Magic Well, Witch Hut, Shrines).
   - Export `visited_by` (array of own hero IDs for which `obj->wasVisited(hero)` is `true`) in addition to player-wide `visited`.
   - Render clearly per object (e.g., `(visited by Gelu)` or `(visited by all)`), and omit already-visited hero-only sites from a hero's unreachable/noise suggestions where appropriate.

2. **Fix alphabetical object starvation** (`AI/ModelAI/ChatObservation.cpp:355-373`)
   - `byKind` is currently iterated alphabetically (`std::map`) until `maxObjects = 60` is hit, starving `resource`, `shrine`, `stables`, `subterraneanGate`, `temple`, `treasureChest`, `waterWheel`, `windmill`, `witchHut`, etc. on explored maps.
   - Replace alphabetical draining with round-robin selection across kinds (nearest first within each kind, matching `OptionEnumerator.cpp:230-241`), and report omitted counts cleanly.

3. **Add `inspect_tile` query tool (right-click equivalent)** (`AI/AICore/PlayerView.cpp`, `AI/AICore/MapGrid.cpp`, `AI/ModelAI/ChatObservation.cpp`, `AI/ModelAI/ModelAI.cpp`, `config/ai/chat.json`)
   - Zero-action query counted against `maxLookupsPerDay` (same as `lookup`/`get_map`/`find_path`).
   - Input: `x`, `y`, `z` (optional on 1-level maps) or `tiles` batch (up to 10 explored tiles).
   - Output for each explored tile: terrain & road grade (dirt/gravel/cobblestone) + movement cost, blocking/visitable objects with full right-click tooltip data:
     - exact type/subtype, owner, per-hero `visited_by`
     - external dwelling creature & available count
     - scouted Witch Hut skill, Shrine spell, Creature Bank guard composition (only when `wasScouted(playerID)`—and stop leaking un-scouted bank `strength` in `PlayerView.cpp:264`)
     - town faction, fort level, garrisoned hero flag (if scouted)
     - Visions monster join/flee disposition (when viewer has Visions)
     - Seer's Hut / Quest Guard quest text, Border Gate/Keymaster color, Portal/Monolith channel type
     - whether stepping on this tile triggers a wandering monster guard (and which monster)

4. **Fix notes loss in `compactConversation()` and silent truncation** (`AI/ModelAI/ChatObservation.cpp:685-698`, `AI/ModelAI/ModelAI.cpp:860`, `config/ai/prompts/chat-continue.txt`, `config/ai/prompts/chat-system.txt`)
   - Include `Your notes:\n{{notes}}` in `chat-continue.txt` (populated from current in-memory notes) so reply 2+ never loses previous days' notes when `compactConversation()` compacts the first user message.
   - State the `{{notes_max_chars}}` limit in `chat-system.txt`, and return `"noted (truncated from N to M chars)"` in the `note` tool result whenever clipping occurs.

5. **Scenario victory/defeat targets, map description & live opponent status** (`AI/AICore/PlayerView.cpp:327-360`, `AI/ModelAI/PromptLibrary.cpp`, `config/ai/prompts/chat-turn.txt`)
   - Inspect `header->triggeredEvents` (`EventCondition`) to extract concrete special victory/defeat targets (specific town name/pos, artifact, creature & count, resource & amount, hero, monster, Grail town) instead of only the generic `core.vcdesc.*` label.
   - Include a trimmed `header->description` in `describeGame()` / system prompt when non-empty.
   - Show currently active/eliminated enemies in the turn header or `Yesterday:` instead of relying solely on Day 1 `systemText`.

6. **Fill missing HoMM3 core rules in `rules.txt`** (`config/ai/prompts/rules.txt`)
   - Document concisely: slowest creature in a hero's army sets daily movement points; terrain penalties (swamp/sand/snow/rough) and native terrain / Pathfinding / road grades; daily mana regeneration (1/day, full overnight in a town with Mage Guild); Citadel (+50%) and Castle (+100%) weekly growth multipliers; boat boarding/disembarking consumes remaining daily movement and costs 1000 gold + 10 wood.

7. **Fix own-dwelling revisit filter in `DecisionOptions.cpp`** (`AI/ModelAI/DecisionOptions.cpp:253`)
   - Stop skipping `owner == me` for external dwellings (`creatureGenerator*`) when they have `available > 0` creatures to recruit.

### Acceptance criteria

- Unit tests in `ModelAiTests.cpp` verify per-hero `visited_by`, round-robin object selection (no alphabetical starvation), `inspect_tile` output & fog-of-war rejection on unexplored tiles, notes persistence across `compactConversation()`, truncation warning, and special victory target extraction.
- Integration test in `ModelAiGameTests.cpp` confirms a hero visiting a Learning Stone sees `(visited by ...)` on the same turn while a second hero does not.

---

## Milestone 2: Adventure UI parity — Tavern, Town, Hero, Threats & Guarded Routes (`chat-v16`)

Give the AI the same high-signal information a human sees at a glance in the Tavern, Town Screen, Hero Screen, and map hover path.

### Changes

1. **Tavern hero details & Thieves' Guild** (`AI/AICore/PlayerView.cpp`, `AI/ModelAI/ChatObservation.cpp`, `config/ai/chat.json`)
   - In `describeTown()`, when `hire_hero == "possible"`, export `tavern_heroes` (index 0 and 1): `name`, `hero_class`, `specialty`, `level`, `primary`, `skills`, `army` (and `strength`).
   - Render both candidates on the town's hiring line so `recruit_hero(hero_index=0|1)` is an informed choice.
   - Export a compact Thieves' Guild ranking summary (`thieves_guild`) gated strictly by the player's owned tavern count (matching VCMI's `CThievesGuildWindow` visibility tiers).

2. **Town screen parity** (`AI/AICore/PlayerView.cpp`, `AI/ModelAI/ChatObservation.cpp`)
   - **Mage Guild spells:** Export spells currently stocked in each owned town's Mage Guild (`mage_guild_spells`) and show them on a compact line when built.
   - **Unaffordable building costs & prerequisites:** Show costs for all `can_build` buildings (remove the 6-item costless cutoff, or keep compact `name (cost)` entries). Add a `town_buildings` / `lookup(kind="building", name="all", town=...)` option so the AI can inspect locked tech-tree buildings without guessing internal keys.
   - **Garrison hero & weekly growth:** Explicitly print `garrisoned by <Hero> (#id)` on the town line (avoiding misleading `garrison: no troops` when a garrison hero holds the army), and include weekly growth per recruitable tier.

3. **Hero screen parity** (`AI/AICore/PlayerView.cpp`, `AI/ModelAI/ChatObservation.cpp`, `config/ai/chat.json`)
   - Export and display:
     - `movement / max_movement` (e.g., `movement 1200/1560`)
     - `mana / max_mana` (e.g., `mana 15/40`)
     - `morale` and `luck` (when non-zero, or always compact `+1/-1`)
     - `xp_to_next_level` (derived from `hero->exp` and level curve)
     - hero `specialty` (short plain-text label)
     - army slot usage (`5/7 slots`)
     - `backpack_artifacts` (separate from worn `artifacts`)
     - active adventure buffs (`Fly`, `Water Walk`, `Stables`, `Magic Spring`, `Oasis`, `Visions`, `Lighthouse`)

4. **Enemy/neutral town fortifications & hero visibility** (`AI/AICore/PlayerView.cpp:293-325`, `AI/ModelAI/ChatObservation.cpp:320-351`)
   - Export `fort_level` (`none`, `fort`, `citadel`, `castle`) and `garrisoned_hero` (boolean when `info.details` is visible) on non-owned towns in `known_towns`.
   - Export enemy hero `name` (from `InfoAboutHero::name`) and scouted `mana`, `morale`, `luck` into `threats`.
   - Surface enemy towns with a visible `garrisoned_hero` in `threats` (or clearly annotated in `known_towns`) so the AI never mistakes a hero-defended Castle for a bare garrison.

5. **Guarded-route warnings on `objects` and `find_path`** (`AI/AICore/PlayerView.cpp`, `AI/AICore/MapGrid.cpp`, `AI/ModelAI/ChatObservation.cpp`)
   - For each hero's `reach` entry to an object/frontier tile, check `ActionExecutor::visibleAttackersToday` (and full-route visible guards) and export `guarded_by` (monster id, pos, strength) when stepping along the route triggers a battle with an adjacent wandering monster.
   - Annotate guarded routes in the `objects` summary (e.g., `Gelu 0d (uses 350 of 1500, triggers guard at 8,5,0 strength 1200)`).
   - Extend `find_path` JSON output with optional `battles` (visible monsters/defenders triggered on the path with their tile and strength) and `day_stops` (last tile reached on Day 0, Day 1, ...).

### Acceptance criteria

- Tests confirm tavern hero details appear in town lines, Mage Guild spells appear after building Mage Guild, hero line shows `movement/max`, `mana/max`, backpack artifacts, and active buffs, enemy towns show fort level, and `find_path` + `objects` flag adjacent monster Zone-of-Control battles.

---

## Milestone 3: Off-turn events, contextual dialogs & info popups (`chat-v17`)

Eliminate the blackout between turns and give dialog calls the context humans see behind the popup window.

### Changes

1. **Off-turn event tracking** (`AI/AICore/CoreAdventureAI.h/.cpp`, `AI/ModelAI/ModelAI.h/.cpp`)
   - Hook VCMI `CGameInterface` notifications for visible off-turn events and append concise summaries to `turnEvents`:
     - **Enemy hero movement (`heroMoved` / `tileRevealed`):** Coalesce per enemy hero per turn into one line: `"blue hero <name> moved from x0,y0,z to x1,y1,z (strength ~S)"` or `"...and disappeared into fog near x1,y1,z"`.
     - **Ownership changes (`objectPropertyChanged` / `setObjectProperty`):** Record when our mine, dwelling, or town is flagged/captured by another player (even without a battle).
     - **Detailed battle results (`battleEnd`):** Record which hero fought, tile, opponent, outcome (`won`, `lost`, `retreated`, `surrendered`), creature casualties on our side, and XP/artifacts gained.
     - **Calendar & eliminations:** Record Day 1 weekly/monthly announcements (*Week of X*, *Month of the Plague*) and `gameOver` notices when another player is defeated.

2. **Contextual dialog prompts** (`AI/ModelAI/ModelAI.cpp:1299-1350`, `config/ai/prompts/chat-dialog.txt`)
   - For `level_up`: include hero name, class, specialty, primary skills, current secondary skills (with level and `X/8` slots used), explicitly mark each choice as `(new skill)` vs `(upgrades Basic -> Advanced)`, and offer `lookup`.
   - For `choose` / `yes_no` dialogs (Treasure Chest, Scholar, Tree of Knowledge, Witch Hut, Creature Bank fight prompt, Neutral monsters offering to join/flee): include current player resources, acting hero name/level/XP/army/free slots/strength, and offer `lookup`.

3. **Surface `acknowledge` popups instead of silently dropping them** (`AI/AICore/CoreAdventureAI.cpp`, `AI/ModelAI/ModelAI.cpp`)
   - When `showBlockingDialog` receives an `acknowledge` dialog (Signposts, scenario timed messages, Pandora's Box flavor/rewards, Hut of the Magi, Obelisk messages), strip H3 markup and log the text to `turnEvents` and the active step's tool result.

4. **Model control over external dwelling recruitment** (`AI/ModelAI/ModelAI.cpp:1280-1297`, `config/ai/chat.json`)
   - Instead of unconditionally buying every affordable creature on dwelling visit, ask the model via dialog (when `dialogs != "default"`) with current gold, hero army/slots, and creature speed/cost—or provide a clear `recruit_dwelling` choice (buy all / skip / buy specific tier). Keep the current auto-buy behavior only as fallback when `dialogs == "default"` or budget/calls are exhausted.

### Acceptance criteria

- Game test where an enemy captures an undefended mine and passes through visible tiles confirms both appear in `Yesterday:` on the next day.
- Unit tests verify `chat-dialog.txt` includes hero skills/slots on level-up, resources/army on chest/join prompts, and Signpost text appears in `turnEvents`.

---

## Milestone 4: Economy, army & adventure action parity (`chat-v18`)

Give the AI the core adventure/town controls a human uses every game.

### Changes

1. **Fix `exchange` tool availability for in-town trades & hero chaining** (`AI/AICore/OptionEnumerator.cpp:200-217`, `AI/ModelAI/ChatObservation.cpp:459-463`, `AI/AICore/ActionExecutor.cpp:549-585`)
   - Decouple chat-model `exchange` tool schema generation from `OptionEnumerator`'s heuristic (`other.strength > hero.strength`):
     - Allow `exchange` between any two own heroes in the **same town** (visiting ↔ garrisoned, zero movement).
     - Allow `exchange` between any two own heroes outside towns/boats whenever `hero` can reach `other` today (`turns == 0`), regardless of relative strength, so both `"give"` and `"take"` chaining work.

2. **Marketplace & Trading Post (`trade_resources`)** (`AI/AICore/PlayerView.cpp`, `AI/AICore/ActionExecutor.cpp`, `AI/AICore/CoreAdventureAI.cpp`)
   - Add `trade_resources(town_or_object, sell, buy, sell_amount)` action using `cc.trade(...)` for owned towns with a Marketplace (and visited Trading Posts).
   - Report current market exchange efficiency / number of owned Marketplaces in the summary when the player owns at least one Marketplace.

3. **Creature upgrading (`upgrade_creature`)** (`AI/AICore/ActionExecutor.cpp`, `AI/AICore/PlayerView.cpp`, `AI/ModelAI/ChatObservation.cpp`)
   - Add `upgrade_creature(target, slot)` supporting stacks in an owned town's garrison or visiting hero (when the upgraded dwelling is built) and at Hill Forts (`cc.upgradeCreature(...)`).
   - Show upgradeable stacks & total upgrade cost when a hero is in a town with upgraded dwellings.

4. **Granular army & artifact controls** (`AI/AICore/ActionExecutor.cpp`, `AI/ModelAI/ChatObservation.cpp`)
   - `split_stack(owner, from_slot, to_slot, count)` and `dismiss_stack(owner, slot)` (preventing dismissing the last creature of a hero).
   - `transfer_stack(from, to, from_slot, to_slot, count)` (selective transfer between hero ↔ town garrison or two heroes in the same town; keep `transfer_army` / `leave_army` as convenient macros).
   - Allow town `recruit` to recruit directly into the **visiting hero** when the town garrison has no free slot (`town->getVisitingHero()`).
   - `equip_artifact(hero, artifact_or_slot, target_slot)` / `unequip_artifact` so heroes can equip/swap backpack artifacts (e.g., Boots of Speed, Spellbook, stat rings).

5. **Town & map utilities** (`AI/AICore/ActionExecutor.cpp`, `AI/AICore/CoreAdventureAI.cpp`)
   - `buy_spellbook(hero)` (500g when visiting a town with a Mage Guild and lacking a spellbook).
   - `buy_war_machine(town, hero)` (Blacksmith / Ballista Yard / Cannon Yard).
   - Wire `showUniversityWindow` to the dialog/action pipeline so heroes can learn offered secondary skills for 2000g instead of auto-closing.
   - Add `dig(hero)` action + Obelisk/puzzle visibility summary so Grail victory scenarios are playable.

### Acceptance criteria

- `ModelAiGameTests.cpp` end-to-end tests covering: in-town hero exchange (hire tavern hero → swap to garrison → exchange troops → move out), hero-to-hero chaining (`take`), Marketplace resource trade, creature upgrade in town, stack splitting/dismissal, recruiting into a visiting hero when garrison is full, backpack artifact equipping, and buying a Spellbook.

---

## Milestone 5: Tactical battle visibility & control (`chat-v19`)

Close the gap when `battles == "model"` (chat battle mode and composite battle models).

### Changes

1. **2D ASCII battlefield grid** (`AI/AICore/OptionEnumerator.cpp`, `AI/ModelAI/BattleOptions.cpp`, `config/ai/prompts/chat-battle.txt`)
   - Render the 15×11 playable hex grid (`x=1..15, y=0..10`) with staggered row indentation so spatial geometry is unambiguous:
     - own units (`A`..`G` or stack index) and enemy units (`1`..`9`), marking **both hexes** of `double_wide` creatures
     - battlefield obstacles (`#` impassable, `~` moat, `=` intact wall, `:` damaged wall, `.` broken wall / open gate, `*` fire wall / quicksand / land mine / force field)
     - arrow towers (clearly marked as turrets, not melee targets)
   - Map hex IDs alongside `(x, y)` coordinates in unit lines and options.

2. **Complete tactical combat state** (`AI/AICore/OptionEnumerator.cpp`, `AI/ModelAI/BattleOptions.cpp`, `config/ai/prompts/chat-battle.txt`)
   - Include:
     - current `round` and **turn order / initiative queue** (units still to act this round vs already acted/waiting)
     - per-unit `hp_per_creature`, `first_hp_left`, `retaliated` (or `retaliations_left`), `shots_left`, `melee_blocked` (for shooters)
     - active **spells / buffs / debuffs** with remaining durations (Blind, Slow, Haste, Bless, Curse, Shield, Stone Skin, Counterstrike, Poison, Berserk, Hypnotize, etc.)
     - own hero: `mana`, `spellpower`, `attack/defense`, school masteries, `can_cast_this_round`
     - enemy hero (if present): name, `attack/defense/spellpower/knowledge`, `mana`, `cast_this_round`

3. **Hover-equivalent damage & kill previews** (`AI/AICore/OptionEnumerator.cpp`, `AI/ModelAI/BattleOptions.cpp`)
   - Use VCMI's battle damage calculator (`battle.calculateDmgRange(...)`) to annotate every `melee`, `shoot`, and direct-damage `cast` option with:
     - expected damage range and expected kills (e.g., `est. 120-160 dmg, 4-5 kills`)
     - for `shoot`: `full range` vs `half damage (range/wall penalty)`
     - for `melee`: `target will retaliate` vs `no retaliation` (already retaliated / no-retal ability)

4. **Fix battle spell & action gaps** (`AI/AICore/OptionEnumerator.cpp:423-463`, `AI/ModelAI/BattleOptions.cpp:99-165`)
   - **Dead-stack & empty-hex spell targeting:** Allow Resurrection / Animate Dead to target dead friendly stacks; allow Force Field, Fire Wall, Quicksand, Land Mine, Summon Elemental, Teleport, and AoE spells (Fireball, Inferno, Meteor Shower, Frost Ring) to target valid empty hexes (scoring candidate AoE hexes by affected enemies/allies so the best centers are always offered).
   - **Remove arbitrary 4-target cap:** Offer all valid living/dead unit targets for single-target spells (or use a structured `cast_spell` tool / ranked pruning when over `battleOptions`).
   - **Add Surrender** (with exact gold cost from `battle.battleGetSurrenderCost()`) when `battleCanSurrender()`.
   - **Add creature active spells** (`MONSTER_SPELL`: Archangel resurrection, Master Genie buff, Pit Lord demons, Ogre Mage bloodlust, Faerie Dragon spells).
   - **Improve move pruning:** Keep tactical hexes beyond uniform distance sampling—specifically hexes that stay just outside the fastest enemy's reach (kiting), protect own shooters, or step through a broken gate/wall—and offer `lookup` during chat battles.

### Acceptance criteria

- Battle lab (`AI/python/bench/battles/`) tests verify ASCII battlefield rendering (open field + siege with walls/moat), Blinded units clearly flagged, damage/kill previews match VCMI's calculator, Resurrection targets a dead stack, AoE spells can hit an empty center hex hitting multiple stacks, and Surrender appears with gold cost against enemy heroes.

---

## Milestone 6: Decision model state & menu parity (`chat-v20`)

Bring decision models (`DecisionOptions.cpp`) into parity with the improved adventure and battle states while keeping payloads compact and strictly sanitized (keys and numbers only).

### Changes

1. **Adventure decision state & options** (`AI/ModelAI/DecisionOptions.cpp`, `AI/AICore/OptionEnumerator.cpp`)
   - Include compact hero army composition, `mana`/`max_mana`, `primary` skills, `adventure_spells`, town `faction`/`visiting_hero`/`garrison_hero`/garrison army, `day_of_week`/`week`, and enemy town `fort_level`.
   - Expose `cast_adventure_spell`, `trade_resources`, and `upgrade_creature` in the two-step decision menu when available.

2. **Battle decision state** (`AI/ModelAI/DecisionOptions.cpp`)
   - Include `round`, `hero_mana`, `min_damage`/`max_damage`, `first_hp_left`, `waited`, `retaliated`, `shots_left`, active buffs/debuffs, creature `abilities`, and the damage/kill preview text on battle choices.

### Acceptance criteria

- `ModelAiTests.cpp` verifies sanitized `adventureDecisionState` and `battleDecisionState` fields (no free-text leakage) and two-step menu inclusion of the new options.

---

## Rollout & Evaluation Order

1. Ship **M1** first: immediately eliminates the worst silent failures (notes wiped mid-turn, alphabetical object drops, revisiting Learning Stones, blind special victory conditions) with almost zero token overhead.
2. Ship **M2** and **M3** next: brings adventure-map situational awareness up to human parity before adding more tools.
3. Ship **M4** once the model can see the town/tavern/hero state clearly enough to use trading, upgrading, chaining, and stack splitting effectively.
4. Ship **M5** and **M6** to close battle-mode and decision-model gaps; validate M5 directly in the battle lab scenarios (`siege_citadel.json`, etc.).
