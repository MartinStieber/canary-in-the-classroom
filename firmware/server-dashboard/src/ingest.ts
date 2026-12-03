// POST /v1/ingest: kontrola, výpočet času slotů, zápis do D1, odpověď s ack.

import * as P from "./proto";
import { canWrite, config, fail, json, nowUnix, readLimited } from "./http";
import { loadPanelSettings } from "./settings";
import { validateIngest, type HistIn, type IngestIn } from "./validate";

/**
 * Čas konce slotu podle cloud_proto.hpp:
 *   ts(seq) = floor(now / SLOT_S) * SLOT_S - (last_seq - seq) * SLOT_S
 * Nejnovější slot dávky se bere jako "teď" (chyba nejvýš jeden slot).
 */
export function slotTime(now: number, lastSeq: number, seq: number): number {
  return Math.floor(now / P.SLOT_S) * P.SLOT_S - (lastSeq - seq) * P.SLOT_S;
}

/** Poslední uložený slot téže řady (team, node_id, boot_id). */
export interface SlotAnchor {
  seq: number;
  ts: number;
}

/**
 * Čas posledního slotu dávky. Když už je uložený dřívější slot stejné řady
 * (stejné boot_id), navazuje na něj: ts = ts_uložený + (seq - seq_uložený) * SLOT_S.
 * Sloty uzlu jdou přesně po 10 min, kdežto odhad z "teď" se mezi dávkami liší
 * až o slot, takže by na hranici dávek vznikly dva sloty se stejným ts nebo
 * mezera 20 min. Navazuje jen, když se navázaný čas od odhadu z "teď" liší
 * nejvýš o jeden slot (jinak platí odhad z "teď", např. po dlouhé pauze).
 */
export function lastSlotTime(now: number, lastSeq: number, anchor: SlotAnchor | null): number {
  const estimate = slotTime(now, lastSeq, lastSeq);
  if (!anchor || anchor.seq > lastSeq) return estimate;
  const chained = anchor.ts + (lastSeq - anchor.seq) * P.SLOT_S;
  return Math.abs(chained - estimate) <= P.SLOT_S ? chained : estimate;
}

/**
 * Čas posledního slotu "prev" (historie předchozího běhu uzlu). Odhad z "teď"
 * tu neplatí, řada skončila restartem uzlu. Proto vždy navazuje na uložené
 * sloty stejného boot_id; bez nich "teď" posunuté o age_s (kdy panel
 * nejnovější slot viděl naposledy), bez age_s aspoň "teď".
 */
export function prevLastSlotTime(now: number, lastSeq: number, ageS: number | null, anchor: SlotAnchor | null): number {
  if (anchor) return anchor.ts + (lastSeq - anchor.seq) * P.SLOT_S;
  return slotTime(now - (ageS ?? 0), lastSeq, lastSeq);
}

/** Kdy v UPSERT_BOOT nahradit uložený čas startu novým. */
const BOOT_TS_REPLACE = `excluded.boot_ts IS NOT NULL AND (node_boots.boot_ts IS NULL OR
  (node_boots.boot_ts_src IS NOT 'uptime' AND excluded.boot_ts_src = 'uptime'))`;

/**
 * Odhad času startu uzlu ze slotů jeho historie: slot seq končí zhruba
 * seq * SLOT_S po startu (seq 1 = prvních 10 min běhu). Přesnost ±1 slot.
 */
export function bootTimeFromSlots(lastSeq: number, lastTs: number): number {
  return lastTs - lastSeq * P.SLOT_S;
}

const LAST_STORED_SLOT = `
SELECT seq, ts FROM samples WHERE team = ?1 AND node_id = ?2 AND boot_id = ?3 ORDER BY seq DESC LIMIT 1`;

// Jedna dávka slotů = jeden SQL příkaz: pole CO2 jde jako jeden JSON parametr
// a json_each z něj udělá řádky. Na free plánu je limit 100 parametrů na dotaz,
// takže 144 hodnot po jedné by se nevešlo.
//   ?1 team, ?2 node_id, ?3 boot_id, ?4 first_seq, ?5 ts posledního slotu,
//   ?6 index posledního slotu (počet - 1), ?7 JSON pole CO2
const INSERT_SAMPLES = `
INSERT OR IGNORE INTO samples (team, node_id, boot_id, seq, ts, co2)
SELECT ?1, ?2, ?3, ?4 + j.key, ?5 - (?6 - j.key) * ${P.SLOT_S}, NULLIF(j.value, 0)
FROM json_each(?7) AS j`;

const INSERT_NODE_STATUS = `
INSERT INTO node_status (received, team, node_id, boot_id, online, rssi, err, co2, t_x100, rh_x100, d15, age_s)
VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12)`;

// Start uzlu (jeden řádek za boot_id). Čas startu z uptime ("uptime", na
// sekundy) má přednost před odhadem ze slotů ("slots", ±10 min); první
// hodnota z uptime se už nepřepisuje (další by se lišily jen o sekundy).
// Důvod restartu: první známý.
//   ?1 team, ?2 node_id, ?3 boot_id, ?4 boot_ts nebo NULL, ?5 zdroj boot_ts,
//   ?6 reset_reason nebo NULL, ?7 now
const UPSERT_BOOT = `
INSERT INTO node_boots (team, node_id, boot_id, boot_ts, boot_ts_src, reset_reason, first_seen, last_seen)
VALUES (?1, ?2, ?3, ?4, CASE WHEN ?4 IS NULL THEN NULL ELSE ?5 END, ?6, ?7, ?7)
ON CONFLICT (team, node_id, boot_id) DO UPDATE SET
  boot_ts = CASE WHEN ${BOOT_TS_REPLACE} THEN excluded.boot_ts ELSE node_boots.boot_ts END,
  boot_ts_src = CASE WHEN ${BOOT_TS_REPLACE} THEN excluded.boot_ts_src ELSE node_boots.boot_ts_src END,
  reset_reason = COALESCE(node_boots.reset_reason, excluded.reset_reason),
  last_seen = MAX(node_boots.last_seen, excluded.last_seen)`;

const INSERT_PANEL_STATUS = `
INSERT INTO panel_status (received, team, battery_mv, battery_pct, exch_ok, exch_fail, cycle, fw, reset_reason,
                          nodes_online, inserted, duplicates)
VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12)`;

interface Ack {
  [P.K_BOOT_ID]: string;
  [P.K_LAST_SEQ]: number;
}

export async function handleIngest(request: Request, env: Env): Promise<Response> {
  // Pořadí kontrol podle README: token, velikost, JSON, verze, schéma, tým.
  if (!(await canWrite(request, env))) return fail(P.HTTP_UNAUTHORIZED, P.ERR_UNAUTHORIZED);

  const raw = await readLimited(request, P.MAX_BODY_BYTES);
  if (raw === null) return fail(P.HTTP_TOO_LARGE, P.ERR_TOO_LARGE, `max ${P.MAX_BODY_BYTES} B`);

  let body: unknown;
  try {
    body = JSON.parse(new TextDecoder().decode(raw));
  } catch {
    return fail(P.HTTP_BAD_REQUEST, P.ERR_BAD_JSON, "tělo není platný JSON");
  }

  const checked = validateIngest(body);
  if (!checked.ok) return fail(P.HTTP_BAD_REQUEST, checked.error, checked.detail);
  const data = checked.value;

  if (!config(env).allowedTeams.has(data.team)) {
    return fail(P.HTTP_FORBIDDEN, P.ERR_FORBIDDEN, `tým ${data.team} není v ALLOWED_TEAMS`);
  }

  const now = nowUnix();
  const result = await store(env.DB, data, now);

  // Nastavený jazyk panelu posílat v každé odpovědi: když se odpověď ztratí
  // nebo panel přijde o NVS, dorovná se při další synchronizaci. sent_at až
  // po uložení dávky (při chybě zápisu panel dostane 500 a jazyk nepřečte).
  const settings = await loadPanelSettings(env.DB, data.team);
  const lang = settings?.lang ?? null;
  if (lang) {
    await env.DB.prepare("UPDATE panel_settings SET sent_at = ?2 WHERE team = ?1").bind(data.team, now).run();
  }

  return json({
    [P.K_OK]: true,
    [P.K_SERVER_UNIX]: now,
    [P.K_ACK]: result.ack,
    [P.K_INSERTED]: result.inserted,
    [P.K_DUPLICATES]: result.duplicates,
    ...(lang ? { [P.K_LANG]: lang } : {}),
  });
}

/** Zapíše celou dávku v jedné transakci (db.batch), takže se uloží celá, nebo nic. */
async function store(db: D1Database, data: IngestIn, now: number) {
  const stmts: D1PreparedStatement[] = [];
  const histNodes: { nodeId: string; count: number; ack: Ack }[] = [];

  // Řady k zápisu: historie aktuálního běhu ("hist"), nebo předchozího ("prev").
  // Validace zaručí, že uzel má nejvýš jednu z nich, takže na uzel je jedno ack.
  type Series = { nodeId: number; bootId: string; hist: HistIn; prevAgeS: number | null | undefined };
  const series: Series[] = data.nodes.flatMap((n): Series[] => {
    if (n.prev) return [{ nodeId: n.node_id, bootId: n.prev.boot_id, hist: n.prev, prevAgeS: n.prev.age_s }];
    if (n.online && n.hist) return [{ nodeId: n.node_id, bootId: n.boot_id, hist: n.hist, prevAgeS: undefined }];
    return [];
  });

  // Poslední uložené sloty řad, na které dávka navazuje (přes primární klíč, 1 řádek na řadu)
  const anchors = series.length
    ? await db.batch(series.map((r) => db.prepare(LAST_STORED_SLOT).bind(data.team, r.nodeId, r.bootId)))
    : [];

  const bootStmts: D1PreparedStatement[] = [];

  series.forEach((r, i) => {
    const anchor = (anchors[i]?.results[0] as SlotAnchor | undefined) ?? null;
    const count = r.hist.co2.length;
    const lastSeq = r.hist.first_seq + count - 1;
    const lastTs = r.prevAgeS === undefined
      ? lastSlotTime(now, lastSeq, anchor)
      : prevLastSlotTime(now, lastSeq, r.prevAgeS, anchor);
    stmts.push(
      db.prepare(INSERT_SAMPLES).bind(
        data.team, r.nodeId, r.bootId, r.hist.first_seq, lastTs, count - 1, JSON.stringify(r.hist.co2),
      ),
    );
    histNodes.push({ nodeId: String(r.nodeId), count, ack: { [P.K_BOOT_ID]: r.bootId, [P.K_LAST_SEQ]: lastSeq } });
    // Start uzlu odhadem ze slotů (i pro "prev", tedy běh, který panel nahrál až po jeho konci)
    bootStmts.push(db.prepare(UPSERT_BOOT).bind(
      data.team, r.nodeId, r.bootId, bootTimeFromSlots(lastSeq, lastTs), "slots", null, now,
    ));
  });

  // Start uzlu podle jeho uptime a důvod restartu (z RESP, přes panel)
  for (const n of data.nodes) {
    if (!n.online) continue;
    const bootTs = n.uptime_s != null ? now - n.uptime_s : null;
    bootStmts.push(db.prepare(UPSERT_BOOT).bind(data.team, n.node_id, n.boot_id, bootTs, "uptime", n.reset_reason, now));
  }

  for (const n of data.nodes) {
    stmts.push(
      n.online
        ? db.prepare(INSERT_NODE_STATUS).bind(
            now, data.team, n.node_id, n.boot_id, 1, n.rssi, n.err,
            n.last.co2, n.last.t_x100, n.last.rh_x100, n.last.d15, n.last.age_s,
          )
        : db.prepare(INSERT_NODE_STATUS).bind(now, data.team, n.node_id, null, 0, null, null, null, null, null, null, null),
    );
  }

  // Starty uzlů až za sloty a stavy: results[i] pro i < histNodes.length
  // musí patřit k řadám slotů (počty vložených slotů níže).
  stmts.push(...bootStmts);

  // Sloty, stav uzlů a starty v jedné transakci. Řádek panel_status až potom,
  // protože potřebuje počty vložených slotů z meta.changes. Kdyby jeho zápis
  // selhal, panel dostane 500 a dávku zopakuje; sloty se díky INSERT OR IGNORE
  // nezdvojí, starty jsou upsert.
  const results = stmts.length > 0 ? await db.batch(stmts) : [];

  let inserted = 0;
  let total = 0;
  const ack: Record<string, Ack> = {};
  histNodes.forEach((h, i) => {
    inserted += results[i]?.meta.changes ?? 0;
    total += h.count;
    // Uloženo (nebo už bylo uložené dřív): panel může posunout "odesláno do".
    ack[h.nodeId] = h.ack;
  });
  const duplicates = total - inserted;

  const p = data.panel;
  await db
    .prepare(INSERT_PANEL_STATUS)
    .bind(
      now, data.team, p.battery_mv, p.battery_pct, p.exch_ok, p.exch_fail, p.cycle, p.fw, p.reset_reason,
      data.nodes.filter((n) => n.online).length, inserted, duplicates,
    )
    .run();

  return { ack, inserted, duplicates };
}
