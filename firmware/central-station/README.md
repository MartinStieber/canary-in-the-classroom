# central-station (zobrazovací panel)

Firmware zobrazovacího panelu (Martin).

**Hardware:** LaskaKit ESPink v3.6 (ESP32-S3), e-paper 7,5" GDEM075F53 (800×480, černá/bílá/červená/žlutá), Li-Pol 4000 mAh.

**Úkol:** většinu času spí, každých 10 min se probudí, přes ESP-NOW si vyžádá data od čidlových uzlů, když je potřeba překreslí displej, jednou za čas nahraje data na server a znovu usne. Protokol viz `../common/let_proto.hpp` (ESP-NOW) a `../common/cloud_proto.hpp` (HTTP), PDF specifikace je v `../common/`.

## Struktura

| Složka | Obsah |
|---|---|
| `src/main.cpp` | Jeden běh `app_main()` = jeden cyklus (viz níže) |
| `components/epd_gdem075f5x/` | Ovladač displeje a grafika |
| `components/dashboard_ui/` | Dashboard: co se kreslí a kdy |
| `components/espnow_manager/` | Komunikace s uzly přes ESP-NOW (stav v NVS), nahrávání na server (`CloudUploader`), hodiny panelu |

## Jak funguje jeden cyklus

Panel se budí každých **10 min** (`kCyclePeriodUs`, jeden slot historie uzlu). Každé probuzení = jeden běh `app_main()` od začátku, co má přežít spánek, je v RTC paměti (`RTC_DATA_ATTR`) nebo v NVS.

1. **Baterie** (ADC na GPIO9, před zapnutím Wi-Fi a displeje). Pod 3,40 V se jednou nakreslí výzva k nabití a panel jde hned spát, bez ESP-NOW a bez nahrávání. Zpět na dashboard až nad 3,60 V (hystereze).
2. **ESP-NOW `sync()`** se všemi třemi uzly (aktuální měření + chybějící sloty historie), pak se Wi-Fi hned vypne. Děje se **v každém cyklu**.
3. **Dashboard:** data se přepíšou do `dashboard.data`. Měření s chybovým příznakem (`LET_E_*` včetně `LET_E_STALE`) nebo starší než 120 s se zobrazí jako „chyba čidla“, neodpovídající uzel jako „odpojeno“.
4. **Překreslit, nebo ne** (`redrawReason()`). Překresluje se, když:
   - na displeji ještě není dashboard (po zapnutí, po výzvě k nabití, po chybě displeje),
   - se změnil jazyk (přišel ze serveru),
   - se poprvé nastavily hodiny (nebo zmizely),
   - se změnila **kategorie** některé učebny (V POŘÁDKU / VYVĚTRAT / NAD LIMITEM / odpojeno / chyba čidla). Zhoršení platí hned na prahu (1000, 1500 ppm), zlepšení až o 50 ppm níž (950, 1450 ppm), aby displej neblikal kolem prahu. Trend ani samotná hodnota CO₂ překreslení nevyvolá,
   - od posledního překreslení uběhly **3 cykly (30 min)** (`kRedrawEveryCycles`).
   
   Jinak displej zůstane, jak je (e-paper obraz drží bez napájení). Každé překreslení je plné (12 až 20 s, bez ghostingu).
5. **Nahrání na server**, když je na řadě (`UploadSchedule`): běžně každých 36 cyklů (6 h), jen při baterii aspoň 3,60 V. Dřív jen po resetu, po chybě, po restartu uzlu (hned v cyklu, kdy ho panel zjistil) a po 413, úplný seznam v [Kdy nahrávat](#kdy-nahrávat). Wi-Fi se zapíná až po vypnutí displeje. Výjimka: dokud panel nemá platné hodiny (po zapnutí), nahrává **před** překreslením, aby čas ze serveru ukázal už v tomto cyklu.
6. **Deep sleep** na zbytek 10minutové periody (délka cyklu se odečte, nejméně 30 s).

Co z toho plyne:
- Data na displeji jsou nejvýš ~30 min stará (pravidelné překreslení každý 3. cyklus).
- Změna kategorie se projeví nejpozději v následujícím probuzení, tedy **do 10 min**, ne okamžitě. Mezi probuzeními panel nic neměří ani nepřijímá.
- Jazyk změněný na webu se k panelu dostane až při dalším nahrání (do 6 h) a na displeji je v cyklu po něm (+10 min).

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

## Stav a TODO (k 2026-12-11)

**Hotovo** (ověřeno v reálném nasazení 4.–10. 12. 2026 se třemi uzly v SE3.142, SE3.146 a SE3.147): ovladač displeje, dashboard (cs/en), `EspNowManager` (REQ/RESP/HIST, až 3 pokusy, stav uzlů v NVS, historie předchozího běhu uzlu po jeho restartu), měření baterie s hysterezí, výzvou k nabití a zálohou bez kalibrace ADC, deep sleep s kompenzací délky cyklu, překreslování po 30 min nebo při změně, `CloudUploader` (Wi-Fi + HTTPS, `ack` v NVS, opakování po chybě), hodiny z `server_unix`.

- [x] **Baterie, pin a dělič:** GPIO9 a poměr 1,769 ověřené podle schématu ESPink v3.6 (R20 1 M / R21 1,3 M). Zbývá kontrola multimetrem na skutečné desce.
- [x] **MAC adresy:** skutečné MAC desek jsou v `let_proto.hpp` (tabulka v [README `common`](../common/README.md#mac-adresy)).
- [x] **Názvy učeben:** `kRoomNames` v `main.cpp` (SE3.142, SE3.146, SE3.147), stejné jsou v `ROOM_NAMES` na serveru.
- [x] **Restart uzlu:** historie předchozího běhu se nahraje hned v cyklu, kdy panel restart zjistil; čekající starší historii další restart nepřepíše. Důvod restartu uzlu (`RESP.reset_reason`) a jeho `uptime_s` jdou na server, dashboard je ukazuje v okně Diagnostika.
- [x] **Čas:** hodiny drží RTC, srovnají se ze `server_unix` po každém úspěšném nahrání (varianta 2, `panel_clock`). Po zapnutí se nahrává hned v 1. cyklu, ještě před překreslením.
- [x] **Strategie překreslování:** každý 3. cyklus (30 min) nebo dřív při změně kategorie, jazyka nebo hodin, viz [Jak funguje jeden cyklus](#jak-funguje-jeden-cyklus). Každé překreslení je plné, takže pravidlo "aspoň 1× za 24 h" je splněné. Co je na displeji, drží `s_shown` v RTC paměti.
- [x] **Jazyk displeje (cs/en):** nastavuje se na webovém dashboardu, server ho posílá v odpovědi na ingest (`"lang"`), `CloudUploader` ho uloží do NVS (jen při změně) a `CloudUploader::language()` ho čte. Texty jsou v `dashboard_render.cpp` (`kStringsCs`, `kStringsEn`).
- [x] **Zastaralé měření:** `LET_E_STALE` nebo `age_s` > 120 s = "chyba čidla" (stejně jako webový dashboard). Neúplná historie se zarovná k "teď" a chybějící sloty jsou v grafu mezera.
- [ ] **Po podpětí** se panel podle kódu budí dál každých 10 min, jen aby změřil baterii. Zvážit delší spánek (DECISIONS bod 6).
- [x] **ESP-NOW vůči druhému týmu:** kanál 1 (`CHANNEL`) koordinovaný s druhým týmem, bez šifrování (`peerInfo.encrypt = false`), filtrování podle `team_id` a MAC.
- [ ] **Měření odběru** (společně s rolí "Napájení a měření"): spánek (≈ 25 µA) a cyklus s překreslením (≈ 0,31 mAh) změřeny 2026-12-02, zbývá cyklus jen se syncem a samotné nahrání. Viz kapitola "Energetická bilance".
- [x] **Integrace se skutečnými uzly:** panel komunikoval se všemi třemi uzly (`sensor-node`) a nahrával na server během nasazení 4.–10. 12. 2026 (pokrytí daty 99 / 84 / 93 %). Jednotlivé scénáře z [README `common`](../common/README.md#co-ověřit-při-prvním-propojení) a [restart uzlu s frontou `prev`](../c3-dummy-node/README.md#test-restartu-uzlu) ručně zvlášť neověřeny.
- [ ] **Uzel 2 (SE3.146) se často restartuje:** během nasazení 58 restartů (pokrytí dat 84 %), po každém se sám znovu připojil. Příčina je vidět v okně Diagnostika (`reset_reason`); doporučeno prověřit USB adaptér a kabeláž.
- [ ] Zkontrolovat zbývající zásobník hlavního tasku (`uxTaskGetStackHighWaterMark`), výchozí je 3584 B.
- [ ] **Cloud:** viz [TODO (cloud)](#todo-cloud).

---

## Cloud (Cloudflare)

Bonus ze zadání (bod 8): ukládat data na cloud pro pozdější analýzu (bod 9). Kapitola vznikla jako návrh (2026-11-28) a **je implementovaná**: panel v `components/espnow_manager/` (`CloudUploader`, `UploadSchedule`, `panel_clock`, podrobnosti v jeho [README](components/espnow_manager/README.md#nahrávání-na-server)), server ve [`server-dashboard`](../server-dashboard/). Ověřeno během nasazení 4.–10. 12. 2026 (analýza vychází z exportu serveru).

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
| Formát | JSON přes HTTPS POST | Worker ho zpracuje bez knihoven a jde ho ladit přes `curl`. Plná dávka (3 × 144 hodnot) je kolem 3,5 kB. |
| Uložení | D1 (SQLite) | Dotazy pro analýzu (doba nad 1000 a 1500 ppm, nárůst) jsou SQL. |
| Duplicity | Klíč `(team, node_id, boot_id, seq)` + `INSERT OR IGNORE` | Opakované odeslání téže dávky je bezpečné. |

### Kdy nahrávat

- Výchozí: každých `kUploadEveryCycles` = 36 cyklů (6 h), počítadlo v RTC paměti. Hodnota je odhad, ladit podle měření odběru.
- Horní mez: uzel drží jen 24 h, takže mezi dvěma úspěšnými nahráními nesmí uplynout 24 h. 6 h nechává prostor pro několik opakování.
- Nikdy víc než **jeden pokus za cyklus** (10 min).
- Nenahrávat při nízké baterii: pod `kUploadMinBatteryV` = 3,60 V se nahrání odloží (neznámé napětí nahrání neblokuje). Pod 3,40 V (výzva k nabití) panel jen spí a odpočet stojí, dokud se baterie nenabije nad 3,60 V.
- Výpadek uzlu ani změna hodnot nahrání **nespustí**. Neodpovídající uzel se pošle jako `"online": false` až v nejbližším nahrání podle plánu.

Dřív než za 36 cyklů se nahrává **jen** v těchto případech (všechny jsou vidět v `panel_status` na serveru: `cycle`, `reset_reason`):

| Kdy | Další nahrání | Proč |
|---|---|---|
| Po jakémkoli resetu kromě probuzení z deep sleep (zapnutí, nahrání firmwaru, pád, watchdog, brownout) | hned v 1. cyklu | `UploadSchedule` je v RTC paměti a reset ji vynuluje. Panel navíc potřebuje čas ze serveru. |
| Nahrání se nepovedlo (Wi-Fi, síť, timeout, 429, 5xx) | za 2, 4, 8, 16, 32 cyklů, nejvýš za 36 | `Retry`, počítadlo selhání v RTC |
| Panel zjistil restart uzlu a měl historii jeho předchozího běhu (`recv_data::restarted`) | **v tomto cyklu** | historie starého běhu je už jen v NVS panelu (`"prev"`, fronta až 2 na uzel). Kdyby čekala ≤ 6 h, další restarty uzlu by frontu zaplnily a nejnovější historie by se zahodila. Neplatí po chybách sítě (běží pauza 2, 4, 8 … cyklů), `UploadSchedule::expedite()` v `main.cpp`. |
| Za uzel se posílala historie jeho předchozího běhu (`"prev"`, po restartu uzlu) místo aktuální, nebo ve frontě čeká další předchozí běh | v příštím cyklu | jedna historie za nahrání; zbytek fronty a aktuální historie čekají (`morePending()`, `main.cpp`) |
| Dávka se nevešla (413 nebo buffer) | v příštích cyklech po jednom uzlu (1, 2, 3), pak zase za 36 | `TooLarge` → `splitNode` |

Typicky tedy po restartu uzlu přijdou na server dvě nahrání 10 min po sobě: v cyklu, kdy ho panel zjistil (stará historie jako `"prev"`), a v dalším (aktuální historie). Při dvou restartech bez nahrání mezi nimi (fronta `[A, B]`) jsou to tři nahrání: `A`, `B`, aktuální. Historie by se ztratila až při třetím restartu dřív, než se fronta stihne nahrát (tři restarty v jednom nebo dvou 10min cyklech, nebo když nahrání delší dobu selhává). Pak čekající starší historie zůstanou a zahodí se ta nejnovější.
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

### Energetická bilance

#### Naměřeno (2026-12-02)

Laboratorní zdroj, shunt na low-side, osciloskop Tektronix TDS1001. Záporná svorka zdroje uzemněná, jinak svodový proud zdroje dělá na 1 kΩ síťový brum ±100 mV.

| Režim | Shunt | Úbytek | Proud | Doba |
|---|---|---|---|---|
| Cyklus s překreslením, plató | 1,1 Ω | ≈ 56 mV | ≈ 51 mA | ≈ 22 s |
| Cyklus s překreslením, špička po probuzení | 1,1 Ω | ≈ 360 mV | ≈ 327 mA | krátký zákmit (při 2,5 s/div možná podhodnocený) |
| Deep sleep celé desky | 1 kΩ | ≈ 25 mV | **≈ 25 µA** | zbytek periody |

Náboj jednoho cyklu s překreslením: 51 mA × 22 s ≈ **0,31 mAh**.

Přepočet na den (144 cyklů, překreslení každý 3. cyklus, využitelných ~3400 mAh):

| Položka | Výpočet | Za den |
|---|---|---|
| Cykly s překreslením (naměřeno) | 48 × 0,31 mAh | 14,9 mAh |
| Cykly jen se syncem (odhad níže) | 96 × 0,042 mAh | 4,0 mAh |
| Nahrání (odhad níže) | 4 × 0,2 mAh | 0,8 mAh |
| Deep sleep (naměřeno) | 25 µA × 24 h | 0,6 mAh |
| **Celkem** | | **≈ 20,3 mAh/den → ≈ 167 dní** |

Při překreslení v každém cyklu (např. CO₂ kolísá kolem prahu) vychází ~46 mAh/den, tedy ~74 dní.

Zbývá změřit: cyklus jen se syncem (bez překreslení) a cyklus s nahráním zvlášť. Naměřený 22s cyklus byl první po zapnutí, takže obsahoval i úvodní nahrání (to probíhá před překreslením); hodnota 0,31 mAh je tedy pro běžné překreslení spíš horní odhad.

#### Původní odhad (před měřením)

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
- Displej dělá ~77 % spotřeby. Největší páka je strategie překreslování: překreslit jen každý 3. cyklus (nebo při změně kategorie) dá u varianty 2 asi 16 mAh/den, tedy ~210 dní. **Tak je to teď implementované** (`kRedrawEveryCycles` = 3), skutečná výdrž záleží na tom, jak často se kategorie mění. Plné překreslení aspoň jednou za 24 h zůstává.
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
      "uptime_s": 86400,
      "reset_reason": "panic",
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
| `nodes[].uptime_s` | `RESP.uptime_s`, sekundy od startu uzlu. Server z něj spočítá čas startu (`received − uptime_s`). Nepovinné. |
| `nodes[].reset_reason` | `RESP.reset_reason` jako text (`CLOUD_RST_*`: `poweron`, `panic`, `task_wdt`, `brownout` …), stejné názvy jako `panel.reset_reason`. Chybí, když ho uzel neposlal. |
| `nodes[].prev` | historie předchozího běhu uzlu (`boot_id`, `first_seq`, `co2`, nepovinně `age_s`), kterou server ještě nepotvrdil. Nesmí být u téhož uzlu spolu s `hist`. |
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

Panel posune "odesláno do" **jen** pro uzly v `ack` a jen po `ok: true`. Hodnoty se ukládají do NVS (namespace `cloud`, klíče `n1_up` až `n3_up`: `boot_id` + `last_seq`). Při změně `boot_id` (restart uzlu) se odesílá znovu od začátku nové historie. Historie starých `boot_id`, které server ještě nepotvrdil, panel drží v NVS (`espnow_mgr`, fronta `n<id>_prev0/1`, nejvýš 2 na uzel) a posílá je po jedné, od nejstarší, jako `"prev"` místo `"hist"` daného uzlu. Po potvrzení každou smaže a další (nebo aktuální historii) pošle hned v příštím cyklu.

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

Čas `ts` ve `samples` se dopočítá při vkládání podle pravidla v kapitole o čase. Po restartu uzlu (nové `boot_id`) začíná nová řada. Kdy a proč restart proběhl, ukládá server do tabulky `node_boots` (čas startu z `uptime_s`, nebo odhadem ze slotů, a `reset_reason`), viz [README serveru](../server-dashboard/README.md#schéma-d1). Skutečné schéma je v `server-dashboard/migrations/`.

### Firmware panelu (implementováno)

Nakonec ne samostatná komponenta `cloud_uploader/`, ale třídy v `components/espnow_manager/` (sdílí NVS a `recv_data` s `EspNowManager`):

1. JSON se skládá do statického bufferu (5 KB) bez alokací na haldě (`cloud_payload`, jde testovat na PC).
2. Wi-Fi STA se připojí až po `EspNowManager::end()`. Síť a TLS běží v pomocném tasku s 10 kB zásobníku (hlavní task má jen 3,5 kB).
3. `esp_http_client` s certifikátovým balíčkem, timeouty: Wi-Fi 10 s, každá HTTP operace 10 s, celé nahrání nejvýš 60 s.
4. Z odpovědi se uloží `ack` a jazyk do NVS a nastaví čas ze `server_unix`.
5. Wi-Fi se vypne, panel jde spát.

V `main.cpp` se nahrává po `dashboard.refresh()` a `dashboard.end()` (displej vypnutý), jen když je na řadě a baterie má aspoň 3,60 V. Bez platných hodin se nahrává ještě před překreslením.

**Tajemství a Wi-Fi:** SSID, heslo, URL a token jsou v `components/espnow_manager/secrets.h` (v `.gitignore`, vytvoří se při buildu ze `secrets.example.h`). **Nikdy do gitu**, repo je veřejné. Podporované sítě: WPA2/WPA3 Personal a otevřené, ne WPA2-Enterprise. U IoT sítě v učebnách ověřit: typ zabezpečení, zda je potřeba registrovat MAC adresu panelu, a hlavně zda z ní jde ven na port 443 (TLS) k `*.workers.dev`.

### Worker a nasazení (mimo tuto složku)

Složka [`firmware/server-dashboard/`](../server-dashboard/) (TypeScript Worker, `wrangler.toml`, migrace D1, webový dashboard, nasazení přes GitHub Actions). Token jako Worker secret `INGEST_TOKEN`. Worker validuje schéma, počítá časy slotů, dělá `INSERT OR IGNORE` a vrací `ack`.

### TODO (cloud)

- [x] Nahrát hned v prvním cyklu po zapnutí (kvůli času), popisky osy grafu s časem, když je čas platný. Mezi nahráními čas drží RTC.
- [x] D1 databáze, Worker, `/v1/ingest`, `/v1/export`, testy se syntetickými daty (vitest).
- [x] Nahrávání v panelu (`CloudUploader`, `secrets.example.h`, zapojení do `main.cpp`).
- [x] Historie předchozího běhu uzlu (`"prev"`) se po jeho restartu nahraje a po potvrzení smaže; fronta 2 předchozích běhů na uzel, při plné frontě se zahodí nejnovější.
- [x] Doplnit `secrets.h` (Wi-Fi, URL Workeru, token) a první nahrání ze skutečného panelu (od 2. 12. 2026).
- [x] Nahrávání z místa nasazení funguje (data za 4.–10. 12. 2026 jsou na serveru).
- [ ] Změřit drift RTC za 6 h na desce (čas přes deep sleep přežije podle dokumentace) a ověřit, jestli je `dashboard.end()` bezpečné volat dvakrát (`main.cpp` to při nahrání po překreslení dělá).
- [ ] Změřit odběr samotného nahrání (spánek a cyklus s překreslením změřeny 2026-12-02, viz Energetická bilance), podle toho upravit `kUploadEveryCycles`.
- [ ] Změřit paměť (halda) při TLS spojení.
- [x] Doplnit do dokumentace pro hodnocení (změřená energetická bilance, popis protokolu cloudu), viz technická dokumentace projektu.
