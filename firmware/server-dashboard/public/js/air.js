// Pomalu plující částice v pozadí karty učebny. Počet roste s CO2, takže je
// "vydýchaný" vzduch vidět na první pohled. Jedna smyčka pro všechny karty,
// stojí, když karta není vidět, záložka je na pozadí nebo je zapnuté omezení pohybu.

import { reducedMotion } from "./util.js";

const fields = new Set();
let running = false;

function loop(now) {
  running = fields.size > 0 && !document.hidden;
  if (!running) return;
  for (const f of fields) if (f.visible) f.step(now);
  requestAnimationFrame(loop);
}
function kick() {
  if (!running && !reducedMotion()) {
    running = true;
    requestAnimationFrame(loop);
  }
}
document.addEventListener("visibilitychange", kick);

const io = new IntersectionObserver((entries) => {
  for (const e of entries) {
    const f = e.target.__air;
    if (f) f.visible = e.isIntersecting;
  }
  kick();
});

export class AirField {
  constructor(canvas) {
    this.canvas = canvas;
    this.ctx = canvas.getContext("2d");
    this.parts = [];
    this.target = 0;
    this.visible = true;
    this.last = performance.now();
    canvas.__air = this;
    io.observe(canvas);
    new ResizeObserver(() => this.resize()).observe(canvas);
    fields.add(this);
    addEventListener("canary:theme", () => this.refreshColor());
    this.resize();
  }

  refreshColor() {
    // Barvu určuje CSS (podle stavu karty a motivu), čte se jen při změně.
    this.base = getComputedStyle(this.canvas).color;
    if (reducedMotion()) this.drawStatic();
  }

  resize() {
    const dpr = Math.min(2, devicePixelRatio || 1);
    const { width, height } = this.canvas.getBoundingClientRect();
    this.w = width;
    this.h = height;
    this.canvas.width = Math.round(width * dpr);
    this.canvas.height = Math.round(height * dpr);
    this.ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    if (reducedMotion()) this.drawStatic();
  }

  /** co2 null = bez dat (žádné částice). */
  set(co2) {
    this.refreshColor();
    this.target = co2 == null ? 0 : Math.round(Math.min(90, Math.max(3, (co2 - 380) / 22)));
    const area = (this.w * this.h) / 90000 || 1;
    this.target = Math.round(this.target * Math.min(1.4, Math.max(0.6, area)));
    while (this.parts.length < this.target) this.parts.push(this.spawn(true));
    if (reducedMotion()) this.drawStatic();
    kick();
  }

  spawn(anywhere) {
    return {
      x: Math.random() * this.w,
      y: anywhere ? Math.random() * this.h : this.h + 6,
      r: 1 + Math.random() * 2.4,
      vx: (Math.random() - 0.5) * 6,
      vy: -2 - Math.random() * 5,
      a: 0,
      life: 0,
      phase: Math.random() * Math.PI * 2,
    };
  }

  step(now) {
    const dt = Math.min(0.05, (now - this.last) / 1000);
    this.last = now;
    const ctx = this.ctx;
    ctx.clearRect(0, 0, this.w, this.h);
    for (let i = this.parts.length - 1; i >= 0; i--) {
      const p = this.parts[i];
      p.life += dt;
      p.phase += dt * 0.8;
      p.x += (p.vx + Math.sin(p.phase) * 4) * dt;
      p.y += p.vy * dt;
      const over = this.parts.length > this.target;
      p.a = Math.min(1, p.a + dt * 0.6) * (over && i >= this.target ? 0.97 : 1);
      if (p.y < -6 || p.x < -6 || p.x > this.w + 6 || (over && p.a < 0.05 && i >= this.target)) {
        if (this.parts.length > this.target) this.parts.splice(i, 1);
        else this.parts[i] = this.spawn(false);
        continue;
      }
      ctx.globalAlpha = 0.22 * p.a;
      ctx.fillStyle = this.base;
      ctx.beginPath();
      ctx.arc(p.x, p.y, p.r, 0, Math.PI * 2);
      ctx.fill();
    }
    ctx.globalAlpha = 1;
  }

  drawStatic() {
    const ctx = this.ctx;
    ctx.clearRect(0, 0, this.w, this.h);
    ctx.globalAlpha = 0.18;
    ctx.fillStyle = this.base ?? "#888";
    for (const p of this.parts.slice(0, this.target)) {
      ctx.beginPath();
      ctx.arc(p.x, p.y, p.r, 0, Math.PI * 2);
      ctx.fill();
    }
    ctx.globalAlpha = 1;
  }
}
