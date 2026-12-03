-- Starty (běhy) uzlů pro diagnostiku restartů: jeden řádek za každé boot_id.
-- Plní ho /v1/ingest (src/ingest.ts), čte /v1/boots (okno Diagnostika).
CREATE TABLE node_boots (
  team         INTEGER NOT NULL,
  node_id      INTEGER NOT NULL,
  boot_id      TEXT    NOT NULL,     -- 8 hex znaků, velká písmena (jako v samples)
  boot_ts      INTEGER,              -- odhad času startu uzlu [unix]; NULL = neznámý
  boot_ts_src  TEXT,                 -- odkud je boot_ts: 'uptime' = received - uptime_s (na sekundy),
                                     -- 'slots' = ze slotů historie ts - seq * 600 (±10 min); NULL = neznámý
  reset_reason TEXT,                 -- proč uzel nastartoval (CLOUD_RST_*: "panic", "poweron", …); NULL = neznámý
  first_seen   INTEGER NOT NULL,     -- kdy server o boot_id poprvé slyšel [unix]
  last_seen    INTEGER NOT NULL,     -- kdy naposledy [unix]
  PRIMARY KEY (team, node_id, boot_id)
) WITHOUT ROWID;
CREATE INDEX node_boots_ts ON node_boots (team, boot_ts);

-- Doplnění z dosavadních dat (před touto migrací panel uptime ani důvod
-- restartu neposílal). Čas startu jen odhadem ze slotů: slot seq končí
-- zhruba seq * 600 s po startu. first_seen/last_seen jsou tu jen přibližné
-- (čas slotů, ne čas příjmu).
INSERT INTO node_boots (team, node_id, boot_id, boot_ts, boot_ts_src, reset_reason, first_seen, last_seen)
SELECT team, node_id, boot_id, MIN(ts - seq * 600), 'slots', NULL, MIN(ts), MAX(ts)
FROM samples
WHERE boot_id IS NOT NULL
GROUP BY team, node_id, boot_id;

-- Boot_id, která uzel hlásil v node_status, ale nemají žádný slot.
INSERT INTO node_boots (team, node_id, boot_id, boot_ts, boot_ts_src, reset_reason, first_seen, last_seen)
SELECT team, node_id, boot_id, NULL, NULL, NULL, MIN(received), MAX(received)
FROM node_status
WHERE online = 1 AND boot_id IS NOT NULL
GROUP BY team, node_id, boot_id
ON CONFLICT (team, node_id, boot_id) DO UPDATE SET
  first_seen = MIN(node_boots.first_seen, excluded.first_seen),
  last_seen  = MAX(node_boots.last_seen, excluded.last_seen);
