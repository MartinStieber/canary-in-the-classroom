/*
 * canary-in-the-classroom: protokol ESP-NOW mezi panelem (central-station)
 * a čidlovými uzly (sensor-node), verze 1.
 *
 * Přepis hlavičkového souboru ze specifikace
 * "Specifikace zpráv ESP-NOW panel ↔ uzel.pdf" (v téže složce).
 * Význam polí, pravidla pro uzel i příklady zpráv jsou v PDF.
 *
 * Tento soubor používají oba firmwary. Měňte ho jen po domluvě a přes pull
 * request. Při změně formátu zvyšte LET_VERSION a upravte i PDF.
 *
 * Změny bez zvýšení LET_VERSION (velikost zpráv zůstává):
 *   - RESP.reserved -> RESP.reset_reason (prosinec 2026). Starší uzel posílá 0,
 *     což nový panel bere jako "neuvedeno". Starší panel ale RESP s nenulovým
 *     bajtem zahodí, proto nejdřív nahrát nový firmware do panelu, pak do uzlů.
 *
 * Shrnutí:
 *   - Iniciátorem je vždy panel. Uzel odpovídá jen na platný REQ.
 *   - panel --REQ-->  uzel
 *     panel <--RESP-- uzel
 *     panel <--HIST-- uzel  (0 až 2 zprávy, podle RESP.hist_chunks)
 *   - Všechny vícebajtové hodnoty jsou little-endian.
 *   - Přijatá data kopírujte do lokální struktury přes memcpy, nepřetypovávejte
 *     ukazatel (příjmový buffer nemusí být zarovnaný).
 *   - Délku zprávy HIST počítejte makrem LET_HIST_LEN(n), ne přes sizeof.
 */
#pragma once
#include <stdint.h>

#define LET_MAGIC      0x4C54u  // 'LT', v bajtech 54 4C
#define LET_VERSION    1
#define LET_TEAM_ID    1
#define LET_NODE_PANEL 0        // node_id panelu; uzly mají 1-3 (učebna)
#define CHANNEL        1        // Wi-Fi kanál, na kterém ESP-NOW běží

enum { LET_MSG_REQ = 0x01, LET_MSG_RESP = 0x02, LET_MSG_HIST = 0x03 };

// REQ flags
#define LET_F_WANT_HIST   (1u << 0)  // poslat historii
#define LET_F_FULL_RESYNC (1u << 1)  // poslat celou historii

// RESP err_flags
#define LET_E_SENSOR_NO_RESP (1u << 0)  // SCD41 neodpovídá na I2C
#define LET_E_CRC            (1u << 1)  // data ze SCD41 mají špatné CRC
#define LET_E_NOT_READY      (1u << 2)  // od startu zatím žádné platné měření
#define LET_E_OUT_OF_RANGE   (1u << 3)  // CO2 < 300 nebo > 5000 ppm
#define LET_E_STALE          (1u << 4)  // age_s > 60
#define LET_I_HIST_PARTIAL   (1u << 5)  // historie má méně než 144 slotů (informativní)

// RESP reset_reason: proč uzel naposledy nastartoval (od tohoto startu běží
// boot_id). Hodnoty odpovídají esp_reset_reason_t z ESP-IDF, uzel je ale
// převádí výslovně (switch), aby nezávisely na verzi ESP-IDF.
// Pole dřív bylo "reserved" (vždy 0), proto 0 = uzel důvod neposílá
// (starší firmware) nebo ho nezná. Neznámou nenulovou hodnotu ber jako LET_RST_OTHER.
enum {
    LET_RST_UNKNOWN    = 0,   // neuvedeno / nezjištěno
    LET_RST_POWERON    = 1,   // zapnutí napájení
    LET_RST_EXT        = 2,   // externí reset (pin EN, tlačítko)
    LET_RST_SW         = 3,   // softwarový restart (esp_restart)
    LET_RST_PANIC      = 4,   // pád programu (panic, výjimka)
    LET_RST_INT_WDT    = 5,   // watchdog přerušení
    LET_RST_TASK_WDT   = 6,   // watchdog úlohy
    LET_RST_WDT        = 7,   // jiný watchdog
    LET_RST_DEEPSLEEP  = 8,   // probuzení z deep sleep
    LET_RST_BROWNOUT   = 9,   // pokles napájecího napětí
    LET_RST_SDIO       = 10,  // reset přes SDIO
    LET_RST_USB        = 11,  // reset přes USB (periferie USB-JTAG/CDC)
    LET_RST_JTAG       = 12,  // reset přes JTAG
    LET_RST_EFUSE      = 13,  // chyba eFuse
    LET_RST_PWR_GLITCH = 14,  // zákmit napájení
    LET_RST_CPU_LOCKUP = 15,  // zaseknutí CPU
    LET_RST_OTHER      = 255, // jiný důvod, který uzel nezná
};

#define LET_HIST_SLOTS   144  // 24 h po 10 min
#define LET_HIST_PER_MSG 100

#define PANEL_MAC {0xA4, 0xCB, 0x8F, 0xC3, 0xC1, 0x50}  // MAC panelu (ESP32-S3, uzel 0)
#define NODE_1_MAC {0xC4, 0xDE, 0xE2, 0x5A, 0x5C, 0x9C}  // MAC uzlu 1 (ESP32-D0WD-V3)
#define NODE_2_MAC {0xA8, 0x42, 0xE3, 0x81, 0x51, 0x3C}  // MAC uzlu 2 (ESP32-D0WD-V3)
#define NODE_3_MAC {0x48, 0xF6, 0xEE, 0x11, 0xDC, 0xFC}  // MAC uzlu 3 (ESP32-C3 dummy)


// Společná hlavička každé zprávy (8 B).
typedef struct __attribute__((packed)) {
    uint16_t magic;    // LET_MAGIC, jinou hodnotu zahodit
    uint8_t  version;  // LET_VERSION
    uint8_t  type;     // LET_MSG_*
    uint8_t  team_id;  // LET_TEAM_ID
    uint8_t  node_id;  // v REQ cílový uzel, v RESP a HIST odesílající uzel
    uint16_t req_id;   // panel zvyšuje s každým REQ, uzel kopíruje do RESP i HIST
} let_hdr_t;

// REQ: panel -> uzel (18 B).
typedef struct __attribute__((packed)) {
    let_hdr_t hdr;
    uint8_t  flags;          // LET_F_*
    uint8_t  reserved;       // 0
    uint32_t known_boot_id;  // boot_id uzlu, který panel zná; 0 = nezná
    uint32_t have_seq;       // poslední slot historie, který už panel má; 0 = žádný
} let_req_t;

// RESP: uzel -> panel (38 B).
typedef struct __attribute__((packed)) {
    let_hdr_t hdr;
    uint32_t boot_id;        // náhodné číslo ze startu uzlu (esp_random()), nikdy 0
    uint32_t uptime_s;       // sekundy od startu uzlu
    uint32_t unix_time;      // skutečný čas, pokud ho uzel zná; jinak 0
    uint16_t co2_ppm;        // poslední platné CO2 [ppm]
    int16_t  temp_c_x100;    // teplota x 100 [°C], 23,45 °C -> 2345
    uint16_t rh_x100;        // vlhkost x 100 [%], 45,67 % -> 4567
    int16_t  co2_delta_15m;  // CO2 nyní minus CO2 před 15 min [ppm]
    uint16_t age_s;          // sekundy od posledního platného měření
    uint16_t err_flags;      // LET_E_* / LET_I_*, 0 = v pořádku
    uint32_t hist_last_seq;  // seq nejnovějšího uzavřeného 10min slotu; 0 = zatím žádný
    uint8_t  hist_chunks;    // počet zpráv HIST, které následují (0-2)
    uint8_t  reset_reason;   // LET_RST_*, proč uzel nastartoval; 0 = neuvedeno (dřív "reserved")
} let_resp_t;

// HIST: uzel -> panel (20 + 2*n B, max. 220 B).
typedef struct __attribute__((packed)) {
    let_hdr_t hdr;
    uint32_t boot_id;      // stejné jako v RESP
    uint32_t first_seq;    // seq první hodnoty v této zprávě
    uint8_t  count;        // počet hodnot n, 1-100
    uint8_t  chunk_idx;    // pořadí této zprávy, od 0
    uint8_t  chunk_total;  // celkový počet zpráv HIST (= hist_chunks z RESP)
    uint8_t  reserved;     // 0
    uint16_t co2_avg[LET_HIST_PER_MSG];  // 10min průměry [ppm], nejstarší první; 0 = slot bez platného měření
} let_hist_t;

#define LET_HIST_HDR_LEN 20
#define LET_HIST_LEN(n)  (LET_HIST_HDR_LEN + 2 * (n))

#ifdef __cplusplus
#define LET_SASSERT(c, m) static_assert(c, m)
#else
#define LET_SASSERT(c, m) _Static_assert(c, m)
#endif
LET_SASSERT(sizeof(let_hdr_t) == 8, "let_hdr_t size");
LET_SASSERT(sizeof(let_req_t) == 18, "let_req_t size");
LET_SASSERT(sizeof(let_resp_t) == 38, "let_resp_t size");
LET_SASSERT(sizeof(let_hist_t) == 220, "let_hist_t size");
