#include <cmath>
#include <cstdint>
#include <cstring>

#include "esp_event.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "let_proto.hpp"

static constexpr char TAG[] = "c3-dummy-node";

// Used if this board's STA MAC is not listed in NODE_1_MAC..NODE_3_MAC
static constexpr uint8_t FALLBACK_NODE_ID = 1;

// Dummy generator timing
static constexpr uint32_t SAMPLE_INTERVAL_MS = 5000;  // 5 s (matches SCD41 cadence)
static constexpr uint32_t HIST_SLOT_SEC      = 600;   // 10 min per history slot
static constexpr uint32_t PREFILL_HIST_SLOTS = 24;    // 4 hours preloaded at boot (0 to disable)
static constexpr uint32_t TX_WAIT_MS         = 50;

static constexpr size_t HIST_CAP          = 144;      // 24 h @ 10-min slots
static constexpr size_t DELTA_15M_SAMPLES = 180;      // 15 min @ 5 s/sample

namespace {

portMUX_TYPE g_state_mux = portMUX_INITIALIZER_UNLOCKED;

uint8_t  g_node_id = FALLBACK_NODE_ID;
uint8_t  g_panel_mac[6] = PANEL_MAC;
uint32_t g_boot_id = 1;
uint8_t  g_reset_reason = LET_RST_UNKNOWN;  // RESP.reset_reason, set once at boot

// Live simulated telemetry
uint16_t g_co2_ppm = 520;
int16_t  g_temp_c_x100 = 2210;
uint16_t g_rh_x100 = 4650;
int16_t  g_co2_delta_15m = INT16_MIN;
int64_t  g_last_sample_us = 0;

// 15-minute rolling buffer for delta calculation
uint16_t g_recent_co2[DELTA_15M_SAMPLES] = {};
size_t   g_recent_count = 0;
size_t   g_recent_head = 0;

// 144-slot circular history buffer (1-based sequence numbers)
uint16_t g_hist_ring[HIST_CAP] = {};
uint32_t g_hist_last_seq = 0;

// Current open 10-minute accumulator
uint32_t g_slot_sum = 0;
uint32_t g_slot_samples = 0;
uint32_t g_cur_slot_idx = 0;

// ESP-NOW synchronization primitives & retry cache
QueueHandle_t     g_req_queue = nullptr;
SemaphoreHandle_t g_tx_done_sem = nullptr;
volatile bool     g_last_tx_ok = false;

bool       g_has_cached_reply = false;
let_resp_t g_cached_resp = {};
let_hist_t g_cached_hist[2] = {};

uint32_t uptime_sec()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000000ULL);
}

// esp_reset_reason() -> LET_RST_* (let_proto.hpp), explicit so the wire
// values do not depend on the ESP-IDF version. Same as sensor-node.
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

uint8_t resolve_node_id(const uint8_t sta_mac[6], uint8_t fallback)
{
    static constexpr uint8_t kNodeMacs[3][6] = {
        NODE_1_MAC,
        NODE_2_MAC,
        NODE_3_MAC,
    };
    for (uint8_t i = 0; i < 3; ++i) {
        if (std::memcmp(sta_mac, kNodeMacs[i], 6) == 0) {
            return static_cast<uint8_t>(i + 1);
        }
    }
    return fallback;
}

void push_closed_slot_locked(uint16_t avg_co2)
{
    g_hist_last_seq++;
    const size_t idx = (g_hist_last_seq - 1U) % HIST_CAP;
    g_hist_ring[idx] = avg_co2;
}

void prefill_history(uint8_t node_id)
{
    taskENTER_CRITICAL(&g_state_mux);
    for (uint32_t i = 0; i < PREFILL_HIST_SLOTS; ++i) {
        const double phase = (static_cast<double>(i) * 0.35) + (node_id * 0.8);
        const double wave = 760.0 + 320.0 * std::sin(phase) + (node_id - 1) * 65.0;
        push_closed_slot_locked(static_cast<uint16_t>(wave));
    }
    taskEXIT_CRITICAL(&g_state_mux);
}

void build_reply(const let_req_t &req, let_resp_t &resp, let_hist_t hist_out[2])
{
    std::memset(&resp, 0, sizeof(resp));
    std::memset(hist_out, 0, sizeof(let_hist_t) * 2);

    const int64_t now_us = esp_timer_get_time();

    uint32_t hist_last_seq = 0;
    uint32_t avail_slots = 0;
    uint32_t start_seq = 0;
    uint16_t slot_copy[HIST_CAP] = {};

    taskENTER_CRITICAL(&g_state_mux);
    resp.hdr.magic   = LET_MAGIC;
    resp.hdr.version = LET_VERSION;
    resp.hdr.type    = LET_MSG_RESP;
    resp.hdr.team_id = LET_TEAM_ID;
    resp.hdr.node_id = g_node_id;
    resp.hdr.req_id  = req.hdr.req_id;

    resp.boot_id       = g_boot_id;
    resp.uptime_s      = static_cast<uint32_t>(now_us / 1000000ULL);
    resp.co2_ppm       = g_co2_ppm;
    resp.temp_c_x100   = g_temp_c_x100;
    resp.rh_x100       = g_rh_x100;
    resp.co2_delta_15m = g_co2_delta_15m;
    resp.age_s         = (g_last_sample_us > 0)
                             ? static_cast<uint16_t>((now_us - g_last_sample_us) / 1000000ULL)
                             : 0;
    resp.err_flags     = 0x0000;
    resp.hist_last_seq = g_hist_last_seq;
    resp.reset_reason  = g_reset_reason;
    hist_last_seq      = g_hist_last_seq;

    const bool want_hist = (req.flags & LET_F_WANT_HIST) != 0;
    if (want_hist && hist_last_seq > 0) {
        const uint32_t max_retained = (hist_last_seq < HIST_CAP) ? hist_last_seq : HIST_CAP;
        const uint32_t oldest_seq   = hist_last_seq - max_retained + 1U;

        const bool full_resync = (req.known_boot_id != g_boot_id) ||
                                 ((req.flags & LET_F_FULL_RESYNC) != 0) ||
                                 (req.have_seq > hist_last_seq);

        if (full_resync) {
            start_seq = oldest_seq;
            avail_slots = max_retained;
        } else if (req.have_seq < hist_last_seq) {
            start_seq = (req.have_seq + 1U < oldest_seq) ? oldest_seq : (req.have_seq + 1U);
            avail_slots = hist_last_seq - start_seq + 1U;
        }

        for (uint32_t i = 0; i < avail_slots; ++i) {
            const uint32_t seq = start_seq + i;
            slot_copy[i] = g_hist_ring[(seq - 1U) % HIST_CAP];
        }
    }
    taskEXIT_CRITICAL(&g_state_mux);

    if (avail_slots == 0) {
        resp.hist_chunks = 0;
        return;
    }

    const uint8_t chunk_total = static_cast<uint8_t>((avail_slots + 99U) / 100U);
    resp.hist_chunks = chunk_total;

    uint32_t offset = 0;
    for (uint8_t c = 0; c < chunk_total; ++c) {
        const uint32_t rem = avail_slots - offset;
        const uint8_t cnt = static_cast<uint8_t>(rem > 100U ? 100U : rem);

        hist_out[c].hdr.magic   = LET_MAGIC;
        hist_out[c].hdr.version = LET_VERSION;
        hist_out[c].hdr.type    = LET_MSG_HIST;
        hist_out[c].hdr.team_id = LET_TEAM_ID;
        hist_out[c].hdr.node_id = g_node_id;
        hist_out[c].hdr.req_id  = req.hdr.req_id;

        hist_out[c].first_seq   = start_seq + offset;
        hist_out[c].chunk_idx   = c;
        hist_out[c].chunk_total = chunk_total;
        hist_out[c].count       = cnt;

        for (uint8_t j = 0; j < cnt; ++j) {
            hist_out[c].co2_avg[j] = slot_copy[offset + j];
        }
        offset += cnt;
    }
}

void on_recv_cb(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (g_req_queue == nullptr || info == nullptr || data == nullptr) {
        return;
    }
    if (len != static_cast<int>(sizeof(let_req_t))) {
        return;
    }
    if (std::memcmp(info->src_addr, g_panel_mac, 6) != 0) {
        return;
    }

    let_req_t req;
    std::memcpy(&req, data, sizeof(req));

    if (req.hdr.magic != LET_MAGIC ||
        req.hdr.version != LET_VERSION ||
        req.hdr.type != LET_MSG_REQ ||
        req.hdr.team_id != LET_TEAM_ID ||
        req.hdr.node_id != g_node_id) {
        return;
    }

    (void)xQueueSend(g_req_queue, &req, 0);
}

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
void on_send_cb(const esp_now_send_info_t *tx_info, esp_now_send_status_t status)
{
    (void)tx_info;
#else
void on_send_cb(const uint8_t *mac_addr, esp_now_send_status_t status)
{
    (void)mac_addr;
#endif
    if (g_tx_done_sem != nullptr) {
        g_last_tx_ok = (status == ESP_NOW_SEND_SUCCESS);
        xSemaphoreGive(g_tx_done_sem);
    }
}

bool send_and_wait(const void *payload, size_t len)
{
    (void)xSemaphoreTake(g_tx_done_sem, 0);
    g_last_tx_ok = false;

    const esp_err_t err = esp_now_send(g_panel_mac, static_cast<const uint8_t *>(payload), len);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_now_send failed: %s", esp_err_to_name(err));
        return false;
    }
    if (xSemaphoreTake(g_tx_done_sem, pdMS_TO_TICKS(TX_WAIT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "esp_now_send callback timeout");
        return false;
    }
    return g_last_tx_ok;
}

void responder_task(void *arg)
{
    (void)arg;
    let_req_t req = {};
    while (true) {
        if (xQueueReceive(g_req_queue, &req, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        const bool is_retry = g_has_cached_reply && (req.hdr.req_id == g_cached_resp.hdr.req_id);
        if (!is_retry) {
            build_reply(req, g_cached_resp, g_cached_hist);
            g_has_cached_reply = true;
        }

        ESP_LOGI(TAG, "REQ id=0x%04X%s -> RESP (co2=%u, delta15m=%d, chunks=%u)",
                 req.hdr.req_id,
                 is_retry ? " [RETRY]" : "",
                 g_cached_resp.co2_ppm,
                 g_cached_resp.co2_delta_15m,
                 g_cached_resp.hist_chunks);

        if (!send_and_wait(&g_cached_resp, sizeof(g_cached_resp))) {
            continue;
        }

        for (uint8_t i = 0; i < g_cached_resp.hist_chunks; ++i) {
            const size_t chunk_len = LET_HIST_LEN(g_cached_hist[i].count);
            if (!send_and_wait(&g_cached_hist[i], chunk_len)) {
                break;
            }
        }
    }
}

void dummy_sensor_task(void *arg)
{
    (void)arg;
    uint32_t tick = 0;

    while (true) {
        const int64_t now_us = esp_timer_get_time();
        const uint32_t up_s = static_cast<uint32_t>(now_us / 1000000ULL);
        const double t = static_cast<double>(tick) * 0.08 + (g_node_id * 0.9);

        // Smooth classroom CO2 curve (~460 ppm to ~1260 ppm) + slight jitter
        const int jitter = static_cast<int>(esp_random() % 11U) - 5;
        const uint16_t co2 = static_cast<uint16_t>(
            840.0 + 380.0 * std::sin(t) + (g_node_id - 1) * 75.0 + jitter);
        const int16_t temp_x100 = static_cast<int16_t>(
            2220.0 + 140.0 * std::sin(t * 0.4) + (g_node_id - 1) * 55);
        const uint16_t rh_x100 = static_cast<uint16_t>(
            4700.0 - 450.0 * std::sin(t * 0.4));

        taskENTER_CRITICAL(&g_state_mux);
        g_co2_ppm = co2;
        g_temp_c_x100 = temp_x100;
        g_rh_x100 = rh_x100;
        g_last_sample_us = now_us;

        // 15-minute delta ring buffer
        if (g_recent_count == DELTA_15M_SAMPLES) {
            const uint16_t oldest = g_recent_co2[g_recent_head];
            g_co2_delta_15m = static_cast<int16_t>(
                static_cast<int32_t>(co2) - static_cast<int32_t>(oldest));
        } else {
            g_co2_delta_15m = INT16_MIN;
            g_recent_count++;
        }
        g_recent_co2[g_recent_head] = co2;
        g_recent_head = (g_recent_head + 1U) % DELTA_15M_SAMPLES;

        // 10-minute history slot rollup
        const uint32_t slot_idx = up_s / HIST_SLOT_SEC;
        if (slot_idx != g_cur_slot_idx) {
            if (g_slot_samples > 0) {
                push_closed_slot_locked(static_cast<uint16_t>(g_slot_sum / g_slot_samples));
            }
            g_cur_slot_idx = slot_idx;
            g_slot_sum = 0;
            g_slot_samples = 0;
        }
        g_slot_sum += co2;
        g_slot_samples++;
        taskEXIT_CRITICAL(&g_state_mux);

        if ((tick % 6U) == 0U) {
            ESP_LOGI(TAG, "Dummy sample [node=%u]: CO2=%u ppm, T=%.2f C, RH=%.2f %%, hist_last_seq=%lu",
                     g_node_id, co2, temp_x100 / 100.0f, rh_x100 / 100.0f,
                     static_cast<unsigned long>(g_hist_last_seq));
        }

        tick++;
        vTaskDelay(pdMS_TO_TICKS(SAMPLE_INTERVAL_MS));
    }
}

}  // namespace

extern "C" void app_main(void)
{
    do {
        g_boot_id = esp_random();
    } while (g_boot_id == 0);
    g_reset_reason = let_reset_reason(esp_reset_reason());

    g_req_queue = xQueueCreate(4, sizeof(let_req_t));
    g_tx_done_sem = xSemaphoreCreateBinary();
    configASSERT(g_req_queue != nullptr && g_tx_done_sem != nullptr);

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(esp_netif_init());
    err = esp_event_loop_create_default();
    if (err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(err);
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_channel(CHANNEL, WIFI_SECOND_CHAN_NONE));

    uint8_t sta_mac[6] = {};
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, sta_mac));
    g_node_id = resolve_node_id(sta_mac, FALLBACK_NODE_ID);

    prefill_history(g_node_id);

    ESP_LOGI(TAG, "Dummy Node STA MAC (copy to NODE_%u_MAC): %02X:%02X:%02X:%02X:%02X:%02X",
             g_node_id,
             sta_mac[0], sta_mac[1], sta_mac[2], sta_mac[3], sta_mac[4], sta_mac[5]);
    ESP_LOGI(TAG, "Active node_id=%u, boot_id=0x%08lX, reset_reason=%u, channel=%d, prefilled_slots=%lu",
             g_node_id, static_cast<unsigned long>(g_boot_id), g_reset_reason, CHANNEL,
             static_cast<unsigned long>(PREFILL_HIST_SLOTS));

    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_recv_cb(on_recv_cb));
    ESP_ERROR_CHECK(esp_now_register_send_cb(on_send_cb));

    esp_now_peer_info_t peer = {};
    std::memcpy(peer.peer_addr, g_panel_mac, 6);
    peer.channel = CHANNEL;
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = false;
    ESP_ERROR_CHECK(esp_now_add_peer(&peer));

    xTaskCreate(dummy_sensor_task, "dummy_sens", 3072, nullptr, 4, nullptr);
    xTaskCreate(responder_task, "espnow_resp", 4096, nullptr, 5, nullptr);
}