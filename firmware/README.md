# Firmware

📖 **[Dokumentace kódu (Doxygen)](https://martinstieber.github.io/canary-in-the-classroom/)**, po každé změně firmwaru v `main` se sama přegeneruje.

| Složka | Obsah |
|---|---|
| `central-station/` | Firmware zobrazovacího panelu |
| `sensor-node/` | Firmware čidlového uzlu |
| `server-dashboard/` | Server a dashboard (Cloudflare Worker + D1, TypeScript) |
| `common/` | Sdílené protokoly: ESP-NOW (`let_proto.hpp`) a HTTP panel ↔ server (`cloud_proto.hpp`) |

Lokální vygenerování (ze složky `firmware/`): `doxygen Doxyfile`, výstup je v `firmware/build/html/index.html`.

node	(charakteristika)	(Mac adresa)	
1	    bez noh	          C4:DE:E2:5A:5C:9C
2	    nohy  	          A8:42:E3:81:51:3C
3	       
<img width="257" height="81" alt="obrazek" src="https://github.com/user-attachments/assets/392673c8-25d1-423a-9849-0ea27fa96c73" />

