#!/usr/bin/env node
// Vygeneruje SQL s ukázkovými daty (výchozí 30 dní) pro lokální D1:
//   npm run db:demo            (= node scripts/seed-demo.mjs > .wrangler/demo.sql && wrangler d1 execute ...)
//   node scripts/seed-demo.mjs --days 60 > demo.sql
//
// Simulace: tři učebny, rozvrh po 45 min, přestávky, občas otevřené okno,
// víkendy prázdné. Uzel 3 se jednou restartuje (nové boot_id, 3 h výpadek),
// uzel 2 má sem tam slot bez měření. Panel nahrává každých 6 h.
// Data jsou jen pro vývoj dashboardu, do produkční databáze je nenahrávejte.

const args = Object.fromEntries(
  process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith("--") ? [...acc, [a.slice(2), all[i + 1]]] : acc), []),
);
const DAYS = Number(args.days ?? 30);
const TEAM = Number(args.team ?? 1);
const SLOT = 600;
const UPLOAD_EVERY = 6 * 3600;
const OUTDOOR = 420;

// Deterministický generátor, ať jsou data při každém spuštění stejná.
let seed = 20261128;
const rnd = () => ((seed = (seed * 1664525 + 1013904223) >>> 0) / 2 ** 32);
const gauss = () => Math.sqrt(-2 * Math.log(rnd() + 1e-9)) * Math.cos(2 * Math.PI * rnd());

const now = Math.floor(Date.now() / 1000);
// Poslední nahrání proběhlo před ~1 h 40 min, data končí tam.
const lastUpload = Math.floor((now - 100 * 60) / SLOT) * SLOT;
const start = Math.floor((lastUpload - DAYS * 86400) / SLOT) * SLOT;

// Rozvrh (místní čas), [začátek, konec] v minutách od půlnoci.
const LESSONS = [
  [8 * 60, 8 * 60 + 45], [8 * 60 + 55, 9 * 60 + 40], [10 * 60, 10 * 60 + 45],
  [10 * 60 + 55, 11 * 60 + 40], [11 * 60 + 50, 12 * 60 + 35], [12 * 60 + 45, 13 * 60 + 30],
  [13 * 60 + 40, 14 * 60 + 25], [14 * 60 + 35, 15 * 60 + 20],
];

// Učebny: počet žáků, nárůst ppm/min na žáka (podle objemu), netěsnost [výměn/h],
// pravděpodobnost otevřeného okna o přestávce.
const ROOMS = [
  { id: 1, pupils: 26, gain: 1.1, leak: 0.7, windowP: 0.3, lessons: 7, temp: 22.8, rh: 43 },
  { id: 2, pupils: 18, gain: 1.05, leak: 1.2, windowP: 0.7, lessons: 6, temp: 21.6, rh: 39 },
  { id: 3, pupils: 30, gain: 0.95, leak: 1.0, windowP: 0.45, lessons: 8, temp: 23.4, rh: 47 },
];

const tz = new Intl.DateTimeFormat("en-GB", { timeZone: "Europe/Prague", weekday: "short", hour: "2-digit", minute: "2-digit", hourCycle: "h23" });
function local(t) {
  const parts = Object.fromEntries(tz.formatToParts(new Date(t * 1000)).map((p) => [p.type, p.value]));
  return { weekend: parts.weekday === "Sat" || parts.weekday === "Sun", min: Number(parts.hour) * 60 + Number(parts.minute) };
}

const hex = () => Math.floor(rnd() * 0xfffffff + 0x10000000).toString(16).toUpperCase();

const samples = [];
const stateAt = new Map(); // `${node}:${slotTs}` -> aktuální hodnoty pro node_status
const boots = {};
const bootRows = []; // node_boots: team, node_id, boot_id, boot_ts, boot_ts_src, reset_reason, first_seen, last_seen

for (const room of ROOMS) {
  let c = OUTDOOR + 30;
  let boot = hex();
  let seq = 0;
  let windowOpen = false;
  let lessonsToday = room.lessons;
  // Uzel 3: restart 9 dní před koncem ve 13:00, 3 h bez napájení.
  const restartAt = room.id === 3 ? Math.floor((lastUpload - 9 * 86400) / 86400) * 86400 + 12 * 3600 : null;
  let restarted = false;
  let acc = 0, n = 0;
  // Uzel běží už před začátkem dat (zapnutý ráno prvního dne)
  bootRows.push([TEAM, room.id, boot, start - 3600, "uptime", "poweron", start, lastUpload]);

  for (let t = start; t <= lastUpload; t += 60) {
    const { weekend, min } = local(t);
    if (min === 0) lessonsToday = room.lessons - (rnd() < 0.3 ? 1 : 0);

    const inLesson = !weekend && LESSONS.slice(0, lessonsToday).some(([a, b]) => min >= a && min < b);
    const breakStart = !weekend && LESSONS.some(([, b]) => min === b);
    if (breakStart) windowOpen = rnd() < room.windowP;
    if (inLesson && LESSONS.some(([a]) => min === a)) windowOpen = rnd() < 0.08; // výjimečně větrá i při hodině

    const people = inLesson ? room.pupils * (0.85 + rnd() * 0.15) : !weekend && min > 7 * 60 + 40 && min < 15 * 60 + 30 ? 3 : 0;
    const vent = windowOpen ? 0.09 : room.leak / 60; // za minutu
    c += people * room.gain * (1 + gauss() * 0.05) - vent * (c - OUTDOOR);
    c = Math.max(OUTDOOR - 10, c);

    if (restartAt && !restarted && t >= restartAt) {
      restarted = true;
      boot = hex();
      seq = 0;
      t += 3 * 3600 - 60; // 3 h bez dat
      bootRows.at(-1)[7] = restartAt;
      bootRows.push([TEAM, room.id, boot, t + 60, "uptime", "poweron", t + 60, lastUpload]); // napájení se vrátilo
      acc = 0; n = 0;
      continue;
    }

    acc += c; n++;
    if ((t + 60) % SLOT === 0) {
      seq++;
      const slotTs = t + 60;
      const glitch = room.id === 2 && rnd() < 0.006;
      const co2 = glitch ? null : Math.round(acc / n + gauss() * 6);
      samples.push([TEAM, room.id, boot, seq, slotTs, co2]);
      const tempC = room.temp + (c - 600) / 2500 + Math.sin((min / 1440) * 2 * Math.PI) * 0.6;
      stateAt.set(`${room.id}:${slotTs}`, {
        boot, co2: co2 ?? Math.round(c), t: Math.round(tempC * 100), rh: Math.round((room.rh + (c - 600) / 300) * 100),
      });
      acc = 0; n = 0;
    }
  }
  boots[room.id] = boot;
}

// Nahrání panelu každých 6 h zpětně od posledního.
const panels = [];
const nodeStatus = [];
let cycle = 1;
let exchOk = 0, exchFail = 0;
for (let u = lastUpload - Math.floor((lastUpload - start) / UPLOAD_EVERY) * UPLOAD_EVERY; u <= lastUpload; u += UPLOAD_EVERY) {
  const frac = (u - start) / (lastUpload - start);
  const mv = Math.round(4150 - frac * 290 + gauss() * 6);
  const pct = Math.max(0, Math.min(100, Math.round(100 - frac * 27)));
  cycle += 36;
  let online = 0;
  for (const room of ROOMS) {
    const s = stateAt.get(`${room.id}:${u}`);
    const prev = stateAt.get(`${room.id}:${u - 900}`);
    if (s) {
      online++;
      exchOk += 36;
      nodeStatus.push([u, TEAM, room.id, s.boot, 1, Math.round(-58 - room.id * 6 + gauss() * 3), room.id === 2 && rnd() < 0.1 ? 1 : 0,
        s.co2, s.t, s.rh, prev ? s.co2 - prev.co2 : 0, Math.floor(rnd() * 20)]);
    } else {
      exchFail += 36;
      nodeStatus.push([u, TEAM, room.id, null, 0, null, null, null, null, null, null, null]);
    }
  }
  exchFail += Math.floor(rnd() * 3);
  panels.push([u, TEAM, mv, pct, exchOk, exchFail, cycle, "0528e6a", "deepsleep", online, online * 36, rnd() < 0.1 ? 3 : 0]);
}

// ---------------------------------------------------------------- výstup SQL
const lit = (v) => (v === null || v === undefined ? "NULL" : typeof v === "number" ? String(v) : `'${String(v).replace(/'/g, "''")}'`);
function inserts(table, cols, rows, chunk = 400) {
  const out = [];
  for (let i = 0; i < rows.length; i += chunk) {
    const vals = rows.slice(i, i + chunk).map((r) => `(${r.map(lit).join(",")})`).join(",\n");
    out.push(`INSERT OR IGNORE INTO ${table} (${cols}) VALUES\n${vals};`);
  }
  return out.join("\n");
}

console.log(`-- Ukázková data: ${DAYS} dní, ${samples.length} slotů, ${panels.length} nahrání. Vygenerováno ${new Date().toISOString()}.`);
console.log("DELETE FROM samples; DELETE FROM panel_status; DELETE FROM node_status; DELETE FROM node_boots;");
console.log(inserts("samples", "team,node_id,boot_id,seq,ts,co2", samples));
console.log(inserts("panel_status", "received,team,battery_mv,battery_pct,exch_ok,exch_fail,cycle,fw,reset_reason,nodes_online,inserted,duplicates", panels));
console.log(inserts("node_status", "received,team,node_id,boot_id,online,rssi,err,co2,t_x100,rh_x100,d15,age_s", nodeStatus));
console.log(inserts("node_boots", "team,node_id,boot_id,boot_ts,boot_ts_src,reset_reason,first_seen,last_seen", bootRows));
