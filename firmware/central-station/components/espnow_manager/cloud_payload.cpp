#include "cloud_payload.hpp"

#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace cloud
{
namespace
{

// ------------------------------------------------------------------- zápis

/** Postupný zápis do pevného bufferu; po přetečení už nic nezapíše. */
class Writer
{
public:
    Writer(char *buf, size_t size) : buf_(buf), size_(size) {}

    void printf(const char *fmt, ...) __attribute__((format(printf, 2, 3)))
    {
        if (overflow_)
        {
            return;
        }

        va_list args;
        va_start(args, fmt);
        const int n = vsnprintf(buf_ + len_, size_ - len_, fmt, args);
        va_end(args);

        if (n < 0 || static_cast<size_t>(n) >= size_ - len_)
        {
            overflow_ = true;
            return;
        }

        len_ += static_cast<size_t>(n);
    }

    /** Klíč objektu: "key": (s čárkou před ním, když comma). */
    void key(const char *k, bool comma = true)
    {
        printf(comma ? ",\"%s\":" : "\"%s\":", k);
    }

    /**
     * Řetězec v uvozovkách; jiné znaky než [A-Za-z0-9 ._+-] nahradí '_',
     * delší než CLOUD_STR_MAX_LEN ořízne.
     */
    void string(const char *s)
    {
        printf("\"");

        for (size_t n = 0; *s != '\0' && n < CLOUD_STR_MAX_LEN && !overflow_; s++, n++)
        {
            const char ch = *s;
            const bool safe = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                              (ch >= '0' && ch <= '9') || ch == ' ' || ch == '.' ||
                              ch == '_' || ch == '-' || ch == '+';
            printf("%c", safe ? ch : '_');
        }

        printf("\"");
    }

    bool overflow() const { return overflow_; }
    size_t length() const { return len_; }

private:
    char *buf_;
    size_t size_;
    size_t len_ = 0;
    bool overflow_ = false;
};

static_assert(CLOUD_BOOT_ID_HEX_LEN == 8, "boot_id se zapisuje přes %08X");

void writePanel(Writer &w, const PanelStatus &panel)
{
    w.key(CLOUD_K_PANEL);
    w.printf("{");

    w.key(CLOUD_K_CYCLE, false);
    w.printf("%" PRIu32, panel.cycle);

    if (panel.fw != nullptr)
    {
        w.key(CLOUD_K_FW);
        w.string(panel.fw);
    }

    if (panel.battery_mv >= 0)
    {
        w.key(CLOUD_K_BATTERY_MV);
        w.printf("%d", panel.battery_mv);
    }

    if (panel.battery_pct >= 0)
    {
        w.key(CLOUD_K_BATTERY_PCT);
        w.printf("%d", panel.battery_pct);
    }

    w.key(CLOUD_K_EXCH_OK);
    w.printf("%" PRIu32, panel.exch_ok);
    w.key(CLOUD_K_EXCH_FAIL);
    w.printf("%" PRIu32, panel.exch_fail);

    if (panel.reset_reason != nullptr)
    {
        w.key(CLOUD_K_RESET_REASON);
        w.string(panel.reset_reason);
    }

    w.printf("}");
}

/** "key": { "first_seq": N, "co2": [...] } bez uzavírací závorky (kvůli "prev"). */
void writeSeriesOpen(Writer &w, const char *key, uint32_t firstSeq, const uint16_t *values, size_t count)
{
    w.key(key);
    w.printf("{");
    w.key(CLOUD_K_FIRST_SEQ, false);
    w.printf("%" PRIu32, firstSeq);
    w.key(CLOUD_K_CO2);
    w.printf("[");

    for (size_t i = 0; i < count; i++)
    {
        w.printf(i == 0 ? "%u" : ",%u", static_cast<unsigned>(values[i]));
    }

    w.printf("]");
}

void writePrev(Writer &w, const NodeReport &node)
{
    if (node.prev == nullptr || node.prev_count == 0)
    {
        return;
    }

    writeSeriesOpen(w, CLOUD_K_PREV, node.prev_first_seq, node.prev, node.prev_count);
    w.key(CLOUD_K_BOOT_ID);
    w.printf("\"%08" PRIX32 "\"", node.prev_boot_id);
    if (node.prev_age_s >= 0)
    {
        w.key(CLOUD_K_AGE_S);
        w.printf("%" PRId64, node.prev_age_s);
    }
    w.printf("}");
}

void writeNode(Writer &w, const NodeReport &node)
{
    w.printf("{");
    w.key(CLOUD_K_NODE_ID, false);
    w.printf("%u", static_cast<unsigned>(node.node_id));

    if (!node.online)
    {
        w.key(CLOUD_K_ONLINE);
        w.printf("false");
        writePrev(w, node);
        w.printf("}");
        return;
    }

    w.key(CLOUD_K_BOOT_ID);
    w.printf("\"%08" PRIX32 "\"", node.boot_id);
    w.key(CLOUD_K_RSSI);
    w.printf("%d", node.rssi);
    w.key(CLOUD_K_ERR);
    w.printf("%u", static_cast<unsigned>(node.err));

    if (node.uptime_s >= 0)
    {
        w.key(CLOUD_K_UPTIME_S);
        w.printf("%" PRId64, node.uptime_s);
    }

    if (node.reset_reason != nullptr)
    {
        w.key(CLOUD_K_RESET_REASON);
        w.string(node.reset_reason);
    }

    w.key(CLOUD_K_LAST);
    w.printf("{");
    w.key(CLOUD_K_CO2, false);
    w.printf("%u", static_cast<unsigned>(node.co2));
    w.key(CLOUD_K_T_X100);
    w.printf("%d", node.t_x100);
    w.key(CLOUD_K_RH_X100);
    w.printf("%u", static_cast<unsigned>(node.rh_x100));
    w.key(CLOUD_K_D15);
    w.printf("%d", node.d15);
    w.key(CLOUD_K_AGE_S);
    w.printf("%u}", static_cast<unsigned>(node.age_s));

    if (node.hist != nullptr && node.hist_count > 0)
    {
        writeSeriesOpen(w, CLOUD_K_HIST, node.hist_first_seq, node.hist, node.hist_count);
        w.printf("}");
    }

    writePrev(w, node);
    w.printf("}");
}

// ------------------------------------------------------------------- čtení
// Minimální čtení JSON: stačí na malou odpověď serveru, nic nealokuje.
// Funkce vracejí ukazatel za přečtenou hodnotu, nebo nullptr při chybě.

constexpr int kMaxDepth = 8;

const char *skipWs(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
    {
        p++;
    }
    return p;
}

/** p ukazuje na '"'. */
const char *skipString(const char *p, const char *end)
{
    if (p >= end || *p != '"')
    {
        return nullptr;
    }

    for (p++; p < end; p++)
    {
        if (*p == '\\')
        {
            if (p + 1 >= end)
            {
                return nullptr; // '\' na posledním bajtu: řetězec není ukončený
            }
            p++; // escapovaný znak přeskočit (u \uXXXX stačí, hex číslice nejsou '"')
            continue;
        }

        if (*p == '"')
        {
            return p + 1;
        }

        if (static_cast<unsigned char>(*p) < 0x20)
        {
            return nullptr; // řídicí znak v řetězci JSON nepovoluje
        }
    }

    return nullptr;
}

const char *skipValue(const char *p, const char *end, int depth);

/** p ukazuje na '{' nebo '['. */
const char *skipContainer(const char *p, const char *end, int depth)
{
    const char close = *p == '{' ? '}' : ']';
    const bool object = close == '}';

    p = skipWs(p + 1, end);

    if (p < end && *p == close)
    {
        return p + 1;
    }

    while (p < end)
    {
        if (object)
        {
            p = skipString(p, end);
            if (p == nullptr)
            {
                return nullptr;
            }

            p = skipWs(p, end);
            if (p >= end || *p != ':')
            {
                return nullptr;
            }
            p = skipWs(p + 1, end);
        }

        p = skipValue(p, end, depth + 1);
        if (p == nullptr)
        {
            return nullptr;
        }

        p = skipWs(p, end);
        if (p >= end)
        {
            return nullptr;
        }

        if (*p == close)
        {
            return p + 1;
        }

        if (*p != ',')
        {
            return nullptr;
        }

        p = skipWs(p + 1, end);
    }

    return nullptr;
}

const char *skipValue(const char *p, const char *end, int depth)
{
    if (p >= end || depth > kMaxDepth)
    {
        return nullptr;
    }

    switch (*p)
    {
    case '{':
    case '[':
        return skipContainer(p, end, depth);
    case '"':
        return skipString(p, end);
    case 't':
        return (end - p >= 4 && memcmp(p, "true", 4) == 0) ? p + 4 : nullptr;
    case 'f':
        return (end - p >= 5 && memcmp(p, "false", 5) == 0) ? p + 5 : nullptr;
    case 'n':
        return (end - p >= 4 && memcmp(p, "null", 4) == 0) ? p + 4 : nullptr;
    default:
        break;
    }

    // Číslo: znaky, které se v čísle mohou vyskytnout
    const char *start = p;
    while (p < end && (*p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E' ||
                       (*p >= '0' && *p <= '9')))
    {
        p++;
    }

    return p > start ? p : nullptr;
}

/**
 * Najde hodnotu klíče v objektu (p ukazuje na '{', objekt je už ověřený).
 * Vrací ukazatel na začátek hodnoty, nebo nullptr.
 */
const char *findMember(const char *p, const char *end, const char *key)
{
    if (p == nullptr || p >= end || *p != '{')
    {
        return nullptr;
    }

    const size_t keyLen = strlen(key);
    p = skipWs(p + 1, end);

    while (p < end && *p == '"')
    {
        const char *keyEnd = skipString(p, end);
        if (keyEnd == nullptr)
        {
            return nullptr;
        }

        // Klíč porovnáváme bez rozbalení escape sekvencí, naše klíče žádné nemají
        const bool match = static_cast<size_t>(keyEnd - p - 2) == keyLen &&
                           memcmp(p + 1, key, keyLen) == 0;

        p = skipWs(keyEnd, end);
        if (p >= end || *p != ':')
        {
            return nullptr;
        }
        p = skipWs(p + 1, end);

        if (match)
        {
            return p;
        }

        p = skipValue(p, end, 1);
        if (p == nullptr)
        {
            return nullptr;
        }

        p = skipWs(p, end);
        if (p < end && *p == ',')
        {
            p = skipWs(p + 1, end);
        }
    }

    return nullptr;
}

/** Nezáporné celé číslo do uint32 (bez desetinné části a exponentu). */
bool parseUint32(const char *p, const char *end, uint32_t &out)
{
    if (p == nullptr || p >= end || *p < '0' || *p > '9')
    {
        return false;
    }

    uint64_t value = 0;

    while (p < end && *p >= '0' && *p <= '9')
    {
        value = value * 10 + static_cast<uint64_t>(*p - '0');
        if (value > UINT32_MAX)
        {
            return false;
        }
        p++;
    }

    if (p < end && (*p == '.' || *p == 'e' || *p == 'E'))
    {
        return false;
    }

    out = static_cast<uint32_t>(value);
    return true;
}

/** Řetězec s přesně CLOUD_BOOT_ID_HEX_LEN (8) hex číslicemi ("A1B2C3D4"). */
bool parseHex32(const char *p, const char *end, uint32_t &out)
{
    if (p == nullptr || end - p < 10 || p[0] != '"' || p[9] != '"')
    {
        return false;
    }

    uint32_t value = 0;

    for (int i = 1; i <= 8; i++)
    {
        const char ch = p[i];
        uint32_t digit;

        if (ch >= '0' && ch <= '9')
        {
            digit = static_cast<uint32_t>(ch - '0');
        }
        else if (ch >= 'a' && ch <= 'f')
        {
            digit = static_cast<uint32_t>(ch - 'a' + 10);
        }
        else if (ch >= 'A' && ch <= 'F')
        {
            digit = static_cast<uint32_t>(ch - 'A' + 10);
        }
        else
        {
            return false;
        }

        value = value << 4 | digit;
    }

    out = value;
    return true;
}

} // namespace

const char *resetReasonName(uint8_t letResetReason)
{
    switch (letResetReason)
    {
    case LET_RST_UNKNOWN:    return nullptr;
    case LET_RST_POWERON:    return CLOUD_RST_POWERON;
    case LET_RST_EXT:        return CLOUD_RST_EXTERNAL;
    case LET_RST_SW:         return CLOUD_RST_SOFTWARE;
    case LET_RST_PANIC:      return CLOUD_RST_PANIC;
    case LET_RST_INT_WDT:    return CLOUD_RST_INT_WDT;
    case LET_RST_TASK_WDT:   return CLOUD_RST_TASK_WDT;
    case LET_RST_WDT:        return CLOUD_RST_WDT;
    case LET_RST_DEEPSLEEP:  return CLOUD_RST_DEEPSLEEP;
    case LET_RST_BROWNOUT:   return CLOUD_RST_BROWNOUT;
    case LET_RST_SDIO:       return CLOUD_RST_SDIO;
    case LET_RST_USB:        return CLOUD_RST_USB;
    case LET_RST_JTAG:       return CLOUD_RST_JTAG;
    case LET_RST_EFUSE:      return CLOUD_RST_EFUSE;
    case LET_RST_PWR_GLITCH: return CLOUD_RST_PWR_GLITCH;
    case LET_RST_CPU_LOCKUP: return CLOUD_RST_CPU_LOCKUP;
    default:                 return CLOUD_RST_OTHER;
    }
}

size_t buildIngestJson(char *buf, size_t size, int team, const PanelStatus &panel,
                       const NodeReport *nodes, size_t nodeCount)
{
    if (buf == nullptr || size == 0 || (nodes == nullptr && nodeCount != 0) ||
        nodeCount > kMaxNodes)
    {
        return 0;
    }

    for (size_t i = 0; i < nodeCount; i++)
    {
        const bool hasHist = nodes[i].hist != nullptr && nodes[i].hist_count > 0;
        const bool hasPrev = nodes[i].prev != nullptr && nodes[i].prev_count > 0;
        if (nodes[i].node_id < 1 || nodes[i].node_id > kMaxNodes ||
            nodes[i].hist_count > kMaxHistory || nodes[i].prev_count > kMaxHistory ||
            (hasHist && hasPrev) || (hasPrev && nodes[i].prev_boot_id == 0))
        {
            return 0;
        }
    }

    Writer w(buf, size);

    w.printf("{");
    w.key(CLOUD_K_V, false);
    w.printf("%d", kFormatVersion);
    w.key(CLOUD_K_TEAM);
    w.printf("%d", team);
    writePanel(w, panel);
    w.key(CLOUD_K_NODES);
    w.printf("[");

    for (size_t i = 0; i < nodeCount; i++)
    {
        if (i != 0)
        {
            w.printf(",");
        }
        writeNode(w, nodes[i]);
    }

    w.printf("]}");

    return w.overflow() ? 0 : w.length();
}

bool parseIngestResponse(const char *body, size_t len, IngestResponse &out)
{
    out = IngestResponse{};

    if (body == nullptr)
    {
        return false;
    }

    const char *end = body + len;
    const char *root = skipWs(body, end);

    // Celé tělo musí být jeden platný objekt
    if (root >= end || *root != '{')
    {
        return false;
    }

    const char *rootEnd = skipValue(root, end, 0);
    if (rootEnd == nullptr || skipWs(rootEnd, end) != end)
    {
        return false;
    }

    const char *v = findMember(root, end, CLOUD_K_OK);
    if (v == nullptr)
    {
        return false;
    }

    if (end - v >= 4 && memcmp(v, "true", 4) == 0)
    {
        out.ok = true;
    }
    else if (!(end - v >= 5 && memcmp(v, "false", 5) == 0))
    {
        return false;
    }

    uint32_t number = 0;

    if (parseUint32(findMember(root, end, CLOUD_K_SERVER_UNIX), end, number))
    {
        out.server_unix = number;
    }

    if (parseUint32(findMember(root, end, CLOUD_K_INSERTED), end, number))
    {
        out.inserted = number;
    }

    if (parseUint32(findMember(root, end, CLOUD_K_DUPLICATES), end, number))
    {
        out.duplicates = number;
    }

    // "lang": jen známé hodnoty, cokoli jiného = Unknown (panel zůstane u svého)
    const char *lang = findMember(root, end, CLOUD_K_LANG);
    const auto isString = [&](const char *value) {
        const size_t n = strlen(value);
        return lang != nullptr && static_cast<size_t>(end - lang) >= n + 2 && lang[0] == '"' &&
               memcmp(lang + 1, value, n) == 0 && lang[n + 1] == '"';
    };
    if (isString(CLOUD_LANG_CS))
    {
        out.lang = Lang::Cs;
    }
    else if (isString(CLOUD_LANG_EN))
    {
        out.lang = Lang::En;
    }

    const char *ack = findMember(root, end, CLOUD_K_ACK);

    if (ack != nullptr && *ack == '{')
    {
        for (size_t i = 0; i < kMaxNodes; i++)
        {
            char key[4];
            snprintf(key, sizeof(key), "%u", static_cast<unsigned>(i + 1));

            const char *node = findMember(ack, end, key);
            if (node == nullptr || *node != '{')
            {
                continue;
            }

            Ack &a = out.ack[i];
            a.present = parseHex32(findMember(node, end, CLOUD_K_BOOT_ID), end, a.boot_id) &&
                        parseUint32(findMember(node, end, CLOUD_K_LAST_SEQ), end, a.last_seq);
        }
    }

    return true;
}

} // namespace cloud
