// Dashboard: načtení dat, filtr rozsahu, vykreslení sekcí.

import { AuthError, LimitError, captureTokenFromUrl, download, getJson, getToken, setToken } from "./api.js";
import { AirField } from "./air.js";
import { Canary, canaryIcon } from "./canary.js";
import { LineChart, sparkline } from "./chart.js";
import { applyStatic, t } from "./i18n.js";
import { initDiagnostics } from "./diagnostics.js";
import { initSettings, panelLangFact, renderSettings } from "./settings.js";
import { insights, points, roomStats, weekProfile, VENT_DROP_PPM } from "./stats.js";
import {
  $, CO2_LIMIT, CO2_WARN, DAY, HOUR, SLOT_S,
  category, categoryLabel, dateInputToUnix, decodeErr, fmt1, fmtAgo, fmtDate, fmtDateTime, fmtDay, fmtDuration,
  fmtInt, fmtPct, fmtTime, h, local, reducedMotion, signal, unixToDateInput, wdLong, wdShort,
} from "./util.js";

const ROOM_IDS = [1, 2, 3];
const roomColor = (id) => `var(--room-${id})`;
const POLL_MS = 120_000;

let canary = null; // vytvoří se dole, po načtení stránky

const S = {
  summary: null,
  series: null,
  spark: null,
  status: null,
  loadedUpload: undefined, // lastUpload(), ke kterému jsou načtené series a status (undefined = zatím nic)
  range: "7d",
  custom: null, // { from, to } z kalendáře nebo přiblížení
  beforeZoom: null,
  school: false,
  visible: new Set(ROOM_IDS),
  heatRoom: null,
  events: "episodes",
  snippet: "python",
  highlight: null,
};

// ------------------------------------------------------------ stav v URL

function readUrl() {
  const q = new URLSearchParams(location.search);
  const r = q.get("r");
  if (["1d", "7d", "30d", "all"].includes(r)) S.range = r;
  const from = Number(q.get("from")), to = Number(q.get("to"));
  if (from && to && to > from) { S.range = "custom"; S.custom = { from, to }; }
  S.school = q.get("school") === "1";
  const rooms = q.get("rooms");
  if (rooms) {
    const ids = rooms.split(",").map(Number).filter((n) => ROOM_IDS.includes(n));
    if (ids.length) S.visible = new Set(ids);
  }
}

function writeUrl() {
  const q = new URLSearchParams();
  if (S.range === "custom" && S.custom) { q.set("from", S.custom.from); q.set("to", S.custom.to); }
  else if (S.range !== "7d") q.set("r", S.range);
  if (S.school) q.set("school", "1");
  if (S.visible.size !== ROOM_IDS.length) q.set("rooms", [...S.visible].join(","));
  const s = q.toString();
  history.replaceState(null, "", `${location.pathname}${s ? `?${s}` : ""}${location.hash}`);
}

// --------------------------------------------------------------- odvozené

const now = () => S.summary?.server_unix ?? Math.floor(Date.now() / 1000);
const lastUpload = () => S.summary?.panel?.received ?? null;
const roomName = (id) => S.summary?.rooms.find((r) => r.node_id === id)?.name ?? t("room.fallback", { id });

function firstSampleTs() {
  const ts = S.summary?.rooms.map((r) => r.first_sample_ts).filter(Boolean) ?? [];
  return ts.length ? Math.min(...ts) : null;
}

/** Rozsah pro graf a analýzu. */
function currentRange() {
  const tNow = now();
  if (S.range === "custom" && S.custom) return S.custom;
  if (S.range === "1d") return { from: tNow - DAY, to: tNow };
  if (S.range === "30d") return { from: tNow - 30 * DAY, to: tNow };
  if (S.range === "all") return { from: (firstSampleTs() ?? tNow - 30 * DAY) - SLOT_S, to: tNow };
  return { from: tNow - 7 * DAY, to: tNow };
}

/** Měření starší než tohle [s] se nezobrazí (kMaxMeasurementAgeS v central-station/src/main.cpp). */
const MAX_MEASUREMENT_AGE_S = 120;

/**
 * Stav učebny podle posledního nahrání, stejně jako e-ink panel: okamžité
 * CO2 z odpovědi uzlu (node_status), ne 10min průměr posledního slotu.
 */
function roomState(room) {
  const st = room.status;
  const offline = st && !st.online;
  const errs = decodeErr(st?.err).filter((e) => e.serious);
  const tooOld = st?.age_s != null && st.age_s > MAX_MEASUREMENT_AGE_S;
  const valid = st && !offline && !errs.length && !tooOld && st.co2 != null;
  const co2 = valid ? st.co2 : null;
  return {
    co2,
    cat: category(co2),
    at: valid ? st.received - (st.age_s ?? 0) : null,
    offline,
    errs,
    tooOld,
    neverSeen: !st,
  };
}

// ------------------------------------------------------------- načítání

async function loadSummary() {
  S.summary = await getJson("/v1/summary");
}

async function loadSeries() {
  const { from, to } = currentRange();
  const tNow = now();
  const [series, spark] = await Promise.all([
    getJson("/v1/series", { from, to }),
    // Graf v kartě: 24 h před posledním nahráním.
    getJson("/v1/series", { from: (lastUpload() ?? tNow) - DAY - SLOT_S, to: tNow }),
  ]);
  S.series = series;
  S.spark = spark;
}

async function loadStatus() {
  S.status = await getJson("/v1/status", { from: now() - 30 * DAY, to: now() + 60 });
}

async function loadAll() {
  document.body.classList.add("loading");
  try {
    await loadSummary();
    await Promise.all([loadSeries(), loadStatus()]);
    S.loadedUpload = lastUpload();
    renderAll();
  } catch (e) {
    handleError(e);
  } finally {
    document.body.classList.remove("loading");
    // Kanárek přiletí, až má stránka konečnou výšku (i když se data nenačetla).
    requestAnimationFrame(() => canary?.arrive());
  }
}

async function reloadRange() {
  writeUrl();
  document.body.classList.add("loading");
  try {
    const { from, to } = currentRange();
    S.series = await getJson("/v1/series", { from, to });
    renderFilters();
    renderChart();
    renderAnalysis();
    renderExportRange();
  } catch (e) {
    handleError(e);
  } finally {
    document.body.classList.remove("loading");
  }
}

async function poll() {
  if (document.hidden) return;
  try {
    await loadSummary();
    // Porovnává se s nahráním, ke kterému jsou načtené řady, ne s předchozím
    // summary: když načtení řad selže, další poll ho zkusí znovu.
    if (lastUpload() !== S.loadedUpload) {
      await Promise.all([loadSeries(), loadStatus()]);
      S.loadedUpload = lastUpload();
      renderAll();
    } else {
      renderFreshness();
      renderRoomsFooter();
      renderSettings(S.summary);
    }
  } catch (e) {
    handleError(e);
  }
}

function handleError(e) {
  if (e instanceof AuthError) return showLogin(!!getToken());
  console.error(e);
  $("#freshness").dataset.state = "error";
  $(".freshness-text").textContent = t("fresh.error");
}

// ---------------------------------------------------------------- login

function showLogin(hadToken) {
  const dlg = $("#login");
  $("#login-bird").replaceChildren(canaryIcon("sleep", 72));
  $("#login-error").textContent = hadToken ? t("login.stale") : "";
  if (!dlg.open) dlg.showModal();
}

$("#login-form").addEventListener("submit", async (e) => {
  e.preventDefault();
  setToken($("#login-token").value.trim());
  try {
    await loadSummary();
    $("#login").close();
    loadAll();
  } catch (err) {
    $("#login-error").textContent = t(err instanceof AuthError ? "login.bad" : "login.down");
  }
});

// ------------------------------------------------------------- hlavička

function renderFreshness() {
  const el = $("#freshness");
  const text = $(".freshness-text");
  const up = lastUpload();
  const interval = S.summary?.upload_interval_s ?? 6 * HOUR;
  if (!up) {
    el.dataset.state = "none";
    text.textContent = t("fresh.none");
    return;
  }
  const age = now() - up;
  if (age <= interval * 1.25) {
    el.dataset.state = "ok";
    text.textContent = t("fresh.ok", { ago: fmtAgo(up, now()) });
  } else if (age <= DAY) {
    el.dataset.state = "late";
    text.textContent = t("fresh.late", { dur: fmtDuration(age / 60), h: interval / HOUR });
  } else {
    el.dataset.state = "lost";
    text.textContent = t("fresh.lost", { dur: fmtDuration(age / 60) });
  }
  el.title = t("fresh.title", { when: fmtDateTime(up, now()) });
}

// --------------------------------------------------------------- přehled

let airFields = new Map();

function renderHero() {
  const lead = $("#hero-lead");
  const rooms = S.summary.rooms.map((r) => ({ ...r, st: roomState(r) }));
  const up = lastUpload();

  if (S.summary.uploads.first == null) {
    lead.replaceChildren(
      t("hero.empty"),
      h("span.muted", t("hero.dev")), h("code", "npm run db:demo"), t("hero.or"), h("code", "npm run simulate"), ".",
    );
    canary?.setMood("sleep", t("bird.empty"));
    return;
  }

  const measured = rooms.filter((r) => r.st.co2 != null);
  const bad = measured.filter((r) => r.st.cat === "warn" || r.st.cat === "limit").sort((a, b) => b.st.co2 - a.st.co2);
  const okCount = measured.length - bad.length;
  const when = measured.length ? Math.max(...measured.map((r) => r.st.at)) : up;
  const parts = [t("hero.last", { when: fmtDateTime(when, now()) })];

  if (!measured.length) parts.push(t("hero.noneValid"));
  else if (!bad.length) parts.push(measured.length === rooms.length ? t("hero.allGood") : t("hero.someGood", { ok: okCount, total: rooms.length }));
  else {
    if (okCount) parts.push(t("hero.okRooms", { n: okCount }));
    for (const r of bad) {
      parts.push(h("strong", r.name), " ", h(`span.pill.pill-${r.st.cat}`, categoryLabel(r.st.cat)), ` (${fmtInt(r.st.co2)} ppm). `);
    }
  }
  lead.replaceChildren(...parts);

  // Nálada kanárka.
  const stale = now() - up > DAY;
  const worst = bad[0];
  if (stale || !measured.length) canary?.setMood("sleep", t("bird.stale"));
  else if (worst?.st.cat === "limit") canary?.setMood("limit", t("bird.limit", { room: worst.name, co2: fmtInt(worst.st.co2) }));
  else if (worst) canary?.setMood("warn", t("bird.warn", { room: worst.name, co2: fmtInt(worst.st.co2) }));
  else canary?.setMood("happy", t("bird.happy"));
}

function countUp(el, value) {
  const prev = Number(el.dataset.value);
  el.dataset.value = value ?? "";
  if (value == null) return void (el.textContent = "–");
  if (!Number.isFinite(prev) || reducedMotion() || prev === value) return void (el.textContent = fmtInt(value));
  const t0 = performance.now();
  const step = (t) => {
    const k = Math.min(1, (t - t0) / 700);
    const e = 1 - (1 - k) ** 3;
    el.textContent = fmtInt(prev + (value - prev) * e);
    if (k < 1) requestAnimationFrame(step);
  };
  requestAnimationFrame(step);
}

function signalIcon(rssi) {
  const s = signal(rssi);
  return h("span.signal", { title: rssi ? `${rssi} dBm` : t("signal.unknown") },
    h("svg", { viewBox: "0 0 16 12", "aria-hidden": "true" },
      ...[0, 1, 2, 3].map((i) => h("rect", { x: i * 4, y: 9 - i * 3, width: 3, height: 3 + i * 3, rx: 0.6, class: i < s.bars ? "on" : "off" })),
    ),
    h("span", s.label),
  );
}

function renderRooms() {
  const wrap = $("#rooms");
  const tNow = now();
  for (const room of S.summary.rooms) {
    const id = room.node_id;
    const st = roomState(room);
    let card = wrap.querySelector(`[data-node="${id}"]`);
    if (!card) {
      const canvas = h("canvas.air", { "aria-hidden": "true" });
      card = h("article.room", { "data-node": id, "aria-labelledby": `room-name-${id}` },
        canvas,
        h("header.room-head",
          h("h3.room-name", { id: `room-name-${id}` }),
          h("span.room-pill"),
        ),
        h("div.room-big",
          h("span.room-num"),
          h("span.room-unit"),
          h("span.room-trend"),
        ),
        h("div.room-spark"),
        h("dl.room-meta"),
        h("div.room-errs"),
        h("footer.room-foot",
          h("span.room-when"),
          h("button.room-focus", { type: "button", onclick: () => focusRoom(id) }),
        ),
      );
      wrap.append(card);
      airFields.set(id, new AirField(canvas));
    }

    card.dataset.cat = st.cat;
    card.querySelector(".room-name").textContent = room.name;
    card.querySelector(".room-unit").textContent = t("room.unit");
    card.querySelector(".room-focus").textContent = t("room.focus");
    const pill = card.querySelector(".room-pill");
    pill.textContent = st.offline ? t("room.offline") : st.errs.length || st.tooOld ? t("room.sensorErr") : categoryLabel(st.cat);
    countUp(card.querySelector(".room-num"), st.co2);

    const s = room.status;
    const trend = card.querySelector(".room-trend");
    trend.replaceChildren();
    if (st.co2 != null && s?.d15 != null) {
      const d = s.d15;
      // Stejné prahy jako e-ink (kTrendSlowPpm, kTrendFastPpm v dashboard_render.cpp).
      const arrow = d > 150 ? "↑" : d > 40 ? "↗" : d < -150 ? "↓" : d < -40 ? "↘" : "→";
      trend.append(h("span.arrow", arrow), t("room.trend", { d: `${d > 0 ? "+" : ""}${fmtInt(d)}` }));
      trend.title = t("room.trendTitle");
    }

    // Graf posledních 24 h.
    const sp = card.querySelector(".room-spark");
    const end = lastUpload() ?? tNow;
    sp.replaceChildren(
      sparkline(S.spark?.nodes[id], { from: end - DAY, to: end, color: roomColor(id) }),
      h("div.spark-axis", h("span", "−24 h"), h("span", `${fmtTime(end)}`)),
    );

    const meta = card.querySelector(".room-meta");
    const online = s?.online;
    meta.replaceChildren(
      h("div", h("dt", t("room.temp")), h("dd", online && s.t_x100 != null ? `${fmt1(s.t_x100 / 100)} °C` : "–")),
      h("div", h("dt", t("room.rh")), h("dd", online && s.rh_x100 != null ? fmtPct(s.rh_x100 / 10000) : "–")),
      h("div", h("dt", t("room.signal")), h("dd", online ? signalIcon(s.rssi) : "–")),
    );

    const errs = card.querySelector(".room-errs");
    errs.replaceChildren(...decodeErr(s?.err).map((e) => h(`span.chip${e.serious ? ".chip-bad" : ""}`, e.label)));

    airFields.get(id)?.set(st.co2);
  }
  renderRoomsFooter();
}

function renderRoomsFooter() {
  for (const room of S.summary.rooms) {
    const card = $(`#rooms [data-node="${room.node_id}"]`);
    if (!card) continue;
    const st = roomState(room);
    const when = card.querySelector(".room-when");
    if (st.at) when.textContent = t("room.asOf", { when: fmtDateTime(st.at, now()), ago: fmtAgo(st.at, now()) });
    else if (room.last_online) when.textContent = t("room.lastSeen", { when: fmtDateTime(room.last_online, now()) });
    else when.textContent = t(st.neverSeen ? "room.neverSeen" : "room.noValid");
  }
  const up = lastUpload();
  $("#rooms-note").textContent = up ? t("rooms.note", { when: fmtDateTime(up, now()) }) : "";
}

function focusRoom(id) {
  S.visible = new Set([id]);
  S.heatRoom = id;
  writeUrl();
  renderFilters();
  renderChart();
  renderAnalysis();
  $("#prubeh").scrollIntoView({ behavior: reducedMotion() ? "auto" : "smooth" });
}

// ---------------------------------------------------------------- filtry

function renderFilters() {
  for (const b of document.querySelectorAll("#range-seg button")) {
    const on = b.dataset.range === S.range;
    b.setAttribute("aria-checked", on);
    b.classList.toggle("active", on);
  }
  const { from, to } = currentRange();
  $("#date-from").value = unixToDateInput(from);
  $("#date-to").value = unixToDateInput(to);
  $("#date-to").max = unixToDateInput(now());
  $("#school-only").checked = S.school;
  $("#zoom-reset").hidden = !S.beforeZoom;

  const chips = $("#room-chips");
  chips.replaceChildren(...ROOM_IDS.map((id) =>
    h("button.chip-toggle", {
      type: "button", "aria-pressed": S.visible.has(id),
      onclick: () => {
        if (S.visible.has(id) && S.visible.size === 1) S.visible = new Set(ROOM_IDS);
        else if (S.visible.has(id)) S.visible.delete(id);
        else S.visible.add(id);
        writeUrl(); renderFilters(); renderChart(); renderAnalysis();
      },
    }, h("span.key", { style: `background: ${roomColor(id)}` }), roomName(id)),
  ));
}

for (const b of document.querySelectorAll("#range-seg button")) {
  b.addEventListener("click", () => {
    S.range = b.dataset.range;
    S.custom = null;
    S.beforeZoom = null;
    S.highlight = null;
    reloadRange();
  });
}
for (const id of ["#date-from", "#date-to"]) {
  $(id).addEventListener("change", () => {
    const from = dateInputToUnix($("#date-from").value);
    const to = Math.min(now(), dateInputToUnix($("#date-to").value, true) ?? now());
    if (from == null || to <= from) return;
    S.range = "custom";
    S.custom = { from, to };
    S.beforeZoom = null;
    reloadRange();
  });
}
$("#school-only").addEventListener("change", (e) => {
  S.school = e.target.checked;
  writeUrl();
  renderAnalysis();
  renderChart();
});

function zoomTo(from, to, highlight = null) {
  if (!S.beforeZoom) S.beforeZoom = { range: S.range, custom: S.custom };
  S.range = "custom";
  S.custom = { from: Math.max(from, (firstSampleTs() ?? from) - SLOT_S), to: Math.min(to, now()) };
  S.highlight = highlight;
  reloadRange();
}
$("#zoom-reset").addEventListener("click", resetZoom);
function resetZoom() {
  if (!S.beforeZoom) return;
  S.range = S.beforeZoom.range;
  S.custom = S.beforeZoom.custom;
  S.beforeZoom = null;
  S.highlight = null;
  reloadRange();
}

// ----------------------------------------------------------------- graf

let mainChart;

function visibleSeries(src) {
  return [...S.visible].sort().map((id) => {
    const s = src?.nodes[id] ?? { t: [], v: [] };
    if (!S.school) return { id, name: roomName(id), color: roomColor(id), t: s.t, v: s.v };
    // Mimo vyučování jen vynechat (čára se v mezerách přeruší).
    const pts = points(s, -Infinity, Infinity, true);
    return { id, name: roomName(id), color: roomColor(id), t: pts.map((p) => p.t), v: pts.map((p) => p.v) };
  });
}

function renderChart() {
  const { from, to } = currentRange();
  mainChart ??= new LineChart($("#main-chart"), {
    height: 360,
    unit: "ppm",
    format: fmtInt,
    brush: true,
    bands: [{ from: CO2_WARN, to: CO2_LIMIT, kind: "warn" }, { from: CO2_LIMIT, to: 1e9, kind: "limit" }],
    onZoom: (a, b) => zoomTo(a, b),
    onReset: resetZoom,
  });
  // Popisky se nastavují pokaždé, kvůli přepnutí jazyka.
  Object.assign(mainChart.o, {
    ariaLabel: t("chart.aria"),
    lines: [
      { value: CO2_WARN, label: t("chart.lineWarn", { v: CO2_WARN }), kind: "warn" },
      { value: CO2_LIMIT, label: t("chart.lineLimit", { v: CO2_LIMIT }), kind: "limit" },
    ],
  });
  mainChart.svg.setAttribute("aria-label", mainChart.o.ariaLabel);
  mainChart.setData({ from, to, bucket: SLOT_S, series: visibleSeries(S.series), highlight: S.highlight });
  $("#chart-sub").textContent = t("chart.sub", { from: fmtDay(from), to: fmtDay(to) }) + (S.school ? t("chart.subSchool") : "");
  if (!$("#chart-table").hidden) renderChartTable();
}

$("#table-toggle").addEventListener("click", (e) => {
  const table = $("#chart-table");
  table.hidden = !table.hidden;
  e.currentTarget.setAttribute("aria-expanded", !table.hidden);
  renderTableToggle();
  if (!table.hidden) renderChartTable();
});

function renderTableToggle() {
  $("#table-toggle").textContent = t($("#chart-table").hidden ? "chart.table" : "chart.tableHide");
}

/** Tabulka hodinových průměrů (přístupná alternativa ke grafu). */
function renderChartTable() {
  const series = visibleSeries(S.series);
  const hours = new Map();
  for (const s of series) {
    for (let i = 0; i < s.t.length; i++) {
      if (s.v[i] == null) continue;
      const key = Math.floor((s.t[i] - SLOT_S / 2) / HOUR) * HOUR;
      const row = hours.get(key) ?? {};
      const c = (row[s.id] ??= { sum: 0, n: 0 });
      c.sum += s.v[i]; c.n++;
      hours.set(key, row);
    }
  }
  const keys = [...hours.keys()].sort((a, b) => b - a);
  $("#chart-table").replaceChildren(
    h("table.stats.compact",
      h("caption.sr", t("chart.caption")),
      h("thead", h("tr", h("th", { scope: "col" }, t("chart.hour")), ...series.map((s) => h("th", { scope: "col" }, s.name)))),
      h("tbody", ...keys.map((k) => h("tr",
        h("th", { scope: "row" }, `${fmtDay(k)} ${local(k).h}:00`),
        ...series.map((s) => {
          const c = hours.get(k)[s.id];
          const v = c ? c.sum / c.n : null;
          return h(`td.num.cat-${category(v)}`, fmtInt(v));
        }),
      ))),
    ),
  );
}

// -------------------------------------------------------------- analýza

function analysisData() {
  const { from, to } = currentRange();
  const dataTo = Math.min(to, lastUpload() ?? to);
  return [...S.visible].sort().map((id) => {
    const room = S.summary.rooms.find((r) => r.node_id === id);
    const pts = points(S.series?.nodes[id], from, to, S.school);
    return {
      id,
      name: roomName(id),
      stats: roomStats(pts, { from, to: dataTo, firstTs: room?.first_sample_ts, school: S.school }),
      profile: weekProfile(pts),
    };
  });
}

function renderAnalysis() {
  const rooms = analysisData();
  const { from, to } = currentRange();
  $("#analysis-sub").textContent = `${fmtDay(from)} – ${fmtDay(to)}${t(S.school ? "analysis.school" : "analysis.allDay")}`;
  renderInsights(rooms);
  renderStatsTable(rooms);
  renderShares(rooms);
  renderEvents(rooms);
  renderHeatmap(rooms);
}

function renderInsights(rooms) {
  const items = insights(rooms, { school: S.school });
  const icon = { limit: "!", ok: "✓", episode: "↑", vent: "↓", gap: "…" };
  $("#insights").replaceChildren(...items.map((it) =>
    h(`div.insight.insight-${it.kind}`,
      h("span.insight-icon", { "aria-hidden": "true" }, icon[it.kind]),
      h("p", h("strong", it.room), " ", it.text,
        it.at ? h("button.link-btn", { type: "button", onclick: () => zoomTo(it.at.start - 3 * HOUR, it.at.end + 3 * HOUR, { from: it.at.start, to: it.at.end }) }, t("insight.show")) : null),
    ),
  ));
}

function renderStatsTable(rooms) {
  const rows = [
    [t("stats.mean"), (s) => `${fmtInt(s.mean)} ppm`],
    [t("stats.median"), (s) => `${fmtInt(s.median)} ppm`],
    [t("stats.p95"), (s) => `${fmtInt(s.p95)} ppm`, t("stats.p95Hint")],
    [t("stats.max"), (s) => (s.max == null ? "–" : h("span", `${fmtInt(s.max)} ppm `, h("small.muted", fmtDateTime(s.maxT, now()))))],
    [t("stats.timeAbove", { v: CO2_WARN }), (s) => fmtDuration(s.minutesWarnOrMore), null, (s) => (s.minutesWarnOrMore > 0 ? "warn" : "")],
    [t("stats.timeAbove", { v: CO2_LIMIT }), (s) => fmtDuration(s.minutesLimit), null, (s) => (s.minutesLimit > 0 ? "limit" : "")],
    [t("stats.shareAbove", { v: CO2_LIMIT }), (s) => fmtPct(s.shares?.limit)],
    [t("stats.longest"), (s) => (s.longest ? fmtDuration(s.longest) : "–")],
    [t("stats.vents"), (s) => `${s.ventilations.length}×`, t("stats.ventsHint", { drop: VENT_DROP_PPM })],
    [t("stats.coverage"), (s) => fmtPct(s.coverage)],
  ];
  $("#stats-table").replaceChildren(
    h("thead", h("tr", h("th", { scope: "col" }, ""), ...rooms.map((r) =>
      h("th", { scope: "col" }, h("span.key", { style: `background: ${roomColor(r.id)}` }), r.name)))),
    h("tbody", ...rows.map(([label, fn, hint, cls]) =>
      h("tr",
        h("th", { scope: "row", title: hint ?? null }, label, hint ? h("span.hint-dot", { "aria-hidden": "true" }, "?") : null),
        ...rooms.map((r) => h(`td.num${cls && cls(r.stats) ? `.cat-${cls(r.stats)}` : ""}`, r.stats.n ? fn(r.stats) : "–")),
      ),
    )),
  );
}

function renderShares(rooms) {
  const cats = [["ok", t("shares.below", { v: CO2_WARN })], ["warn", `${CO2_WARN}–${CO2_LIMIT}`], ["limit", t("shares.above", { v: CO2_LIMIT })]];
  $("#shares").replaceChildren(
    h("div.legend", ...cats.map(([c, l]) => h("span.legend-item", h(`span.swatch.swatch-${c}`), `${l} ppm`))),
    ...rooms.map((r) => {
      const sh = r.stats.shares;
      return h("div.share-row",
        h("div.share-name", h("span.key", { style: `background: ${roomColor(r.id)}` }), r.name),
        sh
          ? h("div.share-bar", { role: "img", "aria-label": cats.map(([c, l]) => `${l} ppm ${fmtPct(sh[c])}`).join(", ") },
            ...cats.filter(([c]) => sh[c] > 0).map(([c, l]) =>
              h(`span.seg-${c}`, { style: `flex-grow: ${sh[c]}`, title: `${l} ppm: ${fmtPct(sh[c])} (${fmtDuration((sh[c] * r.stats.n * SLOT_S) / 60)})` },
                sh[c] >= 0.08 ? fmtPct(sh[c]) : "")))
          : h("div.share-bar.empty", t("noData")),
      );
    }),
  );
}

$("#events-seg").addEventListener("click", (e) => {
  const b = e.target.closest("button");
  if (!b) return;
  S.events = b.dataset.ev;
  for (const x of e.currentTarget.querySelectorAll("button")) x.setAttribute("aria-selected", x === b);
  renderEvents(analysisData());
});

function renderEvents(rooms) {
  const el = $("#events");
  const list = rooms.flatMap((r) =>
    S.events === "episodes"
      ? r.stats.episodes.map((e) => ({ r, t: e.start, end: e.end, main: `${fmtDuration(e.minutes)}`, sub: t("events.peak", { v: fmtInt(e.peak) }), sev: e.peak }))
      : r.stats.ventilations.map((v) => ({ r, t: v.t, end: v.end, main: `−${fmtInt(v.drop)} ppm`, sub: t("events.drop", { a: fmtInt(v.from), b: fmtInt(v.to), dur: fmtDuration(v.minutes) }), sev: v.drop })),
  ).sort((a, b) => b.t - a.t);

  if (!list.length) {
    el.replaceChildren(h("p.empty-note", S.events === "episodes" ? t("events.noEpisodes", { v: CO2_LIMIT }) : t("events.noVents")));
    return;
  }
  el.replaceChildren(
    h("ol.events",
      ...list.slice(0, 40).map((it) =>
        h("li",
          h("button.event", {
            type: "button",
            title: t("events.show"),
            onclick: () => { zoomTo(it.t - 3 * HOUR, it.end + 3 * HOUR, { from: it.t, to: it.end }); $("#prubeh").scrollIntoView({ behavior: reducedMotion() ? "auto" : "smooth" }); },
          },
          h("span.key", { style: `background: ${roomColor(it.r.id)}` }),
          h("span.event-when", `${fmtDay(it.t)} ${fmtTime(it.t)}`),
          h("span.event-room", it.r.name),
          h("strong.event-main", it.main),
          h("span.event-sub", it.sub)),
        ),
      ),
    ),
    ...(list.length > 40 ? [h("p.note", t("events.more", { n: list.length }))] : []),
  );
}

const HEAT_STEPS = [600, 800, 1000, 1200, 1500, 2000];
function heatClass(v) {
  if (v == null) return "h-none";
  let i = 0;
  while (i < HEAT_STEPS.length && v >= HEAT_STEPS[i]) i++;
  return `h-${i}`;
}

function renderHeatmap(rooms) {
  if (!rooms.length) return;
  if (!rooms.some((r) => r.id === S.heatRoom)) {
    S.heatRoom = [...rooms].sort((a, b) => (b.stats.mean ?? 0) - (a.stats.mean ?? 0))[0].id;
  }
  $("#heat-seg").replaceChildren(...rooms.map((r) =>
    h("button", {
      type: "button", role: "radio", "aria-checked": r.id === S.heatRoom, class: r.id === S.heatRoom ? "active" : null,
      onclick: () => { S.heatRoom = r.id; renderHeatmap(analysisData()); },
    }, r.name),
  ));

  const room = rooms.find((r) => r.id === S.heatRoom);
  const cells = room.profile;
  const hoursWithData = cells.filter((c) => c.n).map((c) => c.h);
  const h0 = hoursWithData.length ? Math.max(0, Math.min(...hoursWithData, 6)) : 6;
  const h1 = hoursWithData.length ? Math.min(23, Math.max(...hoursWithData, 17)) : 17;
  const hours = Array.from({ length: h1 - h0 + 1 }, (_, i) => h0 + i);
  const days = [1, 2, 3, 4, 5, 6, 7];

  const grid = h("div.heat", { role: "table", "aria-label": t("heat.gridAria", { room: room.name }), style: `--cols: ${hours.length}` },
    h("div.heat-row.heat-hours", { role: "row" }, h("span", { role: "columnheader" }), ...hours.map((x) => h("span", { role: "columnheader" }, x % 2 === 0 ? `${x}` : ""))),
    ...days.map((wd) =>
      h("div.heat-row", { role: "row" },
        h("span.heat-day", { role: "rowheader" }, wdShort(wd)),
        ...hours.map((hr) => {
          const c = cells.find((x) => x.wd === wd && x.h === hr);
          const label = c.n
            ? t("heat.cell", { wd: wdLong(wd), h: hr, h1: hr + 1, mean: fmtInt(c.mean), n: c.n })
            : t("heat.cellEmpty", { wd: wdLong(wd), h: hr });
          return h(`span.heat-cell.${heatClass(c.mean)}`, { role: "cell", tabindex: c.n ? "0" : null, title: label, "aria-label": label, "data-v": c.n ? Math.round(c.mean) : "" });
        }),
      ),
    ),
  );
  const legend = h("div.heat-legend",
    h("span.muted", "ppm"),
    ...["<600", "600", "800", "1000", "1200", "1500", "2000+"].map((l, i) => h("span.heat-key", h(`span.heat-cell.h-${i}`), l)),
    h("span.heat-key", h("span.heat-cell.h-none"), t("noData")),
  );
  $("#heatmap").replaceChildren(grid, legend);
}

// Hodnota buňky při najetí / fokusu (tooltip se sdílí).
const heatTip = h("div.chart-tip.heat-tip");
document.body.append(heatTip);
for (const ev of ["pointerover", "focusin"]) {
  $("#heatmap").addEventListener(ev, (e) => {
    const c = e.target.closest(".heat-cell[aria-label]");
    if (!c || !c.closest(".heat")) return heatTip.classList.remove("visible");
    const r = c.getBoundingClientRect();
    heatTip.textContent = c.getAttribute("aria-label");
    heatTip.classList.add("visible");
    heatTip.style.left = `${Math.min(innerWidth - heatTip.offsetWidth - 8, r.left + scrollX)}px`;
    heatTip.style.top = `${r.top + scrollY - heatTip.offsetHeight - 8}px`;
  });
}
for (const ev of ["pointerleave", "focusout"]) $("#heatmap").addEventListener(ev, () => heatTip.classList.remove("visible"));

// --------------------------------------------------------------- systém

let batteryChart;

function batteryForecast(rows) {
  // Lineární trend procent za posledních 14 dní (stačí na řádový odhad výdrže).
  const pts = rows.filter((r) => r.battery_pct != null && r.received > now() - 14 * DAY);
  if (pts.length < 6) return null;
  const n = pts.length;
  const mx = pts.reduce((s, p) => s + p.received, 0) / n;
  const my = pts.reduce((s, p) => s + p.battery_pct, 0) / n;
  let num = 0, den = 0;
  for (const p of pts) { num += (p.received - mx) * (p.battery_pct - my); den += (p.received - mx) ** 2; }
  const perDay = (num / den) * DAY;
  if (!(perDay < -0.05)) return { perDay, days: null };
  return { perDay, days: pts.at(-1).battery_pct / -perDay };
}

function renderSystem() {
  const panel = S.summary.panel;
  const rows = S.status?.panel ?? [];
  const facts = $("#panel-facts");
  if (!panel) {
    facts.replaceChildren(h("p.empty-note", t("panel.none")));
  } else {
    const fc = batteryForecast(rows);
    const exchTotal = (panel.exch_ok ?? 0) + (panel.exch_fail ?? 0);
    const expectedUploads = Math.min(30 * DAY, now() - (S.summary.uploads.first ?? now())) / (S.summary.upload_interval_s || 6 * HOUR);
    const fact = (k, v, sub) => h("div", h("dt", k), h("dd", v, sub ? h("small", sub) : null));
    const pl = panelLangFact(S.summary);
    facts.replaceChildren(
      fact(t("panel.battery"), panel.battery_pct != null ? fmtPct(panel.battery_pct / 100) : "–", panel.battery_mv ? `${fmtInt(panel.battery_mv)} mV` : null),
      fact(t("panel.runtime"), fc?.days ? t("panel.runtimeDays", { n: fmtInt(fc.days) }) : "–", fc ? t("panel.runtimeTrend", { v: fmt1(fc.perDay) }) : t("panel.fewData")),
      fact(t("panel.exchanges"), exchTotal ? fmtPct(panel.exch_ok / exchTotal) : "–", t("panel.exchangesSub", { ok: fmtInt(panel.exch_ok), fail: fmtInt(panel.exch_fail) })),
      fact(t("panel.uploads"), `${rows.length}×`, expectedUploads >= 1 ? t("panel.expected", { n: fmtInt(expectedUploads) }) : null),
      fact(t("panel.fw"), panel.fw ?? "–", panel.reset_reason ? t("panel.reset", { r: panel.reset_reason }) : null),
      fact(t("panel.cycles"), fmtInt(panel.cycle)),
      fact(t("panel.lang"), pl.value, pl.sub),
    );
  }

  const mv = rows.filter((r) => r.battery_mv != null);
  batteryChart ??= new LineChart($("#battery-chart"), {
    height: 200, yMin: 3300, yMax: 4300, unit: "mV", format: fmtInt, directLabels: false, gapS: 2 * DAY,
  });
  Object.assign(batteryChart.o, {
    ariaLabel: t("battery.aria"),
    lines: [{ value: 3400, label: t("battery.under"), kind: "limit" }, { value: 3600, label: t("battery.recover"), kind: "warn" }],
  });
  batteryChart.svg.setAttribute("aria-label", batteryChart.o.ariaLabel);
  batteryChart.setData({
    from: now() - 30 * DAY, to: now(), bucket: S.summary.upload_interval_s,
    series: [{ id: "bat", name: t("battery.series"), color: "var(--ink)", t: mv.map((r) => r.received), v: mv.map((r) => r.battery_mv) }],
  });

  // Uzly.
  const ns = S.status?.nodes ?? [];
  $("#nodes-table").replaceChildren(
    h("thead", h("tr", ...t("nodes.cols").map((x) => h("th", { scope: "col" }, x)))),
    h("tbody", ...S.summary.rooms.map((room) => {
      const mine = ns.filter((n) => n.node_id === room.node_id);
      const on = mine.filter((n) => n.online);
      const rssi = on.length ? on.reduce((s, n) => s + n.rssi, 0) / on.length : null;
      const boots = new Set(on.map((n) => n.boot_id)).size;
      const errs = decodeErr(room.status?.err);
      return h("tr",
        h("th", { scope: "row" }, h("span.key", { style: `background: ${roomColor(room.node_id)}` }), room.name),
        h("td", room.last_online ? fmtDateTime(room.last_online, now()) : t("nodes.never")),
        h("td.num", mine.length ? fmtPct(on.length / mine.length) : "–"),
        h("td", rssi != null ? h("span", signalIcon(Math.round(rssi)), h("small.muted", ` ${fmtInt(rssi)} dBm`)) : "–"),
        h("td.num", { title: t("nodes.bootsTitle") }, boots > 1 ? `${boots - 1}×` : "0"),
        h("td", errs.length ? errs.map((e) => h(`span.chip${e.serious ? ".chip-bad" : ""}`, e.label)) : room.status?.online ? t("nodes.ok") : "–"),
      );
    })),
  );

  // Nahrání.
  const last = [...rows].reverse().slice(0, 30);
  $("#uploads-table").replaceChildren(
    h("thead", h("tr", ...t("uploads.cols").map((x) => h("th", { scope: "col" }, x)))),
    h("tbody", ...last.map((r, i) => {
      const prev = last[i + 1];
      const gap = prev ? r.received - prev.received : null;
      const late = gap && gap > (S.summary.upload_interval_s || 6 * HOUR) * 1.5;
      return h("tr",
        h("td", fmtDateTime(r.received, now())),
        h(`td.num${late ? ".cat-warn" : ""}`, gap ? fmtDuration(gap / 60) : "–"),
        h(`td.num${r.nodes_online < 3 ? ".cat-warn" : ""}`, `${r.nodes_online ?? "–"} / 3`),
        h("td.num", fmtInt(r.inserted)),
        h("td.num", r.duplicates ? fmtInt(r.duplicates) : "0"),
        h("td.num", r.battery_pct != null ? fmtPct(r.battery_pct / 100) : "–"),
      );
    })),
  );
}

// ---------------------------------------------------------------- export

function renderExport() {
  $("#export-rooms").replaceChildren(...ROOM_IDS.map((id) =>
    h("label.check", h("input", { type: "checkbox", name: "ex-room", value: id, checked: true }),
      h("span", h("span.key", { style: `background: ${roomColor(id)}` }), roomName(id))),
  ));
  renderExportRange();
  renderSnippet();
}

function renderExportRange() {
  const { from, to } = currentRange();
  $("#ex-range-text").textContent = `(${fmtDate(from)} – ${fmtDate(to)})`;
}

$("#export-form").addEventListener("submit", async (e) => {
  e.preventDefault();
  const f = e.currentTarget;
  const rooms = [...f.querySelectorAll("input[name=ex-room]:checked")].map((x) => x.value);
  if (!rooms.length) return void ($("#export-status").textContent = t("export.pickRoom"));
  const all = f.querySelector("input[name=ex-range]:checked").value === "all";
  const { from, to } = currentRange();
  const status = $("#export-status");
  status.textContent = t("export.downloading");
  try {
    const { name, size } = await download("/v1/export", {
      node: rooms.length === 3 ? null : rooms.join(","),
      from: all ? 0 : from, to: all ? null : to,
      format: f.querySelector("input[name=ex-format]:checked").value,
      iso: $("#ex-iso").checked ? 1 : null,
    });
    status.textContent = t("export.saved", { name, kb: fmtInt(size / 1024) });
  } catch (err) {
    status.textContent = t(err instanceof AuthError ? "export.noAuth" : err instanceof LimitError ? "export.limited" : "export.failed");
  }
});

function snippets() {
  const origin = location.origin;
  const open = S.summary?.public_read ?? true;
  const auth = open ? "" : ' -H "Authorization: Bearer $READ_TOKEN"';
  const pyAuth = open ? "" : `\n    headers={"Authorization": f"Bearer {os.environ['READ_TOKEN']}"},`;
  return {
    python: `import io, os, requests, pandas as pd

r = requests.get(
    "${origin}/v1/export",
    params={"format": "csv", "iso": 1},          # node=1, from=<unix>, to=<unix>${pyAuth}
)
df = pd.read_csv(io.StringIO(r.text), parse_dates=["time"])
df["time"] = df["time"].dt.tz_convert("Europe/Prague")

${t("script.pyHourly")}
hourly = df.pivot_table(index=pd.Grouper(key="time", freq="1h"),
                        columns="node_id", values="co2")
print((df.co2 >= 1500).groupby(df.node_id).mean())   ${t("script.pyShare")}`,
    curl: `${t("script.curlAll")}
curl -o canary.csv${auth} \\
  "${origin}/v1/export?format=csv&iso=1"

${t("script.curlOne")}
curl${auth} \\
  "${origin}/v1/export?node=1&from=$(( $(date +%s) - 7*86400 ))"`,
    excel: t("script.excel"),
  };
}

function renderSnippet() {
  $("#snippet code").textContent = snippets()[S.snippet];
  for (const b of document.querySelectorAll("#snippet-seg button")) b.setAttribute("aria-selected", b.dataset.sn === S.snippet);
}
$("#snippet-seg").addEventListener("click", (e) => {
  const b = e.target.closest("button");
  if (!b) return;
  S.snippet = b.dataset.sn;
  renderSnippet();
});
$("#snippet-copy").addEventListener("click", async (e) => {
  await navigator.clipboard.writeText($("#snippet code").textContent);
  const btn = e.currentTarget;
  btn.textContent = t("script.copied");
  setTimeout(() => (btn.textContent = t("script.copy")), 1800);
});

// ------------------------------------------------------------ celkově

function renderAll() {
  renderSettings(S.summary);
  renderFreshness();
  renderHero();
  renderRooms();
  renderFilters();
  renderChart();
  renderAnalysis();
  renderSystem();
  renderExport();
}

// ----------------------------------------------------- motiv a kanárek

function applyTheme(theme) {
  if (theme) document.documentElement.dataset.theme = theme;
  else delete document.documentElement.dataset.theme;
  dispatchEvent(new Event("canary:theme"));
}
$("#theme-toggle").addEventListener("click", () => {
  const dark = document.documentElement.dataset.theme
    ? document.documentElement.dataset.theme === "dark"
    : matchMedia("(prefers-color-scheme: dark)").matches;
  const next = dark ? "light" : "dark";
  localStorage.setItem("canary.theme", next);
  applyTheme(next);
});
applyTheme(localStorage.getItem("canary.theme"));

/**
 * Kam si kanárek může sednout (na horní hranu prvku). Hodně míst po celé
 * stránce, aby měl vždy něco v okně; učebny, kde je zle, mají přednost.
 * fracRange = kde na hraně (0 = vlevo, 1 = vpravo), los v rozsahu.
 */
function perches() {
  const out = [];
  const add = (sel, fracRange, weight) => {
    for (const el of document.querySelectorAll(sel)) out.push({ el, fracRange, weight });
  };
  for (const card of document.querySelectorAll("#rooms .room")) {
    const w = { limit: 6, warn: 4 }[card.dataset.cat] ?? 1;
    out.push({ el: card, fracRange: [0.55, 0.88], weight: w });
  }
  add(".hero-title", [0.55, 0.95], 0.4);
  add("main .card", [0.6, 0.92], 0.6);
  add("main .section-head", [0.45, 0.9], 0.3);
  add("#insights .insight", [0.6, 0.9], 0.4);
  // Uvnitř dlouhých karet (tabulky, týdenní profil, epizody), ať je místo i uprostřed.
  add("#stats-table tbody tr, #nodes-table tbody tr, #uploads-table tbody tr:nth-child(5n)", [0.7, 0.92], 0.15);
  add("#heatmap .heat-row:nth-child(3n)", [0.75, 0.95], 0.15);
  add("#events .event", [0.7, 0.92], 0.15);
  add(".foot", [0.6, 0.9], 0.2);
  return out;
}

$("#brand-mark").append(canaryIcon("happy", 34));
canary = new Canary(perches);
const birdBtn = $("#bird-toggle");
birdBtn.setAttribute("aria-pressed", canary.enabled);
birdBtn.addEventListener("click", () => {
  canary.setEnabled(!canary.enabled);
  birdBtn.setAttribute("aria-pressed", canary.enabled);
});

// Aktivní sekce v navigaci.
const navLinks = [...document.querySelectorAll(".nav a")];
const sectionObserver = new IntersectionObserver((entries) => {
  for (const e of entries) {
    if (!e.isIntersecting) continue;
    for (const a of navLinks) {
      if (a.getAttribute("href") === `#${e.target.id}`) a.setAttribute("aria-current", "true");
      else a.removeAttribute("aria-current");
    }
  }
}, { rootMargin: "-40% 0px -55% 0px" });
document.querySelectorAll("main .section").forEach((s) => sectionObserver.observe(s));

// ----------------------------------------------------------------- start

// Jazyk dashboardu: statické texty hned, dynamické po přepnutí překreslit.
applyStatic();
renderTableToggle();
addEventListener("canary:lang", () => {
  renderTableToggle();
  if (S.summary) renderAll();
});
initSettings({ onSaved: (summaryPatch) => {
  if (!S.summary) return;
  S.summary.settings = summaryPatch;
  renderSettings(S.summary);
  renderSystem();
} });

initDiagnostics();

captureTokenFromUrl();
readUrl();
loadAll();
setInterval(poll, POLL_MS);
document.addEventListener("visibilitychange", () => { if (!document.hidden) poll(); });
