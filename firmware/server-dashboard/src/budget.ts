// Denní rozpočet přečtených řádků D1 pro náročná čtení (series, export).
//
// D1 na free plánu po 5 M přečtených řádků za den (UTC) vrací chyby. Export
// všeho za rok přečte ~160 tis. řádků a čtení je veřejné, takže pár desítek
// opakovaných exportů by vyřadilo i příjem dat z panelu. Náročná čtení proto
// mají společný denní strop: před dotazem se zkontroluje odhad, po dotazu se
// připíše skutečný počet (meta.rows_read). Ingest a summary se nepočítají.

import * as P from "./proto";
import { json, nowUnix } from "./http";

const DAY = 86400;

/** Strop pro series + export za den. Zbytek free limitu zůstává ingestu a summary. */
export const DAILY_READ_BUDGET = 2_000_000;

const today = (now: number) => Math.floor(now / DAY);

/** Kolik řádků náročná čtení dnes už spotřebovala. */
async function spentToday(db: D1Database, now: number): Promise<number> {
  const row = await db.prepare("SELECT rows FROM read_budget WHERE day = ?1").bind(today(now)).first<{ rows: number }>();
  return row?.rows ?? 0;
}

/**
 * null = dotaz smí proběhnout, jinak odpověď 429. `estimate` je horní odhad
 * řádků, které dotaz přečte (sloty v rozsahu).
 */
export async function checkBudget(db: D1Database, estimate: number): Promise<Response | null> {
  const now = nowUnix();
  const spent = await spentToday(db, now);
  if (spent + estimate <= DAILY_READ_BUDGET) return null;

  const retryAfter = (today(now) + 1) * DAY - now;
  return json(
    {
      [P.K_OK]: false,
      [P.K_ERROR]: P.ERR_RATE_LIMITED,
      detail: `denní limit čtení vyčerpán, zkuste to po půlnoci UTC nebo s kratším rozsahem (zbývá ${Math.max(0, DAILY_READ_BUDGET - spent)} řádků)`,
    },
    P.HTTP_TOO_MANY,
    { "Retry-After": String(retryAfter) },
  );
}

/** Připíše skutečně přečtené řádky k dnešku. */
export async function chargeBudget(db: D1Database, results: D1Result[]): Promise<void> {
  const rows = results.reduce((sum, r) => sum + (r.meta?.rows_read ?? r.results?.length ?? 0), 0);
  if (rows <= 0) return;
  await db
    .prepare("INSERT INTO read_budget (day, rows) VALUES (?1, ?2) ON CONFLICT (day) DO UPDATE SET rows = rows + excluded.rows")
    .bind(today(nowUnix()), rows)
    .run();
}

/** Horní odhad slotů v rozsahu pro daný počet uzlů. */
export const estimateRows = (from: number, to: number, nodes: number): number =>
  Math.max(0, Math.ceil((to - from) / P.SLOT_S) + 1) * nodes;
