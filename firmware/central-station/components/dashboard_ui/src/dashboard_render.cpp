/**
 * @file dashboard_render.cpp
 * @brief Rozvržení a kreslení dashboardu.
 *
 * Obrazovka 800x480:
 *
 *   +--------------------------------------------------+
 *   | záhlaví: nadpis, výměny, baterie                 |
 *   +----------------+----------------+----------------+
 *   | dlaždice       | dlaždice       | dlaždice       |
 *   | (aktuální      | (...)          | (...)          |
 *   |  hodnoty)      |                |                |
 *   +----------------+----------------+----------------+
 *   | graf CO2 24 h  | graf CO2 24 h  | graf CO2 24 h  |
 *   +----------------+----------------+----------------+
 */
#include "dashboard_render.hpp"

#include <cstdio>
#include <ctime>

#include "epd_fonts.h"

namespace dash {
namespace {

/* -------------------------------------------------------------- rozvržení */

constexpr int kHeaderH = 40;
constexpr int kColW = EPD_WIDTH / static_cast<int>(kRoomCount);     /* 266 px */
constexpr int kGap = 6;                             /* mezera mezi sloupci */
constexpr int kTileY = kHeaderH + kGap;
constexpr int kTileH = 250;
constexpr int kChartY = kTileY + kTileH + 2;
constexpr int kChartH = EPD_HEIGHT - kChartY - 2;

/* ------------------------------------------------------------ prahy zobrazení */

constexpr int kBatteryLowPct = 20;                  /* pod touto hodnotou žlutý text */
constexpr int kTrendSlowPpm = 40;                   /* nad: šikmá šipka */
constexpr int kTrendFastPpm = 150;                  /* nad: svislá šipka */
constexpr int kChartMaxPpm = 2000;                  /* horní okraj grafu */

/** Síla signálu: od jakého RSSI [dBm] svítí kolik čárek (1 až 4). */
constexpr int kRssiBarDbm[] = { -90, -80, -70, -60 };
constexpr int kRssiBars = sizeof(kRssiBarDbm) / sizeof(kRssiBarDbm[0]);
constexpr int kRssiWeakBars = 1;                    /* do: čárky červeně */

/* -------------------------------------------------------------------- texty */

/** Všechny texty na displeji v jednom jazyce. Formátovací řetězce pro snprintf. */
struct Strings {
    const char *title;
    const char *catNoData, *catOk, *catWarn, *catLimit;
    const char *signal[kRssiBars + 1];      /* podle počtu čárek 0 až 4 */
    const char *offline, *sensorError;
    const char *lastSeen;                   /* %s = datum a čas */
    const char *trend;                      /* %s šipka, %+d ppm */
    const char *header;                     /* %u ok, %u chyb, %s V, %d % */
    const char *climate;                    /* %s °C, %s % */
    const char *axisStart, *axisMid, *axisNow;
    const char *chargeTitle, *chargeVolts, *chargeHint;  /* chargeVolts: %s = napětí */
    char decimalSep;
    bool czechDate;                         /* "27. 11. v 9:42" místo "27 Nov 9:42" */
};

constexpr Strings kStringsCs = {
    .title = "Kvalita vzduchu v učebnách",
    .catNoData = "BEZ DAT", .catOk = "V POŘÁDKU", .catWarn = "VYVĚTRAT", .catLimit = "NAD LIMITEM",
    .signal = { "téměř bez signálu", "slabý signál", "dostatečný signál", "dobrý signál", "výborný signál" },
    .offline = "odpojeno", .sensorError = "chyba čidla",
    .lastSeen = "naposledy viděn %s",
    .trend = "ppm CO₂   %s %+d / 15 min",
    .header = "výměny %u ✓  %u ✗   baterie %s V %d %%",
    .climate = "%s °C   %s %%",
    .axisStart = "−24 h", .axisMid = "−12 h", .axisNow = "teď",
    .chargeTitle = "NABIJTE BATERII",
    .chargeVolts = "napětí %s V · panel je v bezpečném režimu",
    .chargeHint = "připojte USB-C nabíječku",
    .decimalSep = ',',
    .czechDate = true,
};

constexpr Strings kStringsEn = {
    .title = "Air quality in classrooms",
    .catNoData = "NO DATA", .catOk = "GOOD", .catWarn = "VENTILATE", .catLimit = "ABOVE LIMIT",
    .signal = { "almost no signal", "weak signal", "fair signal", "good signal", "excellent signal" },
    .offline = "offline", .sensorError = "sensor error",
    .lastSeen = "last seen %s",
    .trend = "ppm CO₂   %s %+d / 15 min",
    .header = "exchanges %u ✓  %u ✗   battery %s V %d%%",
    .climate = "%s °C   %s%%",
    .axisStart = "−24 h", .axisMid = "−12 h", .axisNow = "now",
    .chargeTitle = "CHARGE THE BATTERY",
    .chargeVolts = "voltage %s V · the panel is in safe mode",
    .chargeHint = "connect a USB-C charger",
    .decimalSep = '.',
    .czechDate = false,
};

const Strings &stringsFor(Language language)
{
    return language == Language::En ? kStringsEn : kStringsCs;
}

/* ------------------------------------------------------------------ pomocné */

/** Vzhled dlaždice podle kategorie učebny. */
struct TileStyle {
    epd_color_t bg, fg;
    const char *label;
};

TileStyle tileStyle(const Room &room, const Strings &s)
{
    switch (categoryOf(room)) {
    case Category::Limit: return { EPD_RED, EPD_WHITE, s.catLimit };
    case Category::Warn:  return { EPD_YELLOW, EPD_BLACK, s.catWarn };
    case Category::Ok:    return { EPD_WHITE, EPD_BLACK, s.catOk };
    default:              return { EPD_WHITE, EPD_BLACK, s.catNoData };
    }
}

/** Zapíše číslo s daným počtem desetinných míst a s oddělovačem podle jazyka. */
void formatDecimal(char *buf, size_t n, float value, int decimals, const Strings &s)
{
    snprintf(buf, n, "%.*f", decimals, value);
    for (char *p = buf; *p; p++) {
        if (*p == '.') *p = s.decimalSep;
    }
}

/**
 * Zapíše místní datum a čas ("27. 11. v 9:42" / "27 Nov 9:42"). Časové pásmo
 * se bere z TZ, kterou nastavuje aplikace (setenv + tzset), jinak je to UTC.
 */
void formatDateTime(char *buf, size_t n, std::uint32_t unixTime, const Strings &s)
{
    static constexpr const char *kMonths[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    const std::time_t t = static_cast<std::time_t>(unixTime);
    std::tm tm{};
    localtime_r(&t, &tm);
    if (s.czechDate) {
        snprintf(buf, n, "%d. %d. v %d:%02d", tm.tm_mday, tm.tm_mon + 1, tm.tm_hour, tm.tm_min);
    } else {
        snprintf(buf, n, "%d %s %d:%02d", tm.tm_mday, kMonths[tm.tm_mon % 12], tm.tm_hour, tm.tm_min);
    }
}

/** Zapíše místní čas ("7:20"). */
void formatTime(char *buf, size_t n, std::uint32_t unixTime)
{
    const std::time_t t = static_cast<std::time_t>(unixTime);
    std::tm tm{};
    localtime_r(&t, &tm);
    snprintf(buf, n, "%d:%02d", tm.tm_hour, tm.tm_min);
}

/** true, pokud je data.nowUnix platný čas. */
bool hasTime(const DashboardData &data)
{
    return data.nowUnix >= kMinValidUnixTime;
}

/** Počet svítících čárek signálu (0 až kRssiBars). */
int signalBars(int rssiDbm)
{
    int bars = 0;
    while (bars < kRssiBars && rssiDbm >= kRssiBarDbm[bars]) bars++;
    return bars;
}

const char *trendArrow(int trendPpm)
{
    if (trendPpm > kTrendFastPpm)  return "↑";
    if (trendPpm > kTrendSlowPpm)  return "↗";
    if (trendPpm < -kTrendFastPpm) return "↓";
    if (trendPpm < -kTrendSlowPpm) return "↘";
    return "→";
}

/** Jeden řádek textu vycentrovaný na výšku v zadaném obdélníku. */
void drawLabel(epd_canvas_t *c, int x, int y, int w, int h, const char *text,
               const epd_font_t *font, epd_color_t color, epd_halign_t align)
{
    epd_gfx_text_box(c, x, y, w, h, text, font, color, align, EPD_ALIGN_MIDDLE);
}

/* ------------------------------------------------------------------ záhlaví */

void drawHeader(epd_canvas_t *c, const DashboardData &data, const Strings &s)
{
    epd_gfx_fill_rect(c, 0, 0, c->width, kHeaderH, EPD_BLACK);
    const char *title = s.title;
    drawLabel(c, 12, 0, 400, kHeaderH, title, &epd_font_inter_bold_20, EPD_WHITE, EPD_ALIGN_LEFT);

    char volts[16], buf[96];

    /* čas aktualizace hned za nadpisem, jen se synchronizovanými hodinami */
    if (hasTime(data)) {
        formatDateTime(buf, sizeof(buf), data.nowUnix, s);
        const int x = 12 + epd_text_width(&epd_font_inter_bold_20, title) + 14;
        drawLabel(c, x, 0, 200, kHeaderH, buf, &epd_font_inter_regular_16, EPD_WHITE, EPD_ALIGN_LEFT);
    }
    formatDecimal(volts, sizeof(volts), data.battery.voltageV, 2, s);
    snprintf(buf, sizeof(buf), s.header,
             static_cast<unsigned>(data.exchanges.ok), static_cast<unsigned>(data.exchanges.failed),
             volts, data.battery.percent);
    drawLabel(c, 0, 0, c->width - 12, kHeaderH, buf, &epd_font_inter_regular_16,
              data.battery.percent < kBatteryLowPct ? EPD_YELLOW : EPD_WHITE, EPD_ALIGN_RIGHT);
}

/* ----------------------------------------------------------------- dlaždice */

/** Spodní řádek dlaždice: [y, y + kFooterH). */
constexpr int kFooterY = 218;
constexpr int kFooterH = 26;

/**
 * Ikona signálu (stoupající čárky) a slovní hodnocení, vycentrované v řádku
 * [x, x + w) x [y, y + h). Svítící čárky jsou plné, ostatní jen obrys;
 * slabý signál je červený (kromě červené dlaždice).
 */
void drawSignal(epd_canvas_t *c, int x, int y, int w, int h, int rssiDbm, const TileStyle &cat,
                const Strings &s)
{
    constexpr int barW = 5, barGap = 3, barStep = 4, barMinH = 6;
    constexpr int iconW = kRssiBars * barW + (kRssiBars - 1) * barGap;
    constexpr int iconH = barMinH + (kRssiBars - 1) * barStep;
    constexpr int textGap = 8;

    const int bars = signalBars(rssiDbm);
    const char *label = s.signal[bars];
    const epd_font_t *font = &epd_font_inter_regular_16;

    const int groupW = iconW + textGap + epd_text_width(font, label);
    const int left = x + (w - groupW) / 2;
    const int bottom = y + (h + iconH) / 2;          /* ikona vycentrovaná na výšku */

    const epd_color_t on = bars <= kRssiWeakBars && cat.bg != EPD_RED ? EPD_RED : cat.fg;
    for (int i = 0; i < kRssiBars; i++) {
        const int bx = left + i * (barW + barGap);
        const int bh = barMinH + i * barStep;
        if (i < bars) epd_gfx_fill_rect(c, bx, bottom - bh, barW, bh, on);
        else          epd_gfx_rect(c, bx, bottom - bh, barW, bh, cat.fg);
    }

    drawLabel(c, left + iconW + textGap, y, w, h, label, font, on, EPD_ALIGN_LEFT);
}

/** Spodní řádek: síla signálu u odpovídajícího uzlu, jinak kdy byl naposledy viděn. */
void drawTileFooter(epd_canvas_t *c, int x, int y, int w, const Room &room, const TileStyle &cat,
                    const Strings &s)
{
    if (room.status() != Room::Status::Offline) {
        if (room.rssiDbm() != kRssiUnknown) {
            drawSignal(c, x, y + kFooterY, w, kFooterH, room.rssiDbm(), cat, s);
        }
        return;
    }

    if (room.lastSeenUnix() != 0) {
        char when[32], buf[64];
        formatDateTime(when, sizeof(when), room.lastSeenUnix(), s);
        snprintf(buf, sizeof(buf), s.lastSeen, when);
        drawLabel(c, x, y + kFooterY, w, kFooterH, buf,
                  &epd_font_inter_regular_16, cat.fg, EPD_ALIGN_CENTER);
    }
}

/** Obsah dlaždice bez platného měření. */
void drawTileNoData(epd_canvas_t *c, int x, int y, int w, const Room &room, const Strings &s)
{
    const bool sensorError = room.status() == Room::Status::SensorError;

    drawLabel(c, x, y + 40, w, 120, sensorError ? s.sensorError : s.offline,
              &epd_font_inter_bold_32, EPD_RED, EPD_ALIGN_CENTER);
}

/** Obsah dlaždice s platným měřením. */
void drawTileValues(epd_canvas_t *c, int x, int y, int w,
                    const Measurement &m, const TileStyle &cat, const Strings &s)
{
    char buf[64];

    /* velké CO2: číslice vysoké 71 px = 14,5 mm, čitelné ze 3 m */
    snprintf(buf, sizeof(buf), "%u", m.co2Ppm);
    drawLabel(c, x, y + 40, w, 110, buf, &epd_font_digits_96, cat.fg, EPD_ALIGN_CENTER);

    /* jednotka a trend */
    snprintf(buf, sizeof(buf), s.trend, trendArrow(m.co2TrendPpm), m.co2TrendPpm);
    drawLabel(c, x, y + 150, w, 28, buf, &epd_font_inter_bold_16, cat.fg, EPD_ALIGN_CENTER);

    epd_gfx_hline(c, x + 14, y + 184, w - 28, cat.fg);

    /* teplota a vlhkost */
    char temperature[16], humidity[16];
    formatDecimal(temperature, sizeof(temperature), m.temperatureC, 1, s);
    formatDecimal(humidity, sizeof(humidity), m.humidityPct, 0, s);
    snprintf(buf, sizeof(buf), s.climate, temperature, humidity);
    drawLabel(c, x, y + 186, w, 32, buf, &epd_font_inter_bold_24, cat.fg, EPD_ALIGN_CENTER);
}

void drawTile(epd_canvas_t *c, int x, int y, int w, int h, const Room &room, const Strings &s)
{
    const TileStyle cat = tileStyle(room, s);

    epd_gfx_fill_rect(c, x, y, w, h, cat.bg);
    epd_gfx_rect_thick(c, x, y, w, h, 2, EPD_BLACK);

    /* název učebny vlevo, slovní hodnocení vpravo */
    drawLabel(c, x + 10, y + 6, w - 20, 30, room.name(),
              &epd_font_inter_bold_24, cat.fg, EPD_ALIGN_LEFT);
    drawLabel(c, x + 10, y + 6, w - 20, 30, cat.label,
              &epd_font_inter_bold_16, cat.fg, EPD_ALIGN_RIGHT);

    if (room.status() == Room::Status::Ok) {
        drawTileValues(c, x, y, w, room.measurement(), cat, s);
    } else {
        drawTileNoData(c, x, y, w, room, s);
    }
    drawTileFooter(c, x, y, w, room, cat, s);
}

/* --------------------------------------------------------------------- graf */

/** Vykreslovací plocha grafu (bez popisků os). */
struct Plot {
    int x, y, w, h;
};

/** Svislá souřadnice pro hodnotu v ppm; hodnoty nad rozsahem se oříznou. */
int plotY(const Plot &p, int ppm)
{
    if (ppm > kChartMaxPpm) ppm = kChartMaxPpm;
    return p.y + p.h - 1 - static_cast<int>(static_cast<long>(ppm) * (p.h - 1) / kChartMaxPpm);
}

/** Podbarvené zóny nad prahy a čárkované linie prahů. */
void drawChartZones(epd_canvas_t *c, const Plot &p)
{
    const int top = plotY(p, kChartMaxPpm);
    const int warn = plotY(p, kCo2WarnPpm);
    const int limit = plotY(p, kCo2LimitPpm);

    epd_gfx_fill_rect_pattern(c, p.x, top, p.w, limit - top,
                              EPD_RED, EPD_TRANSPARENT, EPD_PATTERN_SPARSE);
    epd_gfx_fill_rect_pattern(c, p.x, limit, p.w, warn - limit,
                              EPD_YELLOW, EPD_TRANSPARENT, EPD_PATTERN_DOTS);

    epd_gfx_hline_dashed(c, p.x, limit, p.w, 6, 3, EPD_RED);
    epd_gfx_hline_dashed(c, p.x, warn, p.w, 6, 3, EPD_BLACK);
}

/** Délka slotu historie [s]; poslední slot grafu odpovídá "teď". */
constexpr std::uint32_t kSlotSeconds = 600;

/** Výška řádku popisku časové osy [px]. */
constexpr int kAxisLabelH = 14;

/**
 * Osy a jejich popisky. @p labelX je levý okraj popisků svislé osy.
 * @p nowUnix platný čas = pod relativní popisky časové osy přidat hodiny.
 */
void drawChartAxes(epd_canvas_t *c, const Plot &p, int labelX, std::uint32_t nowUnix, const Strings &s)
{
    const int baseY = p.y + p.h - 1;

    epd_gfx_vline(c, p.x, p.y, p.h, EPD_BLACK);
    epd_gfx_hline(c, p.x, baseY, p.w, EPD_BLACK);

    /* svislá osa [ppm] */
    static constexpr struct { int ppm; const char *text; } yLabels[] = {
        { 1500, "1500" }, { 1000, "1000" }, { 400, "400" },
    };
    for (const auto &label : yLabels) {
        drawLabel(c, labelX, plotY(p, label.ppm) - 8, p.x - labelX - 4, 16,
                  label.text, &epd_font_inter_regular_12, EPD_BLACK, EPD_ALIGN_RIGHT);
    }

    /* časová osa: začátek, střed, konec */
    const struct { const char *text; epd_halign_t align; } xLabels[] = {
        { s.axisStart, EPD_ALIGN_LEFT }, { s.axisMid, EPD_ALIGN_CENTER }, { s.axisNow, EPD_ALIGN_RIGHT },
    };
    /* Hodiny počítá stejné pravidlo jako server pro časy slotů:
       nejnovější slot = now zaokrouhlený dolů na 10 min, starší po 10 min dozadu. */
    const std::uint32_t lastSlot = nowUnix - nowUnix % kSlotSeconds;
    for (int i = 0; i < 3; i++) {
        int tickX = p.x + i * (p.w - 1) / 2;
        epd_gfx_vline(c, tickX, baseY, 4, EPD_BLACK);
        epd_gfx_text_aligned(c, tickX, baseY + 4, xLabels[i].text,
                             &epd_font_inter_regular_12, EPD_BLACK, xLabels[i].align);
        if (nowUnix >= kMinValidUnixTime) {
            char clock[8];
            const std::uint32_t hoursBack = 24 - 12 * static_cast<std::uint32_t>(i);
            formatTime(clock, sizeof(clock), lastSlot - hoursBack * 3600);
            epd_gfx_text_aligned(c, tickX, baseY + 4 + kAxisLabelH, clock,
                                 &epd_font_inter_regular_12, EPD_BLACK, xLabels[i].align);
        }
    }
}

/** Křivka historie tloušťky 2 px. Chybějící vzorky (0) křivku přeruší. */
void drawChartLine(epd_canvas_t *c, const Plot &p, const Room::History &history)
{
    bool hasPrev = false;
    int prevX = 0, prevY = 0;

    for (int i = 0; i < static_cast<int>(history.size()); i++) {
        if (history[i] == 0) {
            hasPrev = false;
            continue;
        }
        int x = p.x + 1 + static_cast<int>(static_cast<long>(i) * (p.w - 2) /
                                           (static_cast<int>(history.size()) - 1));
        int y = plotY(p, history[i]);
        if (hasPrev) {
            epd_gfx_line_thick(c, prevX, prevY, x, y, 2, EPD_BLACK);
        }
        hasPrev = true;
        prevX = x;
        prevY = y;
    }
}

void drawChart(epd_canvas_t *c, int x, int y, int w, int h, const Room &room,
               std::uint32_t nowUnix, const Strings &s)
{
    /* místo pro popisky os; s hodinami má časová osa dva řádky */
    const int left = 34;
    const int bottom = nowUnix >= kMinValidUnixTime ? 18 + kAxisLabelH : 18;
    const Plot plot = {
        .x = x + left,
        .y = y + 6,
        .w = w - left - 6,
        .h = h - bottom - 6,
    };

    /* pořadí je důležité: křivka musí být nad zónami i osami */
    drawChartZones(c, plot);
    drawChartAxes(c, plot, x, nowUnix, s);
    drawChartLine(c, plot, room.history());
}

}  // namespace

/* --------------------------------------------------------------- obrazovky */

void render(epd_canvas_t &canvas, const DashboardData &data)
{
    epd_canvas_t *c = &canvas;
    const Strings &s = stringsFor(data.language);

    epd_gfx_clear(c, EPD_WHITE);
    drawHeader(c, data, s);

    for (int i = 0; i < static_cast<int>(kRoomCount); i++) {
        /* 800 px nejde dělit třemi: poslední sloupec posuneme o zbylé 2 px */
        const int x = i * kColW + kGap / 2 + (i == static_cast<int>(kRoomCount) - 1 ? 2 : 0);
        const int w = kColW - kGap;
        drawTile(c, x, kTileY, w, kTileH, data.rooms[i], s);
        drawChart(c, x, kChartY, w, kChartH, data.rooms[i], hasTime(data) ? data.nowUnix : 0, s);
    }
}

void renderLowBattery(epd_canvas_t &canvas, float voltageV, Language language)
{
    epd_canvas_t *c = &canvas;
    const Strings &s = stringsFor(language);

    epd_gfx_clear(c, EPD_RED);

    drawLabel(c, 0, 40, c->width, 160, "⚠",
              &epd_font_inter_bold_48, EPD_WHITE, EPD_ALIGN_CENTER);
    drawLabel(c, 0, 170, c->width, 80, s.chargeTitle,
              &epd_font_inter_bold_48, EPD_WHITE, EPD_ALIGN_CENTER);

    char volts[16], buf[96];
    formatDecimal(volts, sizeof(volts), voltageV, 2, s);
    snprintf(buf, sizeof(buf), s.chargeVolts, volts);
    drawLabel(c, 0, 260, c->width, 60, buf,
              &epd_font_inter_regular_24, EPD_WHITE, EPD_ALIGN_CENTER);

    drawLabel(c, 0, 320, c->width, 60, s.chargeHint,
              &epd_font_inter_bold_24, EPD_YELLOW, EPD_ALIGN_CENTER);
}

}  // namespace dash
