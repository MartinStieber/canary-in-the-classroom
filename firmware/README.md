# Firmware

📖 **[Dokumentace kódu (Doxygen)](https://martinstieber.github.io/canary-in-the-classroom/)**, po každé změně firmwaru v `main` se sama přegeneruje.

| Složka | Obsah |
|---|---|
| `central-station/` | Firmware zobrazovacího panelu |
| `sensor-node/` | Firmware čidlového uzlu |
| `common/` | Sdílený protokol ESP-NOW |

Lokální vygenerování (ze složky `firmware/`): `doxygen Doxyfile`, výstup je v `firmware/build/html/index.html`.
