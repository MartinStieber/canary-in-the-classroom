// Kanárek: sedí na hraně karty, která potřebuje pozornost, občas přeletí,
// nálada podle vzduchu. Klik = cvrliknutí a bublina se shrnutím.
//
// Nálady: happy (zpívá), warn (ovívá se), limit (točí se mu hlava), sleep (spí, bez dat).

import { t } from "./i18n.js";
import { h, reducedMotion } from "./util.js";

// Kreslený ve viewBoxu 64 × 56 (nohy dole na y = 50), na stránce zvětšený.
// Při změně měřítka upravit i .canary a .canary-bubble v app.css.
const SCALE = 1.3;
const W = 64 * SCALE;
const H = 56 * SCALE;
const FEET_Y = 50 * SCALE;

function birdSvg() {
  // Kreslený čelem doprava; otočení zajistí transform na obalu.
  return h("svg.canary-svg", { viewBox: "0 0 64 56", width: W, height: H, "aria-hidden": "true" },
    h("g.c-legs",
      h("path", { d: "M27 43 L26 50 M32 43 L33 50 M23.5 50 h5 M30.5 50 h5" }),
    ),
    h("path.c-tail", { d: "M17 31 L3 35 L5 40 L19 37 Z" }),
    h("g.c-body",
      h("ellipse.c-torso", { cx: 29, cy: 33, rx: 15.5, ry: 11.5, transform: "rotate(-12 29 33)" }),
      h("ellipse.c-belly", { cx: 33, cy: 37, rx: 9.5, ry: 6.5, transform: "rotate(-12 33 37)" }),
      h("path.c-wing", { d: "M17 31 Q27 21 38 29 Q31 41 17 36 Z" }),
    ),
    h("g.c-head",
      h("path.c-crest", { d: "M38.5 12.5 Q39 5.5 45 6.5 Q41.5 8.5 42.5 11" }),
      h("circle.c-skull", { cx: 43, cy: 20, r: 10 }),
      h("circle.c-cheek", { cx: 45, cy: 25, r: 2.4 }),
      h("path.c-beak", { d: "M51.5 18.5 L58.5 21.5 L51.5 24.5 Z" }),
      h("g.eye-open", h("circle.c-eye", { cx: 46, cy: 18.5, r: 2.3 }), h("circle.c-glint", { cx: 46.8, cy: 17.7, r: 0.75 })),
      h("path.eye-closed", { d: "M43.6 19 Q46 21 48.4 19" }),
      h("path.eye-x", { d: "M44.2 16.7 L47.8 20.3 M47.8 16.7 L44.2 20.3" }),
    ),
  );
}

function bezier(p0, p1, p2, t) {
  const u = 1 - t;
  return { x: u * u * p0.x + 2 * u * t * p1.x + t * t * p2.x, y: u * u * p0.y + 2 * u * t * p1.y + t * t * p2.y };
}

export class Canary {
  /**
   * @param {() => {el: Element, frac?: number, weight?: number}[]} getPerches
   *        místa k sezení, weight > 1 = přednost (např. učebna, kde je zle)
   */
  constructor(getPerches) {
    this.getPerches = getPerches;
    this.mood = "sleep";
    this.message = "";
    this.pos = null;
    this.perch = null;
    this.flying = false;
    // Do načtení dat (arrive()) je kanárek schovaný: stránka se ještě
    // přeskládá a místo vybrané teď by pak bylo kdekoli uprostřed.
    this.arrived = false;
    this.enabled = localStorage.getItem("canary.bird") !== "off";
    this.timers = [];

    this.bubble = h("div.canary-bubble", { role: "status" });
    this.bird = h("button.canary-bird", { type: "button", "aria-label": t("bird.sr") }, birdSvg());
    this.el = h("div.canary", { "data-mood": this.mood }, this.bubble, this.bird);
    this.bird.addEventListener("click", () => this.poke());
    this.el.style.visibility = "hidden";
    document.body.append(this.el);

    // Po dorolování (a při dlouhém rolování nejpozději po 1,5 s) zkontrolovat,
    // jestli je kanárek celý vidět; když ne, přiletí k novému místu.
    let settleTimer, maxTimer;
    addEventListener("scroll", () => {
      clearTimeout(settleTimer);
      settleTimer = setTimeout(() => { clearTimeout(maxTimer); maxTimer = null; this.ensureVisible(); }, 300);
      maxTimer ??= setTimeout(() => { maxTimer = null; this.ensureVisible(); }, 1500);
    }, { passive: true });
    addEventListener("resize", () => this.reposition());
    // Stránka se přeskládá (načtení dat, tabulka, přepnutí jazyka): sednout zpět na hranu.
    let layoutRaf = 0;
    new ResizeObserver(() => {
      cancelAnimationFrame(layoutRaf);
      layoutRaf = requestAnimationFrame(() => this.reposition());
    }).observe(document.body);
    document.addEventListener("visibilitychange", () => (document.hidden ? this.stopLoops() : this.startLoops()));
    this.setEnabled(this.enabled);
  }

  setEnabled(on) {
    this.enabled = on;
    localStorage.setItem("canary.bird", on ? "on" : "off");
    this.el.hidden = !on;
    if (on) {
      this.startLoops();
      if (this.arrived) requestAnimationFrame(() => this.goTo(this.pickPerch(true), true));
    } else this.stopLoops();
  }

  /**
   * Po načtení stránky: přiletí zpod hlavičky na náhodné místo v horní části
   * okna. Volá main.js, až jsou vykreslená data (stránka má konečnou výšku).
   */
  arrive() {
    if (this.arrived) return;
    this.arrived = true;
    this.el.style.visibility = "";
    if (!this.enabled) return;
    const perch = this.pickPerch(true);
    if (!perch) return;
    const target = this.perchPoint(perch);
    if (reducedMotion()) return this.goTo(perch, true);
    // Start těsně nad viditelnou částí (pod hlavičkou), z náhodné strany.
    const z = this.viewZone();
    const fromLeft = Math.random() < 0.5;
    const x = scrollX + (fromLeft ? Math.random() * z.right * 0.3 : z.right * (0.7 + Math.random() * 0.3) - W);
    this.place({ x, y: scrollY + z.top - H - 6 }, target.x >= x ? 1 : -1);
    this.perch = perch;
    this.fly(this.pos, target);
    // Hláška k náladě (setMood ji před příletem nechal být).
    if (this.mood !== "happy") setTimeout(() => this.say(this.message, 6000), 2200);
  }

  setMood(mood, message) {
    const changed = mood !== this.mood;
    this.mood = mood;
    this.message = message;
    this.el.dataset.mood = mood;
    this.bird.setAttribute("aria-label", t("bird.aria", { msg: message }));
    if (!this.enabled || !this.arrived) return;
    if (changed) {
      this.goTo(this.pickPerch());
      if (mood !== "happy") setTimeout(() => this.say(message, 6000), 1600);
    }
  }

  // --------------------------------------------------------------- místa

  /**
   * Svislá část okna, kde je kanárek opravdu vidět: pod hlavičkou a pod
   * filtrem, když je přilepený nahoře (oba jsou nad kanárkem).
   */
  viewZone() {
    let top = 0;
    for (const el of document.querySelectorAll(".top, .filters")) {
      const cs = getComputedStyle(el);
      if (cs.position !== "sticky" && cs.position !== "fixed") continue;
      const r = el.getBoundingClientRect();
      const stuck = r.top <= (parseFloat(cs.top) || 0) + 1;
      if (stuck && r.height > 0) top = Math.max(top, r.bottom);
    }
    return { top, bottom: innerHeight, left: 0, right: document.documentElement.clientWidth };
  }

  /** Je kanárek celý v okně (ne pod hlavičkou, ne za okrajem)? */
  isVisible() {
    if (!this.pos) return false;
    const z = this.viewZone();
    const x = this.pos.x - scrollX;
    const y = this.pos.y - scrollY;
    return y >= z.top - 4 && y + H <= z.bottom && x >= z.left - 4 && x + W <= z.right + 4;
  }

  /**
   * @param arg  true = jen horní část okna (přílet po načtení),
   *             jinak místo, které se má vynechat (aby přesedl jinam)
   */
  pickPerch(arg) {
    const upper = arg === true;
    const exclude = upper ? null : arg;
    const z = this.viewZone();
    const all = this.getPerches()
      .filter((p) => p.el.isConnected && p.el !== exclude?.el && !p.el.closest(".top, .filters"))
      .map((p) => ({ ...p, rect: p.el.getBoundingClientRect() }))
      .filter((p) => p.rect.width > W + 10 && p.rect.height > 0);
    // Celý kanárek (nad hranou prvku) se musí vejít do viditelné části okna.
    const visible = all.filter((p) => p.rect.top - FEET_Y >= z.top + 8 && p.rect.top <= z.bottom - 24);
    let pool = visible;
    if (upper) {
      const top = visible.filter((p) => p.rect.top <= z.top + (z.bottom - z.top) * 0.55);
      if (top.length) pool = top;
    }
    if (!pool.length) {
      // Nic v okně: nejbližší místo k oknu (zbytek dořeší další rolování).
      const mid = (z.top + z.bottom) / 2;
      pool = [...all].sort((a, b) => Math.abs(a.rect.top - mid) - Math.abs(b.rect.top - mid)).slice(0, 1);
    }
    if (!pool.length) return null;
    // Vážený los: kde je zle, tam sedá častěji.
    const total = pool.reduce((s, p) => s + (p.weight ?? 1), 0);
    let r = Math.random() * total;
    let pick = pool[0];
    for (const p of pool) if ((r -= p.weight ?? 1) <= 0) { pick = p; break; }
    // Místo na hraně: pevné, nebo náhodné v rozsahu (pokaždé trochu jinde).
    const [a, b] = pick.fracRange ?? [pick.frac ?? 0.8, pick.frac ?? 0.8];
    const margin = (W / 2 + 6) / pick.rect.width;
    const frac = Math.min(1 - margin, Math.max(margin, a + Math.random() * (b - a)));
    return { el: pick.el, frac, weight: pick.weight };
  }

  perchPoint(p) {
    const r = p.el.getBoundingClientRect();
    return { x: r.left + scrollX + r.width * p.frac - W / 2, y: r.top + scrollY - FEET_Y + 1 };
  }

  /** Když kanárek není celý vidět (nebo jeho místo zmizelo), přiletí jinam. */
  ensureVisible() {
    if (!this.enabled || !this.arrived || this.flying || !this.pos) return;
    if (this.perch?.el.isConnected && this.isVisible()) return;
    const next = this.pickPerch();
    if (next) this.goTo(next, false, true);
  }

  reposition() {
    if (!this.enabled || !this.arrived || this.flying || !this.perch) return;
    if (!this.perch.el.isConnected) return this.ensureVisible(); // místo zmizelo (překreslení)
    this.place(this.perchPoint(this.perch));
  }

  place({ x, y }, facing = this.facing ?? 1) {
    this.pos = { x, y };
    this.facing = facing;
    this.el.style.transform = `translate(${x.toFixed(1)}px, ${y.toFixed(1)}px)`;
    this.bird.style.transform = `scaleX(${facing})`;
  }

  /**
   * @param enter  kanárek je mimo okno: nepřelétat celou stránku, ale vletět
   *               těsně zpoza okraje, na kterém zmizel (nahoře zpod hlavičky).
   */
  goTo(perch, instant = false, enter = false) {
    if (!perch) return;
    this.perch = perch;
    const target = this.perchPoint(perch);
    if (instant || !this.pos || reducedMotion()) {
      this.place(target, target.x < (this.pos?.x ?? target.x) ? -1 : 1);
      return;
    }
    let from = this.pos;
    if (enter && !this.isVisible()) {
      const z = this.viewZone();
      const above = this.pos.y - scrollY < (z.top + z.bottom) / 2;
      const x = Math.min(Math.max(this.pos.x, scrollX + 8), scrollX + z.right - W - 8);
      from = { x, y: above ? scrollY + z.top - H - 6 : scrollY + z.bottom + 6 };
    }
    this.fly(from, target);
  }

  fly(from, to) {
    const dist = Math.hypot(to.x - from.x, to.y - from.y);
    if (dist < 4) return this.place(to);
    this.flying = true;
    this.bubble.classList.remove("visible");
    this.el.classList.add("flying");
    const facing = to.x >= from.x ? 1 : -1;
    const ctrl = { x: (from.x + to.x) / 2, y: Math.min(from.y, to.y) - Math.min(160, 40 + dist * 0.3) };
    const dur = Math.min(1800, 600 + dist * 1.1);
    const t0 = performance.now();
    const step = (now) => {
      const k = Math.min(1, (now - t0) / dur);
      const e = k < 0.5 ? 2 * k * k : 1 - (-2 * k + 2) ** 2 / 2; // ease in-out
      // Cíl se mohl posunout (scroll, překreslení): míříme na aktuální polohu.
      const live = this.perch?.el.isConnected ? this.perchPoint(this.perch) : to;
      this.place(bezier(from, ctrl, live, e), facing);
      if (k < 1) requestAnimationFrame(step);
      else {
        this.flying = false;
        this.el.classList.remove("flying");
        this.el.classList.add("landing");
        setTimeout(() => this.el.classList.remove("landing"), 400);
        // Během letu se mohlo dál rolovat: zkontrolovat, kde přistál.
        setTimeout(() => this.ensureVisible(), 450);
      }
    };
    requestAnimationFrame(step);
  }

  // ----------------------------------------------------------- chování

  startLoops() {
    this.stopLoops();
    if (!this.enabled) return;
    const every = (min, max, fn) => {
      const tick = () => {
        fn();
        this.timers.push(setTimeout(tick, min + Math.random() * (max - min)));
      };
      this.timers.push(setTimeout(tick, min + Math.random() * (max - min)));
    };
    every(2500, 6000, () => this.blink());
    every(4000, 9000, () => this.fidget());
    every(5000, 11000, () => this.emote());
    every(40000, 80000, () => {
      if (this.mood !== "sleep" && !this.flying && !document.querySelector(".chart:hover")) this.goTo(this.pickPerch(this.perch));
    });
  }

  stopLoops() {
    this.timers.forEach(clearTimeout);
    this.timers = [];
  }

  blink() {
    if (this.mood === "sleep" || this.mood === "limit") return;
    this.el.classList.add("blink");
    setTimeout(() => this.el.classList.remove("blink"), 160);
  }

  fidget() {
    if (this.flying || reducedMotion() || this.mood === "sleep") return;
    const moves = ["tilt", "hop", "peck"];
    const m = moves[Math.floor(Math.random() * moves.length)];
    this.el.classList.add(m);
    setTimeout(() => this.el.classList.remove(m), 700);
  }

  /** Notičky, kašel nebo Zzz, podle nálady. */
  emote() {
    if (this.flying || reducedMotion() || document.hidden) return;
    const glyph = { happy: ["♪", "♫"], warn: ["~"], limit: ["*", "·"], sleep: ["z", "Z"] }[this.mood] ?? [];
    const n = this.mood === "happy" ? 2 + Math.floor(Math.random() * 2) : 1;
    for (let i = 0; i < n; i++) {
      setTimeout(() => {
        const g = h("span.canary-fx", glyph[i % glyph.length]);
        g.dataset.fx = this.mood;
        g.style.setProperty("--dx", `${(this.facing ?? 1) * (8 + Math.random() * 16)}px`);
        this.el.append(g);
        g.addEventListener("animationend", () => g.remove());
      }, i * 380);
    }
  }

  say(text, ms = 4500) {
    if (!text || this.flying) return;
    this.bubble.textContent = text;
    // Bublina je až 230 px široká a začíná 40 px od kanárka: u pravého okraje ji otočit doleva.
    this.bubble.classList.toggle("flip", (this.pos?.x ?? 0) + 40 + 240 > document.documentElement.clientWidth - 12);
    this.bubble.classList.add("visible");
    clearTimeout(this.sayTimer);
    this.sayTimer = setTimeout(() => this.bubble.classList.remove("visible"), ms);
  }

  poke() {
    this.chirp();
    this.el.classList.add("hop");
    setTimeout(() => this.el.classList.remove("hop"), 700);
    this.say(this.message);
  }

  /** Krátké cvrliknutí přes WebAudio (jen po kliknutí, nikdy samo). */
  chirp() {
    try {
      this.audio ??= new AudioContext();
      const ctx = this.audio;
      const now = ctx.currentTime;
      const notes = this.mood === "limit" ? [[1800, 1300, 0.16]] : [[2600, 3900, 0.07], [3000, 4300, 0.08]];
      notes.forEach(([f0, f1, len], i) => {
        const t = now + i * 0.11;
        const osc = ctx.createOscillator();
        const gain = ctx.createGain();
        osc.type = "sine";
        osc.frequency.setValueAtTime(f0, t);
        osc.frequency.exponentialRampToValueAtTime(f1, t + len);
        gain.gain.setValueAtTime(0.0001, t);
        gain.gain.exponentialRampToValueAtTime(0.06, t + 0.012);
        gain.gain.exponentialRampToValueAtTime(0.0001, t + len);
        osc.connect(gain).connect(ctx.destination);
        osc.start(t);
        osc.stop(t + len + 0.02);
      });
    } catch {
      // Bez zvuku, nevadí.
    }
  }
}

/** Malý statický kanárek (logo, prázdné stavy). */
export function canaryIcon(mood = "happy", size = 36) {
  const svg = birdSvg();
  svg.setAttribute("width", size);
  svg.setAttribute("height", Math.round((size * 56) / 64));
  return h("span.canary-icon", { "data-mood": mood }, svg);
}
