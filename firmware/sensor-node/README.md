# sensor-node (čidlový uzel)

Firmware čidlového uzlu (Jakub Oriniak).

**Hardware:** ESP32 DevKit + LaskaKit SCD41 (CO₂, teplota, vlhkost, I2C přes konektor uSup), napájení z USB 5 V. Je stále zapnutý.

**Úkol:** měří CO₂/teplotu/vlhkost, počítá trend za 15 min, drží historii 24 h (10min průměry), hlásí chybu čidla a odpovídá na požadavky panelu přes ESP-NOW. Uzel sám nic neposílá. Protokol viz `../common/let_proto.hpp` a PDF specifikace ve stejné složce.

## Build (PlatformIO)

```bash
cd firmware/sensor-node
pio run                 # build
pio run -t upload       # nahrát
pio device monitor      # sériový monitor
```

Framework je ESP-IDF (přes PlatformIO). Sdílený protokol se includuje přes `src/CMakeLists.txt` (`../../common`).

| Soubor | Obsah |
|---|---|
| `src/main.cpp` | inicializace, smyčka měření, obnova čidla |
| `src/scd41.*` | ovladač SCD41 (I2C) |
| `src/history.*` | 15min trend a 24h historie (144 × 10min průměr) |
| `src/espnow_node.*` | odpovědi panelu přes ESP-NOW (RESP/HIST) |

Piny (LaskaKit ESP32-DEVKit + SCD41 na uSup): SDA = GPIO21, SCL = GPIO22, GPIO2 zapíná napájení 3,3 V konektorů uSup.

## Zapojení

Schéma zapojení viz `../../hardware/`.

## Chování při chybách

- **MAC desky musí být v `../common/let_proto.hpp`** (`NODE_1_MAC` až `NODE_3_MAC`). Podle ní se určí `node_id`. Deska s neznámou MAC to zaloguje (`ESP_LOGE` při startu) a panelu neodpovídá, aby se nevydávala za jiný uzel.
- **Obnova SCD41:** když 30 s nepřijde platný vzorek, uzel znovu spustí periodické měření (stop + start), od druhého pokusu i s resetem sběrnice I2C. Pokusy se opakují s rostoucím odstupem (max. 5 min), dokud čidlo nezačne měřit. Celá deska se nerestartuje, protože by přišla o 24h historii.
- **Hodnoty mimo rozsah** (CO₂ < 300 nebo > 5000 ppm, např. 0 ppm hned po startu čidla) nastaví `LET_E_OUT_OF_RANGE`, ale do 10min průměrů ani do 15min trendu se nezapočítají.
- **Důvod startu:** `esp_reset_reason()` se při startu převede na `LET_RST_*` a posílá v každém `RESP` (`reset_reason`). Panel ho předá na server, dashboard ho ukáže v okně Diagnostika. Starší firmware panelu `RESP` s nenulovým `reset_reason` zahodí, proto nejdřív aktualizovat panel.
- `platformio.ini` má připnutou verzi platformy (`espressif32@7.0.1`, ESP-IDF 6.0.1), stejnou jako panel.
