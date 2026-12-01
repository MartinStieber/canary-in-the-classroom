// Dialog Nastavení: jazyk dashboardu (jen tento prohlížeč, hned) a jazyk
// e-ink panelu (PUT /v1/settings, panel ho převezme při příští synchronizaci).

import { LANGS, LANG_NATIVE, getLang, setLang, t } from "./i18n.js";
import { $, HOUR, fmtDateTime, h } from "./util.js";

// Token jen v sessionStorage (do zavření karty), aby na sdíleném počítači nezůstal.
// Starší verze ho ukládala natrvalo do localStorage: odtud ho smazat.
const ADMIN_KEY = "canary.adminToken";
localStorage.removeItem(ADMIN_KEY);

let summary = null;
let selected = null; // jazyk panelu vybraný v dialogu (ještě neuložený)
let onSaved = () => {};

/** Nastavený jazyk panelu, null = nenastaveno (panel kreslí česky). */
const state = () => summary?.settings?.panel_lang ?? null;
const DEFAULT_PANEL_LANG = "cs";
const now = () => summary?.server_unix ?? Math.floor(Date.now() / 1000);

export function initSettings(opts = {}) {
  onSaved = opts.onSaved ?? onSaved;
  const dlg = $("#settings");

  $("#settings-toggle").addEventListener("click", () => {
    selected = state()?.lang ?? DEFAULT_PANEL_LANG;
    $("#panel-lang-msg").textContent = "";
    $("#admin-token").value = sessionStorage.getItem(ADMIN_KEY) ?? "";
    render();
    dlg.showModal();
  });
  $("#settings-close").addEventListener("click", () => dlg.close());
  // Klik na pozadí (mimo obsah dialogu) zavře.
  dlg.addEventListener("click", (e) => { if (e.target === dlg) dlg.close(); });

  $("#settings-form").addEventListener("submit", (e) => {
    e.preventDefault();
    save();
  });
  addEventListener("canary:lang", render);
  render();
}

/** Volá main.js po každém načtení /v1/summary. */
export function renderSettings(s) {
  summary = s;
  // Otevřený dialog: rozpracovaný výběr nepřepisovat.
  if (!$("#settings").open) selected = state()?.lang ?? DEFAULT_PANEL_LANG;
  render();
}

function seg(el, value, onPick) {
  el.replaceChildren(...LANGS.map((l) =>
    h("button", {
      type: "button", role: "radio", lang: l, "aria-checked": l === value, class: l === value ? "active" : null,
      onclick: () => onPick(l),
    }, LANG_NATIVE[l]),
  ));
}

function statusText(st) {
  if (!summary) return "";
  if (!st) return t("set.default");
  if (st.status === "sent") return t("set.sent", { when: fmtDateTime(st.sent_at, now()) });
  // Odhad dalšího nahrání: poslední nahrání + perioda (když ještě nenastalo).
  const up = summary.panel?.received;
  const next = up ? up + (summary.upload_interval_s || 6 * HOUR) : null;
  const eta = next && next > now() ? t("set.pendingEta", { when: fmtDateTime(next, now()) }) : "";
  return t("set.pending", { lang: t(`lang.${st.lang}`), eta });
}

/** Krátký stav pro fakt "Jazyk panelu" v sekci Systém. */
export function panelLangFact(s) {
  const st = s?.settings?.panel_lang ?? null;
  const when = (ts) => fmtDateTime(ts, s?.server_unix ?? Date.now() / 1000);
  if (!st) return { value: t(`lang.${DEFAULT_PANEL_LANG}`), sub: t("set.defaultShort") };
  return {
    value: t(`lang.${st.lang}`),
    sub: st.status === "sent" ? t("set.sentShort", { when: when(st.sent_at) }) : t("set.pendingShort"),
  };
}

function render() {
  const st = state();
  const waiting = st?.status === "pending";

  // Tečka na ikoně: změna jazyka panelu ještě nebyla odeslána.
  const btn = $("#settings-toggle");
  if (waiting) btn.dataset.pending = "";
  else delete btn.dataset.pending;

  seg($("#dash-lang-seg"), getLang(), (l) => setLang(l));
  seg($("#panel-lang-seg"), selected, (l) => {
    selected = l;
    $("#panel-lang-msg").textContent = "";
    render();
  });

  const hours = (summary?.upload_interval_s || 6 * HOUR) / HOUR;
  $("#panel-lang-note").textContent = t("set.panelLangNote", { h: hours });
  const status = $("#panel-lang-status");
  status.textContent = statusText(st);
  status.dataset.state = st?.status ?? "";

  // Uložit jde jen změna oproti tomu, co je na serveru nastavené
  // (bez nastavení jde uložit i čeština, ať je výslovně nastavená).
  $("#panel-lang-save").disabled = !summary || !selected || (st != null && selected === st.lang);
}

async function save() {
  const msg = $("#panel-lang-msg");
  const token = $("#admin-token").value.trim();
  if (!token) return void (msg.textContent = t("set.needToken"));

  msg.textContent = t("set.saving");
  $("#panel-lang-save").disabled = true;
  try {
    const res = await fetch("/v1/settings", {
      method: "PUT",
      headers: { Authorization: `Bearer ${token}`, "Content-Type": "application/json" },
      body: JSON.stringify({ panel_lang: selected }),
    });
    if (res.status === 401) {
      msg.textContent = t("set.badToken");
      return;
    }
    if (!res.ok) throw new Error(`HTTP ${res.status}`);
    const body = await res.json();
    sessionStorage.setItem(ADMIN_KEY, token);
    msg.textContent = t("set.saved");
    onSaved({ ...summary?.settings, panel_lang: body.panel_lang });
  } catch (e) {
    console.error(e);
    msg.textContent = t("set.failed");
  } finally {
    render();
  }
}
