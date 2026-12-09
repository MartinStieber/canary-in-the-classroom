# hardware

- `schematics/`: schémata zapojení (centrála i jednotka)
  - `01_system`: blokové schéma celého systému (uzly, panel, cloud)
  - `02_centrala`: zobrazovací panel – ESPink v3.6, e-paper, Li-Pol, piny
  - `03_uzel`: čidlový uzel – ESP32-DEVKit + SCD41 přes µŠup, piny
  - SVG do dokumentace, PNG na náhled; `gen_schemata.py` je generuje (piny podle firmwaru)
- `pcb/`: návrhy plošných spojů, pokud nějaké budou
- Seznam součástek (BOM): doplnit sem jako `bom.md` nebo `bom.csv`
