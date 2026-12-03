#include "history.hpp"

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cstring>
#include "esp_random.h"
#include "esp_system.h"

namespace {

// esp_reset_reason() -> LET_RST_* (let_proto.hpp). Výslovně, aby hodnoty na
// lince nezávisely na verzi ESP-IDF.
uint8_t let_reset_reason(esp_reset_reason_t reason)
{
    switch (reason) {
        case ESP_RST_UNKNOWN:    return LET_RST_UNKNOWN;
        case ESP_RST_POWERON:    return LET_RST_POWERON;
        case ESP_RST_EXT:        return LET_RST_EXT;
        case ESP_RST_SW:         return LET_RST_SW;
        case ESP_RST_PANIC:      return LET_RST_PANIC;
        case ESP_RST_INT_WDT:    return LET_RST_INT_WDT;
        case ESP_RST_TASK_WDT:   return LET_RST_TASK_WDT;
        case ESP_RST_WDT:        return LET_RST_WDT;
        case ESP_RST_DEEPSLEEP:  return LET_RST_DEEPSLEEP;
        case ESP_RST_BROWNOUT:   return LET_RST_BROWNOUT;
        case ESP_RST_SDIO:       return LET_RST_SDIO;
        case ESP_RST_USB:        return LET_RST_USB;
        case ESP_RST_JTAG:       return LET_RST_JTAG;
        case ESP_RST_EFUSE:      return LET_RST_EFUSE;
        case ESP_RST_PWR_GLITCH: return LET_RST_PWR_GLITCH;
        case ESP_RST_CPU_LOCKUP: return LET_RST_CPU_LOCKUP;
        default:                 return LET_RST_OTHER;
    }
}

}  // namespace

esp_err_t SensorHistory::init()
{
    reset_reason_ = let_reset_reason(esp_reset_reason());
    mutex_ = xSemaphoreCreateMutex();
    if (mutex_ == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    do {
        boot_id_ = esp_random();
    } while (boot_id_ == 0);
    return ESP_OK;
}

uint32_t SensorHistory::hist_last_seq() const
{
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const uint32_t seq = hist_last_seq_;
    xSemaphoreGive(mutex_);
    return seq;
}

void SensorHistory::record_sample(uint32_t now_s, const scd41_reading_t &reading)
{
    xSemaphoreTake(mutex_, portMAX_DELAY);

    advance_slots_locked(now_s);

    last_valid_ = reading;
    has_valid_ = true;
    last_valid_s_ = now_s;

    error_latch_ &= ~(LET_E_SENSOR_NO_RESP | LET_E_CRC | LET_E_NOT_READY | LET_E_OUT_OF_RANGE);
    if (reading.co2_ppm < 300 || reading.co2_ppm > 5000) {
        // Hodnota mimo rozsah (např. 0 ppm hned po startu SCD41): jen příznak,
        // do 10min průměru ani do 15min trendu se nezapočítá.
        error_latch_ |= LET_E_OUT_OF_RANGE;
        xSemaphoreGive(mutex_);
        return;
    }

    recent_[recent_head_] = {now_s, reading.co2_ppm};
    recent_head_ = (recent_head_ + 1u) % RECENT_CAP;
    if (recent_count_ < RECENT_CAP) {
        ++recent_count_;
    }

    slot_sum_ += reading.co2_ppm;
    ++slot_count_;

    xSemaphoreGive(mutex_);
}

void SensorHistory::record_i2c_error(uint32_t now_s)
{
    xSemaphoreTake(mutex_, portMAX_DELAY);
    advance_slots_locked(now_s);
    error_latch_ |= LET_E_SENSOR_NO_RESP;
    xSemaphoreGive(mutex_);
}

void SensorHistory::record_crc_error(uint32_t now_s)
{
    xSemaphoreTake(mutex_, portMAX_DELAY);
    advance_slots_locked(now_s);
    error_latch_ |= LET_E_CRC;
    xSemaphoreGive(mutex_);
}

void SensorHistory::tick(uint32_t now_s)
{
    xSemaphoreTake(mutex_, portMAX_DELAY);
    advance_slots_locked(now_s);
    xSemaphoreGive(mutex_);
}

void SensorHistory::get_status(uint32_t now_s, scd41_reading_t &reading, int16_t &delta_15m,
                               uint16_t &err_flags, uint32_t &last_seq) const
{
    xSemaphoreTake(mutex_, portMAX_DELAY);
    uint16_t age_s = 0;
    reading = last_valid_;
    delta_15m = compute_delta_15m_locked(now_s);
    err_flags = compute_err_flags_locked(now_s, age_s);
    last_seq = hist_last_seq_;
    xSemaphoreGive(mutex_);
}

void SensorHistory::advance_slots_locked(uint32_t now_s)
{
    const uint32_t target_slot_idx = now_s / SLOT_PERIOD_S;
    while (current_slot_idx_ < target_slot_idx) {
        const uint32_t closed_seq = current_slot_idx_ + 1u;
        uint16_t avg = 0;
        if (slot_count_ > 0) {
            avg = static_cast<uint16_t>((slot_sum_ + (slot_count_ / 2u)) / slot_count_);
        }
        ring_[(closed_seq - 1u) % LET_HIST_SLOTS] = avg;
        hist_last_seq_ = closed_seq;

        slot_sum_ = 0;
        slot_count_ = 0;
        ++current_slot_idx_;
    }
}

int16_t SensorHistory::compute_delta_15m_locked(uint32_t now_s) const
{
    if (!has_valid_ || (now_s - last_valid_s_) > 60u || now_s < 780u || recent_count_ == 0 ||
        (error_latch_ & LET_E_OUT_OF_RANGE) != 0) {
        return 0;
    }

    const uint32_t target_s = now_s - 900u;  // 15 minutes ago
    uint32_t best_diff = UINT32_MAX;
    uint16_t best_co2 = 0;

    for (size_t i = 0; i < recent_count_; ++i) {
        const SamplePoint &pt = recent_[i];
        const uint32_t diff = (pt.timestamp_s >= target_s)
                                  ? (pt.timestamp_s - target_s)
                                  : (target_s - pt.timestamp_s);
        if (diff <= 120u && diff < best_diff) {
            best_diff = diff;
            best_co2 = pt.co2_ppm;
        }
    }

    if (best_diff == UINT32_MAX) {
        return 0;
    }

    const int32_t delta = static_cast<int32_t>(last_valid_.co2_ppm) - static_cast<int32_t>(best_co2);
    return static_cast<int16_t>(std::clamp<int32_t>(delta, INT16_MIN, INT16_MAX));
}

uint16_t SensorHistory::compute_err_flags_locked(uint32_t now_s, uint16_t &age_s_out) const
{
    uint16_t flags = error_latch_;

    if (has_valid_) {
        const uint32_t age = now_s - last_valid_s_;
        age_s_out = static_cast<uint16_t>(std::min<uint32_t>(age, UINT16_MAX));
        if (age > 60u) {
            flags |= LET_E_STALE;
        }
    } else {
        age_s_out = 0;
    }

    if (hist_last_seq_ < LET_HIST_SLOTS) {
        flags |= LET_I_HIST_PARTIAL;
    }

    return flags;
}

void SensorHistory::build_reply(uint8_t node_id, const let_req_t &req, uint32_t now_s,
                                let_resp_t &resp_out, let_hist_t hist_out[2])
{
    xSemaphoreTake(mutex_, portMAX_DELAY);

    advance_slots_locked(now_s);

    uint16_t age_s = 0;
    const uint16_t err_flags = compute_err_flags_locked(now_s, age_s);
    const int16_t delta_15m = compute_delta_15m_locked(now_s);

    std::memset(&resp_out, 0, sizeof(resp_out));
    resp_out.hdr.magic     = LET_MAGIC;
    resp_out.hdr.version   = LET_VERSION;
    resp_out.hdr.type      = LET_MSG_RESP;
    resp_out.hdr.team_id   = LET_TEAM_ID;
    resp_out.hdr.node_id   = node_id;
    resp_out.hdr.req_id    = req.hdr.req_id;
    resp_out.boot_id       = boot_id_;
    resp_out.uptime_s      = now_s;
    resp_out.unix_time     = 0;
    resp_out.co2_ppm       = last_valid_.co2_ppm;
    resp_out.temp_c_x100   = last_valid_.temp_c_x100;
    resp_out.rh_x100       = last_valid_.rh_x100;
    resp_out.co2_delta_15m = delta_15m;
    resp_out.age_s         = age_s;
    resp_out.err_flags     = err_flags;
    resp_out.hist_last_seq = hist_last_seq_;
    resp_out.reset_reason  = reset_reason_;

    uint8_t chunks = 0;
    if ((req.flags & LET_F_WANT_HIST) && hist_last_seq_ > 0) {
        const uint32_t newest = hist_last_seq_;
        const uint32_t oldest = (newest > LET_HIST_SLOTS) ? (newest - LET_HIST_SLOTS + 1u) : 1u;
        uint32_t start_seq = oldest;

        const bool incremental = (req.known_boot_id == boot_id_) &&
                                 ((req.flags & LET_F_FULL_RESYNC) == 0) &&
                                 (req.have_seq <= newest);
        if (incremental) {
            start_seq = std::max<uint32_t>(req.have_seq + 1u, oldest);
        }

        if (start_seq <= newest) {
            const uint32_t total = newest - start_seq + 1u;  // 1..144
            chunks = static_cast<uint8_t>((total + LET_HIST_PER_MSG - 1u) / LET_HIST_PER_MSG);

            uint32_t offset = 0;
            for (uint8_t c = 0; c < chunks; ++c) {
                const uint32_t rem = total - offset;
                const uint8_t count = static_cast<uint8_t>(std::min<uint32_t>(rem, LET_HIST_PER_MSG));

                let_hist_t &h = hist_out[c];
                std::memset(&h, 0, sizeof(h));
                h.hdr.magic   = LET_MAGIC;
                h.hdr.version = LET_VERSION;
                h.hdr.type    = LET_MSG_HIST;
                h.hdr.team_id = LET_TEAM_ID;
                h.hdr.node_id = node_id;
                h.hdr.req_id  = req.hdr.req_id;
                h.boot_id     = boot_id_;
                h.first_seq   = start_seq + offset;
                h.count       = count;
                h.chunk_idx   = c;
                h.chunk_total = chunks;
                h.reserved    = 0;

                for (uint8_t i = 0; i < count; ++i) {
                    const uint32_t seq = h.first_seq + i;
                    h.co2_avg[i] = ring_[(seq - 1u) % LET_HIST_SLOTS];
                }
                offset += count;
            }
        }
    }

    resp_out.hist_chunks = chunks;

    xSemaphoreGive(mutex_);
}