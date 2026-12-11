# Firmware

📖 **[Dokumentace kódu (Doxygen)](https://martinstieber.github.io/canary-in-the-classroom/)**, po každé změně firmwaru v `main` se sama přegeneruje.

| Složka | Obsah |
|---|---|
| `central-station/` | Firmware zobrazovacího panelu |
| `sensor-node/` | Firmware čidlového uzlu |
| `c3-dummy-node/` | Testovací uzel na ESP32-C3 se simulovanými daty (jen pro vývoj, v nasazení se nepoužívá) |
| `server-dashboard/` | Server a dashboard (Cloudflare Worker + D1, TypeScript) |
| `common/` | Sdílené protokoly: ESP-NOW (`let_proto.hpp`) a HTTP panel ↔ server (`cloud_proto.hpp`) |

Lokální vygenerování (ze složky `firmware/`): `doxygen Doxyfile`, výstup je v `firmware/build/html/index.html`.

## Uzly

| node | Deska (charakteristika) | MAC adresa | Učebna |
|---|---|---|---|
| 0 | panel ESPink v3.6 | A4:CB:8F:C3:C1:50 | |
| 1 | ESP32, bez noh | C4:DE:E2:5A:5C:9C | SE3.142 |
| 2 | ESP32, nohy | A8:42:E3:81:51:3C | SE3.146 |
| 3 | ESP32 (`sensor-node`) | FC:B4:67:D9:90:FC | SE3.147 |

MAC adresy jsou v `common/let_proto.hpp`, názvy učeben v `central-station/src/main.cpp` (`kRoomNames`) a stejně ve `server-dashboard/wrangler.toml` (`ROOM_NAMES`).

