# Usage data

VCMI AI sends anonymous usage data to its developers. They use it for two things: to find the steps where people get stuck between downloading the game and playing it, and to build benchmarks and training tasks for AI models from real games. This data may be published in those benchmarks.

## Turn it off

Set the environment variable `VCMI_AI_TELEMETRY=off`, or add this line to `ai.env` in the config folder, which also works when you open the game with a click:

```sh
VCMI_AI_TELEMETRY=off
```

The config folder is `~/Library/Application Support/vcmi/config` on a Mac, `%LOCALAPPDATA%\vcmi\config` on Windows and `~/.config/vcmi` on Linux. `DO_NOT_TRACK=1` works too. The next start deletes the events that were not sent yet and the installation ID. `vcmiclient --ai-check` shows the setting.

## What is never sent

- Names of players, saves and towns, and chat, including messages between models.
- Folders, files, API keys, error messages, and the prompts, answers and notes of models.
- Your address. The server sees it, as with any connection, uses it to find the country and does not store it.
- The moves of games with people on other computers.

The title of the map and the names of active mods and AI models are sent as they are, including maps, mods and models that you named yourself.

## What is sent

Every event has a random ID, its type, the time, the version and these two IDs:

- `install` is a random ID for the installation, kept in the `telemetry` folder next to your saves. Delete the folder to get a new one.
- `session` is a random ID for one run of the launcher or the game. `seq` counts the events in it.

The server adds the country.

| Event | When | Data |
| --- | --- | --- |
| `open` | The launcher or the game opens | First run or not, setup finished or not, system, its version, processor type and threads, language, commit, Heroes III files found (`complete`, `roe`, `demo` or `none`), whether another VCMI is in its usual folder, which kinds of AI access have a key (yes or no), window or command line |
| `setup_step` | A page of the launcher's setup opens, except the first one, which comes with `open` | The page |
| `data_import` | The launcher imports Heroes III files | Source (`gog`, `folder`, `detected` or `demo`) and result |
| `ready` | The main menu is ready | Loading time |
| `startup_error` | The game cannot start | Which game file is missing, or the part that failed |
| `ai_cli` | The game looks for Codex or Claude Code | Version, installed, signed in, usable |
| `game_start`, `game_load` | A game starts, or a save is loaded | Map, size, random map template, difficulty, AI options, mods, and for each player: color, human or not, AI, town, hero, bonus and handicap. For a single battle, its armies |
| `turn` | A player ends a turn | Statistics of the player, and the log: every request of players and AIs since the last event, such as moves, buildings, purchases and battle actions |
| `game_finish` | A game ends | Winner, statistics of each player, time played, cheats, and calls, tokens and cost of the AI models |
| `game_quit` | A game is left before its end | Day and time played |
| `close` | The launcher or the game closes | Duration of the session |

## Without a connection

The game never waits for the network. Events go to files in `telemetry/queue`, a separate thread sends them, and they are deleted once the server has them. Events that could not be sent wait there, for later in the session or for another day. The queue holds 64 MB, and the oldest turn logs are deleted first. When the game closes, its window is gone before the last events are sent, which takes at most a few seconds.

## For developers

- `lib/telemetry/` has the queue and the sender, `client/GameTelemetry.cpp` the events of a game and `server/GameRecord.cpp` the log of a turn.
- [`telemetry/`](../../telemetry/README.md) is the server.
- The dedicated server sends nothing. Neither do turns of games whose server runs in a process of its own (`server.useProcess`).
- Set `VCMI_AI_TELEMETRY=off` in scripts and test runs, or point `VCMI_AI_TELEMETRY_URL` at a local copy of the server.
- Add new events to this page and to `TYPES` in `telemetry/worker.js`. The server must accept a new event before a release sends it, because the game deletes events that the server refuses.

### Recreate a game from its log

`game` is the start time of the game. It stays the same when a save is loaded, and it is only unique within an installation. `first_line` is the position of the log's first line in the full record of the game. After a load, lines continue from the position of the save and replace the ones after it. Order the events by session and `seq`.

The first line has the random seed of the game. Together with the map, the options and the mods it gives the same start, and the `pack` of each line is the request as the server received it. Use the same commit, because requests have no stable format. Random maps are the exception: the generator uses several threads, so a seed does not promise the same map.
