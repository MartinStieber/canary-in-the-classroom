#pragma once

#include <cstdint>
#include "esp_err.h"
#include "esp_idf_version.h"
#include "esp_now.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "history.hpp"
#include "let_proto.hpp"

class EspNowNode {
public:
    esp_err_t init(SensorHistory *history, uint8_t fallback_node_id = 1);
    uint8_t node_id() const { return node_id_; }

private:
    static EspNowNode *instance_;

    SensorHistory *history_ = nullptr;
    uint8_t node_id_ = 1;
    uint8_t panel_mac_[6] = PANEL_MAC;

    QueueHandle_t req_queue_ = nullptr;
    SemaphoreHandle_t tx_done_sem_ = nullptr;
    volatile bool last_tx_ok_ = false;

    // Cached response for identical req_id retries
    bool has_cached_reply_ = false;
    let_resp_t cached_resp_ = {};
    let_hist_t cached_hist_[2] = {};

    static uint8_t resolve_node_id(const uint8_t sta_mac[6], uint8_t fallback);
    static void on_recv_cb(const esp_now_recv_info_t *info, const uint8_t *data, int len);

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
    static void on_send_cb(const esp_now_send_info_t *tx_info, esp_now_send_status_t status);
#else
    static void on_send_cb(const uint8_t *mac_addr, esp_now_send_status_t status);
#endif

    static void responder_task_entry(void *arg);
    void responder_loop();
    bool send_and_wait(const void *payload, size_t len);
};