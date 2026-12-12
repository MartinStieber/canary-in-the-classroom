# 🐤 canary-in-the-classroom

Monitor kvality vzduchu v učebnách (projekt do předmětu LET).
Jako kanárek v dole: dřív než se začneme dusit, dá vědět, že je čas otevřít okno.

## Jak to funguje

```
 [sensor-node] ◄──┐
 [sensor-node] ◄──┼── ESP-NOW dotaz ──  [central-station / panel s e-inkem]
 [sensor-node] ◄──┘   (panel se probudí, zeptá se, překreslí, usne)
```

- **sensor-node** (ESP32 + SCD41, z USB): měří CO₂, teplotu a vlhkost, počítá trend a historii 24 h a odpovídá na dotazy panelu.
- **central-station** (ESPink v3.6 + e-paper 7,5", baterie): většinu času spí, periodicky si vyžádá data od uzlů a zobrazí je.
- **server-dashboard** (Cloudflare Worker + D1): panel mu jednou za několik hodin pošle data, server je uloží pro analýzu a vrátí čas. Dashboard ukazuje stav učeben, analýzu, export a v Nastavení → Diagnostika i kdy a proč se uzly restartovaly.
- Iniciátorem komunikace je vždy panel. Definice protokolů (ESP-NOW i HTTP) jsou v `firmware/common/`.

## Struktura repa

| Složka | Obsah |
|---|---|
| `firmware/central-station/` | Firmware centrální stanice |
| `firmware/sensor-node/` | Firmware měřicí jednotky |
| `firmware/server-dashboard/` | Server a dashboard (Cloudflare Worker + D1) |
| `firmware/common/` | Sdílený protokol a konstanty (jediný zdroj pravdy): ESP-NOW panel ↔ uzel, HTTP panel ↔ server |
| `hardware/` | Schémata zapojení |
| `models/` | 3D modely krabiček pro tisk (STL), po složkách `central-station/` a `sensor-node/` |
| `docs/` | Zadání, technická dokumentace, rendery krabiček |
| `presentation/` | Prezentace |

## Tým

| Role | Kdo |
|---|---|
| Vedoucí týmu, integrace a architektura systému | Martin Stieber |
| Firmware | Martin Stieber, Jakub Oriniak |
| Nasazení systému | Adrian Jiřík |
| Analýza dat | Martin Vašíček, Štěpán Velc, Sebastian Černý |
| Mechanická konstrukce a 3D tisk | David Vavroušek, Štěpán Zelníček |
| Dokumentace | Vladimíra Rošteková, Kateřina Hoffmannová |
| Prezentace | Romana Seidlerová |


## Jak buildit

Viz README v jednotlivých složkách firmwaru.

## Pravidla práce s gitem

Viz [CONTRIBUTING.md](CONTRIBUTING.md).
