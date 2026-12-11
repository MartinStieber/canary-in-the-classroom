# models

3D modely pro tisk.

- `enclosure/`: krabičky pro centrálu a jednotky
- `mounts/`: držáky, úchyty na stěnu

Krabička zobrazovacího panelu je navržená v SolidWorks (`Soustava.SLDASM` s díly `telo`, `viko`, `nosic_USB`, `prichytka_screen_x6`, `pricka_baterka`) a patří do `enclosure/` i s exporty STL.

## Krabička čidlového uzlu (v1)

Navržená ve Fusionu (projekt `LET`, sestava `node_case`). Visí na stěně senzorem a napájením dolů, anténou ESP32 nahoru. Rendery jsou v [`../docs/assets/node-enclosure/`](../docs/assets/node-enclosure/).

| Soubor | Díl | Ks | Orientace tisku |
|---|---|---|---|
| `enclosure/node-enclosure-spodek-v1.stl` | spodek s ESP32, klíčová dírka na vrut a podpěra desky | 1 | dnem na podložce |
| `enclosure/node-enclosure-vrsek-v1.stl` | víko spodku, nese SCD41 | 1 | deskou na podložce (vzhůru nohama) |
| `enclosure/node-enclosure-kryt-v1.stl` | kryt senzoru se štěrbinami a logem VUT | 1 | otvorem na podložce, logo nahoru |
| `enclosure/node-enclosure-distancni-sloupek-v1.stl` | distanční sloupek pod SCD41 | 4 | libovolně |

STL jsou v mm a už natočené v tiskové orientaci. Vše se tiskne bez podpor. Materiál: Prusament PETG (orange). U loga lze na výšce reliéfu (0,6 mm) přidat výměnu filamentu.

Spojovací materiál (zalisovací inserty + šrouby DIN 912):

| Spoj | Insert | Šroub |
|---|---|---|
| ESP32 → spodek | 2× M2,5×4 | 2× M2,5×6 |
| SCD41 → vršek (přes sloupky) | 4× M2,5×4 | 4× M2,5×8 |
| spodek → vršek (zespodu) | 4× M3×5,7 | 4× M3×25 |
| kryt → vršek (shora) | 4× M3×5,7 | 4× M3×12 |

Senzor SCD41 je připojený kabelem μŠup, úhlový pinový header JP2 se neosazuje (nevešel by se do krytu). Na zeď se pověsí na vrut ⌀ do 4 mm s hlavou do 8,5 mm, vyčnívající asi 3 mm.

Konvence: zdrojové soubory (STEP / CAD) + exporty pro tisk (STL / 3MF) a u nich verze v názvu, např. `node-enclosure-v2.stl`.
