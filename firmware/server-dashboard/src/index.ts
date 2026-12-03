// Routování Workeru. Statické soubory dashboardu (public/) servíruje Cloudflare
// sám, Worker běží jen pro /v1/* (viz run_worker_first ve wrangler.toml).

import * as P from "./proto";
import { canRead, config, fail, json } from "./http";
import { handleIngest } from "./ingest";
import { handleBoots, handleExport, handleSeries, handleStatus, handleSummary } from "./read";
import { handleSettings } from "./settings";

const READ_ROUTES: Record<string, (url: URL, env: Env) => Promise<Response>> = {
  "/v1/summary": (_url, env) => handleSummary(env),
  "/v1/series": handleSeries,
  "/v1/status": handleStatus,
  "/v1/boots": handleBoots,
  [P.PATH_EXPORT]: handleExport,
};

async function route(request: Request, env: Env): Promise<Response> {
  const url = new URL(request.url);
  const path = url.pathname.replace(/\/+$/, "");

  if (path === P.PATH_INGEST) {
    if (request.method !== "POST") return fail(405, "method_not_allowed", "použij POST");
    return handleIngest(request, env);
  }

  // Bez tokenu a bez databáze: jestli Worker běží a jestli je čtení veřejné.
  if (path === "/v1/health") {
    return json({ ok: true, public_read: config(env).publicRead });
  }

  // GET = čtení (stejná pravidla jako ostatní čtení), PUT = jen s ADMIN_TOKEN.
  if (path === "/v1/settings") {
    const write = request.method !== "GET" && request.method !== "HEAD";
    if (!write && !(await canRead(request, env, config(env)))) return fail(P.HTTP_UNAUTHORIZED, P.ERR_UNAUTHORIZED);
    return handleSettings(request, env);
  }

  const handler = READ_ROUTES[path];
  if (handler) {
    if (request.method !== "GET" && request.method !== "HEAD") return fail(405, "method_not_allowed", "použij GET");
    if (!(await canRead(request, env, config(env)))) return fail(P.HTTP_UNAUTHORIZED, P.ERR_UNAUTHORIZED);
    return handler(url, env);
  }

  return fail(404, "not_found");
}

export default {
  async fetch(request, env): Promise<Response> {
    try {
      return await route(request, env);
    } catch (e) {
      // Do logu (Observability), panelu jen obecná chyba; 5xx panel zopakuje.
      console.error("unhandled", e instanceof Error ? e.stack : e);
      return fail(500, P.ERR_INTERNAL);
    }
  },
} satisfies ExportedHandler<Env>;
