# central-station (zobrazovací panel)

Firmware zobrazovacího panelu (Martin).

**Hardware:** LaskaKit ESPink v3.6 (ESP32-S3), e-paper 7,5" GDEM075F53 (800×480, černá/bílá/červená/žlutá), Li-Pol 4000 mAh.

**Úkol:** většinu času spí, periodicky se probudí, přes ESP-NOW si vyžádá data od čidlových uzlů, překreslí displej a znovu usne. Protokol viz `../common/let_proto.hpp` a PDF specifikace ve stejné složce.

## Struktura

| Složka | Obsah |
|---|---|
| `src/main.cpp` | Jeden běh `app_main()` = jeden cyklus (viz níže) |
| `components/epd_gdem075f5x/` | Ovladač displeje a grafika |
| `components/dashboard_ui/` | Dashboard: co se kreslí a kdy |
| `components/espnow_manager/` | Komunikace s uzly přes ESP-NOW, stav v NVS |

Cyklus (podle `src/main.cpp`): změřit baterii (při podpětí jen výzva k nabití a spánek) → ESP-NOW `sync()` a vypnout Wi-Fi → vykreslit dashboard → deep sleep na zbytek 10minutové periody.

## Build (PlatformIO)

```bash
cd firmware/central-station
pio run                 # build
pio run -t upload       # nahrát (ESPink přes USB-C)
pio device monitor      # sériový monitor
```

Framework je ESP-IDF (přes PlatformIO), board `esp32-s3-devkitc-1` (ESPink nemá vlastní definici). Sdílený protokol se includuje přes `src/CMakeLists.txt` (`../../common`). Flash je nastavená na 4 MB (`partitions.csv`, `sdkconfig.defaults`).

## Zapojení

Schéma zapojení viz `../../hardware/`.

---

## Stav a TODO (k 2026-11-28)

**Hotovo** (podle kódu v repu, na skutečném panelu s uzly zatím neověřeno): ovladač displeje, dashboard, `EspNowManager` (REQ/RESP/HIST, až 3 pokusy, stav uzlů v NVS), měření baterie s hysterezí a výzvou k nabití, deep sleep s kompenzací délky cyklu.

- [ ] **Baterie:** pin (GPIO9) a dělič (poměr 1,769) v `main.cpp` jsou označené jako neověřené. Ověřit podle schématu ESPinku a multimetrem.
- [ ] **MAC adresy:** v `let_proto.hpp` jsou zástupné (`24:6F:28:00:00:0X`). Doplnit skutečné z desek.
- [ ] **Názvy učeben:** `kRoomNames` v `main.cpp` je zástupné ("Učebna 1" až 3).
- [ ] **Čas:** nikde se nenastavuje (žádné SNTP), takže `time(nullptr)` vrací rok 1970 a "naposledy viděn" se nevypíše. Rozhodnuto: **hodiny drží RTC, synchronizace ze `server_unix` při každém nahrání** (varianta 2, viz "Čas panelu a čas slotů" a "Energetická bilance").
- [x] **Strategie překreslování:** displej se překresluje každý 3. cyklus (30 min, `kRedrawEveryCycles` v `main.cpp`) a dřív, když se v cyklu změní kategorie některé učebny (V POŘÁDKU / VYVĚTRAT / NAD LIMITEM, odpojeno, chyba čidla), jazyk nebo se poprvé nastaví hodiny. Zhoršení platí hned na prahu, zlepšení až 50 ppm pod ním (`kCo2HysteresisPpm`), aby displej neblikal kolem prahu. Trend změnu nevyvolá. Každé překreslení je plné, takže pravidlo "aspoň 1× za 24 h" je splněné. Co je na displeji, drží `s_shown` v RTC paměti.
- [x] **Jazyk displeje (cs/en):** nastavuje se na dashboardu, server ho posílá v odpovědi na ingest (`"lang"`), `CloudUploader` ho uloží do NVS (jen při změně) a `CloudUploader::language()` ho čte. Displej se v novém jazyce překreslí v cyklu po nahrání. Texty jsou v `dashboard_render.cpp` (`kStringsCs`, `kStringsEn`).
- [ ] **Po podpětí** se panel podle kódu budí dál každých 10 min, jen aby změřil baterii. Zvážit delší spánek.
- [ ] **ESP-NOW vůči druhému týmu:** kanál (`CHANNEL` = 1) a šifrování (`peerInfo.encrypt = false`) domluvit s druhým týmem.
- [ ] **Měření odběru** (společně s rolí "Napájení a měření"): proud celé desky ve spánku, energie jednoho překreslení a jednoho nahrání. Odhad je v kapitole "Energetická bilance".
- [ ] **Integrační test** se skutečnými uzly (k 2026-11-28 je `sensor-node` jen blink).
- [ ] Zkontrolovat zbývající zásobník hlavního tasku (`uxTaskGetStackHighWaterMark`), výchozí je 3584 B.
- [ ] **Cloud:** viz další kapitola.

---

## Cloud (Cloudflare): návrh

Bonus ze zadání (bod 8): ukládat data na cloud pro pozdější analýzu (bod 9). **Zatím jen návrh, žádný kód.**

> K 2026-11-28 nebyl v propojeném Cloudflare účtu žádný Worker, D1 databáze ani KV namespace a R2 nebylo zapnuté. Všechno je tedy potřeba vytvořit.

### Architektura

```
 uzly ──ESP-NOW──► panel ──HTTPS POST (JSON)──► Cloudflare Worker ──► D1 (SQLite)
                     ▲                                │
                     └──── odpověď: ok, server_unix, ack ◄┘          GET /v1/export (CSV) ──► analýza
```

### Rozhodnutí a důvody

| Otázka | Rozhodnutí | Proč |
|---|---|---|
| Kdo nahrává | **Panel** | Uzly mají ESP-NOW napevno na kanálu 1. Po připojení k Wi-Fi AP by radio muselo přejít na kanál AP a ESP-NOW by přestalo sedět. Panel po `espnow.end()` radio stejně nepoužívá. |
| Kdy | Po překreslení displeje, jen každých N cyklů | Čerstvost displeje se hodnotí, cloud je bonus. Wi-Fi se tak nepřekrývá s displejem (`dashboard.end()` předtím). |
| Co nahrávat | Hlavně **10min sloty historie** (`boot_id` + `seq` + CO₂) a stav panelu | Uzel drží 24 h, takže stačí nahrávat dávkově. Poslední měření je v historii za max. 10 min stejně. |
| Formát | JSON přes HTTPS POST | Worker ho zpracuje bez knihoven a jde ho ladit přes `curl`. Plná dávka (3 × 144 hodnot) je řádově 3 KB. |
| Uložení | D1 (SQLite) | Dotazy pro analýzu (doba nad 1000 a 1500 ppm, nárůst) jsou SQL. |
| Duplicity | Klíč `(team, node_id, boot_id, seq)` + `INSERT OR IGNORE` | Opakované odeslání téže dávky je bezpečné. |

### Kdy nahrávat

- Výchozí: každých `kUploadEveryCycles` = 36 cyklů (6 h), počítadlo v RTC paměti. Hodnota je odhad, ladit podle měření odběru.
- Horní mez: uzel drží jen 24 h, takže mezi dvěma úspěšnými nahráními nesmí uplynout 24 h. 6 h nechává prostor pro několik opakování.
- Po neúspěchu: další pokus za 2^selhání cyklů, nejvýš za 36 cyklů (počítadlo selhání v RTC). Nikdy víc než **jeden pokus za cyklus**.
- Nenahrávat při nízké baterii (práh doplnit, nad `kBatteryCriticalV`).
- Orientační energie jednoho nahrání: `E = I × t`. Odhad 6 s při průměrných ~120 mA (**neměřeno**) = asi 0,2 mAh (rozsah 0,1–0,42 mAh), tedy asi 0,8 mAh za den při 4 nahráních. Skutečnou hodnotu změřit.
- Nahrávat v každém cyklu se nevyplatí, viz "Energetická bilance".

### Čas panelu a čas slotů

Uzly ani panel nemají skutečný čas, takže ho dodává server:

1. Panel se zeptá uzlů, pošle data na server a v odpovědi dostane `server_unix` (spolu s `ack`).
2. Server bere nejnovější slot (`last_seq`, tedy `first_seq + počet − 1`) jako aktuální a starší sloty podepíše po 10 minutách dozadu:
   `ts(seq) = floor10(server_now) − (last_seq − seq) × 600`, kde `floor10` zaokrouhlí dolů na 10 minut (`:00`, `:10`, `:20` ...).
3. Panel nastaví systémový čas (`settimeofday`) a **stejným pravidlem** spočítá popisky osy grafu (např. `−6 h` a pod tím `7:20`). Server i panel tak vychází ze stejného času a stejné mřížky.
4. Mezi dvěma nahráními čas drží RTC (varianta 2): ESP-IDF jím udržuje systémový čas i přes deep sleep, takže stačí volat `time()`. Po každém úspěšném nahrání se čas znovu srovná podle `server_unix`.

Přesnost je nejvýš jeden slot (10 min): nejnovější uzavřený slot skončil před 0 až 10 minutami, ne přesně "teď". Pro analýzu po hodinách to nevadí. Specifikace v `common` nic nepřidává a nic se v ní měnit nemusí.

Co z toho plyne pro panel:
- Do prvního úspěšného nahrání panel čas nezná. **Proto nahrát hned v prvním cyklu po zapnutí** (RTC počítadla jsou po zapnutí nulová), ne až za 6 h.
- Popisky osy dávají smysl jen s platným časem. Bez něj (po zapnutí před prvním nahráním, při neúspěchu) nechat jen relativní osu ze zadání (`−24 h … teď`).
- RTC čas přežije deep sleep a reset, **ne však úplné odpojení napájení** (power-on reset). Proto první nahrání hned po zapnutí.
- Drift RTC: dokumentace ESP-IDF u interního RC oscilátoru uvádí řádově sekundy za den a závislost na teplotě. Za 6 h to bude nejvýš pár sekund. I kdyby byl drift 1 %, je to 3,6 min za 6 h, tedy méně než zrnitost slotů (10 min). Přesnost popisků proto určuje zrnitost slotů, ne hodiny.
- Volitelně `CONFIG_RTC_CLK_SRC_INT_8MD256` (stabilnější zdroj, +5 µA, tedy +0,12 mAh/den). Zatím není potřeba.
- Neověřeno: skutečný drift na desce (změřit) a jestli to s Wi-Fi/ESP-NOW nic nekazí.

### Energetická bilance (odhad, neměřeno)

Odhad pro 144 cyklů za den, využitelných ~3400 mAh z 4000 mAh (cutoff 3,4 V, ztráty), proud brán přímo z baterie. **Všechny vstupy kromě spánku čipu jsou odhad**, deska ESPink nemá v dokumentaci uvedený odběr ve spánku.

| Položka | Předpoklad | Na cyklus | Za den |
|---|---|---|---|
| Deep sleep celé desky | 50 µA (neověřeno, reálně 10 µA až 1 mA) | | 1,2 mAh |
| ESP-NOW sync | 1,5 s × 100 mA | 0,042 mAh | 6,0 mAh |
| Překreslení displeje | 20 s × 30 mA (ESP ~20 mA + panel ~10 mA) | 0,167 mAh | 24,0 mAh |
| Nahrání na server | 6 s × 120 mA | 0,2 mAh | viz níže |

Podklady: modul ESP32-S3 ve spánku 8,14 µA (čip až 7 µA), aktivní ~24 mA (dokumentace ESP-IDF); analogický 7,5" panel 8 mA (max 12 mA), 26,4 mW, 13–18 s na update (specifikace GDEW075C64, **ne** GDEM075F53, čtyřbarevný bude spíš náročnější). Proud Wi-Fi je z paměti, ne z datasheetu.

Tři varianty času:

| Varianta | Nahrání/den | Spotřeba | Výdrž | Poznámka |
|---|---|---|---|---|
| 1: relativní osa, bez hodin | 4 | ~32 mAh/den | ~105 dní | bez popisků času |
| **2: RTC hodiny + synchronizace při nahrání (zvoleno)** | 4 | ~32 mAh/den | ~105 dní | popisky ±10 min, čas ztracen jen při odpojení napájení |
| 3: nahrání každý cyklus | 144 | ~60 mAh/den | ~57 dní (37–75) | stejná přesnost popisků jako varianta 2 |

Závěry:
- Displej dělá ~77 % spotřeby. Největší páka je strategie překreslování: překreslit jen každý 3. cyklus (nebo při změně kategorie) dá u varianty 2 asi 16 mAh/den, tedy ~210 dní. Plné překreslení aspoň jednou za 24 h zůstává.
- Proud celé desky ve spánku je největší neznámá: při 0,5 mA místo 50 µA klesne výdrž varianty 2 na ~80 dní.
- Nahrání na výdrž varianty 2 skoro nemá vliv, na variantu 3 rozhodující.

### Struktury zpráv

Konstanty (cesty, klíče, limity, HTTP kódy) jsou v [`common/cloud_proto.hpp`](../common/cloud_proto.hpp), firmware je includuje. Tato kapitola vysvětluje význam a důvody.

#### `POST /v1/ingest`

Hlavičky: `Authorization: Bearer <INGEST_TOKEN>`, `Content-Type: application/json`.

```json
{
  "v": 1,
  "team": 1,
  "panel": {
    "fw": "0528e6a",
    "cycle": 4211,
    "battery_mv": 3920,
    "battery_pct": 78,
    "exch_ok": 1284,
    "exch_fail": 7,
    "reset_reason": "deepsleep"
  },
  "nodes": [
    {
      "node_id": 1,
      "boot_id": "A1B2C3D4",
      "rssi": -61,
      "err": 0,
      "last": { "co2": 1234, "t_x100": 2345, "rh_x100": 4567, "d15": 180, "age_s": 3 },
      "hist": { "first_seq": 501, "co2": [1180, 1210, 1254] }
    },
    { "node_id": 2, "online": false }
  ]
}
```

| Pole | Význam |
|---|---|
| `v` | verze formátu cloudu (zvýšit při změně), nezávislá na `LET_VERSION` |
| `team` | `LET_TEAM_ID`, aby se data týmů nemíchala |
| `panel.*` | stav panelu: `battery_*` z ADC, `exch_*` počítadla z RTC, `fw` = zkrácený git hash (nepovinné) |
| `nodes[].boot_id` | hex `RESP.boot_id`, 8 znaků |
| `nodes[].rssi` | `recv_data.RSSI` [dBm] |
| `nodes[].err` | `RESP.err_flags` |
| `nodes[].last` | poslední měření, jen když uzel odpověděl (`recv_data.valid`). Jednotky jako v protokolu (`t_x100`, `rh_x100`, `d15` = `co2_delta_15m`). |
| `nodes[].hist.first_seq` | `seq` první hodnoty v poli. Nejnovější je `first_seq + počet − 1` (`last_seq`). |
| `nodes[].hist.co2` | 10min průměry [ppm] za sebou, `0` = slot bez platného měření (stejně jako v protokolu). Jen sloty, které ještě nejsou potvrzené (viz `ack`). |
| `nodes[].online` | `false` = uzel neodpověděl, pak jsou ostatní pole uzlu vynechána |

Do dávky patří jen uzly, které mají historii potvrzenou (`history_valid`) a ještě neodeslaná data.

**Odpověď `200`:**

```json
{
  "ok": true,
  "server_unix": 1795872000,
  "ack": {
    "1": { "boot_id": "A1B2C3D4", "last_seq": 503 }
  },
  "inserted": 3,
  "duplicates": 0
}
```

Panel posune "odesláno do" **jen** pro uzly v `ack` a jen po `ok: true`. Hodnoty se ukládají do NVS (namespace `cloud`, klíče `n1_up` až `n3_up`: `boot_id` + `last_seq`). Při změně `boot_id` (restart uzlu) se odesílá znovu od začátku nové historie. Historii starého `boot_id`, kterou server ještě nepotvrdil, panel drží v NVS (`espnow_mgr`, `n<id>_prev`) a pošle ji při dalším nahrání jako `"prev"` místo `"hist"` daného uzlu. Po potvrzení ji smaže a aktuální historii pošle hned v příštím cyklu.

**Chyby:**

| Kód | Význam | Panel |
|---|---|---|
| 400 | špatný JSON nebo schéma | nezkoušet znovu, zalogovat |
| 401 | špatný token | nezkoušet znovu, zalogovat |
| 413 | moc velké | další pokus po uzlech zvlášť |
| 429, 5xx, timeout | dočasně | zopakovat v dalším cyklu podle pravidla výše |

#### `GET /v1/export?node=1&from=<unix>&to=<unix>&format=csv`

Pro analýzu (bod 9 zadání). Vrací `ts,node_id,boot_id,seq,co2`. Chráněný tokenem (stejný, nebo samostatný čtecí).

### Schéma D1 (návrh)

```sql
CREATE TABLE samples (
  team INTEGER NOT NULL, node_id INTEGER NOT NULL, boot_id TEXT NOT NULL,
  seq INTEGER NOT NULL, ts INTEGER NOT NULL,
  co2 INTEGER,                         -- NULL = slot bez měření
  PRIMARY KEY (team, node_id, boot_id, seq)
) WITHOUT ROWID;
CREATE INDEX samples_ts ON samples (team, node_id, ts);
CREATE TABLE panel_status (
  id INTEGER PRIMARY KEY AUTOINCREMENT, received INTEGER NOT NULL, team INTEGER NOT NULL,
  battery_mv INTEGER, battery_pct INTEGER, exch_ok INTEGER, exch_fail INTEGER,
  cycle INTEGER, fw TEXT, reset_reason TEXT
);
CREATE TABLE node_status (
  id INTEGER PRIMARY KEY AUTOINCREMENT, received INTEGER NOT NULL, team INTEGER NOT NULL,
  node_id INTEGER NOT NULL, boot_id TEXT, online INTEGER NOT NULL,
  rssi INTEGER, err INTEGER, co2 INTEGER, t_x100 INTEGER, rh_x100 INTEGER, d15 INTEGER, age_s INTEGER
);
```

Čas `ts` ve `samples` se dopočítá při vkládání podle pravidla v kapitole o čase. Po restartu uzlu (nové `boot_id`) začíná nová řada. Kdy proběhl, je poznat podle mezery v časech.

### Plán pro firmware panelu

Nová komponenta `components/cloud_uploader/` (podobné rozhraní jako `EspNowManager`: `begin()` / nahrání / `end()`):

1. Sestavit JSON do statického bufferu (asi 4 KB) bez alokací na haldě.
2. Připojit Wi-Fi STA (jiné rádio než ESP-NOW, `EspNowManager::end()` Wi-Fi zrušil a `esp_netif_init` i event loop nechal). `esp_netif_create_default_wifi_sta()` zatím nikdo nevolá.
3. `esp_http_client` s certifikátovým balíčkem (`CONFIG_MBEDTLS_CERTIFICATE_BUNDLE`), timeouty: připojení do Wi-Fi 10 s, požadavek 10 s.
4. Zpracovat odpověď, uložit `ack` do NVS, nastavit čas ze `server_unix`.
5. Zavolat `end()` a jít spát.

Zapojení do `main.cpp`: po `dashboard.refresh()` a `dashboard.end()` (napájení displeje vypnuté), jen když je nahrání na řadě a baterie je v pořádku.

**Tajemství a Wi-Fi:** SSID, heslo a token **nikdy do gitu**. Repo je veřejné. Navrhuji `secrets.hpp` (v `.gitignore`) a `secrets.example.hpp` s prázdnými hodnotami v repu. V učebnách je speciální IoT síť. Ověřit: typ zabezpečení (jednoduché heslo je v pořádku, WPA2-Enterprise by bylo potřeba řešit zvlášť), zda je potřeba registrovat MAC adresu panelu, a hlavně zda z ní jde ven na port 443 (TLS) k `*.workers.dev`.

### Worker a nasazení (mimo tuto složku)

Složka [`firmware/server-dashboard/`](../server-dashboard/) (TypeScript Worker, `wrangler.toml`, `schema.sql`, dashboard). Token jako Worker secret `INGEST_TOKEN`. Worker validuje schéma, počítá časy slotů, dělá `INSERT OR IGNORE` a vrací `ack`.

### TODO (cloud)

- [ ] Nahrát hned v prvním cyklu po zapnutí (kvůli času) a v dashboardu doplnit popisky osy (`−6 h` + čas), když je čas platný. Mezi nahráními čas drží RTC.
- [ ] IoT síť v učebnách: zabezpečení, registrace MAC, přístup ven na 443.
- [ ] Vytvořit D1 databázi a Worker, nasadit schéma.
- [ ] Napsat `/v1/ingest`, `/v1/export` a otestovat přes `curl` se syntetickými daty (bez hardwaru).
- [ ] `cloud_uploader` + `secrets.example.hpp` + zapojení do `main.cpp`.
- [ ] Změřit drift RTC za 6 h na desce (čas přes deep sleep přežije podle dokumentace) a ověřit, jestli je `dashboard.end()` bezpečné volat dvakrát.
- [ ] Změřit odběr nahrání, spánku celé desky a překreslení, upravit `kUploadEveryCycles` a energetickou bilanci.
- [ ] Změřit paměť (halda) při TLS spojení.
- [ ] Doplnit do dokumentace pro hodnocení (změřená energetická bilance místo odhadu, popis protokolu cloudu).
