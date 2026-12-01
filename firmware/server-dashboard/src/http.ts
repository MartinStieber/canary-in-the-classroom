// Společné: odpovědi, autorizace, konfigurace z [vars].

import * as P from "./proto";

export interface Config {
  allowedTeams: Set<number>;
  dashboardTeam: number;
  publicRead: boolean;
  roomNames: Record<string, string>;
  uploadIntervalS: number;
}

export function config(env: Env): Config {
  const teams = String(env.ALLOWED_TEAMS ?? "1")
    .split(/[,\s]+/)
    .filter(Boolean)
    .map(Number)
    .filter(Number.isInteger);

  const roomNames: Record<string, string> = {};
  try {
    const parsed: unknown = JSON.parse(String(env.ROOM_NAMES ?? "{}"));
    if (parsed && typeof parsed === "object" && !Array.isArray(parsed)) {
      // Jen neprázdné řetězce; ostatní učebny dostanou "Učebna N".
      for (const [k, v] of Object.entries(parsed)) if (typeof v === "string" && v.trim()) roomNames[k] = v;
    }
  } catch {
    console.warn("ROOM_NAMES není platný JSON, používám výchozí názvy učeben");
  }

  // Neplatné DASHBOARD_TEAM (např. překlep) by dalo NaN a dashboard by byl tiše prázdný.
  const fallbackTeam = teams[0] ?? 1;
  const dashboardTeam = Number(env.DASHBOARD_TEAM ?? fallbackTeam);
  if (!Number.isInteger(dashboardTeam)) console.warn(`DASHBOARD_TEAM "${env.DASHBOARD_TEAM}" není celé číslo, používám ${fallbackTeam}`);

  return {
    allowedTeams: new Set(teams),
    dashboardTeam: Number.isInteger(dashboardTeam) ? dashboardTeam : fallbackTeam,
    publicRead: String(env.PUBLIC_READ ?? "0") === "1",
    roomNames,
    uploadIntervalS: Number(env.UPLOAD_INTERVAL_S ?? 21600) || 21600,
  };
}

const NO_STORE = { "Cache-Control": "no-store" };

export function json(body: unknown, status = 200, headers: HeadersInit = {}): Response {
  return new Response(JSON.stringify(body), {
    status,
    headers: { "Content-Type": "application/json; charset=utf-8", ...NO_STORE, ...headers },
  });
}

/** Chybová odpověď ve formátu cloud_proto.hpp: { ok: false, error, [detail] }. */
export function fail(status: number, error: string, detail?: string): Response {
  return json(detail ? { [P.K_OK]: false, [P.K_ERROR]: error, detail } : { [P.K_OK]: false, [P.K_ERROR]: error }, status);
}

function bearer(request: Request): string | null {
  const h = request.headers.get(P.AUTH_HEADER);
  if (!h || !h.startsWith(P.AUTH_PREFIX)) return null;
  return h.slice(P.AUTH_PREFIX.length).trim() || null;
}

const encoder = new TextEncoder();

/** Porovnání tokenů v konstantním čase (přes SHA-256, aby měly stejnou délku). */
async function sameToken(a: string, b: string): Promise<boolean> {
  const [ha, hb] = await Promise.all([
    crypto.subtle.digest("SHA-256", encoder.encode(a)),
    crypto.subtle.digest("SHA-256", encoder.encode(b)),
  ]);
  return crypto.subtle.timingSafeEqual(ha, hb);
}

async function matchesAny(request: Request, secrets: (string | undefined)[]): Promise<boolean> {
  const token = bearer(request);
  if (!token) return false;
  for (const s of secrets) {
    if (s && (await sameToken(token, s))) return true;
  }
  return false;
}

/** Zápis: jen INGEST_TOKEN. */
export function canWrite(request: Request, env: Env): Promise<boolean> {
  return matchesAny(request, [env.INGEST_TOKEN]);
}

/**
 * Změna nastavení (jazyk panelu): jen ADMIN_TOKEN. INGEST_TOKEN tu záměrně
 * neplatí: dashboard si token pamatuje v prohlížeči a na sdíleném (školním)
 * počítači by tak zůstal token, kterým jde zapisovat data. Bez nastaveného
 * ADMIN_TOKEN nastavení změnit nejde.
 */
export function canAdmin(request: Request, env: Env): Promise<boolean> {
  return matchesAny(request, [env.ADMIN_TOKEN]);
}

/** Čtení: veřejné (PUBLIC_READ = "1"), nebo READ_TOKEN, nebo INGEST_TOKEN. */
export async function canRead(request: Request, env: Env, cfg: Config): Promise<boolean> {
  return cfg.publicRead || matchesAny(request, [env.READ_TOKEN, env.INGEST_TOKEN]);
}

/**
 * Přečte tělo nejvýš do `limit` bajtů. Vrací null, když je delší
 * (nespoléhá jen na Content-Length, panel ho posílá, curl s -T ne).
 */
export async function readLimited(request: Request, limit: number): Promise<Uint8Array | null> {
  const declared = Number(request.headers.get("Content-Length"));
  if (Number.isFinite(declared) && declared > limit) return null;
  if (!request.body) return new Uint8Array();

  const reader = request.body.getReader();
  const chunks: Uint8Array[] = [];
  let total = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    total += value.byteLength;
    if (total > limit) {
      await reader.cancel();
      return null;
    }
    chunks.push(value);
  }

  const out = new Uint8Array(total);
  let off = 0;
  for (const c of chunks) {
    out.set(c, off);
    off += c.byteLength;
  }
  return out;
}

/** Celé číslo z query, nebo výchozí hodnota. */
export function intParam(url: URL, name: string, fallback: number): number {
  const raw = url.searchParams.get(name);
  if (raw === null || raw === "") return fallback;
  const n = Number(raw);
  return Number.isFinite(n) ? Math.trunc(n) : fallback;
}

export const nowUnix = (): number => Math.floor(Date.now() / 1000);
