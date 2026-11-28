// Časový čárový graf v SVG: pásma prahů, záměrný kříž s tooltipem pro všechny
// řady, přiblížení tažením (dvojklik = zpět), ovládání šipkami.

import { HOUR, DAY, clamp, fmtDay, fmtTime, fmtDateTime, h, local } from "./util.js";

const MONTHS = ["", "led", "úno", "bře", "dub", "kvě", "čvn", "čvc", "srp", "zář", "říj", "lis", "pro"];

function niceStep(span, count) {
  const raw = span / Math.max(1, count);
  const mag = 10 ** Math.floor(Math.log10(raw));
  for (const m of [1, 2, 2.5, 5, 10]) if (m * mag >= raw) return m * mag;
  return 10 * mag;
}

/** Popisky osy x v místním čase: hodiny, dny, nebo měsíce podle rozsahu. */
function timeTicks(from, to, width) {
  const span = to - from;
  const target = Math.max(3, Math.floor(width / 84));
  const options = [
    [HOUR, "h", 1], [2 * HOUR, "h", 2], [3 * HOUR, "h", 3], [6 * HOUR, "h", 6], [12 * HOUR, "h", 12],
    [DAY, "d", 1], [2 * DAY, "d", 2], [7 * DAY, "w", 7], [10 * DAY, "d", 10], [30 * DAY, "m", 1],
  ];
  const [, unit, n] = options.find(([s]) => span / s <= target) ?? options.at(-1);
  const ticks = [];
  for (let t = Math.ceil(from / HOUR) * HOUR; t <= to; t += HOUR) {
    const l = local(t);
    let keep = false;
    if (unit === "h") keep = l.h % n === 0;
    else if (unit === "d") keep = l.h === 0 && (n === 1 || l.d % n === 1);
    else if (unit === "w") keep = l.h === 0 && l.wd === 1;
    else keep = l.h === 0 && l.d === 1;
    if (!keep) continue;
    const major = l.h === 0;
    const label = unit === "m" ? `${MONTHS[l.mo]} ${l.y}` : unit === "h" && !major ? fmtTime(t) : fmtDay(t);
    ticks.push({ t, label, major });
  }
  return ticks;
}

/** Průměr po skupinách, když je bodů víc než pixelů (mezery zachová). */
function downsample(t, v, maxPoints, gapS) {
  if (t.length <= maxPoints) return { t, v, k: 1 };
  const k = Math.ceil(t.length / maxPoints);
  const ot = [];
  const ov = [];
  for (let i = 0; i < t.length; i += k) {
    let s = 0, n = 0, last = t[i];
    for (let j = i; j < Math.min(i + k, t.length); j++) {
      if (j > i && t[j] - t[j - 1] > gapS) break;
      if (v[j] != null) { s += v[j]; n++; }
      last = t[j];
    }
    ot.push(last);
    ov.push(n ? s / n : null);
  }
  return { t: ot, v: ov, k };
}

function nearestIndex(arr, x) {
  let lo = 0, hi = arr.length - 1;
  if (hi < 0) return -1;
  while (hi - lo > 1) {
    const mid = (lo + hi) >> 1;
    if (arr[mid] < x) lo = mid; else hi = mid;
  }
  return Math.abs(arr[lo] - x) <= Math.abs(arr[hi] - x) ? lo : hi;
}

export class LineChart {
  constructor(container, opts = {}) {
    this.el = container;
    this.o = {
      height: 320, yMin: 300, yMaxAtLeast: 1700, yMax: null, unit: "ppm",
      format: (v) => String(Math.round(v)), bands: [], lines: [], brush: false,
      directLabels: true, gapS: 1200, ariaLabel: "Graf", ...opts,
    };
    this.data = null;
    this.hoverT = null;
    this.el.classList.add("chart");
    this.svg = h("svg", { role: "img", "aria-label": this.o.ariaLabel, tabindex: "0" });
    this.tip = h("div.chart-tip", { role: "status", "aria-live": "polite" });
    this.el.append(this.svg, this.tip);
    new ResizeObserver(() => this.render()).observe(this.el);
    this.bindEvents();
  }

  setData(data) {
    this.data = data;
    this.render();
  }

  // ------------------------------------------------------------- měřítka
  layout() {
    const w = Math.max(280, this.el.clientWidth);
    const hgt = this.o.height;
    // Popisky na konci čar jen tam, kde je místo; na mobilu stačí legenda nad grafem.
    this.labelsOn = this.o.directLabels && this.data?.series.length > 1 && w >= 560;
    const right = this.labelsOn ? 104 : 14;
    const m = { l: 46, r: right, t: 24, b: 30 };
    return { w, hgt, m, pw: w - m.l - m.r, ph: hgt - m.t - m.b };
  }

  render() {
    const svg = this.svg;
    svg.replaceChildren();
    if (!this.data) return;
    const L = (this.L = this.layout());
    const { from, to } = this.data;
    svg.setAttribute("viewBox", `0 0 ${L.w} ${L.hgt}`);
    svg.setAttribute("width", L.w);
    svg.setAttribute("height", L.hgt);

    // Řady po zjednodušení na šířku grafu.
    this.series = this.data.series.map((s) => ({ ...s, ...downsample(s.t, s.v, L.pw * 1.5, this.o.gapS) }));

    let vmax = -Infinity;
    for (const s of this.series) for (const v of s.v) if (v != null && v > vmax) vmax = v;
    const yMin = this.o.yMin;
    let yMax = this.o.yMax ?? Math.max(this.o.yMaxAtLeast, vmax * 1.06);
    const step = niceStep(yMax - yMin, Math.max(3, Math.floor(L.ph / 56)));
    if (this.o.yMax == null) yMax = Math.ceil(yMax / step) * step;

    const x = (this.x = (t) => L.m.l + ((t - from) / (to - from)) * L.pw);
    this.tAt = (px) => from + ((px - L.m.l) / L.pw) * (to - from);
    const y = (this.y = (v) => L.m.t + L.ph - ((clamp(v, yMin, yMax) - yMin) / (yMax - yMin)) * L.ph);

    const g = h("g");
    svg.append(g);

    // Pásma prahů (pod mřížkou a čarami).
    for (const b of this.o.bands) {
      const top = y(Math.min(b.to, yMax));
      const bottom = y(Math.max(b.from, yMin));
      if (bottom - top > 0) g.append(h("rect", { class: `band band-${b.kind}`, x: L.m.l, y: top, width: L.pw, height: bottom - top }));
    }
    if (this.data.highlight) {
      const { from: hf, to: ht } = this.data.highlight;
      const x0 = clamp(x(hf), L.m.l, L.m.l + L.pw);
      const x1 = clamp(x(ht), L.m.l, L.m.l + L.pw);
      g.append(h("rect", { class: "highlight", x: x0, y: L.m.t, width: Math.max(2, x1 - x0), height: L.ph }));
    }

    // Mřížka a osa y.
    for (let v = Math.ceil(yMin / step) * step; v <= yMax; v += step) {
      g.append(
        h("line", { class: "grid", x1: L.m.l, x2: L.m.l + L.pw, y1: y(v), y2: y(v) }),
        h("text", { class: "tick tick-y", x: L.m.l - 8, y: y(v), dy: "0.32em", "text-anchor": "end" }, this.o.format(v)),
      );
    }
    g.append(h("text", { class: "tick unit", x: L.m.l - 8, y: 11, "text-anchor": "end" }, this.o.unit));

    // Prahové čáry s popiskem.
    for (const ln of this.o.lines) {
      if (ln.value < yMin || ln.value > yMax) continue;
      g.append(h("line", { class: `threshold threshold-${ln.kind}`, x1: L.m.l, x2: L.m.l + L.pw, y1: y(ln.value), y2: y(ln.value) }));
    }

    // Osa x.
    g.append(h("line", { class: "axis", x1: L.m.l, x2: L.m.l + L.pw, y1: L.m.t + L.ph, y2: L.m.t + L.ph }));
    let lastLabelX = -Infinity;
    for (const tk of timeTicks(from, to, L.pw)) {
      const px = x(tk.t);
      if (tk.major) g.append(h("line", { class: "grid grid-major", x1: px, x2: px, y1: L.m.t, y2: L.m.t + L.ph }));
      if (px - lastLabelX < 56) continue;
      lastLabelX = px;
      g.append(h("text", { class: `tick tick-x${tk.major ? " major" : ""}`, x: px, y: L.m.t + L.ph + 18, "text-anchor": "middle" }, tk.label));
    }

    // Čáry.
    const clipId = `clip-${Math.random().toString(36).slice(2, 8)}`;
    g.append(h("defs", h("clipPath", { id: clipId }, h("rect", { x: L.m.l, y: L.m.t - 2, width: L.pw, height: L.ph + 4 }))));
    const lines = h("g", { "clip-path": `url(#${clipId})` });
    g.append(lines);
    for (const s of this.series) {
      // Po zjednodušení jsou body od sebe k slotů; mezera = výpadek až nad tím.
      const gap = Math.max(this.o.gapS, (this.data.bucket ?? 600) * 2) * s.k;
      let d = "";
      let pen = false;
      for (let i = 0; i < s.t.length; i++) {
        const v = s.v[i];
        if (v == null || (i > 0 && s.t[i] - s.t[i - 1] > gap)) pen = false;
        if (v == null) continue;
        d += `${pen ? "L" : "M"}${x(s.t[i]).toFixed(1)},${y(v).toFixed(1)}`;
        pen = true;
      }
      lines.append(h("path", { class: "line", d, style: `stroke: ${s.color}` }));
    }

    // Popisky prahů až nad čarami (s lemem v barvě pozadí), ať je data nepřekryjí.
    for (const ln of this.o.lines) {
      if (ln.value < yMin || ln.value > yMax) continue;
      g.append(h("text", { class: `threshold-label threshold-label-${ln.kind}`, x: L.m.l + 6, y: y(ln.value) - 5 }, ln.label));
    }

    // Popisky řad na konci čar (barva jen u značky, text v barvě písma).
    if (this.labelsOn) {
      const ends = this.series
        .map((s) => {
          for (let i = s.v.length - 1; i >= 0; i--) if (s.v[i] != null) return { s, y: y(s.v[i]) };
          return null;
        })
        .filter(Boolean)
        .sort((a, b) => a.y - b.y);
      // Rozestoupit o 15 px a nepustit pod osu (při stejných hodnotách se jinak sjedou dolů).
      for (let i = 1; i < ends.length; i++) ends[i].y = Math.max(ends[i].y, ends[i - 1].y + 15);
      const bottom = L.m.t + L.ph - 4;
      for (let i = ends.length - 1; i >= 0; i--) {
        const limit = i === ends.length - 1 ? bottom : ends[i + 1].y - 15;
        ends[i].y = Math.min(ends[i].y, limit);
      }
      for (const e of ends) {
        const lx = L.m.l + L.pw + 8;
        g.append(
          h("line", { class: "label-key", x1: lx, x2: lx + 12, y1: e.y, y2: e.y, style: `stroke: ${e.s.color}` }),
          h("text", { class: "direct-label", x: lx + 17, y: e.y, dy: "0.32em" }, e.s.name),
        );
      }
    }

    // Vrstva pro kurzor.
    this.cross = h("line", { class: "crosshair", y1: L.m.t, y2: L.m.t + L.ph, visibility: "hidden" });
    this.dots = h("g", { class: "hover-dots" });
    this.sel = h("rect", { class: "brush", y: L.m.t, height: L.ph, visibility: "hidden" });
    this.hit = h("rect", { class: "hit", x: L.m.l, y: L.m.t, width: L.pw, height: L.ph });
    g.append(this.cross, this.dots, this.sel, this.hit);

    if (!this.series.some((s) => s.v.some((v) => v != null))) {
      g.append(h("text", { class: "empty", x: L.m.l + L.pw / 2, y: L.m.t + L.ph / 2, "text-anchor": "middle" }, "V tomto rozsahu nejsou žádná data"));
    }
    if (this.hoverT != null) this.showAt(this.hoverT);
  }

  // ------------------------------------------------------------ interakce
  bindEvents() {
    let dragX = null;
    const px = (e) => {
      const r = this.svg.getBoundingClientRect();
      return ((e.clientX - r.left) / r.width) * this.L.w;
    };
    this.svg.addEventListener("pointermove", (e) => {
      if (!this.L) return;
      const p = px(e);
      if (dragX != null && this.o.brush) {
        const a = clamp(Math.min(dragX, p), this.L.m.l, this.L.m.l + this.L.pw);
        const b = clamp(Math.max(dragX, p), this.L.m.l, this.L.m.l + this.L.pw);
        this.sel.setAttribute("x", a);
        this.sel.setAttribute("width", b - a);
        this.sel.setAttribute("visibility", "visible");
      }
      if (p < this.L.m.l || p > this.L.m.l + this.L.pw) return this.hide();
      this.showAt(this.tAt(p));
    });
    this.svg.addEventListener("pointerleave", () => { if (dragX == null) this.hide(); });
    this.svg.addEventListener("pointerdown", (e) => {
      if (!this.o.brush || e.button !== 0 || e.pointerType === "touch") return;
      dragX = px(e);
      this.svg.setPointerCapture(e.pointerId);
    });
    this.svg.addEventListener("pointerup", (e) => {
      if (dragX == null) return;
      const p = px(e);
      const a = Math.min(dragX, p), b = Math.max(dragX, p);
      dragX = null;
      this.sel.setAttribute("visibility", "hidden");
      if (b - a > 10 && this.o.onZoom) this.o.onZoom(Math.round(this.tAt(a)), Math.round(this.tAt(b)));
    });
    this.svg.addEventListener("dblclick", () => this.o.onReset?.());
    this.svg.addEventListener("keydown", (e) => {
      const times = this.series?.find((s) => s.t.length)?.t;
      if (!times) return;
      let i = this.hoverT == null ? times.length - 1 : nearestIndex(times, this.hoverT);
      if (e.key === "ArrowLeft") i = Math.max(0, i - (e.shiftKey ? 6 : 1));
      else if (e.key === "ArrowRight") i = Math.min(times.length - 1, i + (e.shiftKey ? 6 : 1));
      else if (e.key === "Home") i = 0;
      else if (e.key === "End") i = times.length - 1;
      else if (e.key === "Escape") return this.hide();
      else return;
      e.preventDefault();
      this.showAt(times[i]);
    });
    this.svg.addEventListener("focus", () => {
      const times = this.series?.find((s) => s.t.length)?.t;
      if (times?.length) this.showAt(times.at(-1));
    });
    this.svg.addEventListener("blur", () => this.hide());
  }

  hide() {
    this.hoverT = null;
    this.cross?.setAttribute("visibility", "hidden");
    this.dots?.replaceChildren();
    this.tip.classList.remove("visible");
  }

  showAt(t) {
    if (!this.series) return;
    // Najít nejbližší skutečný bod ze všech řad, ať kříž "skočí" na data.
    let best = null;
    for (const s of this.series) {
      const i = nearestIndex(s.t, t);
      if (i >= 0 && (best == null || Math.abs(s.t[i] - t) < Math.abs(best - t))) best = s.t[i];
    }
    if (best == null) return;
    this.hoverT = best;
    const cx = this.x(best);
    this.cross.setAttribute("x1", cx);
    this.cross.setAttribute("x2", cx);
    this.cross.setAttribute("visibility", "visible");

    const tol = (this.data.bucket ?? 600) * 1.5 * Math.max(...this.series.map((s) => s.k));
    const rows = [];
    this.dots.replaceChildren();
    for (const s of this.series) {
      const i = nearestIndex(s.t, best);
      const ok = i >= 0 && Math.abs(s.t[i] - best) <= tol && s.v[i] != null;
      const v = ok ? s.v[i] : null;
      if (ok) this.dots.append(h("circle", { class: "hover-dot", cx, cy: this.y(v), r: 4.5, style: `fill: ${s.color}` }));
      rows.push({ s, v });
    }
    rows.sort((a, b) => (b.v ?? -1) - (a.v ?? -1));

    const bucket = this.data.bucket ?? 600;
    const head = bucket > 600 ? `${fmtDateTime(best - bucket)} – ${fmtTime(best)}` : fmtDateTime(best);
    this.tip.replaceChildren(
      h("div.tip-time", head),
      ...rows.map(({ s, v }) =>
        h("div.tip-row",
          h("span.tip-key", { style: `background: ${s.color}` }),
          h("strong.tip-val", v == null ? "–" : `${this.o.format(v)}${this.o.unitInTip === false ? "" : ` ${this.o.unit}`}`),
          this.series.length > 1 ? h("span.tip-name", s.name) : null,
        ),
      ),
    );
    this.tip.classList.add("visible");
    const scale = this.svg.getBoundingClientRect().width / this.L.w || 1;
    const tipW = this.tip.offsetWidth;
    const left = cx * scale + 14 + tipW > this.el.clientWidth ? cx * scale - tipW - 14 : cx * scale + 14;
    this.tip.style.left = `${Math.max(0, left)}px`;
    this.tip.style.top = `${this.L.m.t * scale}px`;
  }
}

/** Malý graf v kartě učebny (bez interakce; detail je v hlavním grafu). */
export function sparkline(series, { from, to, width = 260, height = 56, color, yMax = 2000 }) {
  const yMin = 350;
  const x = (t) => ((t - from) / (to - from)) * width;
  const y = (v) => height - 2 - ((clamp(v, yMin, yMax) - yMin) / (yMax - yMin)) * (height - 4);
  let d = "";
  let pen = false;
  for (let i = 0; i < (series?.t.length ?? 0); i++) {
    const t = series.t[i], v = series.v[i];
    if (t <= from) continue;
    if (v == null || (i > 0 && t - series.t[i - 1] > 1200)) pen = false;
    if (v == null) continue;
    d += `${pen ? "L" : "M"}${x(t).toFixed(1)},${y(v).toFixed(1)}`;
    pen = true;
  }
  return h("svg.spark", { viewBox: `0 0 ${width} ${height}`, preserveAspectRatio: "none", "aria-hidden": "true" },
    h("rect", { class: "band band-warn", x: 0, width, y: y(1500), height: y(1000) - y(1500) }),
    h("rect", { class: "band band-limit", x: 0, width, y: 0, height: y(1500) }),
    h("path", { class: "spark-line", d, style: `stroke: ${color}`, "vector-effect": "non-scaling-stroke" }),
  );
}
