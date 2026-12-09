"""Generátor blokových schémat zapojení (SVG) pro canary-in-the-classroom.

Spuštění: python3 gen_schemata.py  (PNG: rsvg-convert -z 1.5 X.svg -o X.png)
"""
from pathlib import Path

OUT = Path(__file__).parent

FONT = "DejaVu Sans, Arial, Helvetica, sans-serif"
C = {
    "mcu": ("#E8F0FE", "#3B6FD8"),
    "periph": ("#E9F6EC", "#2E8B57"),
    "power": ("#FFF3E0", "#D9821C"),
    "cloud": ("#F3E8FD", "#8E44AD"),
    "neutral": ("#F4F4F4", "#666666"),
}
INK = "#222222"
MUTED = "#666666"


class Svg:
    def __init__(self, w, h, title):
        self.w, self.h = w, h
        self.parts = []
        self.title = title

    def add(self, s):
        self.parts.append(s)

    def text(self, x, y, s, size=13, weight="normal", anchor="middle", color=INK, italic=False):
        style = ' font-style="italic"' if italic else ""
        self.add(f'<text x="{x}" y="{y}" font-size="{size}" font-weight="{weight}" '
                 f'text-anchor="{anchor}" fill="{color}"{style}>{s}</text>')

    def box(self, x, y, w, h, title, lines=(), kind="mcu", title_size=14, rx=8):
        fill, stroke = C[kind]
        self.add(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{rx}" '
                 f'fill="{fill}" stroke="{stroke}" stroke-width="2"/>')
        n = 1 + len(lines)
        line_h = 17
        total = title_size + 4 + (n - 1) * line_h
        ty = y + h / 2 - total / 2 + title_size
        self.text(x + w / 2, ty, title, size=title_size, weight="bold")
        for i, ln in enumerate(lines):
            self.text(x + w / 2, ty + 6 + (i + 1) * line_h - 4, ln, size=12, color="#333")

    def frame(self, x, y, w, h, label, bottom=False):
        self.add(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="12" fill="none" '
                 f'stroke="#888" stroke-width="1.5" stroke-dasharray="7 5"/>')
        ly = y + h - 12 if bottom else y + 20
        self.text(x + 12, ly, label, size=13, weight="bold", anchor="start", color="#555")

    def line(self, pts, color=INK, width=2, dash=None, end=True, start=False):
        d = " ".join(f"{'M' if i == 0 else 'L'}{x},{y}" for i, (x, y) in enumerate(pts))
        dash_attr = f' stroke-dasharray="{dash}"' if dash else ""
        mid = color.lstrip("#")
        m_end = f' marker-end="url(#a{mid})"' if end else ""
        m_start = f' marker-start="url(#s{mid})"' if start else ""
        self.add(f'<path d="{d}" fill="none" stroke="{color}" stroke-width="{width}"'
                 f'{dash_attr}{m_end}{m_start}/>')

    def label(self, x, y, s, size=11.5, anchor="middle", color=INK, bg=True, weight="normal"):
        if bg:
            wpx = len(s) * size * 0.58 + 8
            bx = {"middle": x - wpx / 2, "start": x - 4, "end": x - wpx + 4}[anchor]
            self.add(f'<rect x="{bx:.1f}" y="{y - size - 1}" width="{wpx:.1f}" height="{size + 7}" '
                     f'rx="3" fill="white" fill-opacity="0.92"/>')
        self.text(x, y, s, size=size, anchor=anchor, color=color, weight=weight)

    def render(self, colors):
        markers = []
        for col in colors:
            mid = col.lstrip("#")
            markers.append(
                f'<marker id="a{mid}" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" '
                f'markerHeight="7" orient="auto"><path d="M0,0 L10,5 L0,10 z" fill="{col}"/></marker>')
            markers.append(
                f'<marker id="s{mid}" viewBox="0 0 10 10" refX="1" refY="5" markerWidth="7" '
                f'markerHeight="7" orient="auto"><path d="M10,0 L0,5 L10,10 z" fill="{col}"/></marker>')
        head = (f'<svg xmlns="http://www.w3.org/2000/svg" width="{self.w}" height="{self.h}" '
                f'viewBox="0 0 {self.w} {self.h}" font-family="{FONT}">\n'
                f'<title>{self.title}</title>\n<defs>{"".join(markers)}</defs>\n'
                f'<rect width="100%" height="100%" fill="white"/>\n')
        return head + "\n".join(self.parts) + "\n</svg>\n"


PWR = "#D9821C"
GND = "#555555"
SIG = "#3B6FD8"
RF = "#8E44AD"
I2C = "#2E8B57"
ALL = [PWR, GND, SIG, RF, I2C, INK]


def legend(s, x, y, items):
    for i, (col, dash, txt) in enumerate(items):
        yy = y + i * 20
        da = f' stroke-dasharray="{dash}"' if dash else ""
        s.add(f'<line x1="{x}" y1="{yy}" x2="{x + 34}" y2="{yy}" stroke="{col}" stroke-width="2.5"{da}/>')
        s.text(x + 42, yy + 4, txt, size=12, anchor="start", color="#333")


# ---------------------------------------------------------------- 1) systém
def system():
    s = Svg(1160, 560, "Blokové schéma systému – Monitor kvality vzduchu v učebnách")
    s.text(580, 34, "Blokové schéma systému", size=20, weight="bold")
    s.text(580, 56, "3 čidlové uzly v učebnách · 1 bateriový zobrazovací panel · volitelný cloud",
           size=13, color=MUTED)

    rooms = ["Učebna 1", "Učebna 2", "Učebna 3"]
    for i, r in enumerate(rooms):
        y = 90 + i * 140
        s.frame(30, y, 380, 120, f"{r} · čidlový uzel {i + 1}")
        s.box(50, y + 34, 100, 70, "USB 5 V", ["adaptér 230 V"], kind="power", title_size=13)
        s.box(185, y + 34, 105, 70, "ESP32", ["DevKit"], kind="mcu", title_size=13)
        s.box(320, y + 34, 75, 70, "SCD41", ["CO₂, T, RH"], kind="periph", title_size=13)
        s.line([(150, y + 69), (183, y + 69)], color=PWR)
        s.line([(290, y + 69), (318, y + 69)], color=I2C, end=True, start=True)
        s.label(304, y + 58, "I²C", size=10.5, color=I2C)
        # ESP-NOW link k panelu
        s.line([(475, y + 60), (412, y + 60)], color=RF, dash="7 5")

    s.line([(475, 150), (475, 430)], color=RF, dash="7 5", end=False)
    s.line([(475, 195), (558, 195)], color=RF, dash="7 5")
    s.label(475, 88, "ESP-NOW, kanál 1", size=12, color=RF, weight="bold", anchor="start")
    s.label(475, 106, "panel → REQ, uzel → RESP / HIST", size=11, color=RF, anchor="start")

    # panel
    s.frame(540, 120, 300, 280, "Zobrazovací panel (centrála)")
    s.box(560, 160, 260, 70, "LaskaKit ESPink v3.6", ["ESP32-S3 · deep sleep, buzení á 10 min"],
          kind="mcu", title_size=14)
    s.box(560, 300, 125, 80, "E-paper 7,5″", ["800 × 480", "4 barvy"], kind="periph", title_size=13)
    s.box(700, 300, 120, 80, "Li-Pol", ["3,7 V", "4000 mAh"], kind="power", title_size=13)
    s.line([(622, 232), (622, 298)], color=SIG)
    s.label(622, 270, "SPI", size=11, color=SIG)
    s.line([(760, 298), (760, 232)], color=PWR)
    s.label(760, 270, "VBAT", size=11, color=PWR)

    # cloud
    s.frame(900, 120, 230, 280, "Cloud (bonus)")
    s.box(920, 160, 190, 70, "Wi-Fi AP", ["IoT síť školy"], kind="neutral", title_size=13)
    s.box(920, 250, 190, 60, "Cloudflare Worker", ["+ databáze D1"], kind="cloud", title_size=13)
    s.box(920, 330, 190, 55, "Webový dashboard", [], kind="cloud", title_size=13)
    s.line([(822, 195), (918, 195)], color=RF, dash="7 5")
    s.label(870, 186, "HTTPS POST", size=10.5, color=RF)
    s.label(870, 214, "á 6 h", size=10.5, color=RF)
    s.line([(1015, 232), (1015, 248)], color=RF)
    s.line([(1015, 312), (1015, 328)], color=INK)

    legend(s, 40, 520, [(PWR, None, "napájení"), (I2C, None, "I²C")])
    legend(s, 240, 520, [(SIG, None, "SPI"), (RF, "7 5", "rádiové spojení (2,4 GHz)")])
    s.text(1130, 540, "canary-in-the-classroom · LET 2026", size=11, anchor="end", color="#999")
    return s


# ---------------------------------------------------------------- 2) centrála
def central():
    s = Svg(1180, 600, "Schéma zapojení – zobrazovací panel (centrála)")
    s.text(590, 34, "Zobrazovací panel (centrála) – blokové schéma zapojení", size=20, weight="bold")
    s.text(590, 56, "LaskaKit ESPink v3.6 + e-paper GDEM075F53 + Li-Pol 4000 mAh", size=13, color=MUTED)

    # externí napájení
    s.box(30, 110, 150, 70, "USB-C", ["5 V: nabíjení,", "programování"], kind="power", title_size=13)
    s.box(30, 330, 150, 80, "Li-Pol článek", ["3,7 V · 4000 mAh", "konektor JST"], kind="power",
          title_size=13)

    # deska
    s.frame(240, 80, 560, 450, "LaskaKit ESPink v3.6", bottom=True)
    s.box(265, 110, 150, 70, "Nabíjecí obvod", ["Li-Pol, součást desky", "proud 400 mA"], kind="power", title_size=13)
    s.box(265, 220, 150, 70, "Stabilizátor", ["3,3 V (na desce)"], kind="power", title_size=13)
    s.box(265, 400, 150, 70, "Dělič napětí", ["U_bat / U_pin = 1,77"], kind="power", title_size=13)
    s.box(470, 180, 140, 250, "ESP32-S3", ["MCU", "Wi-Fi 2,4 GHz"], kind="mcu", title_size=16)
    s.box(650, 105, 140, 77, "Tranzistor", ["spíná napájení", "e-paperu a µŠup"], kind="power", title_size=13)
    s.box(715, 260, 70, 190, "FPC", ["konektor", "displeje"], kind="neutral", title_size=13)

    # napájecí cesty
    s.line([(182, 145), (263, 145)], color=PWR)
    s.label(222, 138, "VBUS", size=10.5, color=PWR)
    s.line([(340, 182), (340, 218)], color=PWR)
    s.label(340, 202, "VBAT", size=10.5, color=PWR)
    s.line([(182, 370), (220, 370), (220, 160), (263, 160)], color=PWR, start=True)
    s.line([(220, 255), (263, 255)], color=PWR)
    s.line([(220, 370), (220, 435), (263, 435)], color=PWR)
    s.label(200, 300, "VBAT", size=10.5, color=PWR)
    s.line([(417, 255), (468, 255)], color=PWR)
    s.label(442, 247, "3V3", size=10.5, color=PWR)
    s.line([(417, 435), (450, 435), (450, 400), (468, 400)], color=SIG)
    s.label(340, 490, "→ GPIO9 · ADC1_CH8", size=10.5, color=SIG)

    # spínač displeje
    s.line([(580, 178), (580, 143), (648, 143)], color=SIG)
    s.label(590, 132, "GPIO47", size=10.5, color=SIG, anchor="start")
    s.line([(750, 184), (750, 258)], color=PWR)
    s.label(750, 224, "VCC", size=10.5, color=PWR)

    # SPI + řídicí signály ESP32 -> FPC
    sig = [("MOSI · GPIO11", False), ("SCLK · GPIO12", False), ("CS · GPIO10", False),
           ("DC · GPIO48", False), ("RST · GPIO45", False), ("BUSY · GPIO38", True)]
    for i, (name, inbound) in enumerate(sig):
        y = 280 + i * 26
        if inbound:
            s.line([(713, y), (612, y)], color=SIG)
        else:
            s.line([(612, y), (713, y)], color=SIG)
        s.text(660, y - 4, name.replace(" · ", " "), size=9.5, color=SIG)

    # displej
    s.box(870, 230, 270, 250, "E-paper GDEM075F53", ["7,5″ · 800 × 480 px", "černá, bílá, červená, žlutá",
                                                     "", "překreslení 12–20 s", "bez napájení drží obraz"],
          kind="periph", title_size=14)
    s.line([(787, 355), (868, 355)], color=INK, width=4, end=False)
    s.label(828, 345, "FPC kabel", size=10.5)

    # signálová tabulka u displeje
    s.text(870, 515, "SPI2_HOST, 10 MHz · BUSY je vstup do ESP32", size=11.5, anchor="start", color="#333")

    # anténa
    s.line([(500, 178), (500, 112)], color=RF, end=False)
    s.add(f'<path d="M485,98 L500,112 L515,98" fill="none" stroke="{RF}" stroke-width="2"/>')
    s.label(478, 100, "ESP-NOW kanál 1 + Wi-Fi (HTTPS)", size=11, color=RF, anchor="end")

    legend(s, 40, 548, [(PWR, None, "napájení"), (SIG, None, "signál / data")])
    legend(s, 240, 548, [(RF, None, "anténa (2,4 GHz)"), (INK, None, "kabel displeje")])
    s.text(1150, 585, "piny: firmware/central-station (EPD_CONFIG_ESPINK_V3, main.cpp)", size=11,
           anchor="end", color="#999")
    return s


# ---------------------------------------------------------------- 3) uzel
def node():
    s = Svg(1100, 470, "Schéma zapojení – čidlový uzel")
    s.text(550, 34, "Čidlový uzel – blokové schéma zapojení", size=20, weight="bold")
    s.text(550, 56, "LaskaKit ESP32-DEVKit + LaskaKit SCD41 přes konektor µŠup · 3 kusy (1 na učebnu)",
           size=13, color=MUTED)

    s.box(30, 160, 150, 80, "USB adaptér", ["230 V → 5 V"], kind="power", title_size=13)

    s.frame(230, 90, 565, 300, "LaskaKit ESP32-DEVKit", bottom=True)
    s.box(255, 160, 110, 80, "USB-C", ["konektor"], kind="neutral", title_size=13)
    s.box(250, 290, 120, 70, "Stabilizátor", ["3,3 V pro ESP32"], kind="power", title_size=13)
    s.box(420, 140, 150, 210, "ESP32", ["MCU", "Wi-Fi 2,4 GHz", "napájen trvale"], kind="mcu",
          title_size=16)
    s.box(612, 130, 128, 80, "Stabilizátor", ["3,3 V pro µŠup", "EN ← GPIO2"], kind="power", title_size=13)
    s.box(645, 250, 90, 110, "µŠup", ["konektor", "JST-SH 4p"], kind="neutral", title_size=13)

    s.line([(182, 200), (253, 200)], color=PWR)
    s.label(218, 192, "5 V", size=10.5, color=PWR)
    s.line([(310, 242), (310, 288)], color=PWR)
    s.label(310, 268, "5 V", size=10.5, color=PWR)
    s.line([(372, 325), (418, 325)], color=PWR)
    s.label(392, 317, "3V3", size=10.5, color=PWR)
    s.line([(780, 170), (742, 170)], color=PWR)
    s.label(762, 162, "5 V", size=10.5, color=PWR)

    s.line([(572, 170), (610, 170)], color=SIG)
    s.label(591, 162, "GPIO2", size=10.5, color=SIG)
    s.line([(690, 212), (690, 248)], color=PWR)
    s.label(690, 232, "3V3", size=10.5, color=PWR)

    s.line([(572, 280), (643, 280)], color=I2C, start=True)
    s.label(607, 272, "SDA · GPIO21", size=10, color=I2C)
    s.line([(572, 320), (643, 320)], color=I2C)
    s.label(607, 312, "SCL · GPIO22", size=10, color=I2C)

    s.box(860, 200, 220, 150, "SCD41", ["CO₂ (fotoakustické NDIR)", "teplota, vlhkost",
                                        "I²C adresa 0x62"], kind="periph", title_size=16)
    s.line([(737, 305), (858, 305)], color=INK, width=4, end=False)
    s.label(824, 296, "kabel µŠup", size=10.5)
    s.text(824, 324, "3V3, GND,", size=9.5, color="#333")
    s.text(824, 337, "SDA, SCL", size=9.5, color="#333")

    s.text(970, 380, "v krabičce tepelně oddělen od ESP32", size=11.5, color="#333", italic=True)

    # anténa
    s.line([(495, 138), (495, 110)], color=RF, end=False)
    s.add(f'<path d="M480,98 L495,112 L510,98" fill="none" stroke="{RF}" stroke-width="2"/>')
    s.label(520, 112, "ESP-NOW kanál 1 (odpovídá panelu)", size=11, color=RF, anchor="start")

    legend(s, 40, 420, [(PWR, None, "napájení"), (SIG, None, "řídicí signál (EN)")])
    legend(s, 240, 420, [(I2C, None, "I²C"), (RF, None, "anténa (2,4 GHz)")])
    s.text(1070, 455, "piny: firmware/sensor-node/src/main.cpp", size=11, anchor="end", color="#999")
    return s


for name, fn in [("01_system", system), ("02_centrala", central), ("03_uzel", node)]:
    (OUT / f"{name}.svg").write_text(fn().render(ALL), encoding="utf-8")
    print("ok", name)
