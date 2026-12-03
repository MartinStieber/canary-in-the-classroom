# dashboard_ui

Dashboard kvality vzduchu pro tři učebny na e-paperu 7,5" GDEM075F53 (800×480, černá/bílá/červená/žlutá). C++ komponenta pro ESP-IDF nad ovladačem [`epd_gdem075f5x`](../epd_gdem075f5x/).

Použití: **zapíšeš hodnoty do `dashboard.data` a zavoláš `refresh()`**. Kreslení i obsluhu displeje řeší knihovna.

## Rychlý start

V `CMakeLists.txt` své komponenty přidej `REQUIRES dashboard_ui`.

```cpp
#include "dashboard_ui.hpp"

static dash::Dashboard dashboard;   // static: objekt má přes 1 kB

extern "C" void app_main(void)
{
    epd_config_t cfg = EPD_CONFIG_ESPINK_V3();
    ESP_ERROR_CHECK(dashboard.begin(cfg));

    dash::Room &room = dashboard.data.rooms[0];
    room.setName("SE3.143");
    room.setMeasurement({
        .co2Ppm       = 1234,
        .co2TrendPpm  = 180,        // změna za 15 min
        .temperatureC = 23.4f,
        .humidityPct  = 45.0f,
    }, -67);                        // RSSI odpovědi uzlu [dBm]

    dashboard.data.battery   = {.voltageV = 3.92f, .percent = 78};
    dashboard.data.exchanges = {.ok = 1284, .failed = 7};

    ESP_ERROR_CHECK(dashboard.refresh());    // trvá cca 12-20 s
    dashboard.end();                         // vypne napájení displeje
}
```

## Jak do sebe třídy zapadají

```
Dashboard dashboard              ← ovládá displej: begin, refresh, test, end
 └── DashboardData data          ← všechno, co se má zobrazit
      ├── Room rooms[0]          ← název, stav, měření, historie
      ├── Room rooms[1]
      ├── Room rooms[2]
      ├── Battery battery
      └── ExchangeStats exchanges
```

`Dashboard` říká **kdy a jak** kreslit, `DashboardData` **co** kreslit a `Room` je jeden sloupec z těch dat.

### `Room &room` je reference, ne nová učebna

Všechny tři učebny už existují uvnitř `dashboard.data`, žádnou nevytváříš. `&` znamená referenci, tedy jiné jméno pro existující objekt. Podobá se pointeru, ale píše se s tečkou, nemůže být null a nedá se přesměrovat jinam.

```cpp
dash::Room &room = dashboard.data.rooms[0];
room.setName("SE3.143");                        // zapíše přímo do dashboardu

dashboard.data.rooms[0].setName("SE3.143");     // totéž bez zkratky
```

**Pozor na chybějící `&`.** Vznikne kopie. Přeloží se to bez chyby, ale na displeji se nic nezmění:

```cpp
dash::Room room = dashboard.data.rooms[0];      // KOPIE
room.setName("SE3.143");                        // změní jen kopii
```

### Proč je `DashboardData` zvlášť

Je to obyčejná struktura s hodnotami, bez práce s displejem:

- `test()` si vytvoří vlastní `DashboardData` s vymyšlenými hodnotami, takže skutečná data v `dashboard.data` zůstanou.
- Kreslicí kód dostane jen data a plátno. O hardwaru nic neví, takže jde přeložit i na PC.

## Ladění

`test()` zobrazí obrazovku s vymyšlenými hodnotami, uzly nejsou potřeba. Do `dashboard.data` nezapisuje.

```cpp
dashboard.test();                                   // běžný provoz
dashboard.test(dash::TestScreen::ErrorStates);      // odpojeno, chyba čidla, slabý signál, slabá baterie
dashboard.test(dash::TestScreen::LowBattery);       // výzva k nabití
```

Každé volání překreslí displej, tedy trvá stejně jako `refresh()`.

## API

### `dash::Dashboard`

| Člen | Popis |
|---|---|
| `begin(config)` | Inicializuje displej a alokuje framebuffer (96 kB). |
| `end()` | Uvolní paměť, vypne napájení displeje a podrží ho vypnuté i v deep sleepu. Volá ho i destruktor. |
| `refresh()` | Vykreslí `data` a překreslí displej. |
| `test(screen)` | Testovací obrazovka. |
| `showLowBattery(voltageV)` | Celoplošná výzva k nabití místo dashboardu. |
| `data` | Zobrazované hodnoty (`dash::DashboardData`). |

Metody pracující s displejem vracejí `esp_err_t`.

### `dash::DashboardData`

| Člen | Typ | Obsah |
|---|---|---|
| `rooms` | `std::array<Room, 3>` | Učebny, sloupce zleva |
| `battery` | `Battery` | `voltageV`, `percent` |
| `exchanges` | `ExchangeStats` | `ok`, `failed` |
| `nowUnix` | `std::uint32_t` | Čas, ke kterému data platí (unixový, UTC). Platný čas se vypíše v záhlaví a pod časovou osou grafu přibudou hodiny (`−24 h` / `12:10`), počítané od času zaokrouhleného dolů na 10 min. 0 = bez hodin, osa je jen relativní. |

### `dash::Room`

| Metoda | Popis |
|---|---|
| `setName(name)` | Název (nejvýš 23 bajtů UTF-8, delší se ořízne). |
| `setMeasurement(m, rssiDbm)` | Aktuální hodnoty a síla signálu; stav `Ok`. |
| `setSensorError(rssiDbm)` | Uzel odpovídá, ale nemá platné měření („chyba čidla“). |
| `setOffline(lastSeenUnix)` | Uzel neodpovídá („odpojeno“). Výchozí stav. |
| `setHistory(values, count)` | Historie CO₂ pro graf. |
| `name()`, `status()`, `measurement()`, `rssiDbm()`, `lastSeenUnix()`, `history()` | Čtení hodnot. |

`rssiDbm` je nepovinné; `dash::kRssiUnknown` (0) znamená „nezobrazovat“. `lastSeenUnix` je unixový čas (UTC), kdy uzel naposledy odpověděl; 0 nebo čas před rokem 2024 (nesynchronizované hodiny) znamená „neznámo“ a nic se nevypíše.

### Kategorie učebny

| Funkce / konstanta | Popis |
|---|---|
| `dash::categoryOf(room)` | Kategorie podle aktuálních dat (`Ok`, `Warn`, `Limit`, odpojeno, chyba čidla), stejné prahy jako barva dlaždice. Podle ní se kreslí. |
| `dash::categoryWithHysteresis(room, shown)` | Kategorie s hysterezí vůči té, která je na displeji: do horšího pásma hned na prahu, do lepšího až `kCo2HysteresisPpm` (50 ppm) pod ním. Změna stavu uzlu se projeví vždy. Aplikace podle ní rozhoduje, jestli překreslit (`redrawReason()` v `main.cpp`). |
| `kCo2WarnPpm`, `kCo2LimitPpm` | Prahy 1000 a 1500 ppm (stejné jako na webovém dashboardu). |

Podrobnosti jsou v [`dashboard_ui.hpp`](include/dashboard_ui.hpp) a [`dashboard_data.hpp`](include/dashboard_data.hpp).

## Pravidla

- **Data se na displej dostanou až s `refresh()`.** Zůstávají nastavená do dalšího přepsání, takže stačí měnit jen to nové.
- **Index učebny se nekontroluje.** Platí `0` až `dash::kRoomCount - 1`.
- **Jen jedna instance** může mít displej (`begin()` druhé vrátí `ESP_ERR_INVALID_STATE`).
- **Deep sleep data smaže.** Po probuzení nastav všechno znovu, včetně názvů a historie. Co má spánek přežít, ulož si v aplikaci (např. `RTC_DATA_ATTR`).
- **`refresh()` blokuje** po celou dobu překreslení.
- **Není thread-safe.** Používej z jednoho tasku, ne přímo z callbacku ESP-NOW.

## Historie pro graf

- 10min průměry, **nejstarší první**; poslední hodnota je „teď“.
- Graf pojme `dash::kHistoryLength` = 144 hodnot (24 h). Kratší pole se zarovná doprava, z delšího se vezme konec.
- `0` znamená „bez dat“, v křivce vznikne mezera. Osamocený vzorek mezi dvěma mezerami se nevykreslí.
- Osa končí na 2000 ppm, vyšší hodnoty se oříznou.
- `setHistory()` nahrazuje celou historii; nové hodnoty z uzlu si aplikace skládá sama.

## Co se zobrazuje

| CO₂ [ppm] | Dlaždice | Popisek |
|---|---|---|
| pod 1000 | bílá | V POŘÁDKU |
| 1000–1499 | žlutá | VYVĚTRAT |
| 1500 a víc | červená | NAD LIMITEM |
| odpojeno / chyba čidla | bílá | BEZ DAT |

Spodní řádek dlaždice:

- **uzel odpovídá** (`Ok`, `SensorError`): ikona signálu se čtyřmi čárkami a slovní hodnocení,
- **uzel odpojený** (`Offline`): „naposledy viděn 28. 11. v 9:42“, jen pokud je čas známý.

| RSSI [dBm] | Čárky | Text |
|---|---|---|
| −60 a víc | 4 | výborný signál |
| −70 až −61 | 3 | dobrý signál |
| −80 až −71 | 2 | dostatečný signál |
| −90 až −81 | 1 | slabý signál (červeně) |
| pod −90 | 0 | téměř bez signálu (červeně) |

Datum a čas se vypisují v místním čase podle proměnné prostředí `TZ`. Aplikace ji nastaví jednou po startu, jinak se ukáže UTC:

```cpp
setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
tzset();
```

Baterie pod 20 % se zvýrazní žlutým textem v záhlaví.

Šipka trendu: `→` do ±40 ppm za 15 min, `↗`/`↘` nad 40, `↑`/`↓` nad 150.

Prahy CO₂ jsou v [`dashboard_data.hpp`](include/dashboard_data.hpp), ostatní (baterie, trend, signál) na začátku [`dashboard_render.cpp`](src/dashboard_render.cpp). Popisky svislé osy grafu (400, 1000, 1500) jsou zapsané zvlášť v `drawChartAxes()`.

## Napojení na ESP-NOW

Zjednodušený příklad převodu výstupu `EspNowManager::sync()` z komponenty [`espnow_manager`](../espnow_manager/). Které příznaky (`LET_E_*` z [`let_proto.hpp`](../../../common/let_proto.hpp)) znamenají chybu čidla, rozhoduje aplikace. Skutečná verze je `applySync()` v [`src/main.cpp`](../../src/main.cpp): bere i `LET_E_STALE` a měření starší než 120 s jako chybu čidla a neúplnou historii zarovná k "teď".

Čas posledního kontaktu si musí pamatovat aplikace, aby přežil deep sleep (`RTC_DATA_ATTR`). Bez synchronizovaných hodin se nevypíše nic.

```cpp
RTC_DATA_ATTR static uint32_t lastSeenUnix[dash::kRoomCount];

void applySync(dash::DashboardData &data, const EspNowManager::recv_data &rx)
{
    const uint32_t now = static_cast<uint32_t>(time(nullptr));

    // pole recv_data se indexují node_id - 1, stejně jako učebny
    for (size_t i = 0; i < dash::kRoomCount; i++) {
        dash::Room &room = data.rooms[i];

        if (!rx.valid[i]) {
            room.setOffline(lastSeenUnix[i]);
            continue;
        }
        lastSeenUnix[i] = now;

        const uint16_t fatal = LET_E_SENSOR_NO_RESP | LET_E_CRC |
                               LET_E_NOT_READY | LET_E_OUT_OF_RANGE | LET_E_STALE;
        if ((rx.err_flags[i] & fatal) || rx.age_s[i] > 120) {
            room.setSensorError(rx.RSSI[i]);
            continue;
        }

        room.setMeasurement({
            .co2Ppm       = rx.co2_ppm[i],
            .co2TrendPpm  = rx.co2_delta_15m[i],
            .temperatureC = rx.temp_c_x100[i] / 100.0f,
            .humidityPct  = rx.rh_x100[i] / 100.0f,
        }, rx.RSSI[i]);
    }
}
```

## Struktura

```
dashboard_ui/
├── include/
│   ├── dashboard_ui.hpp          třída Dashboard
│   └── dashboard_data.hpp        Room, Measurement, DashboardData, konstanty
└── src/
    ├── dashboard_ui.cpp          obsluha displeje
    ├── dashboard_data.cpp        metody Room
    ├── dashboard_render.cpp/.hpp rozvržení a kreslení (bez hardwaru)
    └── dashboard_demo.cpp/.hpp   testovací data
```
