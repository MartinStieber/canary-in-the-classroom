# Hardware: zapojení a jak funguje

Systém je postavený jen z hotových desek LaskaKit, takže nemá vlastní plošný spoj ani nic pájeného. Všechno zapojení jsou kabely do konektorů: baterie (JST), displej (FPC), čidlo (µŠup) a USB-C. Schémata jsou proto bloková: ukazují, co je na deskách, jak teče napájení a které piny používá firmware.

Piny ve schématech odpovídají firmwaru (`firmware/central-station`, `firmware/sensor-node`). Když se ve firmwaru změní, je potřeba upravit i `gen_schemata.py` a schémata vygenerovat znovu (viz [Úpravy schémat](#úpravy-schémat)).

---

## 1. Celý systém

![Blokové schéma systému](01_system.svg)

V každé ze tří učeben je **čidlový uzel**. Je to ESP32 DevKit se senzorem SCD41, napájený z USB adaptéru a zapnutý pořád. Uzel měří, počítá 15min trend a drží 24h historii v desetiminutových průměrech. Sám nic neposílá, jen odpovídá na dotazy.

Na chodbě visí **zobrazovací panel** (ESPink v3.6 s e-paperem a baterií). Většinu času spí v deep sleep a jednou za 10 minut se probudí. Uzlů se zeptá přes **ESP-NOW** (kanál 1), podle potřeby překreslí displej a zase usne. Komunikaci vždy začíná panel: pošle `REQ` a uzel odpoví `RESP`, případně `HIST` s historií. Spícímu panelu by totiž zprávy od uzlů nepřišly. Formát zpráv popisuje `firmware/common/let_proto.hpp`.

Jako bonus panel jednou za 6 hodin nahraje data přes školní IoT Wi-Fi (HTTPS) na **Cloudflare Worker** s databází D1. Z ní čerpá webový dashboard. V odpovědi serveru panel dostane i přesný čas.

---

## 2. Zobrazovací panel (centrála)

![Schéma zapojení panelu](02_centrala.svg)

### Napájení

- Panel běží z **Li-Pol článku 3,7 V / 4000 mAh** připojeného konektorem JST. Napětí baterie (VBAT) jde do **stabilizátoru 3,3 V**, který napájí ESP32-S3.
- **USB-C** slouží k nabíjení a nahrávání firmwaru. Nabíjecí obvod je přímo na desce, ve výchozím nastavení nabíjí proudem 400 mA (pájecí propojkou na spodní straně jde přepnout na 260 mA). Panel tedy může viset na zdi bez kabelu a nabíjí se jen občas.

### Měření baterie

- Baterie je připojená přes **odporový dělič** (poměr U_bat / U_pin = 1,77) na **GPIO9**, tedy kanál 8 převodníku ADC1. ADC1 je zvolený proto, že na rozdíl od ADC2 funguje i se zapnutou Wi-Fi.
- Firmware měří hned po probuzení, ještě před zapnutím Wi-Fi a displeje, aby baterie nebyla zatížená. Napětí je průměr 16 vzorků.
- Ochrana baterie: pod **3,40 V** panel jednou zobrazí výzvu k nabití a dál jen spí, bez rádia a bez překreslování. Normální provoz se obnoví až po nabití nad **3,60 V** (hystereze). Pod 3,60 V se také nenahrává na cloud.

### Displej

- E-paper **GDEM075F53** (7,5″, 800 × 480 px, černá, bílá, červená a žlutá) je připojený plochým kabelem do konektoru FPC na desce.
- Data jdou po **SPI** (SPI2, 10 MHz):

  | Signál | GPIO | Směr | Význam |
  |---|---|---|---|
  | MOSI | 11 | ESP → displej | data |
  | SCLK | 12 | ESP → displej | hodiny SPI |
  | CS | 10 | ESP → displej | výběr čipu |
  | DC | 48 | ESP → displej | příkaz / data |
  | RST | 45 | ESP → displej | reset řadiče |
  | BUSY | 38 | displej → ESP | řadič pracuje (překreslení trvá 12–20 s) |

- **Napájení displeje spíná tranzistor** na desce, ovládaný z **GPIO47** (HIGH = zapnuto). Stejný tranzistor napájí i konektory µŠup na ESPinku, které nepoužíváme. Displej je zapnutý jen během překreslení. Před deep sleep ho firmware vypne a GPIO47 podrží v LOW (`gpio_hold_en`), takže ve spánku displej nebere nic. Obraz na e-paperu zůstane i bez napájení.

### Rádio

ESP-NOW i Wi-Fi pro nahrávání používají stejnou anténu ESP32-S3, ale nikdy neběží současně s displejem. Pořadí v jednom probuzení je:

1. změřit baterii,
2. zapnout rádio, zeptat se uzlů (ESP-NOW), vypnout rádio,
3. pokud je důvod (každý 3. cyklus, tedy po 30 min, nebo když se změní kategorie některé učebny), zapnout displej a překreslit ho,
4. jednou za 6 h vypnout displej a nahrát data na cloud (Wi-Fi),
5. vypnout displej a usnout tak, aby další probuzení přišlo 10 min po tomto.

Proudové špičky rádia a displeje se tak nesčítají.

### Odběr (změřeno 2. 12. 2026)

Měřeno na bočníku: ve spánku asi **25 µA**, jeden cyklus s překreslením asi **0,31 mAh** (špička asi 327 mA hned po probuzení, potom asi 51 mA po dobu 22 s). Výpočet výdrže je v kapitole „Energetická bilance“ v [README centrální stanice](../firmware/central-station/README.md).

---

## 3. Čidlový uzel

![Schéma zapojení uzlu](03_uzel.svg)

### Napájení

- Uzel napájí **USB adaptér 5 V** přes konektor USB-C na desce. Baterii nemá a je zapnutý pořád, aby mohl kdykoli odpovědět panelu.
- Na desce jsou **dva stabilizátory 3,3 V**:
  - první napájí ESP32 a běží trvale,
  - druhý napájí **konektor µŠup** (a tím čidlo) a zapíná se pinem **EN z GPIO2**. Firmware hned po startu nastaví GPIO2 do HIGH a 100 ms počká, než čidlo naběhne. Bez toho by SCD41 nemělo napájení a na I²C by neodpovídalo.

### Čidlo SCD41

- Připojené kabelem µŠup (JST-SH, 4 piny: 3V3, GND, SDA, SCL), nic se nepájí.
- Komunikuje po **I²C**: SDA = **GPIO21**, SCL = **GPIO22**, 100 kHz, adresa čidla **0x62**.
- Měří CO₂ (fotoakustickým NDIR), teplotu a vlhkost, nový vzorek dává každých 5 s. Když 30 s nepřijde platný vzorek, firmware měření znovu spustí, od druhého pokusu i s resetem sběrnice I²C; pokusy se opakují s rostoucím odstupem (nejvýše po 5 min). Celá deska se nerestartuje, protože by přišla o 24h historii v RAM.
- ESP32 se za provozu (hlavně kvůli Wi-Fi) zahřívá. Proto je SCD41 v krabičce **tepelně oddělené** od desky a má vlastní větrání, jinak by ukazovalo vyšší teplotu a nižší vlhkost.

### Rádio

Uzel poslouchá na ESP-NOW (kanál 1) a odpovídá jen panelu. Svůj `node_id` pozná podle MAC adresy, kterou má uvedenou v `firmware/common/let_proto.hpp`. Deska s neznámou MAC neodpovídá.

---

## Soubory

| Soubor | Obsah |
|---|---|
| `01_system.svg` / `.png` | celý systém: uzly, panel, cloud |
| `02_centrala.svg` / `.png` | zobrazovací panel: ESPink v3.6, e-paper, baterie, piny |
| `03_uzel.svg` / `.png` | čidlový uzel: ESP32-DEVKit + SCD41, piny |
| `gen_schemata.py` | generátor všech tří SVG |

SVG je do dokumentace (dá se zvětšovat bez ztráty kvality), PNG je na rychlý náhled.

## Úpravy schémat

Schémata se nekreslí ručně, generuje je `gen_schemata.py`:

```bash
cd hardware
python3 gen_schemata.py                       # přepíše 01–03 *.svg
for f in 0*.svg; do rsvg-convert -z 1.5 "$f" -o "${f%.svg}.png"; done   # PNG náhledy
```

Skript potřebuje jen Python 3. Pro PNG je potřeba `rsvg-convert` (balíček `librsvg2-bin`).
