# Firmware

📖 **[Dokumentace kódu (Doxygen)](https://martinstieber.github.io/canary-in-the-classroom/)**, po každé změně firmwaru v `main` se sama přegeneruje.

| Složka | Obsah |
|---|---|
| `central-station/` | Firmware zobrazovacího panelu |
| `sensor-node/` | Firmware čidlového uzlu |
| `server-dashboard/` | Server a dashboard (Cloudflare Worker + D1, TypeScript) |
| `common/` | Sdílené protokoly: ESP-NOW (`let_proto.hpp`) a HTTP panel ↔ server (`cloud_proto.hpp`) |

Lokální vygenerování (ze složky `firmware/`): `doxygen Doxyfile`, výstup je v `firmware/build/html/index.html`.
