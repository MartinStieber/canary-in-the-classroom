// Formátování, čas v Europe/Prague, kategorie CO2, malý pomocník pro DOM.

export const TZ = "Europe/Prague";
export const CO2_WARN = 1000; // stejně jako kCo2WarnPpm v dashboard_data.hpp
export const CO2_LIMIT = 1500; // kCo2LimitPpm
export const SLOT_S = 600;
export const HOUR = 3600;
export const DAY = 86400;

/** Vyučování pro filtr "jen školní doba": Po–Pá, 7:30–15:30 místního času. */
export const SCHOOL = { days: [1, 2, 3, 4, 5], fromMin: 7 * 60 + 30, toMin: 15 * 60 + 30 };

// ------------------------------------------------------------------- čísla

const nf = new Intl.NumberFormat("cs-CZ");
const nf1 = new Intl.NumberFormat("cs-CZ", { maximumFractionDigits: 1, minimumFractionDigits: 1 });
export const fmtInt = (n) => (n == null || Number.isNaN(n) ? "–" : nf.format(Math.round(n)));
export const fmt1 = (n) => (n == null || Number.isNaN(n) ? "–" : nf1.format(n));
export const fmtPct = (x) => (x == null || Number.isNaN(x) ? "–" : `${nf.format(Math.round(x * 100))} %`);

/** Délka v minutách jako "3 h 20 min", "45 min", "2 dny 4 h". */
export function fmtDuration(min) {
  if (min == null) return "–";
  min = Math.round(min);
  if (min < 60) return `${min} min`;
  const d = Math.floor(min / 1440);
  const h = Math.floor((min % 1440) / 60);
  const m = min % 60;
  if (d > 0) return `${d} ${d === 1 ? "den" : d < 5 ? "dny" : "dní"}${h ? ` ${h} h` : ""}`;
  return m ? `${h} h ${m} min` : `${h} h`;
}

// --------------------------------------------------------------------- čas

const partsFmt = new Intl.DateTimeFormat("en-GB", {
  timeZone: TZ, year: "numeric", month: "2-digit", day: "2-digit",
  hour: "2-digit", minute: "2-digit", weekday: "short", hourCycle: "h23",
});
const WD = { Mon: 1, Tue: 2, Wed: 3, Thu: 4, Fri: 5, Sat: 6, Sun: 7 };
const partsCache = new Map();

/** Místní složky času (Europe/Prague) pro unix [s]. Výsledek je cachovaný po hodinách. */
export function local(t) {
  const hourKey = Math.floor(t / HOUR);
  let base = partsCache.get(hourKey);
  if (!base) {
    const p = Object.fromEntries(partsFmt.formatToParts(new Date(hourKey * HOUR * 1000)).map((x) => [x.type, x.value]));
    base = { y: +p.year, mo: +p.month, d: +p.day, h: +p.hour, wd: WD[p.weekday] };
    if (partsCache.size > 20000) partsCache.clear();
    partsCache.set(hourKey, base);
  }
  const min = Math.floor((t % HOUR) / 60);
  return { ...base, min, minOfDay: base.h * 60 + min };
}

export function isSchoolTime(t) {
  const l = local(t);
  return SCHOOL.days.includes(l.wd) && l.minOfDay >= SCHOOL.fromMin && l.minOfDay < SCHOOL.toMin;
}

const WD_SHORT = ["", "po", "út", "st", "čt", "pá", "so", "ne"];
export const WD_LONG = ["", "pondělí", "úterý", "středa", "čtvrtek", "pátek", "sobota", "neděle"];
export const WD_ABBR = WD_SHORT;

const pad = (n) => String(n).padStart(2, "0");
export const fmtTime = (t) => { const l = local(t); return `${l.h}:${pad(l.min)}`; };
export const fmtDate = (t) => { const l = local(t); return `${l.d}. ${l.mo}.`; };
export const fmtDay = (t) => { const l = local(t); return `${WD_SHORT[l.wd]} ${l.d}. ${l.mo}.`; };
export function fmtDateTime(t, now = Date.now() / 1000) {
  const l = local(t);
  const n = local(now);
  const sameDay = l.y === n.y && l.mo === n.mo && l.d === n.d;
  const yesterday = local(now - DAY);
  const isYesterday = l.y === yesterday.y && l.mo === yesterday.mo && l.d === yesterday.d;
  const day = sameDay ? "dnes" : isYesterday ? "včera" : fmtDay(t);
  return `${day} ${fmtTime(t)}`;
}

/** "právě teď", "před 12 min", "před 3 h 5 min", "před 2 dny". */
export function fmtAgo(t, now = Date.now() / 1000) {
  const s = Math.max(0, now - t);
  if (s < 90) return "právě teď";
  const min = Math.round(s / 60);
  if (min < 60) return `před ${min} min`;
  if (min < 48 * 60) {
    const h = Math.floor(min / 60);
    const m = min % 60;
    return m && h < 6 ? `před ${h} h ${m} min` : `před ${Math.round(min / 60)} h`;
  }
  const d = Math.round(min / 1440);
  return d === 1 ? "včera" : `před ${d} dny`;
}

/** Den (YYYY-MM-DD) z <input type=date> na unix začátku dne v Praze. */
export function dateInputToUnix(value, endOfDay = false) {
  if (!value) return null;
  const [y, m, d] = value.split("-").map(Number);
  // Půlnoc v Praze: zkusit UTC posun +1 a +2 h a vzít ten, který sedí.
  for (const off of [1, 2]) {
    const t = Date.UTC(y, m - 1, d, 0, 0) / 1000 - off * HOUR;
    const l = local(t);
    if (l.h === 0 && l.d === d) return endOfDay ? t + DAY - 1 : t;
  }
  return Date.UTC(y, m - 1, d) / 1000;
}
export function unixToDateInput(t) {
  const l = local(t);
  return `${l.y}-${pad(l.mo)}-${pad(l.d)}`;
}

// ---------------------------------------------------------------- kategorie

/** Stav podle e-ink panelu: ok (V POŘÁDKU), warn (VYVĚTRAT), limit (NAD LIMITEM), none (BEZ DAT). */
export function category(co2) {
  if (co2 == null) return "none";
  if (co2 >= CO2_LIMIT) return "limit";
  if (co2 >= CO2_WARN) return "warn";
  return "ok";
}
export const CATEGORY_LABEL = { ok: "V pořádku", warn: "Vyvětrat", limit: "Nad limitem", none: "Bez dat" };
export const CATEGORY_RANK = { none: 0, ok: 1, warn: 2, limit: 3 };

/** RSSI [dBm] na 0–4 čárky a slovo. */
export function signal(rssi) {
  if (rssi == null || rssi === 0) return { bars: 0, label: "neznámý" };
  if (rssi >= -60) return { bars: 4, label: "výborný" };
  if (rssi >= -70) return { bars: 3, label: "dobrý" };
  if (rssi >= -80) return { bars: 2, label: "slabý" };
  return { bars: 1, label: "velmi slabý" };
}

/** Bity err_flags (let_proto.hpp) na lidské popisky. */
export const ERR_BITS = [
  [1 << 0, "čidlo neodpovídá (I²C)", true],
  [1 << 1, "špatné CRC dat z čidla", true],
  [1 << 2, "zatím žádné platné měření", true],
  [1 << 3, "CO₂ mimo rozsah 300–5000 ppm", true],
  [1 << 4, "poslední měření starší než 60 s", true],
  [1 << 5, "historie zatím kratší než 24 h", false],
];
export function decodeErr(err) {
  if (!err) return [];
  return ERR_BITS.filter(([bit]) => err & bit).map(([, label, serious]) => ({ label, serious }));
}

// --------------------------------------------------------------------- DOM

/**
 * h("div.card#id", { onclick, "aria-label": "..." }, child, "text", ...)
 * Text vždy jako textNode (data ze serveru nikdy přes innerHTML).
 */
export function h(sel, attrs, ...children) {
  const [, tag = "div", rest = ""] = sel.match(/^([a-z0-9-]+)?(.*)$/i) ?? [];
  const el = tag === "svg" || SVG_TAGS.has(tag) ? document.createElementNS(SVG_NS, tag) : document.createElement(tag);
  for (const m of rest.matchAll(/([.#])([\w-]+)/g)) {
    if (m[1] === ".") el.classList.add(m[2]);
    else el.id = m[2];
  }
  if (attrs && (typeof attrs !== "object" || attrs instanceof Node || Array.isArray(attrs))) {
    children.unshift(attrs);
    attrs = null;
  }
  for (const [k, v] of Object.entries(attrs ?? {})) {
    if (v == null || v === false) continue;
    if (k.startsWith("on")) el.addEventListener(k.slice(2), v);
    else if (k === "text") el.textContent = v;
    else if (k === "style") {
      // Přes CSSOM: atribut style by přísná CSP (bez 'unsafe-inline') zablokovala.
      for (const decl of String(v).split(";")) {
        const i = decl.indexOf(":");
        if (i > 0) el.style.setProperty(decl.slice(0, i).trim(), decl.slice(i + 1).trim());
      }
    }
    else el.setAttribute(k, v === true ? "" : v);
  }
  for (const c of children.flat(Infinity)) {
    if (c == null || c === false) continue;
    el.append(c instanceof Node ? c : document.createTextNode(String(c)));
  }
  return el;
}
export const SVG_NS = "http://www.w3.org/2000/svg";
const SVG_TAGS = new Set(["g", "path", "rect", "circle", "line", "text", "polyline", "polygon", "ellipse", "defs", "clipPath", "pattern", "title", "tspan", "linearGradient", "stop"]);

export const $ = (sel, root = document) => root.querySelector(sel);
export const clamp = (x, a, b) => Math.min(b, Math.max(a, x));
export const reducedMotion = () => window.matchMedia("(prefers-reduced-motion: reduce)").matches;
