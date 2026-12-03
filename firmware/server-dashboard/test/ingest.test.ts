import { env, exports } from "cloudflare:workers";
import { describe, expect, it } from "vitest";
import { DAILY_READ_BUDGET } from "../src/budget";
import { canRead, config } from "../src/http";
import { bootTimeFromSlots, lastSlotTime, prevLastSlotTime } from "../src/ingest";

const BASE = "https://canary.test";
const INGEST = { Authorization: "Bearer test-ingest", "Content-Type": "application/json" };

type Json = Record<string, any>;

function payload(over: Json = {}): Json {
  return {
    v: 1,
    team: 1,
    panel: { fw: "0528e6a", cycle: 4211, battery_mv: 3920, battery_pct: 78, exch_ok: 1284, exch_fail: 7, reset_reason: "deepsleep" },
    nodes: [
      {
        node_id: 1, boot_id: "A1B2C3D4", rssi: -61, err: 0,
        last: { co2: 1234, t_x100: 2345, rh_x100: 4567, d15: 180, age_s: 3 },
        hist: { first_seq: 501, co2: [1180, 1210, 1254] },
      },
      { node_id: 2, online: false },
    ],
    ...over,
  };
}

function post(body: unknown, headers: Record<string, string> = INGEST): Promise<Response> {
  return exports.default.fetch(`${BASE}/v1/ingest`, {
    method: "POST",
    headers,
    body: typeof body === "string" ? body : JSON.stringify(body),
  });
}

function get(path: string, token = "test-read"): Promise<Response> {
  return exports.default.fetch(`${BASE}${path}`, { headers: { Authorization: `Bearer ${token}` } });
}

describe("POST /v1/ingest", () => {
  it("uloží dávku, vrátí ack a server_unix", async () => {
    const res = await post(payload());
    expect(res.status).toBe(200);
    const body = (await res.json()) as Json;

    expect(body.ok).toBe(true);
    expect(body.inserted).toBe(3);
    expect(body.duplicates).toBe(0);
    expect(body.ack).toEqual({ "1": { boot_id: "A1B2C3D4", last_seq: 503 } });
    expect(Math.abs(body.server_unix - Date.now() / 1000)).toBeLessThan(5);

    const rows = await env.DB.prepare("SELECT seq, ts, co2 FROM samples ORDER BY seq").all<Json>();
    const slot = Math.floor(body.server_unix / 600) * 600;
    expect(rows.results).toEqual([
      { seq: 501, ts: slot - 1200, co2: 1180 },
      { seq: 502, ts: slot - 600, co2: 1210 },
      { seq: 503, ts: slot, co2: 1254 },
    ]);

    const nodes = await env.DB.prepare("SELECT node_id, online, co2 FROM node_status ORDER BY node_id").all<Json>();
    expect(nodes.results).toEqual([
      { node_id: 1, online: 1, co2: 1234 },
      { node_id: 2, online: 0, co2: null },
    ]);

    const panel = await env.DB.prepare("SELECT battery_mv, nodes_online, inserted, duplicates FROM panel_status").first<Json>();
    expect(panel).toEqual({ battery_mv: 3920, nodes_online: 1, inserted: 3, duplicates: 0 });
  });

  it("opakované odeslání je bezpečné: duplicity, ack zůstává", async () => {
    await post(payload());
    const body = (await (await post(payload())).json()) as Json;
    expect(body.inserted).toBe(0);
    expect(body.duplicates).toBe(3);
    expect(body.ack["1"]).toEqual({ boot_id: "A1B2C3D4", last_seq: 503 });
    const n = await env.DB.prepare("SELECT COUNT(*) AS n FROM samples").first<number>("n");
    expect(n).toBe(3);
  });

  it("částečný překryv vloží jen nové sloty", async () => {
    await post(payload());
    const next = payload();
    next.nodes[0].hist = { first_seq: 502, co2: [1210, 1254, 1300, 1320] };
    const body = (await (await post(next)).json()) as Json;
    expect(body.inserted).toBe(2);
    expect(body.duplicates).toBe(2);
    expect(body.ack["1"].last_seq).toBe(505);
  });

  it("restart uzlu (nové boot_id) začne novou řadu", async () => {
    await post(payload());
    const next = payload();
    next.nodes[0].boot_id = "deadbeef"; // malá písmena se normalizují
    next.nodes[0].hist = { first_seq: 1, co2: [900] };
    const body = (await (await post(next)).json()) as Json;
    expect(body.ack["1"]).toEqual({ boot_id: "DEADBEEF", last_seq: 1 });
    const boots = await env.DB.prepare("SELECT DISTINCT boot_id FROM samples ORDER BY boot_id").all<Json>();
    expect(boots.results.map((r) => r.boot_id)).toEqual(["A1B2C3D4", "DEADBEEF"]);
  });

  it("další dávka navazuje na čas posledního uloženého slotu", async () => {
    const now = Math.floor(Date.now() / 1000);
    const slot = Math.floor(now / 600) * 600;
    // Předchozí dávka odhadla čas o slot dřív, než by vyšel z "teď"
    await env.DB.prepare("INSERT INTO samples (team, node_id, boot_id, seq, ts, co2) VALUES (1, 1, 'A1B2C3D4', 500, ?1, 1100)")
      .bind(slot - 1200).run();
    await post(payload());
    const rows = await env.DB.prepare("SELECT seq, ts FROM samples ORDER BY seq").all<Json>();
    const ts = rows.results.map((r) => r.ts);
    expect(ts).toEqual([slot - 1200, slot - 1200 + 600, slot - 1200 + 1200, slot - 1200 + 1800]);
  });

  it("navázání: jiné boot_id nebo velký rozdíl od odhadu = odhad z teď", () => {
    const now = 1_800_000_000;
    const slot = Math.floor(now / 600) * 600;
    expect(lastSlotTime(now, 10, null)).toBe(slot);
    expect(lastSlotTime(now, 10, { seq: 9, ts: slot - 600 })).toBe(slot);
    expect(lastSlotTime(now, 10, { seq: 9, ts: slot - 1200 })).toBe(slot - 600);
    expect(lastSlotTime(now, 10, { seq: 9, ts: slot - 86400 })).toBe(slot);
    expect(lastSlotTime(now, 10, { seq: 11, ts: slot })).toBe(slot);
  });

  it("prev (historie předchozího běhu) se uloží pod svým boot_id a potvrdí v ack", async () => {
    const p = payload();
    delete p.nodes[0].hist;
    p.nodes[0].prev = { boot_id: "9f00aa12", first_seq: 37, age_s: 1800, co2: [810, 0] };
    const res = await post(p);
    expect(res.status).toBe(200);
    const body = (await res.json()) as Json;
    expect(body.ack).toEqual({ "1": { boot_id: "9F00AA12", last_seq: 38 } });
    const slot = Math.floor((body.server_unix - 1800) / 600) * 600;
    const rows = await env.DB.prepare("SELECT boot_id, seq, ts, co2 FROM samples ORDER BY seq").all<Json>();
    expect(rows.results).toEqual([
      { boot_id: "9F00AA12", seq: 37, ts: slot - 600, co2: 810 },
      { boot_id: "9F00AA12", seq: 38, ts: slot, co2: null },
    ]);
  });

  it("prev navazuje na už uložené sloty stejného boot_id, i u offline uzlu", async () => {
    await env.DB.prepare("INSERT INTO samples (team, node_id, boot_id, seq, ts, co2) VALUES (1, 2, '9F00AA12', 36, 1790000000, 700)").run();
    const p = payload();
    p.nodes[1] = { node_id: 2, online: false, prev: { boot_id: "9F00AA12", first_seq: 37, co2: [710, 720] } };
    const body = (await (await post(p)).json()) as Json;
    expect(body.ack["2"]).toEqual({ boot_id: "9F00AA12", last_seq: 38 });
    const rows = await env.DB.prepare("SELECT seq, ts FROM samples WHERE node_id = 2 ORDER BY seq").all<Json>();
    expect(rows.results.map((r) => r.ts)).toEqual([1790000000, 1790000600, 1790001200]);
  });

  it("prev bez age_s a bez uložených slotů = odhad z teď", () => {
    const now = 1_800_000_000;
    const slot = Math.floor(now / 600) * 600;
    expect(prevLastSlotTime(now, 5, null, null)).toBe(slot);
    expect(prevLastSlotTime(now, 5, 600, null)).toBe(slot - 600);
    expect(prevLastSlotTime(now, 5, 600, { seq: 3, ts: 1000 })).toBe(2200);
  });

  it("0 v historii se uloží jako NULL (slot bez měření)", async () => {
    const p = payload();
    p.nodes[0].hist.co2 = [800, 0, 820];
    await post(p);
    const rows = await env.DB.prepare("SELECT co2 FROM samples ORDER BY seq").all<Json>();
    expect(rows.results.map((r) => r.co2)).toEqual([800, null, 820]);
  });

  it("uzel bez historie se do ack nedostane", async () => {
    const p = payload();
    delete p.nodes[0].hist;
    const body = (await (await post(p)).json()) as Json;
    expect(body.ack).toEqual({});
    expect(body.inserted).toBe(0);
  });

  it("plná dávka 3 × 144 slotů se vejde do limitu a uloží", async () => {
    const hist = { first_seq: 1000, co2: Array.from({ length: 144 }, (_, i) => 400 + i * 7) };
    const nodes = [1, 2, 3].map((id) => ({
      node_id: id, boot_id: `0000000${id}`, rssi: -70, err: 32,
      last: { co2: 1400, t_x100: 2200, rh_x100: 4000, d15: -20, age_s: 5 }, hist,
    }));
    const body = JSON.stringify(payload({ nodes }));
    expect(body.length).toBeLessThan(8192);
    const res = (await (await post(body)).json()) as Json;
    expect(res.inserted).toBe(432);
    expect(Object.keys(res.ack)).toEqual(["1", "2", "3"]);
  });

  it("dávka bez uzlů projde", async () => {
    const res = await post(payload({ nodes: [] }));
    expect(res.status).toBe(200);
  });
});

describe("chyby /v1/ingest", () => {
  const cases: [string, () => Promise<Response>, number, string][] = [
    ["bez tokenu", () => post(payload(), { "Content-Type": "application/json" }), 401, "unauthorized"],
    ["špatný token", () => post(payload(), { ...INGEST, Authorization: "Bearer nope" }), 401, "unauthorized"],
    ["čtecí token nesmí zapisovat", () => post(payload(), { ...INGEST, Authorization: "Bearer test-read" }), 401, "unauthorized"],
    ["moc velké tělo", () => post("x".repeat(8193)), 413, "too_large"],
    ["není JSON", () => post("{nope"), 400, "bad_json"],
    ["JSON, ale ne objekt", () => post("[1,2]"), 400, "bad_json"],
    ["neznámá verze", () => post(payload({ v: 2 })), 400, "bad_version"],
    ["chybí panel", () => post(payload({ panel: undefined })), 400, "bad_schema"],
    ["node_id mimo rozsah", () => post(payload({ nodes: [{ node_id: 4, online: false }] })), 400, "bad_schema"],
    ["opakované node_id", () => post(payload({ nodes: [{ node_id: 2, online: false }, { node_id: 2, online: false }] })), 400, "bad_schema"],
    ["cizí tým", () => post(payload({ team: 7 })), 403, "forbidden"],
  ];

  for (const [name, run, status, error] of cases) {
    it(name, async () => {
      const res = await run();
      expect(res.status).toBe(status);
      expect(((await res.json()) as Json).error).toBe(error);
    });
  }

  it.each([
    ["boot_id krátké", (p: Json) => (p.nodes[0].boot_id = "ABC")],
    ["boot_id nula", (p: Json) => (p.nodes[0].boot_id = "00000000")],
    ["hist přes 144", (p: Json) => (p.nodes[0].hist.co2 = Array(145).fill(500))],
    ["hist desetinné číslo", (p: Json) => (p.nodes[0].hist.co2 = [500.5])],
    ["first_seq 0", (p: Json) => (p.nodes[0].hist.first_seq = 0)],
    ["fw se zakázaným znakem", (p: Json) => (p.panel.fw = "a\"b")],
    ["chybí last", (p: Json) => delete p.nodes[0].last],
    ["rssi mimo int8", (p: Json) => (p.nodes[0].rssi = -200)],
    ["hist i prev zároveň", (p: Json) => (p.nodes[0].prev = { boot_id: "9F00AA12", first_seq: 1, co2: [500] })],
    ["prev se stejným boot_id", (p: Json) => {
      delete p.nodes[0].hist;
      p.nodes[0].prev = { boot_id: "A1B2C3D4", first_seq: 1, co2: [500] };
    }],
    ["prev bez boot_id", (p: Json) => (p.nodes[1].prev = { first_seq: 1, co2: [500] })],
    ["prev age_s záporné", (p: Json) => (p.nodes[1].prev = { boot_id: "9F00AA12", first_seq: 1, age_s: -1, co2: [500] })],
    ["uptime_s záporné", (p: Json) => (p.nodes[0].uptime_s = -5)],
    ["reset_reason uzlu se zakázaným znakem", (p: Json) => (p.nodes[0].reset_reason = "pan<ic")],
  ])("bad_schema: %s", async (_name, mutate) => {
    const p = payload();
    mutate(p);
    const res = await post(p);
    expect(res.status).toBe(400);
    const body = (await res.json()) as Json;
    expect(body.error).toBe("bad_schema");
    expect(typeof body.detail).toBe("string");
  });

  it("GET na ingest = 405", async () => {
    const res = await exports.default.fetch(`${BASE}/v1/ingest`);
    expect(res.status).toBe(405);
  });
});

describe("čtení", () => {
  it("čtení je veřejné (PUBLIC_READ = 1), zápis dál jen s tokenem", async () => {
    const res = await exports.default.fetch(`${BASE}/v1/summary`);
    expect(res.status).toBe(200);
    expect(((await res.json()) as Json).public_read).toBe(true);
    expect((await post(payload(), { "Content-Type": "application/json" })).status).toBe(401);
  });

  it("zamčený režim (PUBLIC_READ = 0): bez tokenu ne, s READ_TOKEN ano", async () => {
    const locked = { ...env, PUBLIC_READ: "0" } as unknown as Env;
    const cfg = config(locked);
    const req = (token?: string) => new Request(`${BASE}/v1/summary`, token ? { headers: { Authorization: `Bearer ${token}` } } : {});
    expect(await canRead(req(), locked, cfg)).toBe(false);
    expect(await canRead(req("nope"), locked, cfg)).toBe(false);
    expect(await canRead(req("test-read"), locked, cfg)).toBe(true);
  });

  it("summary vrací poslední stav a názvy učeben", async () => {
    await post(payload());
    const body = (await (await get("/v1/summary")).json()) as Json;
    expect(body.uploads.first).toBe(body.panel.received);
    expect(body.panel.battery_pct).toBe(78);
    expect(body.rooms).toHaveLength(3);
    expect(body.rooms[0].name).toBe("SE3.142");
    expect(body.rooms[0].status.co2).toBe(1234);
    expect(body.rooms[0].last_sample.co2).toBe(1254);
    expect(body.rooms[1].status.online).toBe(0);
    expect(body.rooms[1].last_online).toBeNull();
    expect(body.rooms[2].status).toBeNull();
  });

  it("series vrací sloty po uzlech, i zprůměrované", async () => {
    await post(payload());
    const raw = (await (await get("/v1/series?node=1")).json()) as Json;
    expect(raw.nodes["1"].v).toEqual([1180, 1210, 1254]);
    const hourly = (await (await get("/v1/series?node=1&bucket=86400")).json()) as Json;
    expect(hourly.nodes["1"].v.length).toBeLessThanOrEqual(2);
  });

  it("export CSV má sloupce podle cloud_proto.hpp", async () => {
    await post(payload());
    const res = await get("/v1/export?node=1&format=csv", "test-ingest");
    expect(res.headers.get("Content-Type")).toContain("text/csv");
    const lines = (await res.text()).trim().split("\n");
    expect(lines[0]).toBe("ts,node_id,boot_id,seq,co2");
    expect(lines).toHaveLength(4);
    expect(lines[1]).toMatch(/^\d+,1,A1B2C3D4,501,1180$/);
  });

  it("export bez from je omezený na 400 dní zpět", async () => {
    const res = await get("/v1/export?format=csv");
    const name = res.headers.get("Content-Disposition")!.match(/-(\d+)-(\d+)\.csv/)!;
    expect(Number(name[2]) - Number(name[1])).toBe(400 * 86400);
  });

  it("series a export se připisují do denního rozpočtu čtení", async () => {
    await post(payload());
    await get("/v1/export?node=1");
    const row = await env.DB.prepare("SELECT rows FROM read_budget").first<{ rows: number }>();
    expect(row!.rows).toBeGreaterThan(0);
  });

  it("po vyčerpání rozpočtu vrací series i export 429, ingest a summary dál fungují", async () => {
    const day = Math.floor(Date.now() / 1000 / 86400);
    await env.DB.prepare("INSERT INTO read_budget (day, rows) VALUES (?1, ?2)").bind(day, DAILY_READ_BUDGET).run();
    for (const path of ["/v1/export", "/v1/series?node=1"]) {
      const res = await get(path);
      expect(res.status).toBe(429);
      expect(Number(res.headers.get("Retry-After"))).toBeGreaterThan(0);
      expect(((await res.json()) as Json).error).toBe("rate_limited");
    }
    expect((await post(payload())).status).toBe(200);
    expect((await get("/v1/summary")).status).toBe(200);
  });

  it("export odmítne neznámý uzel", async () => {
    const res = await get("/v1/export?node=9");
    expect(res.status).toBe(400);
  });

  it("neplatné DASHBOARD_TEAM a ROOM_NAMES nerozbijí konfiguraci", () => {
    const cfg = config({ ...env, DASHBOARD_TEAM: "x", ROOM_NAMES: '{"1":"A","2":5,"3":""}' } as unknown as Env);
    expect(cfg.dashboardTeam).toBe(1);
    expect(cfg.roomNames).toEqual({ "1": "A" });
  });

  it("health je bez tokenu", async () => {
    const res = await exports.default.fetch(`${BASE}/v1/health`);
    expect(await res.json()).toEqual({ ok: true, public_read: true });
  });
});

describe("jazyk panelu", () => {
  function put(body: unknown, token = "test-admin"): Promise<Response> {
    return exports.default.fetch(`${BASE}/v1/settings`, {
      method: "PUT",
      headers: { Authorization: `Bearer ${token}`, "Content-Type": "application/json" },
      body: JSON.stringify(body),
    });
  }
  const state = async () => ((await (await get("/v1/settings")).json()) as Json).panel_lang;
  const ingestLang = async () => ((await (await post(payload())).json()) as Json).lang;

  it("bez nastavení server jazyk neposílá", async () => {
    expect(await ingestLang()).toBeUndefined();
    expect(await state()).toBeNull();
  });

  it("změna: pending, po synchronizaci sent; jazyk se posílá pokaždé", async () => {
    expect((await put({ panel_lang: "en" })).status).toBe(200);
    expect(await state()).toMatchObject({ lang: "en", status: "pending", sent_at: null });

    expect(await ingestLang()).toBe("en");
    const sent = await state();
    expect(sent).toMatchObject({ lang: "en", status: "sent" });
    expect(sent.sent_at).toBeGreaterThanOrEqual(sent.requested_at);

    // I další odpověď nese jazyk (panel se dorovná po ztracené odpovědi).
    expect(await ingestLang()).toBe("en");
  });

  it("nová změna vrátí stav na pending", async () => {
    await put({ panel_lang: "en" });
    await post(payload());
    await put({ panel_lang: "cs" });
    expect(await state()).toMatchObject({ lang: "cs", status: "pending", sent_at: null });
    expect(await ingestLang()).toBe("cs");
  });

  it("stejný jazyk znovu nesmaže stav sent", async () => {
    await put({ panel_lang: "en" });
    await post(payload());
    await put({ panel_lang: "en" });
    expect((await state()).status).toBe("sent");
  });

  it("pole lang v panelu (starý firmware) server ignoruje", async () => {
    const p = payload();
    p.panel.lang = "en";
    const res = await post(p);
    expect(res.status).toBe(200);
    expect(((await res.json()) as Json).lang).toBeUndefined();
  });

  it("summary nese stav jazyka panelu", async () => {
    expect(((await (await get("/v1/summary")).json()) as Json).settings.panel_lang).toBeNull();
    await put({ panel_lang: "en" });
    const body = (await (await get("/v1/summary")).json()) as Json;
    expect(body.settings.panel_lang).toMatchObject({ lang: "en", status: "pending" });
  });

  it.each([
    ["bez tokenu", () => exports.default.fetch(`${BASE}/v1/settings`, { method: "PUT", body: "{}" }), 401],
    ["čtecí token nestačí", () => put({ panel_lang: "en" }, "test-read"), 401],
    ["INGEST_TOKEN nestačí (zůstal by v prohlížeči)", () => put({ panel_lang: "en" }, "test-ingest"), 401],
    ["neznámý jazyk", () => put({ panel_lang: "de" }), 400],
    ["není JSON", () => exports.default.fetch(`${BASE}/v1/settings`, { method: "PUT", headers: { Authorization: "Bearer test-admin" }, body: "{" }), 400],
  ])("PUT /v1/settings: %s", async (_name, run, status) => {
    expect((await run()).status).toBe(status);
  });
});

describe("starty uzlů (diagnostika restartů)", () => {
  const boots = () =>
    env.DB.prepare("SELECT node_id, boot_id, boot_ts, boot_ts_src, reset_reason FROM node_boots ORDER BY node_id, boot_id").all<Json>();

  it("čas startu z uptime_s a důvod restartu z uzlu", async () => {
    const p = payload();
    p.nodes[0].uptime_s = 7200;
    p.nodes[0].reset_reason = "panic";
    const body = (await (await post(p)).json()) as Json;
    expect((await boots()).results).toEqual([
      { node_id: 1, boot_id: "A1B2C3D4", boot_ts: body.server_unix - 7200, boot_ts_src: "uptime", reset_reason: "panic" },
    ]);
  });

  it("bez uptime_s (starší panel) odhad ze slotů, důvod neznámý", async () => {
    const body = (await (await post(payload())).json()) as Json;
    const slot = Math.floor(body.server_unix / 600) * 600;
    expect((await boots()).results).toEqual([
      { node_id: 1, boot_id: "A1B2C3D4", boot_ts: slot - 503 * 600, boot_ts_src: "slots", reset_reason: null },
    ]);
    expect(bootTimeFromSlots(3, 10_000)).toBe(10_000 - 1800);
  });

  it("první čas z uptime se nepřepisuje, odhad ze slotů ho nenahradí; důvod zůstává", async () => {
    const p = payload();
    p.nodes[0].uptime_s = 7200;
    p.nodes[0].reset_reason = "brownout";
    const first = (await (await post(p)).json()) as Json;
    const q = payload();
    q.nodes[0].uptime_s = 1; // nesmysl, nesmí přepsat
    delete q.nodes[0].reset_reason;
    await post(q);
    expect((await boots()).results[0]).toMatchObject({ boot_ts: first.server_unix - 7200, boot_ts_src: "uptime", reset_reason: "brownout" });
  });

  it("prev zapíše start předchozího běhu (odhad ze slotů)", async () => {
    const p = payload();
    p.nodes[1] = { node_id: 2, online: false, prev: { boot_id: "9F00AA12", first_seq: 1, age_s: 600, co2: [700, 710] } };
    const body = (await (await post(p)).json()) as Json;
    const last = Math.floor((body.server_unix - 600) / 600) * 600;
    const row = (await boots()).results.find((r) => r.boot_id === "9F00AA12");
    expect(row).toEqual({ node_id: 2, boot_id: "9F00AA12", boot_ts: last - 2 * 600, boot_ts_src: "slots", reset_reason: null });
  });

  it("GET /v1/boots vrací starty v rozsahu, seřazené, s názvy učeben a startem před rozsahem", async () => {
    const t0 = 1_790_000_000;
    await env.DB.batch([
      env.DB.prepare("INSERT INTO node_boots VALUES (1, 2, 'AAAAAAAA', ?1, 'slots', NULL, ?1, ?1)").bind(t0 - 86400),
      env.DB.prepare("INSERT INTO node_boots VALUES (1, 2, 'BBBBBBBB', ?1, 'uptime', 'panic', ?1, ?1)").bind(t0 + 100),
      env.DB.prepare("INSERT INTO node_boots VALUES (1, 1, 'CCCCCCCC', NULL, NULL, NULL, ?1, ?1)").bind(t0 + 50),
    ]);
    const body = (await (await get(`/v1/boots?from=${t0}&to=${t0 + 3600}`)).json()) as Json;
    expect(body.boots.map((b: Json) => [b.node_id, b.boot_id, b.ts, b.ts_src, b.reset_reason])).toEqual([
      [1, "CCCCCCCC", t0 + 50, "seen", null],
      [2, "BBBBBBBB", t0 + 100, "uptime", "panic"],
    ]);
    expect(body.before["2"]).toMatchObject({ boot_id: "AAAAAAAA", ts: t0 - 86400 });
    expect(body.before["1"]).toBeNull();
    expect(body.rooms[1]).toEqual({ node_id: 2, name: "SE3.146" });
  });

  it("GET /v1/boots odmítne neznámý uzel", async () => {
    expect((await get("/v1/boots?node=9")).status).toBe(400);
  });
});
