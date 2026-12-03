// Čtecí endpointy pro dashboard a analýzu: /v1/summary, /v1/series, /v1/status, /v1/boots, /v1/export.
// Každý dotaz na samples filtruje (team, node_id, ts), aby šel přes index samples_ts
// a nepočítal se do limitu přečtených řádků víc, než je potřeba.

import * as P from "./proto";
import { config, fail, intParam, json, nowUnix, type Config } from "./http";
import { chargeBudget, checkBudget, estimateRows } from "./budget";
import { panelLangState } from "./settings";

const DAY = 86400;
const MAX_RANGE_S = 400 * DAY;
const NODE_IDS = Array.from({ length: P.MAX_NODES }, (_, i) => i + 1);

/** Rozsah from..to z query, ořezaný na rozumné meze. */
function range(url: URL, defaultSpan: number): { from: number; to: number } {
  const now = nowUnix();
  const to = Math.min(intParam(url, "to", now), now + DAY);
  let from = intParam(url, "from", to - defaultSpan);
  if (from >= to) from = to - defaultSpan;
  if (to - from > MAX_RANGE_S) from = to - MAX_RANGE_S;
  return { from, to };
}

/** Uzly z ?node=1,2 (nebo všechny). */
function nodesParam(url: URL): number[] | null {
  const raw = url.searchParams.get("node");
  if (!raw) return NODE_IDS;
  const ids = raw.split(",").map(Number);
  if (ids.some((n) => !NODE_IDS.includes(n))) return null;
  return [...new Set(ids)].sort();
}

function roomName(cfg: Config, nodeId: number): string {
  return cfg.roomNames[String(nodeId)] ?? `Učebna ${nodeId}`;
}

// ------------------------------------------------------------------ summary

export async function handleSummary(env: Env): Promise<Response> {
  const cfg = config(env);
  const team = cfg.dashboardTeam;
  const db = env.DB;

  const perNode = NODE_IDS.flatMap((id) => [
    db.prepare("SELECT * FROM node_status WHERE team = ?1 AND node_id = ?2 ORDER BY received DESC LIMIT 1").bind(team, id),
    db.prepare("SELECT received FROM node_status WHERE team = ?1 AND node_id = ?2 AND online = 1 ORDER BY received DESC LIMIT 1").bind(team, id),
    db.prepare("SELECT ts, co2 FROM samples WHERE team = ?1 AND node_id = ?2 ORDER BY ts DESC LIMIT 1").bind(team, id),
    db.prepare("SELECT ts FROM samples WHERE team = ?1 AND node_id = ?2 ORDER BY ts ASC LIMIT 1").bind(team, id),
  ]);

  const [panelRes, uploadsRes, ...nodeRes] = await db.batch([
    db.prepare("SELECT * FROM panel_status WHERE team = ?1 ORDER BY received DESC LIMIT 1").bind(team),
    // Jen první nahrání přes index (COUNT(*) by při každém pollu dashboardu četl celou tabulku).
    db.prepare("SELECT received AS first FROM panel_status WHERE team = ?1 ORDER BY received ASC LIMIT 1").bind(team),
    ...perNode,
  ]);

  const panelLang = await panelLangState(db, team);

  const first = <T>(r: D1Result | undefined) => (r?.results[0] as T | undefined) ?? null;
  const uploads = first<{ first: number }>(uploadsRes);

  const rooms = NODE_IDS.map((id, i) => {
    const base = i * 4;
    return {
      node_id: id,
      name: roomName(cfg, id),
      status: first<Record<string, unknown>>(nodeRes[base]),
      last_online: first<{ received: number }>(nodeRes[base + 1])?.received ?? null,
      last_sample: first<{ ts: number; co2: number | null }>(nodeRes[base + 2]),
      first_sample_ts: first<{ ts: number }>(nodeRes[base + 3])?.ts ?? null,
    };
  });

  return json({
    server_unix: nowUnix(),
    team,
    upload_interval_s: cfg.uploadIntervalS,
    public_read: cfg.publicRead,
    slot_s: P.SLOT_S,
    panel: first<Record<string, unknown>>(panelRes),
    uploads: { first: uploads?.first ?? null },
    settings: { panel_lang: panelLang },
    rooms,
  });
}

// ------------------------------------------------------------------- series

/**
 * Průběh CO2 po uzlech. bucket [s] = šířka průměrování (násobek slotu),
 * výchozí 600 = surové 10min sloty.
 */
export async function handleSeries(url: URL, env: Env): Promise<Response> {
  const cfg = config(env);
  const nodes = nodesParam(url);
  if (!nodes) return fail(400, "bad_request", "node: 1 až " + P.MAX_NODES);

  const { from, to } = range(url, 7 * DAY);
  const bucket = Math.max(P.SLOT_S, Math.round(intParam(url, "bucket", P.SLOT_S) / P.SLOT_S) * P.SLOT_S);

  const stmt = env.DB.prepare(
    `SELECT (ts / CAST(?4 AS INTEGER)) * CAST(?4 AS INTEGER) AS t, CAST(ROUND(AVG(co2)) AS INTEGER) AS v
     FROM samples WHERE team = ?1 AND node_id = ?2 AND ts > ?3 AND ts <= ?5
     GROUP BY t ORDER BY t`,
  );
  const limited = await checkBudget(env.DB, estimateRows(from, to, nodes.length));
  if (limited) return limited;
  const results = await env.DB.batch(nodes.map((id) => stmt.bind(cfg.dashboardTeam, id, from, bucket, to)));
  await chargeBudget(env.DB, results);

  const out: Record<string, { t: number[]; v: (number | null)[] }> = {};
  nodes.forEach((id, i) => {
    const rows = (results[i]?.results ?? []) as { t: number; v: number | null }[];
    out[String(id)] = { t: rows.map((r) => r.t), v: rows.map((r) => r.v) };
  });

  return json({ from, to, bucket, nodes: out });
}

// ------------------------------------------------------------------- status

/** Historie stavu panelu a uzlů (baterie, signál, chyby) pro diagnostiku. */
export async function handleStatus(url: URL, env: Env): Promise<Response> {
  const cfg = config(env);
  const { from, to } = range(url, 30 * DAY);
  const [panel, nodes] = await env.DB.batch([
    env.DB.prepare(
      `SELECT received, battery_mv, battery_pct, exch_ok, exch_fail, cycle, fw, reset_reason, nodes_online, inserted, duplicates
       FROM panel_status WHERE team = ?1 AND received > ?2 AND received <= ?3 ORDER BY received`,
    ).bind(cfg.dashboardTeam, from, to),
    env.DB.prepare(
      `SELECT received, node_id, boot_id, online, rssi, err, co2, t_x100, rh_x100, d15, age_s
       FROM node_status WHERE team = ?1 AND received > ?2 AND received <= ?3 ORDER BY received, node_id`,
    ).bind(cfg.dashboardTeam, from, to),
  ]);
  return json({ from, to, panel: panel?.results ?? [], nodes: nodes?.results ?? [] });
}

// -------------------------------------------------------------------- boots

/**
 * Starty uzlů (restarty) pro okno Diagnostika: GET /v1/boots?from=&to=&node=1,2
 * Výchozí rozsah 90 dní. Řádek = jedno boot_id; ts = boot_ts, a když není
 * známý, first_seen (ts_src pak "seen"). Navíc pro každý uzel poslední start
 * PŘED rozsahem (before), aby šlo spočítat, jak dlouho běžel ten první.
 * Tabulka je malá (restarty jsou vzácné), do rozpočtu čtení se nepočítá.
 */
export async function handleBoots(url: URL, env: Env): Promise<Response> {
  const cfg = config(env);
  const nodes = nodesParam(url);
  if (!nodes) return fail(400, "bad_request", "node: 1 až " + P.MAX_NODES);
  const { from, to } = range(url, 90 * DAY);

  const cols = `node_id, boot_id, COALESCE(boot_ts, first_seen) AS ts,
    CASE WHEN boot_ts IS NULL THEN 'seen' ELSE boot_ts_src END AS ts_src,
    reset_reason, first_seen, last_seen`;
  const inRange = env.DB.prepare(
    `SELECT ${cols} FROM node_boots
     WHERE team = ?1 AND node_id = ?2 AND COALESCE(boot_ts, first_seen) > ?3 AND COALESCE(boot_ts, first_seen) <= ?4
     ORDER BY ts`,
  );
  const before = env.DB.prepare(
    `SELECT ${cols} FROM node_boots
     WHERE team = ?1 AND node_id = ?2 AND COALESCE(boot_ts, first_seen) <= ?3
     ORDER BY ts DESC LIMIT 1`,
  );
  const results = await env.DB.batch(nodes.flatMap((id) => [
    inRange.bind(cfg.dashboardTeam, id, from, to),
    before.bind(cfg.dashboardTeam, id, from),
  ]));

  type Row = { node_id: number; boot_id: string; ts: number; ts_src: string; reset_reason: string | null; first_seen: number; last_seen: number };
  const boots: Row[] = [];
  const prior: Record<string, Row | null> = {};
  nodes.forEach((id, i) => {
    boots.push(...((results[2 * i]?.results ?? []) as Row[]));
    prior[String(id)] = ((results[2 * i + 1]?.results ?? [])[0] as Row | undefined) ?? null;
  });
  boots.sort((a, b) => a.ts - b.ts || a.node_id - b.node_id);

  return json({
    server_unix: nowUnix(),
    from,
    to,
    rooms: nodes.map((id) => ({ node_id: id, name: roomName(cfg, id) })),
    before: prior,
    boots,
  });
}

// ------------------------------------------------------------------- export

/**
 * GET /v1/export?node=1&from=<unix>&to=<unix>&format=csv
 * Sloupce ts,node_id,boot_id,seq,co2 (cloud_proto.hpp). Prázdné co2 = slot bez měření.
 * Navíc: node vynechat = všechny uzly, format=json, iso=1 přidá sloupec time (UTC, ISO 8601).
 */
export async function handleExport(url: URL, env: Env): Promise<Response> {
  const cfg = config(env);
  const nodes = nodesParam(url);
  if (!nodes) return fail(400, "bad_request", "node: 1 až " + P.MAX_NODES);

  const format = url.searchParams.get("format") ?? "csv";
  if (format !== "csv" && format !== "json") return fail(400, "bad_request", "format: csv nebo json");
  const iso = url.searchParams.get("iso") === "1";

  // Bez from (nebo from=0) = všechno, ale nejvýš MAX_RANGE_S zpět (jako ostatní čtení).
  const now = nowUnix();
  const to = Math.min(intParam(url, "to", now), now + DAY);
  const from = Math.max(intParam(url, "from", 0), to - MAX_RANGE_S);

  const stmt = env.DB.prepare(
    `SELECT ts, node_id, boot_id, seq, co2 FROM samples
     WHERE team = ?1 AND node_id = ?2 AND ts >= ?3 AND ts <= ?4 ORDER BY ts, seq`,
  );
  const limited = await checkBudget(env.DB, estimateRows(from, to, nodes.length));
  if (limited) return limited;
  const results = await env.DB.batch(nodes.map((id) => stmt.bind(cfg.dashboardTeam, id, from, to)));
  await chargeBudget(env.DB, results);
  type Row = { ts: number; node_id: number; boot_id: string; seq: number; co2: number | null };
  const rows = results.flatMap((r) => (r.results ?? []) as Row[]).sort((a, b) => a.ts - b.ts || a.node_id - b.node_id);

  const name = `canary-${nodes.length === NODE_IDS.length ? "all" : "node" + nodes.join("-")}-${from}-${to}`;

  if (format === "json") {
    return json(iso ? rows.map((r) => ({ ...r, time: new Date(r.ts * 1000).toISOString() })) : rows, 200, {
      "Content-Disposition": `attachment; filename="${name}.json"`,
    });
  }

  const header = iso ? "ts,time,node_id,boot_id,seq,co2" : "ts,node_id,boot_id,seq,co2";
  const lines = rows.map((r) =>
    [r.ts, ...(iso ? [new Date(r.ts * 1000).toISOString()] : []), r.node_id, r.boot_id, r.seq, r.co2 ?? ""].join(","),
  );
  return new Response([header, ...lines].join("\n") + "\n", {
    headers: {
      "Content-Type": "text/csv; charset=utf-8",
      "Content-Disposition": `attachment; filename="${name}.csv"`,
      "Cache-Control": "no-store",
    },
  });
}
