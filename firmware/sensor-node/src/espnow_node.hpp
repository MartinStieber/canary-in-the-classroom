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
    esp_err_t init(SensorHistory *history);
    // 0 = MAC desky není v let_proto.hpp, uzel na REQ neodpovídá.
    uint8_t node_id() const { return node_id_; }

private:
    static EspNowNode *instance_;

    SensorHistory *history_ = nullptr;
    uint8_t node_id_ = 0;
    uint8_t panel_mac_[6] = PANEL_MAC;

    QueueHandle_t req_queue_ = nullptr;
    SemaphoreHandle_t tx_done_sem_ = nullptr;
    volatile bool last_tx_ok_ = false;
    // Callbacky odeslání chodí ve stejném pořadí jako esp_now_send(). Podle
    // počítadel se pozná, že callback patří k právě čekajícímu odeslání, a ne
    // k předchozímu, které už vypršelo.
    volatile uint32_t tx_done_count_ = 0;
    uint32_t tx_sent_count_ = 0;

    // Uložená odpověď pro opakovaný REQ (stejný req_id i obsah požadavku)
    bool has_cached_reply_ = false;
    let_req_t cached_req_ = {};
    let_resp_t cached_resp_ = {};
    let_hist_t cached_hist_[2] = {};

    static uint8_t resolve_node_id(const uint8_t sta_mac[6]);
    static bool same_request(const let_req_t &a, const let_req_t &b);
    static void on_recv_cb(const esp_now_recv_info_t *info, const uint8_t *data, int len);

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
    static void on_send_cb(const esp_now_send_info_t *tx_info, esp_now_send_status_t status);
#else
    static void on_send_cb(const uint8_t *mac_addr, esp_now_send_status_t status);
#endif

    static void responder_task_entry(void *arg);
    void responder_loop();
    bool send_and_wait(const void *payload, size_t len);
    bool wait_tx_done(uint32_t target, uint32_t timeout_ms);
};