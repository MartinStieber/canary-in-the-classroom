// Analýza 10min slotů v prohlížeči. Čas slotu (ts) je jeho KONEC, proto se pro
// zařazení do hodiny / školní doby bere střed slotu (ts - 300 s).

import { CO2_LIMIT, CO2_WARN, SLOT_S, isSchoolTime, local } from "./util.js";

const MID = SLOT_S / 2;
/** Pokles, který považujeme za vyvětrání: aspoň o tolik ppm za jeden slot. */
export const VENT_DROP_PPM = 150;
const VENT_FROM_PPM = 900;

/** Naměřené body v rozsahu (from, to], volitelně jen ve školní době. */
export function points(series, from, to, school) {
  const out = [];
  if (!series) return out;
  for (let i = 0; i < series.t.length; i++) {
    const t = series.t[i];
    const v = series.v[i];
    if (t <= from || t > to || v == null) continue;
    if (school && !isSchoolTime(t - MID)) continue;
    out.push({ t, v });
  }
  return out;
}

/** Počet slotů, které v rozsahu měly být (od prvního měření uzlu). */
function expectedSlots(from, to, firstTs, school) {
  if (firstTs == null) return 0;
  // Sloty s koncem t v (from, to] a ne dřív než první měření uzlu.
  const start = Math.ceil(Math.max(from + 1, firstTs) / SLOT_S) * SLOT_S;
  let n = 0;
  for (let t = start; t <= to; t += SLOT_S) {
    if (!school || isSchoolTime(t - MID)) n++;
  }
  return n;
}

function quantile(sorted, q) {
  if (!sorted.length) return null;
  const pos = (sorted.length - 1) * q;
  const lo = Math.floor(pos);
  const hi = Math.ceil(pos);
  return sorted[lo] + (sorted[hi] - sorted[lo]) * (pos - lo);
}

/** Souvislé úseky slotů splňujících podmínku (mezera > 1 slot úsek přeruší). */
function runs(pts, test) {
  const out = [];
  let cur = null;
  for (let i = 0; i < pts.length; i++) {
    const p = pts[i];
    const contiguous = cur && p.t - pts[i - 1].t === SLOT_S;
    if (test(p.v)) {
      if (!contiguous || !cur) {
        if (cur) out.push(cur);
        cur = { start: p.t - SLOT_S, end: p.t, peak: p.v, peakT: p.t };
      } else {
        cur.end = p.t;
        if (p.v > cur.peak) { cur.peak = p.v; cur.peakT = p.t; }
      }
    } else if (cur) {
      out.push(cur);
      cur = null;
    }
  }
  if (cur) out.push(cur);
  return out.map((r) => ({ ...r, minutes: (r.end - r.start) / 60 }));
}

/** Prudké poklesy CO2 = nejspíš otevřené okno. Navazující poklesy se sloučí. */
function ventilations(pts) {
  const out = [];
  let cur = null;
  for (let i = 1; i < pts.length; i++) {
    const a = pts[i - 1];
    const b = pts[i];
    const step = b.t - a.t === SLOT_S;
    const drop = a.v - b.v;
    if (step && drop >= VENT_DROP_PPM / 2 && (cur || (drop >= VENT_DROP_PPM && a.v >= VENT_FROM_PPM))) {
      if (!cur) cur = { t: a.t, from: a.v, to: b.v, end: b.t };
      else { cur.to = b.v; cur.end = b.t; }
    } else if (cur) {
      out.push(cur);
      cur = null;
    }
  }
  if (cur) out.push(cur);
  return out.map((v) => ({ ...v, drop: v.from - v.to, minutes: (v.end - v.t) / 60 }));
}

export function roomStats(pts, { from, to, firstTs, school }) {
  const values = pts.map((p) => p.v);
  const sorted = [...values].sort((a, b) => a - b);
  const n = values.length;
  const expected = expectedSlots(from, to, firstTs, school);
  let max = null;
  let maxT = null;
  let sum = 0;
  let warn = 0;
  let limit = 0;
  for (const p of pts) {
    sum += p.v;
    if (max == null || p.v > max) { max = p.v; maxT = p.t; }
    if (p.v >= CO2_LIMIT) limit++;
    else if (p.v >= CO2_WARN) warn++;
  }
  const episodes = runs(pts, (v) => v >= CO2_LIMIT);
  return {
    n,
    expected,
    coverage: expected ? Math.min(1, n / expected) : null,
    mean: n ? sum / n : null,
    median: quantile(sorted, 0.5),
    p95: quantile(sorted, 0.95),
    max,
    maxT,
    minutesWarnOrMore: (warn + limit) * (SLOT_S / 60),
    minutesLimit: limit * (SLOT_S / 60),
    shares: n ? { ok: (n - warn - limit) / n, warn: warn / n, limit: limit / n } : null,
    episodes,
    longest: episodes.reduce((m, e) => Math.max(m, e.minutes), 0),
    ventilations: ventilations(pts),
  };
}

/** Týdenní profil: průměr CO2 po dnech v týdnu (1–7) a hodinách (0–23). */
export function weekProfile(pts) {
  const sum = Array.from({ length: 8 }, () => new Float64Array(24));
  const cnt = Array.from({ length: 8 }, () => new Uint32Array(24));
  for (const p of pts) {
    const l = local(p.t - MID);
    sum[l.wd][l.h] += p.v;
    cnt[l.wd][l.h]++;
  }
  const cells = [];
  for (let wd = 1; wd <= 7; wd++) {
    for (let hr = 0; hr < 24; hr++) {
      const c = cnt[wd][hr];
      cells.push({ wd, h: hr, n: c, mean: c ? sum[wd][hr] / c : null });
    }
  }
  return cells;
}

const WD_IN = ["", "v pondělí", "v úterý", "ve středu", "ve čtvrtek", "v pátek", "v sobotu", "v neděli"];

/**
 * Několik vět o tom, co data ukazují. Jen z čísel, žádné obecné rady.
 * rooms: [{ name, stats, profile }]
 */
export function insights(rooms, { school }) {
  const out = [];
  const withData = rooms.filter((r) => r.stats.n > 0);
  if (!withData.length) return out;
  const scope = school ? "školní doby" : "měřeného času";

  const worst = [...withData].sort((a, b) => (b.stats.shares?.limit ?? 0) - (a.stats.shares?.limit ?? 0))[0];
  if (worst.stats.shares.limit >= 0.02) {
    // Nejhorší hodina v týdnu (aspoň 3 měření).
    const cell = worst.profile.filter((c) => c.n >= 3).sort((a, b) => b.mean - a.mean)[0];
    out.push({
      kind: "limit",
      room: worst.name,
      text: `je nad ${CO2_LIMIT} ppm ${Math.round(worst.stats.shares.limit * 100)} % ${scope}` +
        (cell ? `, nejhůř ${WD_IN[cell.wd]} ${cell.h}–${cell.h + 1} h (průměr ${Math.round(cell.mean)} ppm).` : "."),
    });
  }

  const good = withData.filter((r) => (r.stats.shares?.ok ?? 0) >= 0.9);
  for (const r of good.slice(0, 2)) {
    out.push({ kind: "ok", room: r.name, text: `má ${Math.round(r.stats.shares.ok * 100)} % ${scope} pod ${CO2_WARN} ppm.` });
  }

  const longest = [...withData].sort((a, b) => b.stats.longest - a.stats.longest)[0];
  if (longest.stats.longest >= 40) {
    const ep = longest.stats.episodes.reduce((m, e) => (e.minutes > m.minutes ? e : m));
    out.push({ kind: "episode", room: longest.name, text: `měla nejdelší úsek nad ${CO2_LIMIT} ppm: ${Math.round(ep.minutes)} min v kuse, špička ${Math.round(ep.peak)} ppm.`, at: ep });
  }

  const vents = withData.map((r) => ({ r, n: r.stats.ventilations.length })).sort((a, b) => a.n - b.n);
  if (vents.length > 1 && vents.at(-1).n > 0) {
    const most = vents.at(-1);
    out.push({ kind: "vent", room: most.r.name, text: `větrala nejčastěji: ${most.n}× prudký pokles CO₂ (o ${VENT_DROP_PPM}+ ppm za 10 min).` });
  }

  const gaps = withData.filter((r) => r.stats.coverage != null && r.stats.coverage < 0.9);
  for (const r of gaps) {
    out.push({ kind: "gap", room: r.name, text: `má data jen za ${Math.round(r.stats.coverage * 100)} % rozsahu (výpadek uzlu nebo panelu).` });
  }
  return out;
}
