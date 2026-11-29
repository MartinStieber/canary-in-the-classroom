// Nastavení panelu (zatím jen jazyk): GET a PUT /v1/settings.
//
// Jazyk panelu:
//   1. dashboard uloží požadovaný jazyk (PUT)                   -> "pending"
//   2. panel se ozve, server mu jazyk pošle v odpovědi na ingest -> "sent"
// Server ho pak posílá v každé další odpovědi (panel se tak dorovná, když
// odpověď ztratí nebo přijde o NVS). Panel jazyk zpět nehlásí, takže "sent"
// znamená "odesláno", ne "potvrzeno". Bez nastavení server jazyk neposílá
// a panel kreslí ve svém (výchozí čeština).

import * as P from "./proto";
import { canAdmin, config, fail, json, nowUnix, readLimited } from "./http";

export interface PanelSettingsRow {
  lang: P.Lang;
  requested_at: number;
  sent_at: number | null;
}

export interface PanelLangState {
  lang: P.Lang;
  requested_at: number;
  sent_at: number | null;
  /** pending = panel ho dostane při příští synchronizaci, sent = poslán v odpovědi. */
  status: "pending" | "sent";
}

export function loadPanelSettings(db: D1Database, team: number): Promise<PanelSettingsRow | null> {
  return db
    .prepare("SELECT lang, requested_at, sent_at FROM panel_settings WHERE team = ?1")
    .bind(team)
    .first<PanelSettingsRow>();
}

/** Stav jazyka panelu pro dashboard; null = jazyk se nikdy nenastavoval. */
export async function panelLangState(db: D1Database, team: number): Promise<PanelLangState | null> {
  const s = await loadPanelSettings(db, team);
  if (!s) return null;
  const sent = s.sent_at != null && s.sent_at >= s.requested_at;
  return { lang: s.lang, requested_at: s.requested_at, sent_at: s.sent_at, status: sent ? "sent" : "pending" };
}

// Stejný jazyk znovu nic nemění (jinak by se stav "sent" vrátil na "pending").
const UPSERT_LANG = `
INSERT INTO panel_settings (team, lang, requested_at, sent_at) VALUES (?1, ?2, ?3, NULL)
ON CONFLICT (team) DO UPDATE SET lang = excluded.lang, requested_at = excluded.requested_at, sent_at = NULL
WHERE panel_settings.lang <> excluded.lang`;

export async function handleSettings(request: Request, env: Env): Promise<Response> {
  const team = config(env).dashboardTeam;

  if (request.method === "GET" || request.method === "HEAD") {
    return json({ team, panel_lang: await panelLangState(env.DB, team) });
  }

  if (request.method !== "PUT" && request.method !== "POST") return fail(405, "method_not_allowed", "použij GET nebo PUT");
  if (!(await canAdmin(request, env))) return fail(P.HTTP_UNAUTHORIZED, P.ERR_UNAUTHORIZED, "nastavení mění jen ADMIN_TOKEN");

  const raw = await readLimited(request, 1024);
  if (raw === null) return fail(P.HTTP_TOO_LARGE, P.ERR_TOO_LARGE);
  let body: unknown;
  try {
    body = JSON.parse(new TextDecoder().decode(raw));
  } catch {
    return fail(P.HTTP_BAD_REQUEST, P.ERR_BAD_JSON, "tělo není platný JSON");
  }

  const lang = (body as Record<string, unknown> | null)?.panel_lang;
  if (!P.isLang(lang)) return fail(P.HTTP_BAD_REQUEST, P.ERR_BAD_SCHEMA, `panel_lang: ${P.LANGS.join(" nebo ")}`);

  await env.DB.prepare(UPSERT_LANG).bind(team, lang, nowUnix()).run();
  return json({ ok: true, team, panel_lang: await panelLangState(env.DB, team) });
}
