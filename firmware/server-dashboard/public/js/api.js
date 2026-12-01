// Volání /v1/* s čtecím tokenem. Token je jen v localStorage tohoto prohlížeče.
// Odkaz se dá sdílet i s tokenem: https://…/#token=XYZ (fragment se na server
// neposílá, stránka si ho uloží a z adresy smaže).

const KEY = "canary.readToken";

export class AuthError extends Error {}
/** 429: server vyčerpal denní limit čtení (viz src/budget.ts). */
export class LimitError extends Error {}

export function captureTokenFromUrl() {
  const m = location.hash.match(/(?:^#|&)token=([^&]+)/);
  if (!m) return;
  setToken(decodeURIComponent(m[1]));
  const rest = location.hash.replace(/(?:^#|&)token=[^&]+/, "").replace(/^&/, "");
  history.replaceState(null, "", location.pathname + location.search + (rest ? `#${rest}` : ""));
}

export const getToken = () => localStorage.getItem(KEY);
export function setToken(t) {
  if (t) localStorage.setItem(KEY, t);
  else localStorage.removeItem(KEY);
}

export async function api(path, params = {}) {
  const url = new URL(path, location.origin);
  for (const [k, v] of Object.entries(params)) if (v != null) url.searchParams.set(k, v);
  const token = getToken();
  const res = await fetch(url, { headers: token ? { Authorization: `Bearer ${token}` } : {} });
  if (res.status === 401) throw new AuthError("unauthorized");
  if (res.status === 429) throw new LimitError("rate_limited");
  if (!res.ok) throw new Error(`${path}: HTTP ${res.status}`);
  return res;
}

export const getJson = async (path, params) => (await api(path, params)).json();

/** Stáhne soubor přes fetch (kvůli hlavičce s tokenem) a nabídne ho k uložení. */
export async function download(path, params) {
  const res = await api(path, params);
  const name = res.headers.get("Content-Disposition")?.match(/filename="([^"]+)"/)?.[1] ?? "export";
  const blob = await res.blob();
  const a = document.createElement("a");
  a.href = URL.createObjectURL(blob);
  a.download = name;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 5000);
  return { name, size: blob.size };
}
