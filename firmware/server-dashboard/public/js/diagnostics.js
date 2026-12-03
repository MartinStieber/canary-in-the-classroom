// Okno Diagnostika (otevírá se z Nastavení): kdy a proč se čidlové uzly
// restartovaly. Data z GET /v1/boots (tabulka node_boots, plní ji ingest).
//
// Jeden start = jedno boot_id. Čas startu je přesný na sekundy, když ho
// server spočítal z uptime uzlu (ts_src "uptime"), jinak odhad ze slotů
// historie (±10 min, "slots") nebo jen kdy o něm server poprvé slyšel ("seen").
// Důvod posílá uzel v RESP.reset_reason (let_proto.hpp); starší firmware uzlu
// ho neposílá, pak je "neznámý".

import { getJson } from "./api.js";
import { t } from "./i18n.js";
import { $, DAY, fmtDate, fmtDateTime, fmtDuration, fmtInt, h, local } from "./util.js";

/** Skupiny důvodů: tvar a barva značky v časové ose (barva nikdy sama, vždy i tvar a text). */
const GROUPS = {
  crash: { shape: "diamond", color: "var(--limit)", reasons: ["panic", "int_wdt", "task_wdt", "wdt", "cpu_lockup", "efuse"] },
  power: { shape: "triangle", color: "var(--warn)", reasons: ["poweron", "brownout", "pwr_glitch"] },
  manual: { shape: "circle", color: "var(--ink-2)", reasons: ["external", "software", "usb", "jtag", "sdio", "deepsleep"] },
  unknown: { shape: "ring", color: "var(--ink-3)", reasons: [] },
};
const GROUP_ORDER = ["crash", "power", "manual", "unknown"];

export function reasonGroup(reason) {
  for (const g of GROUP_ORDER) if (GROUPS[g].reasons.includes(reason)) return g;
  return "unknown";
}

/** Popisek důvodu; neznámý kód ze serveru se ukáže tak, jak je. */
export function reasonLabel(reason) {
  if (!reason) return t("rst.none");
  const key = `rst.${reason}`;
  const label = t(key);
  return label === key ? reason : label;
}

const RANGES = [["7d", 7], ["30d", 30], ["90d", 90], ["365d", 365]];

let range = "30d";
let data = null; // poslední odpověď /v1/boots
let loading = false;

export function initDiagnostics() {
  const dlg = $("#diag");
  $("#diag-open").addEventListener("click", () => {
    $("#settings").close();
    dlg.showModal();
    load();
  });
  $("#diag-close").addEventListener("click", () => dlg.close());
  dlg.addEventListener("click", (e) => { if (e.target === dlg) dlg.close(); });
  addEventListener("canary:lang", () => { if (dlg.open) render(); });
  addEventListener("canary:theme", () => { if (dlg.open) render(); });
  renderRange();
}

function renderRange() {
  $("#diag-range").replaceChildren(...RANGES.map(([id]) =>
    h("button", {
      type: "button", role: "radio", "aria-checked": id === range, class: id === range ? "active" : null,
      onclick: () => { if (id !== range) { range = id; renderRange(); load(); } },
    }, t(`diag.range.${id}`)),
  ));
}

async function load() {
  if (loading) return;
  loading = true;
  $("#diag-status").textContent = t("loading");
  try {
    const days = RANGES.find(([id]) => id === range)[1];
    const now = Math.floor(Date.now() / 1000);
    data = await getJson("/v1/boots", { from: now - days * DAY, to: now + 60 });
    $("#diag-status").textContent = "";
    render();
  } catch (e) {
    console.error(e);
    $("#diag-status").textContent = t("diag.failed");
  } finally {
    loading = false;
  }
}

/** Starty jednoho uzlu v čase, s předchozím startem (i před rozsahem). */
function perRoom() {
  return data.rooms.map((room, i) => {
    const boots = data.boots.filter((b) => b.node_id === room.node_id);
    let prev = data.before?.[String(room.node_id)] ?? null;
    const rows = boots.map((b) => {
      const row = { ...b, prev };
      prev = b;
      return row;
    });
    return { ...room, index: i, rows };
  });
}

function render() {
  if (!data) return;
  renderRange();
  const rooms = perRoom();
  renderSummary(rooms);
  renderTimeline(rooms);
  renderLegend();
  renderTable(rooms);
}

// ------------------------------------------------------------- souhrn

function renderSummary(rooms) {
  $("#diag-summary").replaceChildren(...rooms.map((room) => {
    // Restart = start, před kterým uzel už běžel (první známý start je spíš zapojení).
    const restarts = room.rows.filter((r) => r.prev);
    const crashes = restarts.filter((r) => reasonGroup(r.reset_reason) === "crash").length;
    const last = room.rows.at(-1);
    return h("div.diag-room",
      h("div.diag-room-name", h("span.key", { style: `background: var(--room-${room.node_id})` }), room.name),
      h("div.diag-room-count", t("diag.restarts", { n: restarts.length })),
      crashes ? h("div.diag-room-crash", t("diag.crashes", { n: crashes })) : null,
      h("div.diag-room-last", last
        ? t("diag.lastStart", { when: fmtDateTime(last.ts, data.server_unix), reason: reasonLabel(last.reset_reason) })
        : t("diag.noStart")),
    );
  }));
}

// ------------------------------------------------------- časová osa

const W = 760;
const LANE = 52;
const M = { l: 92, r: 16, t: 10, b: 28 };

function marker(shape, x, y, color) {
  const r = 7;
  // Barvy přes style (CSSOM), ne přes atributy: stejně jako chart.js
  const style = shape === "ring" ? `fill: var(--surface); stroke: ${color}` : `fill: ${color}; stroke: var(--surface)`;
  const common = { class: "diag-mark", style, "stroke-width": 2 };
  if (shape === "diamond") return h("polygon", { ...common, points: `${x},${y - r - 1} ${x + r + 1},${y} ${x},${y + r + 1} ${x - r - 1},${y}` });
  if (shape === "triangle") return h("polygon", { ...common, points: `${x},${y - r - 1} ${x + r + 1},${y + r} ${x - r - 1},${y + r}` });
  return h("circle", { ...common, cx: x, cy: y, r: shape === "ring" ? r - 1 : r });
}

/** Půlnoci (Praha) mezi from a to, s krokem ve dnech, ať je popisků nejvýš ~8. */
function dayTicks(from, to) {
  const span = (to - from) / DAY;
  const step = [1, 2, 7, 14, 30, 61].find((s) => span / s <= 8) ?? 91;
  const out = [];
  const l = local(from);
  let tick = from - l.minOfDay * 60 - (from % 60) + DAY; // první půlnoc po from
  while (tick < to) {
    const lt = local(tick);
    if (lt.h !== 0) tick -= lt.h * 3600; // přechod letního času
    out.push(tick);
    tick += step * DAY;
  }
  return out;
}

function renderTimeline(rooms) {
  const { from, to } = data;
  const H = M.t + rooms.length * LANE + M.b;
  const x = (ts) => M.l + ((ts - from) / (to - from)) * (W - M.l - M.r);
  const svg = h("svg.diag-svg", { viewBox: `0 0 ${W} ${H}`, role: "img", "aria-label": t("diag.chartAria") });
  const tip = $("#diag-tip");

  for (const tick of dayTicks(from, to)) {
    svg.append(
      h("line.diag-grid", { x1: x(tick), x2: x(tick), y1: M.t, y2: H - M.b }),
      h("text.diag-axis", { x: x(tick), y: H - 8, "text-anchor": "middle" }, fmtDate(tick)),
    );
  }

  rooms.forEach((room, i) => {
    const laneY = M.t + i * LANE + LANE / 2;
    svg.append(
      h("text.diag-lane", { x: 0, y: laneY + 4 }, room.name),
      h("line.diag-track", { x1: M.l, x2: W - M.r, y1: laneY, y2: laneY }),
    );
    // Starty blízko sebe (např. dva restarty za hodinu na 30denní ose) by se
    // překryly: další značku posunout nad/pod osu.
    const STACK = [0, -13, 13];
    let lastX = -Infinity;
    let level = 0;
    for (const b of room.rows) {
      const g = reasonGroup(b.reset_reason);
      const mx = x(b.ts);
      level = mx - lastX < 15 ? (level + 1) % STACK.length : 0;
      lastX = mx;
      const y = laneY + STACK[level];
      const label = `${room.name}: ${fmtDateTime(b.ts, data.server_unix)}, ${reasonLabel(b.reset_reason)}`;
      const show = () => {
        tip.replaceChildren(
          h("div.tip-time", fmtDateTime(b.ts, data.server_unix), b.ts_src !== "uptime" ? ` (${t(`diag.src.${b.ts_src}`)})` : ""),
          h("div.tip-row", h("strong", room.name)),
          h("div.tip-row", reasonLabel(b.reset_reason)),
          b.prev ? h("div.tip-row.tip-name", t("diag.ranBefore", { d: fmtDuration((b.ts - b.prev.ts) / 60) })) : null,
          h("div.tip-row.tip-name.mono", b.boot_id),
        );
        const box = svg.getBoundingClientRect();
        const scale = box.width / W;
        tip.style.left = `${Math.min(Math.max(0, mx * scale - 90), box.width - 190)}px`;
        tip.style.top = `${(y + 14) * scale}px`;
        tip.classList.add("visible");
      };
      const hide = () => tip.classList.remove("visible");
      svg.append(h("g.diag-hit", { tabindex: 0, role: "img", "aria-label": label, onpointerenter: show, onpointerleave: hide, onfocus: show, onblur: hide },
        h("circle", { cx: mx, cy: y, r: 12, fill: "transparent" }),
        marker(GROUPS[g].shape, mx, y, GROUPS[g].color),
      ));
    }
    if (!room.rows.length) svg.append(h("text.diag-empty", { x: (M.l + W - M.r) / 2, y: laneY - 8, "text-anchor": "middle" }, t("diag.noStartShort")));
  });

  $("#diag-timeline").replaceChildren(svg);
}

function renderLegend() {
  $("#diag-legend").replaceChildren(...GROUP_ORDER.map((g) => {
    const svg = h("svg", { viewBox: "0 0 20 20", width: 16, height: 16, "aria-hidden": "true" }, marker(GROUPS[g].shape, 10, 10, GROUPS[g].color));
    return h("span.diag-legend-item", svg, t(`diag.group.${g}`));
  }));
}

// ------------------------------------------------------------ tabulka

function renderTable(rooms) {
  const rows = rooms.flatMap((room) => room.rows.map((r) => ({ ...r, room }))).sort((a, b) => b.ts - a.ts);
  if (!rows.length) {
    $("#diag-table").replaceChildren(h("caption.empty-note", t("diag.none")));
    $("#diag-count").textContent = "";
    return;
  }
  $("#diag-table").replaceChildren(
    h("thead", h("tr", ...t("diag.cols").map((c) => h("th", { scope: "col" }, c)))),
    h("tbody", ...rows.map((r) => {
      const g = reasonGroup(r.reset_reason);
      return h("tr",
        h("td.num", fmtDateTime(r.ts, data.server_unix), r.ts_src !== "uptime" ? h("small.muted", ` ${t(`diag.src.${r.ts_src}`)}`) : null),
        h("th", { scope: "row" }, h("span.key", { style: `background: var(--room-${r.room.node_id})` }), r.room.name),
        h("td", h(`span.chip${g === "crash" ? ".chip-bad" : ""}`, reasonLabel(r.reset_reason)),
          r.reset_reason ? h("small.muted.mono", ` ${r.reset_reason}`) : null),
        h("td.num", r.prev ? fmtDuration((r.ts - r.prev.ts) / 60) : "–"),
        h("td.mono", r.boot_id),
      );
    })),
  );
  $("#diag-count").textContent = t("diag.count", { n: fmtInt(rows.length) });
}
