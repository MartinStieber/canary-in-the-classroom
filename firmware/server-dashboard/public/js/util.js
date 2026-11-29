// Formátování, čas v Europe/Prague, kategorie CO2, malý pomocník pro DOM.
// Texty a formát čísel podle jazyka dashboardu (i18n.js), čas je vždy pražský.

import { getLang, t } from "./i18n.js";

export const TZ = "Europe/Prague";
export const CO2_WARN = 1000; // stejně jako kCo2WarnPpm v dashboard_data.hpp
export const CO2_LIMIT = 1500; // kCo2LimitPpm
export const SLOT_S = 600;
export const HOUR = 3600;
export const DAY = 86400;

/** Vyučování pro filtr "jen školní doba": Po–Pá, 7:30–15:30 místního času. */
export const SCHOOL = { days: [1, 2, 3, 4, 5], fromMin: 7 * 60 + 30, toMin: 15 * 60 + 30 };

// ------------------------------------------------------------------- čísla

// Formátovače podle jazyka (Intl.NumberFormat je drahé vytvářet pokaždé).
const numFmts = new Map();
function nf(digits) {
  const key = `${getLang()}:${digits}`;
  let f = numFmts.get(key);
  if (!f) {
    f = new Intl.NumberFormat(t("locale"), digits ? { maximumFractionDigits: digits, minimumFractionDigits: digits } : {});
    numFmts.set(key, f);
  }
  return f;
}
export const fmtInt = (n) => (n == null || Number.isNaN(n) ? "–" : nf(0).format(Math.round(n)));
export const fmt1 = (n) => (n == null || Number.isNaN(n) ? "–" : nf(1).format(n));
export const fmtPct = (x) => (x == null || Number.isNaN(x) ? "–" : t("pct", { n: nf(0).format(Math.round(x * 100)) }));

/** Délka v minutách jako "3 h 20 min", "45 min", "2 dny 4 h" / "2 days 4 h". */
export function fmtDuration(min) {
  if (min == null) return "–";
  min = Math.round(min);
  if (min < 60) return `${min} min`;
  const d = Math.floor(min / 1440);
  const h = Math.floor((min % 1440) / 60);
  const m = min % 60;
  if (d > 0) return `${t("days", { n: d })}${h ? ` ${h} h` : ""}`;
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

/** Den v týdnu (1 = pondělí): zkratka, celé jméno, "v pondělí" / "on Monday". */
export const wdShort = (wd) => t("wd.short")[wd];
export const wdLong = (wd) => t("wd.long")[wd];
export const wdOn = (wd) => t("wd.on")[wd];
export const monthShort = (mo) => t("months")[mo];

const pad = (n) => String(n).padStart(2, "0");
export const fmtTime = (ts) => { const l = local(ts); return `${l.h}:${pad(l.min)}`; };
export const fmtDate = (ts) => { const l = local(ts); return t("date", { d: l.d, mo: l.mo }); };
export const fmtDay = (ts) => { const l = local(ts); return t("day", { wd: wdShort(l.wd), d: l.d, mo: l.mo }); };
export function fmtDateTime(ts, now = Date.now() / 1000) {
  const l = local(ts);
  const n = local(now);
  const sameDay = l.y === n.y && l.mo === n.mo && l.d === n.d;
  const yesterday = local(now - DAY);
  const isYesterday = l.y === yesterday.y && l.mo === yesterday.mo && l.d === yesterday.d;
  const day = sameDay ? t("today") : isYesterday ? t("yesterday") : fmtDay(ts);
  return `${day} ${fmtTime(ts)}`;
}

/** "právě teď", "před 12 min", "před 3 h 5 min", "před 2 dny" (a anglicky). */
export function fmtAgo(ts, now = Date.now() / 1000) {
  const s = Math.max(0, now - ts);
  if (s < 90) return t("ago.now");
  const min = Math.round(s / 60);
  if (min < 60) return t("ago", { d: `${min} min` });
  if (min < 48 * 60) {
    const h = Math.floor(min / 60);
    const m = min % 60;
    return t("ago", { d: m && h < 6 ? `${h} h ${m} min` : `${Math.round(min / 60)} h` });
  }
  const d = Math.round(min / 1440);
  return d === 1 ? t("yesterday") : t("ago.days", { n: d });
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
export const categoryLabel = (cat) => t(`cat.${cat}`);
export const CATEGORY_RANK = { none: 0, ok: 1, warn: 2, limit: 3 };

/** RSSI [dBm] na 0–4 čárky a slovo. */
export function signal(rssi) {
  const bars = rssi == null || rssi === 0 ? 0 : rssi >= -60 ? 4 : rssi >= -70 ? 3 : rssi >= -80 ? 2 : 1;
  return { bars, label: t(bars ? `signal.${bars}` : "signal.unknown") };
}

/** Bity err_flags (let_proto.hpp): bit, vážná chyba? Popisek je v i18n.js jako err.<index>. */
export const ERR_BITS = [
  [1 << 0, true],
  [1 << 1, true],
  [1 << 2, true],
  [1 << 3, true],
  [1 << 4, true],
  [1 << 5, false],
];
export function decodeErr(err) {
  if (!err) return [];
  return ERR_BITS.flatMap(([bit, serious], i) => (err & bit ? [{ label: t(`err.${i}`), serious }] : []));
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
