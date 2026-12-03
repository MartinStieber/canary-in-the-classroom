#pragma once

#include <cstdint>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "let_proto.hpp"
#include "scd41.hpp"

class SensorHistory {
public:
    // Vrací ESP_ERR_NO_MEM, když se nepodaří vytvořit mutex.
    esp_err_t init();

    uint32_t boot_id() const { return boot_id_; }
    // Proč uzel nastartoval (LET_RST_*), posílá se v RESP.reset_reason.
    uint8_t reset_reason() const { return reset_reason_; }
    uint32_t hist_last_seq() const;

    // Called from the sensor polling loop
    void record_sample(uint32_t now_s, const scd41_reading_t &reading);
    void record_i2c_error(uint32_t now_s);
    void record_crc_error(uint32_t now_s);
    void tick(uint32_t now_s);

    // Snapshot for serial logging
    void get_status(uint32_t now_s, scd41_reading_t &reading, int16_t &delta_15m,
                    uint16_t &err_flags, uint32_t &last_seq) const;

    // Builds RESP and 0..2 HIST packets atomically under mutex
    void build_reply(uint8_t node_id, const let_req_t &req, uint32_t now_s,
                     let_resp_t &resp_out, let_hist_t hist_out[2]);

private:
    struct SamplePoint {
        uint32_t timestamp_s;
        uint16_t co2_ppm;
    };

    static constexpr size_t RECENT_CAP = 240;  // ~20 min at 5 s interval
    static constexpr uint32_t SLOT_PERIOD_S = 600;  // 10 min

    mutable SemaphoreHandle_t mutex_ = nullptr;
    uint32_t boot_id_ = 0;
    uint8_t reset_reason_ = LET_RST_UNKNOWN;

    // Latest valid measurement
    scd41_reading_t last_valid_ = {0, 0, 0};
    bool has_valid_ = false;
    uint32_t last_valid_s_ = 0;
    uint16_t error_latch_ = LET_E_NOT_READY;

    // Recent samples ring buffer for 15-minute CO2 delta
    SamplePoint recent_[RECENT_CAP] = {};
    size_t recent_head_ = 0;
    size_t recent_count_ = 0;

    // Active 10-minute slot accumulator
    uint32_t current_slot_idx_ = 0;  // 0 -> building seq 1 ([0..599] s)
    uint64_t slot_sum_ = 0;
    uint32_t slot_count_ = 0;

    // Closed 24-hour history ring buffer (144 slots, 1-based seq)
    uint16_t ring_[LET_HIST_SLOTS] = {};
    uint32_t hist_last_seq_ = 0;

    void advance_slots_locked(uint32_t now_s);
    int16_t compute_delta_15m_locked(uint32_t now_s) const;
    uint16_t compute_err_flags_locked(uint32_t now_s, uint16_t &age_s_out) const;
};