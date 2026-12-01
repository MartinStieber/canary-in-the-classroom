-- Denní rozpočet přečtených řádků pro náročná čtení (/v1/series, /v1/export).
-- Free plán D1 má 5 M přečtených řádků za den (UTC). Když ho opakované
-- exporty vyčerpají, D1 vrací chyby a selže i /v1/ingest. Proto náročná
-- čtení odmítají (429), když za den spotřebují víc než rozpočet.
CREATE TABLE read_budget (
  day  INTEGER PRIMARY KEY,          -- floor(unix / 86400), den v UTC
  rows INTEGER NOT NULL              -- přečtené řádky (meta.rows_read) za ten den
);
