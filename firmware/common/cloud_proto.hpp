/*
 * canary-in-the-classroom: formát zpráv mezi panelem (central-station)
 * a serverem (server-dashboard, Cloudflare Worker), verze 1.
 *
 * Jediný zdroj pravdy pro HTTP rozhraní: cesty, hlavičky, názvy klíčů JSON,
 * limity a kódy odpovědí. Firmware panelu ho includuje (cloud_payload,
 * cloud_uploader), server ho zrcadlí v TypeScriptu (viz README
 * server-dashboard). Měňte ho jen přes pull request a vždy na obou stranách.
 * Při nekompatibilní změně zvyšte CLOUD_FORMAT_VERSION.
 *
 * Verze je nezávislá na LET_VERSION (protokol ESP-NOW v let_proto.hpp).
 *
 * POST CLOUD_PATH_INGEST, hlavičky:
 *   Authorization: Bearer <token>
 *   Content-Type:  application/json
 *
 * Požadavek (pole v [] jsou nepovinná):
 *   {
 *     "v": CLOUD_FORMAT_VERSION,
 *     "team": LET_TEAM_ID,
 *     "panel": { ["fw": "0528e6a",] "cycle": 4211, ["battery_mv": 3920,]
 *                ["battery_pct": 78,] "exch_ok": 1284, "exch_fail": 7,
 *                ["reset_reason": "deepsleep"] },
 *     "nodes": [
 *       { "node_id": 1, "boot_id": "A1B2C3D4", "rssi": -61, "err": 0,
 *         ["uptime_s": 86400,] ["reset_reason": "panic",]
 *         "last": { "co2": 1234, "t_x100": 2345, "rh_x100": 4567,
 *                   "d15": 180, "age_s": 3 },
 *         ["hist": { "first_seq": 501, "co2": [1180, 1210, 1254] }] },
 *       { "node_id": 2, "online": false,
 *         ["prev": { "boot_id": "9F00AA12", "first_seq": 37, ["age_s": 1800,]
 *                    "co2": [810, 820] }] }
 *     ]
 *   }
 *
 *   - "online": false = uzel neodpověděl, ostatní pole uzlu chybí.
 *     U uzlu, který odpověděl, "online" chybí.
 *   - "boot_id" je RESP.boot_id jako přesně CLOUD_BOOT_ID_HEX_LEN hex znaků.
 *   - "err" = RESP.err_flags (LET_E_* / LET_I_*).
 *   - "uptime_s" = RESP.uptime_s (sekundy od startu uzlu, tj. od začátku
 *     běhu boot_id). Server z něj dopočítá čas startu: received - uptime_s.
 *     Chybí u starších panelů.
 *   - "reset_reason" (u uzlu) = RESP.reset_reason jako text, stejné názvy
 *     jako u panelu (CLOUD_RST_*). Chybí, když ho uzel neposlal (0).
 *   - "last" má jednotky jako RESP (t_x100, rh_x100), "d15" = co2_delta_15m.
 *   - "hist.co2" jsou 10min průměry za sebou od "first_seq", nejstarší první,
 *     0 = slot bez platného měření. Nejvýš CLOUD_HIST_MAX hodnot.
 *     Nejnovější slot (first_seq + počet - 1) je "teď" pro výpočet času slotu:
 *       ts(seq) = floor(server_now / CLOUD_SLOT_S) * CLOUD_SLOT_S
 *                 - (last_seq - seq) * CLOUD_SLOT_S
 *   - "prev" = historie PŘEDCHOZÍHO běhu uzlu (jiné boot_id), kterou server
 *     ještě nepotvrdil. Panel ji pošle po restartu uzlu, aby se neztratily
 *     sloty, které stáhl, ale nestihl nahrát. Smí být i u "online": false,
 *     ve stejném uzlu ale nesmí být zároveň "hist" (server vrátí 400).
 *     "age_s" = před kolika sekundami panel naposledy viděl nejnovější slot
 *     "prev" (chybí = neví, např. bez hodin). Čas slotů "prev": navazuje na
 *     už uložené sloty stejného boot_id; když žádné nejsou, jako u "hist",
 *     jen s "teď" posunutým o "age_s". "ack" uzlu pak potvrzuje "prev"
 *     (má boot_id z "prev").
 *   - Řetězce ("fw", "reset_reason" panelu i uzlu) jen [A-Za-z0-9 ._+-],
 *     nejvýš CLOUD_STR_MAX_LEN znaků.
 *   - Neznámé klíče server ignoruje.
 *
 * Odpověď 200:
 *   { "ok": true, "server_unix": 1795872000,
 *     "ack": { "1": { "boot_id": "A1B2C3D4", "last_seq": 503 } },
 *     "inserted": 3, "duplicates": 0, ["lang": "en"] }
 *
 *   - "ack" je klíčovaný node_id jako řetězcem. Uzel v něm je jen tehdy,
 *     když server jeho historii z tohoto požadavku uložil (nebo ji už měl).
 *   - Panel posune "odesláno do" jen po "ok": true a jen u uzlů v "ack".
 *   - "lang" (CLOUD_LANG_*) = jazyk panelu nastavený na dashboardu. Server
 *     ho posílá v každé úspěšné odpovědi, pokud je nastavený (bez nastavení
 *     chybí a panel zůstane u svého, výchozí CLOUD_LANG_CS). Posílá se
 *     pokaždé, aby se panel sám dorovnal, když se odpověď ztratí nebo panel
 *     přijde o NVS. Panel ho uloží do NVS (jen když se liší) a při změně
 *     v dalším cyklu překreslí displej. Neznámou hodnotu ignoruje.
 *
 * Odpověď s chybou (kód podle CLOUD_HTTP_*):
 *   { "ok": false, "error": CLOUD_ERR_* }
 *
 * GET CLOUD_PATH_EXPORT?node=1&from=<unix>&to=<unix>&format=csv
 *   CSV se sloupci ts,node_id,boot_id,seq,co2. Stejná autorizace.
 */
#pragma once
#include "let_proto.hpp"

#define CLOUD_FORMAT_VERSION 1

// ------------------------------------------------------------------ HTTP

#define CLOUD_PATH_INGEST   "/v1/ingest"
#define CLOUD_PATH_EXPORT   "/v1/export"
#define CLOUD_AUTH_HEADER   "Authorization"
#define CLOUD_AUTH_PREFIX   "Bearer "
#define CLOUD_CONTENT_TYPE  "application/json"

#define CLOUD_HTTP_OK            200  // přijato, tělo s "ok"
#define CLOUD_HTTP_BAD_REQUEST   400  // špatný JSON, schéma nebo verze: neopakovat
#define CLOUD_HTTP_UNAUTHORIZED  401  // chybí nebo nesedí token: neopakovat
#define CLOUD_HTTP_FORBIDDEN     403  // token nesmí zapisovat za tento tým: neopakovat
#define CLOUD_HTTP_TOO_LARGE     413  // tělo > CLOUD_MAX_BODY_BYTES: poslat uzly po jednom
#define CLOUD_HTTP_TOO_MANY      429  // dočasně, opakovat později (stejně jako 5xx)

// ---------------------------------------------------------------- limity

#define CLOUD_MAX_NODES       3               // node_id 1 až CLOUD_MAX_NODES
#define CLOUD_HIST_MAX        LET_HIST_SLOTS  // nejvíc slotů historie za uzel v jednom požadavku
#define CLOUD_SLOT_S          600             // délka slotu historie [s]
#define CLOUD_BOOT_ID_HEX_LEN 8               // "boot_id" jako hex řetězec
#define CLOUD_STR_MAX_LEN     32              // "fw", "reset_reason"
#define CLOUD_MAX_BODY_BYTES  8192            // větší tělo server odmítne s 413

// ---------------------------------------------- klíče JSON: požadavek

#define CLOUD_K_V            "v"
#define CLOUD_K_TEAM         "team"
#define CLOUD_K_PANEL        "panel"
#define CLOUD_K_FW           "fw"
#define CLOUD_K_CYCLE        "cycle"
#define CLOUD_K_BATTERY_MV   "battery_mv"
#define CLOUD_K_BATTERY_PCT  "battery_pct"
#define CLOUD_K_EXCH_OK      "exch_ok"
#define CLOUD_K_EXCH_FAIL    "exch_fail"
#define CLOUD_K_RESET_REASON "reset_reason"
#define CLOUD_K_NODES        "nodes"
#define CLOUD_K_NODE_ID      "node_id"
#define CLOUD_K_ONLINE       "online"
#define CLOUD_K_BOOT_ID      "boot_id"
#define CLOUD_K_RSSI         "rssi"
#define CLOUD_K_ERR          "err"
#define CLOUD_K_LAST         "last"
#define CLOUD_K_CO2          "co2"            // v "last" číslo, v "hist" pole
#define CLOUD_K_T_X100       "t_x100"
#define CLOUD_K_RH_X100      "rh_x100"
#define CLOUD_K_D15          "d15"
#define CLOUD_K_AGE_S        "age_s"
#define CLOUD_K_HIST         "hist"
#define CLOUD_K_FIRST_SEQ    "first_seq"
#define CLOUD_K_PREV         "prev"           // historie předchozího boot_id (viz výše), nepovinné
#define CLOUD_K_UPTIME_S     "uptime_s"       // u uzlu: RESP.uptime_s, nepovinné
// CLOUD_K_RESET_REASON se používá i u uzlu (RESP.reset_reason), nepovinné

// ----------------------------------------------- klíče JSON: odpověď

#define CLOUD_K_OK           "ok"
#define CLOUD_K_SERVER_UNIX  "server_unix"
#define CLOUD_K_ACK          "ack"
#define CLOUD_K_LAST_SEQ     "last_seq"       // v "ack" spolu s CLOUD_K_BOOT_ID
#define CLOUD_K_LANG         "lang"           // jazyk panelu (CLOUD_LANG_*), nepovinné
#define CLOUD_K_INSERTED     "inserted"
#define CLOUD_K_DUPLICATES   "duplicates"
#define CLOUD_K_ERROR        "error"

// ------------------------------------------------ hodnoty CLOUD_K_LANG

#define CLOUD_LANG_CS "cs"  // čeština (výchozí)
#define CLOUD_LANG_EN "en"  // angličtina

// ------------------------------------------ hodnoty CLOUD_K_RESET_REASON
// Stejné pro panel (esp_reset_reason()) i uzly (RESP.reset_reason, LET_RST_*).
// Server neznámé hodnoty přijme (jen ověří povolené znaky).

#define CLOUD_RST_POWERON    "poweron"
#define CLOUD_RST_EXTERNAL   "external"
#define CLOUD_RST_SOFTWARE   "software"
#define CLOUD_RST_PANIC      "panic"
#define CLOUD_RST_INT_WDT    "int_wdt"
#define CLOUD_RST_TASK_WDT   "task_wdt"
#define CLOUD_RST_WDT        "wdt"
#define CLOUD_RST_DEEPSLEEP  "deepsleep"
#define CLOUD_RST_BROWNOUT   "brownout"
#define CLOUD_RST_SDIO       "sdio"
#define CLOUD_RST_USB        "usb"
#define CLOUD_RST_JTAG       "jtag"
#define CLOUD_RST_EFUSE      "efuse"
#define CLOUD_RST_PWR_GLITCH "pwr_glitch"
#define CLOUD_RST_CPU_LOCKUP "cpu_lockup"
#define CLOUD_RST_OTHER      "other"

// --------------------------------------------- hodnoty CLOUD_K_ERROR

#define CLOUD_ERR_BAD_JSON     "bad_json"      // 400: tělo není JSON objekt
#define CLOUD_ERR_BAD_SCHEMA   "bad_schema"    // 400: chybí pole, špatný typ nebo rozsah
#define CLOUD_ERR_BAD_VERSION  "bad_version"   // 400: "v" server nezná
#define CLOUD_ERR_UNAUTHORIZED "unauthorized"  // 401
#define CLOUD_ERR_FORBIDDEN    "forbidden"     // 403
#define CLOUD_ERR_TOO_LARGE    "too_large"     // 413
#define CLOUD_ERR_RATE_LIMITED "rate_limited"  // 429
#define CLOUD_ERR_INTERNAL     "internal"      // 5xx
