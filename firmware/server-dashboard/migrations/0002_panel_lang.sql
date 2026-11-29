-- Jazyk panelu nastavený na dashboardu (jeden řádek za tým). Bez řádku
-- server jazyk neposílá a panel kreslí ve svém (výchozí čeština).
CREATE TABLE panel_settings (
  team         INTEGER PRIMARY KEY,
  lang         TEXT    NOT NULL,     -- požadovaný jazyk panelu ("cs", "en")
  requested_at INTEGER NOT NULL,     -- kdy se na dashboardu změnil [unix]
  sent_at      INTEGER               -- kdy ho server naposledy poslal v odpovědi na ingest (NULL = zatím ne)
);
