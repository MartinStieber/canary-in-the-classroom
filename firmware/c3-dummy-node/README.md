# c3-dummy-node (testovací uzel se simulovanými daty)

Náhrada čidlového uzlu pro vývoj a testy panelu bez SCD41. Běží na libovolné desce s **ESP32-C3** a odpovídá panelu stejným protokolem jako [`sensor-node`](../sensor-node/) (`../common/let_proto.hpp`), jen místo měření generuje plynulou křivku CO₂, teploty a vlhkosti.

Ve skutečném nasazení se nepoužívá, všechny tři učebny mají `sensor-node` (MAC v `let_proto.hpp`). Pro test je potřeba MAC desky C3 dočasně zapsat do jednoho z `NODE_1_MAC` až `NODE_3_MAC` místo skutečného uzlu (a ten odpojit), jinak se C3 hlásí jako uzel 1 (`FALLBACK_NODE_ID`) a kolidoval by se skutečným uzlem 1.

## Build (ESP-IDF)

Projekt je čistě ESP-IDF (bez PlatformIO), `sdkconfig` je pro `esp32c3` a ESP-IDF 6.x:

```bash
. $IDF_PATH/export.sh           # prostředí ESP-IDF
cd firmware/c3-dummy-node
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Sdílený protokol se includuje přes `src/CMakeLists.txt` (`../../common`).

## Co dělá

| Část | Chování |
|---|---|
| `node_id` | Podle STA MAC (`NODE_1_MAC` až `NODE_3_MAC`). **Neznámá MAC = `FALLBACK_NODE_ID` (1)**, na rozdíl od `sensor-node`, který s neznámou MAC mlčí. MAC desky vypíše při startu (`copy to NODE_x_MAC`). |
| `boot_id` | Náhodné (`esp_random()`), nikdy 0, nové po každém startu. |
| `reset_reason` | `esp_reset_reason()` převedené na `LET_RST_*`, zjistí se jednou při startu a posílá v každém `RESP` (reset tlačítkem = `LET_RST_EXT`, odpojení napájení = `LET_RST_POWERON`). |
| Měření | Každých 5 s sinusovka CO₂ (~460 až ~1260 ppm, posunutá podle `node_id`) s malým šumem, teplota a vlhkost podobně. `err_flags` vždy 0. |
| Trend 15 min | Rozdíl proti hodnotě před 180 vzorky; dokud jich není dost, `INT16_MIN`. |
| Historie | 144 slotů po 10 min podle `uptime` (slot se uzavře, když `uptime / 600` přeskočí). Po startu je předvyplněno `PREFILL_HIST_SLOTS` = 24 slotů (4 h), aby panel hned měl co kreslit. |
| Odpověď | `RESP` + 0 až 2× `HIST` podle pravidel v [README `common`](../common/README.md#co-uzel-pošle). Opakovaný REQ se stejným `req_id` dostane uloženou odpověď (porovnává se jen `req_id`). |

Konstanty jsou na začátku [`src/main.cpp`](src/main.cpp) (`SAMPLE_INTERVAL_MS`, `PREFILL_HIST_SLOTS`, `FALLBACK_NODE_ID` …).

## Test restartu uzlu

Uzel se dá kdykoli restartovat tlačítkem RESET (EN): přijde o historii, dostane nové `boot_id` a jako důvod pošle `LET_RST_EXT`. Panel pak:

1. v příštím cyklu pozná nové `boot_id`, zařadí historii starého běhu do fronty `prev` a nahraje ji ještě v tomto cyklu (log `Node <id> restarted (boot …), upload moved to this cycle`),
2. v dalším cyklu nahraje aktuální historii,
3. na dashboardu se start objeví v okně **Nastavení → Diagnostika** s důvodem „reset tlačítkem (EN)“.

Pro rychlejší test jde v panelu dočasně snížit `kUploadEveryCycles` v `central-station/src/main.cpp` (pak vrátit na 36).

**Fronta dvou předchozích běhů.** Dva restarty uvnitř jednoho cyklu panelu frontu nezaplní: panel uvidí jen poslední `boot_id` a historii prostředního běhu nikdy nestáhl. Frontu `[A, B]` vytvoří nahrání, které mezi restarty selže:

1. Vypnout Wi-Fi síť panelu (nebo AP) a resetovat uzel. Panel v příštím cyklu zařadí `A` (`keeping … (1 in queue)`), nahrání selže.
2. Po dalším cyklu panelu resetovat uzel znovu. Panel zařadí `B` (`(2 in queue)`).
3. Zapnout síť. Po pauze po chybách (2, 4 … cykly) panel nahraje `A`, v dalším cyklu `B` a pak aktuální historii (`confirmed by server … (1 still waiting)`, pak `(0 still waiting)`).
4. Na serveru (`/v1/export` nebo okno Diagnostika) jsou všechny tři běhy. Třetí reset před nahráním fronty by nejnovější historii zahodil (`older histories still waiting for upload`).

## Omezení

- Data jsou umělá, nepatří do analýzy. Na serveru se od skutečných uzlů nijak neliší (stejný formát), poznají se jen podle `node_id` a tvaru křivky.
- Prefill je v historii i po restartu: první 4 h nového běhu jsou vymyšlené.
