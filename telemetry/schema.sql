CREATE TABLE IF NOT EXISTS events (
  id TEXT PRIMARY KEY,
  type TEXT NOT NULL,
  time INTEGER NOT NULL,     -- when it happened, on the clock of the player's computer (Unix ms, UTC)
  received INTEGER NOT NULL, -- when it arrived; much later than time if the player was offline
  install TEXT NOT NULL,     -- random id of the installation
  session TEXT NOT NULL,     -- random id of one run of the launcher or the game
  seq INTEGER NOT NULL,      -- order of the events in a session
  app TEXT NOT NULL,         -- launcher or client
  version TEXT NOT NULL,
  country TEXT,              -- two letters, from Cloudflare
  data TEXT NOT NULL         -- JSON, see docs/ai/TELEMETRY.md
) WITHOUT ROWID;
CREATE INDEX IF NOT EXISTS events_type_time ON events (type, time);
CREATE INDEX IF NOT EXISTS events_session ON events (session, seq);

-- Steps to the first game, one row per installation. Command-line runs without a window do not count
CREATE VIEW IF NOT EXISTS funnel AS
SELECT install,
  min(time) AS first_seen,
  max(country) AS country,
  max(CASE WHEN type = 'open' THEN json_extract(data, '$.os') END) AS os,
  max(type = 'open' AND app = 'launcher') AS opened_launcher,
  max(type = 'setup_step' AND json_extract(data, '$.step') = 'game_data') AS reached_game_data,
  max(type = 'data_import' AND json_extract(data, '$.result') <> 'ok') AS import_failed,
  max(type = 'open' AND json_extract(data, '$.heroes3') IN ('complete', 'demo')
    OR type = 'data_import' AND json_extract(data, '$.result') = 'ok') AS has_heroes3,
  max(type = 'open' AND app = 'client') AS opened_game,
  max(type = 'ready') AS game_loaded,
  max(type = 'game_start') AS started_game,
  max(type = 'turn') AS played_turn,
  max(type = 'game_finish') AS finished_game
FROM events
WHERE session NOT IN (SELECT session FROM events WHERE type = 'open' AND json_extract(data, '$.headless') = 1)
GROUP BY install;
