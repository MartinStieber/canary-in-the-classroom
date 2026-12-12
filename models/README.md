# models

3D modely pro tisk. Složky se jmenují stejně jako firmware v [`../firmware/`](../firmware/):

- `central-station/`: krabička zobrazovacího panelu
- `sensor-node/`: krabička čidlového uzlu

Konvence názvů: `<zařízení>-<díl>-v<verze>.stl`, např. `sensor-node-kryt-v2.stl`. Do gitu jen finální verze (viz [CONTRIBUTING](../CONTRIBUTING.md)).

## Krabička zobrazovacího panelu (`central-station`, v1)

Navržená v SolidWorks (sestava `Soustava.SLDASM`). V repu jsou jen exporty STL, zdrojové soubory SolidWorks ne. Visí na zdi na šířku, deska ESPink je ve spodním výběžku (USB-C z boku), baterie má vlastní uchycení za displejem. Render je v [`../docs/assets/central-station-enclosure/`](../docs/assets/central-station-enclosure/).

| Soubor | Díl v SolidWorks | Popis | Ks |
|---|---|---|---|
| `central-station/central-station-telo-v1.stl` | `telo` | tělo s rámečkem displeje, bočními větracími mřížkami a přihrádkou na akumulátor | 1 |
| `central-station/central-station-viko-v1.stl` | `viko` | odnímatelné zadní víko se zapuštěným závěsem na vrut | 1 |
| `central-station/central-station-nosic-usb-v1.stl` | `nosic_USB` | vysouvací nosič desky ESPink | 1 |
| `central-station/central-station-prichytka-screen-v1.stl` | `prichytka_screen_x6` | příchytka displeje (s měkkou podložkou) | 6 |
| `central-station/central-station-pricka-baterka-v1.stl` | `pricka_baterka` | příčka přes baterii | 1 |

STL jsou v mm, v souřadnicích CADu (ne natočené pro tisk), orientaci zvolte ve sliceru. Materiál: PETG. Tělo má půdorys 194 × 151 mm a hloubku 46 mm.

Spojovací materiál (mosazné zalisovací inserty + šrouby):

| Spoj | Šroub | Hlava |
|---|---|---|
| zadní víko | 4× M3×6 | zápustná 90°, imbus |
| příchytky displeje | 6× M2,5×5 | nízká válcová |
| deska ESPink na nosič | 4× M2,5×4 | nízká válcová |
| vysouvací nosič | 2× M2,5×6 | nízká válcová |
| příčka přes baterii | 2× M2,5×5 | nízká válcová |

Tlačítka RESET a IO40 se mačkají tenkým hrotem otvory v zadní straně (po sejmutí panelu ze zdi).

## Krabička čidlového uzlu (`sensor-node`, v1)

Navržená ve Fusionu (projekt `LET`, sestava `node_case`). Visí na stěně senzorem a napájením dolů, anténou ESP32 nahoru. Rendery jsou v [`../docs/assets/node-enclosure/`](../docs/assets/node-enclosure/).

| Soubor | Díl | Ks | Orientace tisku |
|---|---|---|---|
| `sensor-node/sensor-node-spodek-v1.stl` | spodek s ESP32, klíčová dírka na vrut a podpěra desky | 1 | dnem na podložce |
| `sensor-node/sensor-node-vrsek-v1.stl` | víko spodku, nese SCD41 | 1 | deskou na podložce (vzhůru nohama) |
| `sensor-node/sensor-node-kryt-v1.stl` | kryt senzoru se štěrbinami a logem VUT | 1 | otvorem na podložce, logo nahoru |
| `sensor-node/sensor-node-distancni-sloupek-v1.stl` | distanční sloupek pod SCD41 | 4 | libovolně |

STL jsou v mm a už natočené v tiskové orientaci. Vše se tiskne bez podpor. Materiál: Prusament PETG (orange). U loga lze na výšce reliéfu (0,6 mm) přidat výměnu filamentu.

Spojovací materiál (zalisovací inserty + šrouby DIN 912):

| Spoj | Insert | Šroub |
|---|---|---|
| ESP32 → spodek | 2× M2,5×4 | 2× M2,5×6 |
| SCD41 → vršek (přes sloupky) | 4× M2,5×4 | 4× M2,5×8 |
| spodek → vršek (zespodu) | 4× M3×5,7 | 4× M3×25 |
| kryt → vršek (shora) | 4× M3×5,7 | 4× M3×12 |

Senzor SCD41 je připojený kabelem μŠup, úhlový pinový header JP2 se neosazuje (nevešel by se do krytu). Na zeď se pověsí na vrut ⌀ do 4 mm s hlavou do 8,5 mm, vyčnívající asi 3 mm.
