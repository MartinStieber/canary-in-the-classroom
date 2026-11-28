-- Schéma D1 pro canary-in-the-classroom (návrh z README central-station).
-- Změny schématu = nový soubor 0002_*.sql, tento už neměnit.

-- 10min sloty historie z uzlů. Klíč zaručuje, že opakované odeslání dávky
-- nic nezdvojí (INSERT OR IGNORE).
CREATE TABLE samples (
  team    INTEGER NOT NULL,
  node_id INTEGER NOT NULL,
  boot_id TEXT    NOT NULL,          -- 8 hex znaků, velká písmena
  seq     INTEGER NOT NULL,
  ts      INTEGER NOT NULL,          -- unix [s], konec slotu dopočítaný serverem
  co2     INTEGER,                   -- NULL = slot bez platného měření
  PRIMARY KEY (team, node_id, boot_id, seq)
) WITHOUT ROWID;
CREATE INDEX samples_ts ON samples (team, node_id, ts);

-- Jeden řádek za každé přijaté nahrání.
CREATE TABLE panel_status (
  id           INTEGER PRIMARY KEY AUTOINCREMENT,
  received     INTEGER NOT NULL,     -- server_unix
  team         INTEGER NOT NULL,
  battery_mv   INTEGER,
  battery_pct  INTEGER,
  exch_ok      INTEGER,
  exch_fail    INTEGER,
  cycle        INTEGER,
  fw           TEXT,
  reset_reason TEXT,
  nodes_online INTEGER,              -- kolik uzlů v dávce odpovědělo
  inserted     INTEGER,              -- nově uložené sloty
  duplicates   INTEGER               -- sloty, které server už měl
);
CREATE INDEX panel_status_team ON panel_status (team, received);

-- Stav každého uzlu při každém nahrání.
CREATE TABLE node_status (
  id       INTEGER PRIMARY KEY AUTOINCREMENT,
  received INTEGER NOT NULL,
  team     INTEGER NOT NULL,
  node_id  INTEGER NOT NULL,
  boot_id  TEXT,
  online   INTEGER NOT NULL,
  rssi     INTEGER,
  err      INTEGER,
  co2      INTEGER,
  t_x100   INTEGER,
  rh_x100  INTEGER,
  d15      INTEGER,
  age_s    INTEGER
);
CREATE INDEX node_status_node ON node_status (team, node_id, received);
