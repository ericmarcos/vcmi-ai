# Idea: AI event history and on-demand memory recall

Drafted 2026-12-20 against VCMI `develop` (`chat-v20`, after PR #24). Revised 2026-12-22 after checking the first draft against saved transcripts.

## Problem

Each day in `ModelAI` starts a new chat conversation. Two pieces of memory carry over:

- `Yesterday:` (`lastTurnEvents`), discarded after one day.
- `Your notes:` (`notes`), one string of at most 800 characters that each `note` call replaces.

Enemy sightings, lost mines and battle results are therefore gone after a day unless the model copies them into its notes.

## Evidence

The main source is one 55-day game of `gpt-6.3-astra` at `medium` effort (`chat-v12` and `chat-v13`, transcript `1797369409`).

| Assumption in the first draft | Observed |
| --- | --- |
| Models skip `note` | Notes changed on 50 of 55 turns. The earlier figure of 3 of 10 days comes from two 5-day games at `low` effort. |
| 800 characters are too few | The longest note had 686 characters. |
| A mid-day `note` overwrites the plan | No day had more than one `note` call. |
| Strategy drifts between days | The goal of breaking east to find red held for weeks. Guard stacks blocked the way. |

The game shows a different problem. The model ordered a hero to the same redwood observatory on 19 days, and the hero arrived about 13 times, although the notes often recorded the visit. The observatory has `visitMode` `unlimited`, so `wasVisited` returns false and the summary never marks it as visited.

Limits of this evidence:

- It is one game of one model.
- It predates `chat-v17`, which added events seen during other players' turns.
- No transcript of a real model on `chat-v20` was found.

## Proposed design

All of it records only what the player observed, and adds no strategy advice to the prompts.

### 1. Last visit of unlimited-visit objects

Show the day of the player's last visit in the object's summary line, for example `redwoodObservatory at 30,99,0 (last visited day 19)`. State the fact only; do not say whether another visit is useful.

- `CoreAdventureAI::heroVisit` already receives the hero and the object.
- The visit days need to be stored in the save.

### 2. Persistent event history

Keep a short history in the turn summary, maintained by `ModelAI` without tool calls. `SeenEvents` already produces most of the input, which is discarded after a day.

- **Battles:** day, tile, heroes, outcome and own losses.
- **Ownership:** own towns and mines lost to other players, and towns captured.
- **Players:** eliminations.
- **Enemy heroes:** one line per hero with the last tile, estimated strength, direction into the fog and age, for example `Sandro (blue): last seen day 11 at 14,22,0, strength ~15000, 4 days ago`.

Routine moves and pickups are left out. The age is always shown, so that an old sighting does not read as a current position.

A limit in `config/ai/chat.json` sets the number of lines; 0 turns the history off. The initial target is 12 to 20 lines, about 250 to 400 tokens.

### 3. Deferred: `recall` query tool

A query without an action that shares `maxLookupsPerDay`:

- `recall(battle=<id>)`: armies, enemy primary skills, spells cast, rounds, losses and outcome.
- `recall(entity="<hero/town/player>")`: sightings, contested objects and battles over time.
- `recall(day=<n>)`: events, actions, `intent` and `notes` of that day.

Reconsider it only if games with the event history show models failing for lack of older detail. Use of optional queries varies: the `gpt-6.3-astra` game made 26 `lookup` calls, Haiku 5.5 made 1 in three games and Opus 5.5 made none in its documented games. Spells cast and starting armies also need new capture code, because `SeenEvents` records only the result of a battle.

### Dropped from the first draft

- **`strategy` field and weekly review:** the transcripts show no strategy drift, and a prompted review would steer how models plan. Prompts state goals and rules only.
- **Higher `notesMaxChars`:** no note reached the current limit.

## Effect on the benchmark

Deciding what to remember is part of what the notes measure. An automatic history reduces that difference between models. Recording observed facts is acceptable if every model gets the same history, but results with and without it are not comparable. The history therefore needs a switch and a new template version.

## Evaluation

Run the same models, maps, seeds and budgets with the history off and on, using several seeds. Include item 1 in both groups, so that the comparison measures only the history.

Win rate varies too much over a few games to be the only measure. Also compare:

- repeated visits to an object that gave nothing new;
- losses to an enemy hero seen on an earlier day;
- days on which notes changed, and their length;
- input tokens and cost per day.

## Implementation notes

- **Memory:** `ModelAI::saveMemory` and `loadMemory` store the history next to `notes`. Older saves load with an empty history.
- **Events:** store them as structured data and format them when the summary is built. `lastTurnEvents` holds formatted text.
- **Enemy sightings:** `SeenEvents::KnownHero` holds name, owner and strength. It needs the day and tile, and it is not saved today.
- **Save size:** cap the stored entries. `saveMemory` sends the whole memory to the server after each turn and battle.
- **Privacy:** the history is private to the player. Only `intent` is shown in the in-game chat.

## Order of work

1. Show the last visit of unlimited-visit objects.
2. Add the event history behind its limit.
3. Run the evaluation.
4. Decide on `recall` from the results.

## Open questions

- Should the history drop an enemy hero after a number of days, or only when the hero is defeated?
- Should decision models get the same history in their state?
