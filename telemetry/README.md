# Telemetry server

A Cloudflare Worker that receives the [usage data of VCMI AI](../docs/ai/TELEMETRY.md). Events go to a D1 table and the logs of turns to an R2 bucket.

## Deploy

You need the Cloudflare account of heroesbench.com, with R2 turned on.

```sh
cd telemetry
npx wrangler login
npx wrangler r2 bucket create vcmi-ai-game-logs
npx wrangler d1 create vcmi-ai-telemetry
```

Put the `database_id` that the last command prints in `wrangler.toml`. Then create the table and publish. This also creates the DNS record of `telemetry.heroesbench.com`.

```sh
npx wrangler d1 execute vcmi-ai-telemetry --remote --command "$(sed 's/ *-- .*$//' schema.sql)"
npx wrangler deploy
```

Until the server is up, games keep their events and send them later.

## Questions

Run them with `npx wrangler d1 execute vcmi-ai-telemetry --remote --command "…"`.

```text
-- How far do people get?
SELECT os, count(*) AS installs, sum(reached_game_data) AS reached_game_data, sum(has_heroes3) AS has_heroes3,
  sum(opened_game) AS opened_game, sum(started_game) AS started_game, sum(finished_game) AS finished_game
FROM funnel GROUP BY os;

-- Why do imports of the game files fail?
SELECT json_extract(data, '$.source') AS source, json_extract(data, '$.result') AS result, count(DISTINCT install) AS installs
FROM events WHERE type = 'data_import' GROUP BY 1, 2 ORDER BY 3 DESC;

-- Which opponents do people choose?
SELECT json_extract(p.value, '$.opponent') AS opponent, count(*) AS games
FROM events, json_each(data, '$.players') AS p
WHERE type = 'game_start' AND json_extract(p.value, '$.human') = 0 GROUP BY 1 ORDER BY 2 DESC;

-- Sessions without a "close" event: crashes, or computers that are still offline
SELECT version, count(*) AS sessions FROM events AS o
WHERE type = 'open' AND NOT EXISTS (SELECT 1 FROM events AS c WHERE c.session = o.session AND c.type = 'close') GROUP BY 1;

-- Logs of one game, in order. A file holds several turns: each has `lines` lines from `log_line`, counted from 0
SELECT session, seq, json_extract(data, '$.first_line') AS first_line, json_extract(data, '$.log_key') AS log_key,
  json_extract(data, '$.log_line') AS log_line, json_extract(data, '$.lines') AS lines
FROM events WHERE type = 'turn' AND install = '…' AND json_extract(data, '$.game') = 1798061716 ORDER BY time, seq;
```

## Test

```sh
node --test telemetry/worker.test.mjs
node telemetry/local.mjs /tmp/telemetry 8788
```

The second command runs the server on this computer. Start the game with `VCMI_AI_TELEMETRY_URL=http://127.0.0.1:8788/v1/events` to fill it.
