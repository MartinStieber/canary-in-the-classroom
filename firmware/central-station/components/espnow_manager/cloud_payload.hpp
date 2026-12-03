#pragma once

#include <cstddef>
#include <cstdint>

#include "cloud_proto.hpp"

/**
 * Formát zpráv pro cloud (POST CLOUD_PATH_INGEST). Klíče, limity a význam
 * polí určuje firmware/common/cloud_proto.hpp.
 *
 * Jen sestavení JSON a čtení odpovědi, bez ESP-IDF, bez haldy. Dá se proto
 * přeložit a otestovat i na PC.
 */
namespace cloud
{

/** Verze formátu cloudu (pole "v"), nezávislá na LET_VERSION. */
inline constexpr int kFormatVersion = CLOUD_FORMAT_VERSION;

/** Nejvyšší node_id, které umí odpověď (ack) nést. */
inline constexpr size_t kMaxNodes = CLOUD_MAX_NODES;

/** Nejvíc slotů historie za uzel v jednom požadavku. */
inline constexpr size_t kMaxHistory = CLOUD_HIST_MAX;

/** Stav panelu (objekt "panel"). */
struct PanelStatus
{
    const char *fw = nullptr;           // verze firmwaru; nullptr = vynechat
    uint32_t cycle = 0;                 // počet cyklů od zapnutí
    int battery_mv = -1;                // napětí baterie [mV]; < 0 = neznámé, vynechat
    int battery_pct = -1;               // nabití [%]; < 0 = neznámé, vynechat
    uint32_t exch_ok = 0;               // úspěšné výměny s uzly
    uint32_t exch_fail = 0;             // neúspěšné výměny s uzly
    const char *reset_reason = nullptr; // důvod posledního resetu; nullptr = vynechat
};

/** Jeden uzel (prvek pole "nodes"). */
struct NodeReport
{
    uint8_t node_id = 0;
    bool online = false;       // false = uzel neodpověděl, ostatní pole se nepoužijí

    uint32_t boot_id = 0;
    int8_t rssi = 0;
    uint16_t err = 0;          // RESP.err_flags
    int64_t uptime_s = -1;     // RESP.uptime_s; < 0 = vynechat
    const char *reset_reason = nullptr; // RESP.reset_reason jako text (resetReasonName); nullptr = vynechat
    uint16_t co2 = 0;
    int16_t t_x100 = 0;
    uint16_t rh_x100 = 0;
    int16_t d15 = 0;           // co2_delta_15m
    uint16_t age_s = 0;

    uint32_t hist_first_seq = 0;      // seq první hodnoty v hist
    const uint16_t *hist = nullptr;   // 10min průměry; nullptr nebo hist_count 0 = bez "hist"
    uint16_t hist_count = 0;

    // "prev": historie předchozího běhu uzlu (smí být i u online == false,
    // nesmí být zároveň s hist)
    uint32_t prev_boot_id = 0;
    uint32_t prev_first_seq = 0;
    const uint16_t *prev = nullptr;   // nullptr nebo prev_count 0 = bez "prev"
    uint16_t prev_count = 0;
    int64_t prev_age_s = -1;          // < 0 = neznámé, vynechat
};

/**
 * Název důvodu startu uzlu (RESP.reset_reason, LET_RST_*) pro JSON
 * (CLOUD_RST_*). LET_RST_UNKNOWN (0) vrátí nullptr (klíč se vynechá),
 * neznámou hodnotu CLOUD_RST_OTHER.
 */
const char *resetReasonName(uint8_t letResetReason);

/**
 * Sestaví tělo POST /v1/ingest.
 *
 * @return délka JSON bez koncové nuly, nebo 0, když se nevešel do bufferu
 *         (nebo jsou špatné parametry, např. hist_count > kMaxHistory,
 *         nebo hist i prev u jednoho uzlu)
 */
size_t buildIngestJson(char *buf, size_t size, int team, const PanelStatus &panel,
                       const NodeReport *nodes, size_t nodeCount);

/** Jazyk panelu (CLOUD_K_LANG v odpovědi). Hodnota se ukládá do NVS, neměnit pořadí. */
enum class Lang : uint8_t
{
    Unknown = 0, // chybí nebo neznámá hodnota
    Cs = 1,      // CLOUD_LANG_CS (výchozí)
    En = 2,      // CLOUD_LANG_EN
};

/** Potvrzení jednoho uzlu z odpovědi ("ack"). */
struct Ack
{
    bool present = false;
    uint32_t boot_id = 0;
    uint32_t last_seq = 0;
};

/** Odpověď 200 na POST /v1/ingest. */
struct IngestResponse
{
    bool ok = false;
    uint32_t server_unix = 0;   // 0 = chybí nebo není číslo
    Ack ack[kMaxNodes];         // index = node_id - 1
    uint32_t inserted = 0;
    uint32_t duplicates = 0;
    Lang lang = Lang::Unknown;  // jazyk nastavený na dashboardu; Unknown = server ho neposlal
};

/**
 * Přečte odpověď serveru. Neznámé klíče ignoruje, chybějící nepovinné
 * ("server_unix", "ack", "inserted", "duplicates", "lang") nechá na výchozí hodnotě.
 *
 * @return false, když tělo není platný JSON objekt nebo chybí "ok"
 */
bool parseIngestResponse(const char *body, size_t len, IngestResponse &out);

} // namespace cloud
