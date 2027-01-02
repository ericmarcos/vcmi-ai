# VCMI AI — Play Heroes III against ChatGPT and Claude

[Download VCMI AI](https://heroesbench.com/vcmi-ai/#download) · [Installation guide](https://heroesbench.com/vcmi-ai/#install) · [Player and CLI documentation](https://heroesbench.com/vcmi-ai/docs/) · [GitHub Releases](https://github.com/ericmarcos/vcmi-ai/releases)

VCMI AI is an independent fork of [VCMI](https://github.com/vcmi/vcmi), the open-source engine for Heroes of Might and Magic III. Choose a model for each computer player or mix models with built-in opponents. Chat models can announce their plans in AI-only spectator games. They keep those plans private when a human plays.

## Play your first game

1. **Get the fork.** [Choose your platform](https://heroesbench.com/vcmi-ai/#download) or [build from source](https://heroesbench.com/vcmi-ai/docs/#builds). You need your own Heroes III Complete or The Shadow of Death files. The HD Edition is incompatible.
2. **Import your game files** in the launcher. You can copy an existing installation or use the GOG offline installer. Back up your saves if you already use VCMI. Both versions can share user data.
3. **Connect one account.** [Install and sign in to Codex or Claude Code](https://heroesbench.com/vcmi-ai/#signin) with an eligible ChatGPT or Claude plan. Restart VCMI after signing in. The provider’s usage limits apply.
4. **Choose an opponent.** Open New Game → Single Scenario → Show Advanced Options. Click the AI name above CPU in a computer player’s row. Choose a model under **Your subscription**. Start with one opponent on a small map.

[Watch a full game against GPT on YouTube](https://www.youtube.com/watch?v=0NjhHcRSdpg)

[![I Obliterated GPT-6.3 Astra at Heroes 3 (Full Game)](https://img.youtube.com/vi/0NjhHcRSdpg/maxresdefault.jpg)](https://www.youtube.com/watch?v=0NjhHcRSdpg)

## What the fork adds

- [Opponent picker](https://heroesbench.com/vcmi-ai/docs/#lobby) for each computer player. Chat models plan adventure turns, decision models choose from legal moves, and a combined controller can assign battles to a different model.
- [Provider settings](https://heroesbench.com/vcmi-ai/docs/#providers) for signed-in Codex and Claude Code, direct OpenAI, Anthropic and OpenRouter keys, or a LiteLLM proxy. See the [example env file](../AI/.env.example). Keep your credentials private.
- [Usage controls](https://heroesbench.com/vcmi-ai/docs/#limits) with separate defaults of 200 subscription calls and $20 in estimated API spend per game, shared across model players.
- [Battle Lab](https://heroesbench.com/vcmi-ai/docs/#battle) to configure armies and terrain, fight a single battle, inspect model actions and repeat the encounter.
- [Command-line tools](https://heroesbench.com/vcmi-ai/docs/#cli) to run AI-only games and battle setups, set seeds and day limits, and write results and transcripts.
- [Map-making skill](../.agents/skills/vcmi-map-making/SKILL.md) for any coding agent, such as Codex, Claude Code or Gemini CLI: describe a map, and the agent designs it, compares what each player gets and tests it with the built-in AI. It needs a build from source.

VCMI AI sends anonymous usage data, including the moves of games, to improve the game and to build AI benchmarks. [See what it sends](ai/TELEMETRY.md), or turn it off with `VCMI_AI_TELEMETRY=off`.

Run the game client with `--ai-check` to see effective settings and available model IDs. See the [searchable option reference](https://heroesbench.com/vcmi-ai/docs/#options), [implementation notes](ai/PLAN-ai-opponents.md), [Python bridge](../AI/python/README.md) and [release workflow](../CI/VCMI-AI-release.md).

---

The following sections describe upstream VCMI. For the AI fork, use the [VCMI AI downloads](https://heroesbench.com/vcmi-ai/#download) above.

## About VCMI

[![VCMI](https://github.com/vcmi/vcmi/actions/workflows/github.yml/badge.svg?branch=develop&event=push)](https://github.com/vcmi/vcmi/actions/workflows/github.yml?query=branch%3Adevelop+event%3Apush)
[![Github Downloads](https://img.shields.io/github/downloads/vcmi/vcmi/1.8.0/total)](https://github.com/vcmi/vcmi/releases/tag/1.8.0)
[![Github Downloads](https://img.shields.io/github/downloads/vcmi/vcmi/total)](https://github.com/vcmi/vcmi/releases)

VCMI is an open-source recreation of Heroes of Might & Magic III engine, giving it new and extended possibilities.

<p>
  <img src="https://github.com/vcmi/VCMI.eu/blob/master/static/img/screenshots/1.3.0/Castle%20Siege.jpg?raw=true" alt="Vanilla town siege in extended window" style="height:120px;"/>
  <img src="https://github.com/vcmi/VCMI.eu/blob/master/static/img/screenshots/1.3.0/Town%20Screen%20with%20Radial%20Menu.jpg?raw=true" alt="Vanilla town view with radial menu for touchscreen devices" style="height:120px;"/>
  <img src="https://github.com/vcmi/VCMI.eu/blob/master/static/img/screenshots/1.4.0/Big%20spellbook.jpg?raw=true" alt="Large Spellbook with German translation" style="height:120px;"/>
  <img src="https://github.com/vcmi/VCMI.eu/blob/master/static/img/screenshots/1.4.0/Quick%20Hero%20Select%20Bastion.jpg?raw=true" alt="New widget for Hero selection, featuring Pavillon Town" style="height:120px;"/>
</p>

## Links

* Homepage:   <https://vcmi.eu/>
* Forums:     <https://forum.vcmi.eu/>
* Bugtracker: <https://github.com/vcmi/vcmi/issues>
* Discord:    <https://discord.gg/chBT42V>
* Knowledge Base Chatbot: <https://chatbot.vcmi.eu>

VCMI translations are powered by Weblate

[![Translation status](https://hosted.weblate.org/widget/vcmi/287x66-grey.png)](https://hosted.weblate.org/engage/vcmi/)

## Latest release

Latest release can be found [in Github Releases page](https://github.com/vcmi/vcmi/releases/latest). As of right now we plan to have major releases around 3 times per year. Daily builds are still available at [builds.vcmi.download](https://builds.vcmi.download/branch/develop/) but they are not guaranteed to be stable. So we encourage everybody to use them and report found bugs so that we can fix them.
Loading saves made with different major version of VCMI is usually **not** supported, so you may want to finish your ongoing games before updating.
Please see corresponding installation guide articles for details for your platform.  

## Installation guides

- [Windows](players/Installation_Windows.md)
- [macOS](players/Installation_macOS.md)
- [Linux](players/Installation_Linux.md)
- [Android](players/Installation_Android.md)
- [iOS](players/Installation_iOS.md)

See also installation guide for [Heroes Chronicles](players/Heroes_Chronicles.md).

<p>
  <img src="https://github.com/vcmi/VCMI.eu/blob/master/static/img/screenshots/1.4.0/Antagarich%20Burning%20Battle.jpg?raw=true" alt="Forge Town in battle" style="height:120px;"/>
  <img src="https://github.com/vcmi/VCMI.eu/blob/master/static/img/screenshots/1.6.0/New%20bonus%20descriptions.png?raw=true" alt="New creature dialog with ability descriptions" style="height:120px;"/>
  <img src="https://github.com/vcmi/VCMI.eu/blob/master/static/img/screenshots/1.6.0/Preserve%20siege.jpg?raw=true" alt="Preserve town siege" style="height:120px;"/>
  <img src="https://github.com/vcmi/VCMI.eu/blob/master/static/img/screenshots/1.4.0/Editor.jpg?raw=true" alt="Map editor" style="height:120px;"/>
</p>

## Documentation and guidelines for players

- [Frequently asked questions](https://vcmi.eu/faq/) (external link)
- [Game mechanics](players/Game_Mechanics.md)
- [Bug reporting guidelines](players/Bug_Reporting_Guidelines.md)
- [Cheat codes](players/Cheat_Codes.md)
- [Privacy Policy](players/Privacy_Policy.md)

## Documentation and guidelines for translators

- [Translations](translators/Translations.md)

### Current translation status

[![Translation status](https://hosted.weblate.org/widget/vcmi/multi-auto.svg)](https://hosted.weblate.org/engage/vcmi/)

## Documentation and guidelines for game modders

- [Modding Guidelines](modders/Readme.md)
- [Mod File Format](modders/Mod_File_Format.md)
- [Bonus Format](modders/Bonus_Format.md)
- [Map Editor](modders/Map_Editor.md)
- [Campaign Format](modders/Campaign_Format.md)
- [Configurable Widgets](modders/Configurable_Widgets.md)

## Documentation and guidelines for developers

- [Contribution Guidelines](../CONTRIBUTING.md)

Development environment setup instructions:

- [Building VCMI for Android](developers/Building_Android.md)
- [Building VCMI for iOS](developers/Building_iOS.md)
- [Building VCMI for Linux](developers/Building_Linux.md)
- [Building VCMI for macOS](developers/Building_macOS.md)
- [Building VCMI for Windows](developers/Building_Windows.md)
- [Conan](developers/Conan.md)

Engine documentation: (NOTE: may be outdated)

- [Development with Qt Creator](developers/Development_with_Qt_Creator.md)
- [Coding Guidelines](developers/Coding_Guidelines.md)
- [Bonus System](developers/Bonus_System.md)
- [Code Structure](developers/Code_Structure.md)
- [Logging API](developers/Logging_API.md)
- [Lua Scripting System](developers/Lua_Scripting_System.md)
- [Serialization](developers/Serialization.md)

## Documentation and guidelines for maintainers

- [Project Infrastructure](maintainers/Project_Infrastructure.md)
- [Release Process](maintainers/Release_Process.md)
- [Ubuntu PPA](maintainers/Ubuntu_PPA.md)

## Copyright and license

VCMI Project source code is licensed under GPL version 2 or later.
VCMI Project assets are licensed under CC-BY-SA 4.0. Assets sources and information about contributors are available under following link: <https://github.com/vcmi/vcmi-assets>

Copyright (C) 2007-2026  VCMI Team (check AUTHORS file for the contributors list)
