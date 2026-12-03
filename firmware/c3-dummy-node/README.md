# c3-dummy-node (testovací uzel se simulovanými daty)

Náhrada čidlového uzlu pro vývoj a testy panelu bez SCD41. Běží na libovolné desce s **ESP32-C3** a odpovídá panelu stejným protokolem jako [`sensor-node`](../sensor-node/) (`../common/let_proto.hpp`), jen místo měření generuje plynulou křivku CO₂, teploty a vlhkosti.

Teď je to uzel 3 (`NODE_3_MAC` v `let_proto.hpp`), učebna SE3.147.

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

1. v příštím cyklu pozná nové `boot_id`, přesune historii starého běhu do `prev` a nahraje ji ještě v tomto cyklu (log `Node 3 restarted (boot …), upload moved to this cycle`),
2. v dalším cyklu nahraje aktuální historii,
3. na dashboardu se start objeví v okně **Nastavení → Diagnostika** s důvodem „reset tlačítkem (EN)“.

Pro rychlejší test jde v panelu dočasně snížit `kUploadEveryCycles` v `central-station/src/main.cpp` (pak vrátit na 36).

## Omezení

- Data jsou umělá, nepatří do analýzy. Na serveru se od skutečných uzlů nijak neliší (stejný formát), poznají se jen podle `node_id` a tvaru křivky.
- Prefill je v historii i po restartu: první 4 h nového běhu jsou vymyšlené.
