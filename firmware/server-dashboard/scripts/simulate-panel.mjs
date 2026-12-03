#!/usr/bin/env node
// Chová se jako panel: pošle POST /v1/ingest a podle "ack" si posune "odesláno do".
// Stav (boot_id, seq, potvrzené sloty) drží v .wrangler/sim-state.json, takže
// opakované spuštění posílá jen nové sloty, stejně jako skutečný panel.
//
//   npm run simulate                       # 36 nových slotů (6 h) na uzel, localhost:8787
//   npm run simulate -- --slots 6          # jen hodina
//   npm run simulate -- --offline 2        # uzel 2 neodpověděl
//   npm run simulate -- --restart 3        # uzel 3 se restartoval (nové boot_id)
//   npm run simulate -- --lose             # odpověď "se ztratí": ack se neuloží, příště se pošle znovu
//   npm run simulate -- --url https://canary.<účet>.workers.dev --token ...
//
// Token: --token, jinak proměnná CANARY_TOKEN, jinak INGEST_TOKEN z .dev.vars.

import { existsSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";

const argv = process.argv.slice(2);
const flag = (name) => argv.includes(`--${name}`);
const opt = (name, fallback) => {
  const i = argv.indexOf(`--${name}`);
  return i >= 0 && argv[i + 1] && !argv[i + 1].startsWith("--") ? argv[i + 1] : fallback;
};

function devToken() {
  if (!existsSync(".dev.vars")) return undefined;
  const m = readFileSync(".dev.vars", "utf8").match(/^INGEST_TOKEN=(.*)$/m);
  return m?.[1].trim();
}

const url = opt("url", "http://localhost:8787").replace(/\/+$/, "") + "/v1/ingest";
const token = opt("token", process.env.CANARY_TOKEN ?? devToken());
const slots = Number(opt("slots", 36));
const offline = new Set(String(opt("offline", "")).split(",").filter(Boolean).map(Number));
const restart = new Set(String(opt("restart", "")).split(",").filter(Boolean).map(Number));

if (!token) {
  console.error("Chybí token: --token, CANARY_TOKEN nebo INGEST_TOKEN v .dev.vars");
  process.exit(1);
}

const STATE = ".wrangler/sim-state.json";
const hex = () => Math.floor(Math.random() * 0xefffffff + 0x10000000).toString(16).toUpperCase();
const state = existsSync(STATE)
  ? JSON.parse(readFileSync(STATE, "utf8"))
  : { cycle: 0, exch_ok: 0, exch_fail: 0, nodes: {} };

const nodes = [];
for (const id of [1, 2, 3]) {
  let n = state.nodes[id];
  if (!n || restart.has(id)) {
    // Důvod startu jako RESP.reset_reason: první start = zapnutí, --restart = pád (pro okno Diagnostika)
    n = state.nodes[id] = { boot_id: hex(), hist: [], first_seq: 1, acked: 0, co2: 500 + id * 80, reset: n ? "panic" : "poweron" };
    console.log(`uzel ${id}: nové boot_id ${n.boot_id}`);
  }

  if (offline.has(id)) {
    state.exch_fail += slots;
    nodes.push({ node_id: id, online: false });
    continue;
  }

  // Nové sloty: náhodná procházka kolem typické třídy.
  for (let i = 0; i < slots; i++) {
    n.co2 = Math.round(Math.min(2600, Math.max(410, n.co2 + (Math.random() - 0.45) * 120)));
    n.hist.push(n.co2);
  }
  // Uzel drží jen 144 slotů.
  if (n.hist.length > 144) {
    n.first_seq += n.hist.length - 144;
    n.hist = n.hist.slice(-144);
  }
  state.exch_ok += slots;

  const lastSeq = n.first_seq + n.hist.length - 1;
  const fromSeq = Math.max(n.acked + 1, n.first_seq);
  const unsent = n.hist.slice(fromSeq - n.first_seq);
  const prev = n.hist.at(-3) ?? n.co2;

  nodes.push({
    node_id: id,
    boot_id: n.boot_id,
    rssi: -55 - id * 7 - Math.round(Math.random() * 6),
    err: 0,
    uptime_s: lastSeq * 600 + 120, // slot seq končí seq × 600 s po startu
    ...(n.reset ? { reset_reason: n.reset } : {}),
    last: { co2: n.co2, t_x100: 2150 + id * 60, rh_x100: 4100 + id * 150, d15: n.co2 - prev, age_s: 4 },
    ...(unsent.length ? { hist: { first_seq: fromSeq, co2: unsent } } : {}),
  });
  console.log(`uzel ${id}: posílám seq ${fromSeq}..${lastSeq} (${unsent.length} slotů)`);
}

state.cycle += slots;
const body = {
  v: 1,
  team: 1,
  panel: {
    fw: "sim", cycle: state.cycle, battery_mv: 3950, battery_pct: 81,
    exch_ok: state.exch_ok, exch_fail: state.exch_fail, reset_reason: "deepsleep",
  },
  nodes,
};
const text = JSON.stringify(body);
console.log(`POST ${url} (${text.length} B)`);

const res = await fetch(url, {
  method: "POST",
  headers: { Authorization: `Bearer ${token}`, "Content-Type": "application/json" },
  body: text,
});
const reply = await res.json().catch(() => null);
console.log(`HTTP ${res.status}`, JSON.stringify(reply));

if (res.ok && reply?.ok && !flag("lose")) {
  for (const [id, a] of Object.entries(reply.ack ?? {})) {
    const n = state.nodes[id];
    if (n && n.boot_id === a.boot_id) n.acked = a.last_seq;
  }
} else if (flag("lose")) {
  console.log("--lose: ack zahozen, příští běh pošle stejné sloty znovu (server je označí jako duplicity)");
}

mkdirSync(".wrangler", { recursive: true });
writeFileSync(STATE, JSON.stringify(state, null, 2));
