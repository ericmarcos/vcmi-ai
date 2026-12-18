# ASCII map comparison batches

The same-seed batches of [`PLAN-ascii-map.md`](PLAN-ascii-map.md) Part 5. They call real models, so they need the router or provider keys of the user's env file and cost money. Commands run from the repository root unless stated.

- Opponent under test: `openai:gpt-6.3-astra` at the default `low` effort; Jev as `litellm-decisions:openrouter/jev`.
- Opponent: `builtin:Nullkiller2`.
- Map `Maps/bench/s2p_seed1`; the same seeds, day cap, `--max-seconds` and parallelism in every batch of a comparison.
- Transcript entries, `results.json` and saved memory record `template_version` and `auto_maps`; the daily query cap is not recorded, so the batch name carries it.

## Switching `autoMaps`

No flag or environment variable overrides `config/ai/chat.json`, and the `CONFIG/` mount is `bundledOnly`, so the user data folder cannot replace it. `build/bin/config` links to the source `config/`, so the edit applies to every game started from this build: finish one batch before switching.

```sh
sed -i '' 's/"autoMaps" : 1,/"autoMaps" : 0,/' config/ai/chat.json   # tools only
sed -i '' 's/"autoMaps" : 0,/"autoMaps" : 1,/' config/ai/chat.json   # the shipped value
grep '"autoMaps"' config/ai/chat.json
```

`autoMaps` switches both the automatic maps of chat summaries and the adventure map of decision requests. After a batch, check that every game ran with the intended value:

```sh
grep -h '"auto_maps"' build/ai-runs/<name>/*/results.json | sort | uniq -c
```

## Baseline: `chat-v13` from `461a5db41`

```sh
git worktree add ../vcmi-chat-v13 461a5db41
git -C ../vcmi-chat-v13 submodule update --init
cmake -S ../vcmi-chat-v13 -B ../vcmi-chat-v13/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build ../vcmi-chat-v13/build -j10
cd ../vcmi-chat-v13/AI/python
VCMI_RUNS_DIR="$OLDPWD/build/ai-runs" python3 eval_batch.py --model openai:gpt-6.3-astra --versus builtin:Nullkiller2 \
  --maps Maps/bench/s2p_seed1 --seeds 1,2,3,4 --max-days 30 --max-seconds 3600 --parallel 2 --name astra-chat-v13-cap12
```

`git worktree add` does not check out submodules, which the Discord and innoextract options need. `eval_batch.py` of the worktree runs the worktree's `build/bin/vcmiclient`; `VCMI_RUNS_DIR` puts the run folders next to the others. `chat-v13` has a cap of 12 queries a day and no map tools.

## Tools only and full: `chat-v14`, cap 24

```sh
sed -i '' 's/"autoMaps" : 1,/"autoMaps" : 0,/' config/ai/chat.json
grep '"autoMaps"' config/ai/chat.json   # "autoMaps" : 0,
(cd AI/python && python3 eval_batch.py --model openai:gpt-6.3-astra --versus builtin:Nullkiller2 \
  --maps Maps/bench/s2p_seed1 --seeds 1,2,3,4 --max-days 30 --max-seconds 3600 --parallel 2 --name astra-chat-v14-tools-cap24)

sed -i '' 's/"autoMaps" : 0,/"autoMaps" : 1,/' config/ai/chat.json
grep '"autoMaps"' config/ai/chat.json   # "autoMaps" : 1,
(cd AI/python && python3 eval_batch.py --model openai:gpt-6.3-astra --versus builtin:Nullkiller2 \
  --maps Maps/bench/s2p_seed1 --seeds 1,2,3,4 --max-days 30 --max-seconds 3600 --parallel 2 --name astra-chat-v14-full-cap24)
```

## Jev with and without the adventure map

```sh
grep '"autoMaps"' config/ai/chat.json   # "autoMaps" : 1,
(cd AI/python && python3 eval_batch.py --model litellm-decisions:openrouter/jev --versus builtin:Nullkiller2 \
  --maps Maps/bench/s2p_seed1 --seeds 1,2,3,4,5,6,7,8,9,10 --max-days 60 --max-seconds 3600 --parallel 4 --name jev-v14-map)

sed -i '' 's/"autoMaps" : 1,/"autoMaps" : 0,/' config/ai/chat.json
grep '"autoMaps"' config/ai/chat.json   # "autoMaps" : 0,
(cd AI/python && python3 eval_batch.py --model litellm-decisions:openrouter/jev --versus builtin:Nullkiller2 \
  --maps Maps/bench/s2p_seed1 --seeds 1,2,3,4,5,6,7,8,9,10 --max-days 60 --max-seconds 3600 --parallel 4 --name jev-v14-nomap)
```

## Restoring the shipped value

```sh
sed -i '' 's/"autoMaps" : 0,/"autoMaps" : 1,/' config/ai/chat.json
grep '"autoMaps"' config/ai/chat.json   # "autoMaps" : 1,
```

Each batch writes `eval.json` and `eval.md` in `build/ai-runs/<name>/`; `calls_by_purpose`, `lookups`, `map_queries`, `path_queries` and `auto_maps` are in each game's `results.json`.
