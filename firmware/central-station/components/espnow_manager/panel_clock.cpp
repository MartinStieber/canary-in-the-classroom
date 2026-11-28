#include "panel_clock.hpp"

#include <cinttypes>
#include <ctime>
#include <sys/time.h>

#include "esp_attr.h"
#include "esp_log.h"

namespace panel_clock
{
namespace
{

constexpr const char *TAG = "PanelClock";

/** Kdy proběhla poslední synchronizace; RTC paměť přežije deep sleep. */
RTC_DATA_ATTR uint32_t s_lastSyncUnix = 0;

/** Systémový čas bez kontroly platnosti. */
uint32_t rawNow()
{
    const time_t t = time(nullptr);
    return t < 0 ? 0 : static_cast<uint32_t>(t);
}

} // namespace

bool isValid()
{
    return isValidUnix(rawNow());
}

uint32_t now()
{
    const uint32_t t = rawNow();
    return isValidUnix(t) ? t : 0;
}

bool set(uint32_t unix)
{
    if (!isValidUnix(unix))
    {
        ESP_LOGW(TAG, "Ignoring invalid time %" PRIu32, unix);
        return false;
    }

    const uint32_t before = rawNow();

    timeval tv{};
    tv.tv_sec = static_cast<time_t>(unix);

    if (settimeofday(&tv, nullptr) != 0)
    {
        ESP_LOGE(TAG, "settimeofday failed");
        return false;
    }

    if (isValidUnix(before) && s_lastSyncUnix != 0)
    {
        // Rozdíl mezi časem serveru a RTC = drift za dobu od minulé synchronizace
        const int64_t correction = static_cast<int64_t>(unix) - before;
        ESP_LOGI(TAG, "Clock corrected by %+" PRId64 " s after %" PRIu32 " s since last sync",
                 correction, before - s_lastSyncUnix);
    }
    else
    {
        ESP_LOGI(TAG, "Clock set to %" PRIu32 " (was not synchronized)", unix);
    }

    s_lastSyncUnix = unix;
    return true;
}

uint32_t lastSyncUnix()
{
    return s_lastSyncUnix;
}

} // namespace panel_clock
