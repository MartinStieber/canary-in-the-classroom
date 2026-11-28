// Kontrola těla POST /v1/ingest podle cloud_proto.hpp. Neznámé klíče se ignorují.

import * as P from "./proto";

export interface PanelIn {
  fw: string | null;
  cycle: number;
  battery_mv: number | null;
  battery_pct: number | null;
  exch_ok: number;
  exch_fail: number;
  reset_reason: string | null;
}

export interface LastIn {
  co2: number;
  t_x100: number;
  rh_x100: number;
  d15: number;
  age_s: number;
}

export interface HistIn {
  first_seq: number;
  co2: number[];
}

export type NodeIn =
  | { node_id: number; online: false }
  | {
      node_id: number;
      online: true;
      boot_id: string; // normalizované na velká písmena
      rssi: number;
      err: number;
      last: LastIn;
      hist: HistIn | null; // null = chybí nebo je prázdné
    };

export interface IngestIn {
  v: number;
  team: number;
  panel: PanelIn;
  nodes: NodeIn[];
}

export type ValidationResult =
  | { ok: true; value: IngestIn }
  | { ok: false; error: string; detail: string };

/** Chyba s cestou k poli, která se vrátí v "detail" (pomáhá při ladění přes curl). */
class SchemaError extends Error {}

const UINT32_MAX = 0xffffffff;
const SAFE_STR = /^[A-Za-z0-9 ._+-]*$/;
const BOOT_ID = new RegExp(`^[0-9A-Fa-f]{${P.BOOT_ID_HEX_LEN}}$`);

type Obj = Record<string, unknown>;

function isObj(x: unknown): x is Obj {
  return typeof x === "object" && x !== null && !Array.isArray(x);
}

function obj(parent: Obj, key: string, path: string): Obj {
  const v = parent[key];
  if (!isObj(v)) throw new SchemaError(`${path}${key}: očekáván objekt`);
  return v;
}

function int(parent: Obj, key: string, min: number, max: number, path: string): number {
  const v = parent[key];
  if (typeof v !== "number" || !Number.isInteger(v)) {
    throw new SchemaError(`${path}${key}: očekáváno celé číslo`);
  }
  if (v < min || v > max) throw new SchemaError(`${path}${key}: mimo rozsah ${min}..${max}`);
  return v;
}

function optInt(parent: Obj, key: string, min: number, max: number, path: string): number | null {
  return parent[key] === undefined ? null : int(parent, key, min, max, path);
}

function optStr(parent: Obj, key: string, path: string): string | null {
  const v = parent[key];
  if (v === undefined) return null;
  if (typeof v !== "string") throw new SchemaError(`${path}${key}: očekáván řetězec`);
  if (v.length > P.STR_MAX_LEN) throw new SchemaError(`${path}${key}: delší než ${P.STR_MAX_LEN}`);
  if (!SAFE_STR.test(v)) throw new SchemaError(`${path}${key}: nepovolené znaky`);
  return v;
}

function panel(root: Obj): PanelIn {
  const p = obj(root, P.K_PANEL, "");
  const path = `${P.K_PANEL}.`;
  return {
    fw: optStr(p, P.K_FW, path),
    cycle: int(p, P.K_CYCLE, 0, UINT32_MAX, path),
    battery_mv: optInt(p, P.K_BATTERY_MV, 0, 10000, path),
    battery_pct: optInt(p, P.K_BATTERY_PCT, 0, 100, path),
    exch_ok: int(p, P.K_EXCH_OK, 0, UINT32_MAX, path),
    exch_fail: int(p, P.K_EXCH_FAIL, 0, UINT32_MAX, path),
    reset_reason: optStr(p, P.K_RESET_REASON, path),
  };
}

function node(n: unknown, i: number): NodeIn {
  const path = `${P.K_NODES}[${i}].`;
  if (!isObj(n)) throw new SchemaError(`${P.K_NODES}[${i}]: očekáván objekt`);

  const node_id = int(n, P.K_NODE_ID, 1, P.MAX_NODES, path);
  const online = n[P.K_ONLINE];
  if (online !== undefined && typeof online !== "boolean") {
    throw new SchemaError(`${path}${P.K_ONLINE}: očekáváno true/false`);
  }
  if (online === false) return { node_id, online: false };

  const boot = n[P.K_BOOT_ID];
  if (typeof boot !== "string" || !BOOT_ID.test(boot)) {
    throw new SchemaError(`${path}${P.K_BOOT_ID}: očekáváno ${P.BOOT_ID_HEX_LEN} hex znaků`);
  }
  if (/^0+$/.test(boot)) throw new SchemaError(`${path}${P.K_BOOT_ID}: nesmí být 0`);

  const l = obj(n, P.K_LAST, path);
  const lp = `${path}${P.K_LAST}.`;
  const last: LastIn = {
    co2: int(l, P.K_CO2, 0, 0xffff, lp),
    t_x100: int(l, P.K_T_X100, -0x8000, 0x7fff, lp),
    rh_x100: int(l, P.K_RH_X100, 0, 0xffff, lp),
    d15: int(l, P.K_D15, -0x8000, 0x7fff, lp),
    age_s: int(l, P.K_AGE_S, 0, 0xffff, lp),
  };

  let hist: HistIn | null = null;
  if (n[P.K_HIST] !== undefined) {
    const h = obj(n, P.K_HIST, path);
    const hp = `${path}${P.K_HIST}.`;
    const first_seq = int(h, P.K_FIRST_SEQ, 1, UINT32_MAX, hp);
    const arr = h[P.K_CO2];
    if (!Array.isArray(arr)) throw new SchemaError(`${hp}${P.K_CO2}: očekáváno pole`);
    if (arr.length > P.HIST_MAX) throw new SchemaError(`${hp}${P.K_CO2}: víc než ${P.HIST_MAX} hodnot`);
    arr.forEach((v, j) => {
      if (typeof v !== "number" || !Number.isInteger(v) || v < 0 || v > 0xffff) {
        throw new SchemaError(`${hp}${P.K_CO2}[${j}]: očekáváno celé číslo 0..65535`);
      }
    });
    if (first_seq + arr.length - 1 > UINT32_MAX) {
      throw new SchemaError(`${hp}: poslední seq přetéká uint32`);
    }
    if (arr.length > 0) hist = { first_seq, co2: arr as number[] };
  }

  return {
    node_id,
    online: true,
    boot_id: boot.toUpperCase(),
    rssi: int(n, P.K_RSSI, -128, 127, path),
    err: int(n, P.K_ERR, 0, 0xffff, path),
    last,
    hist,
  };
}

export function validateIngest(body: unknown): ValidationResult {
  if (!isObj(body)) return { ok: false, error: P.ERR_BAD_JSON, detail: "tělo není JSON objekt" };

  const v = body[P.K_V];
  if (typeof v !== "number" || !Number.isInteger(v)) {
    return { ok: false, error: P.ERR_BAD_SCHEMA, detail: `${P.K_V}: očekáváno celé číslo` };
  }
  if (!P.SUPPORTED_VERSIONS.includes(v)) {
    return { ok: false, error: P.ERR_BAD_VERSION, detail: `${P.K_V}=${v}, server zná ${P.SUPPORTED_VERSIONS.join(", ")}` };
  }

  try {
    const team = int(body, P.K_TEAM, 0, 255, "");
    const p = panel(body);
    const rawNodes = body[P.K_NODES];
    if (!Array.isArray(rawNodes)) throw new SchemaError(`${P.K_NODES}: očekáváno pole`);
    if (rawNodes.length > P.MAX_NODES) throw new SchemaError(`${P.K_NODES}: víc než ${P.MAX_NODES} uzly`);

    const nodes = rawNodes.map(node);
    const ids = new Set(nodes.map((n) => n.node_id));
    if (ids.size !== nodes.length) throw new SchemaError(`${P.K_NODES}: opakované ${P.K_NODE_ID}`);

    return { ok: true, value: { v, team, panel: p, nodes } };
  } catch (e) {
    if (e instanceof SchemaError) return { ok: false, error: P.ERR_BAD_SCHEMA, detail: e.message };
    throw e;
  }
}
