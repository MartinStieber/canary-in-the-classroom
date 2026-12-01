#include "espnow_node.hpp"

#include <cstring>
#include "esp_event.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char *TAG = "espnow-node";
constexpr uint32_t TX_WAIT_MS = 50;

uint32_t uptime_sec()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000000ULL);
}

EspNowNode *EspNowNode::instance_ = nullptr;

uint8_t EspNowNode::resolve_node_id(const uint8_t sta_mac[6])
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
    return 0;
}

bool EspNowNode::same_request(const let_req_t &a, const let_req_t &b)
{
    return a.hdr.req_id == b.hdr.req_id &&
           a.flags == b.flags &&
           a.known_boot_id == b.known_boot_id &&
           a.have_seq == b.have_seq;
}

esp_err_t EspNowNode::init(SensorHistory *history)
{
    if (history == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    history_ = history;
    instance_ = this;

    req_queue_ = xQueueCreate(4, sizeof(let_req_t));
    tx_done_sem_ = xSemaphoreCreateBinary();
    if (req_queue_ == nullptr || tx_done_sem_ == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return err;
    }

    err = esp_netif_init();
    if (err != ESP_OK) {
        return err;
    }

    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_wifi_start();
    if (err != ESP_OK) {
        return err;
    }

    err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_wifi_set_channel(CHANNEL, WIFI_SECOND_CHAN_NONE);
    if (err != ESP_OK) {
        return err;
    }

    uint8_t sta_mac[6] = {};
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, sta_mac));
    node_id_ = resolve_node_id(sta_mac);

    if (node_id_ == 0) {
        // Neznámá deska by se jinak tvářila jako jiný uzel a odpovědi by se pletly.
        ESP_LOGE(TAG, "STA MAC %02X:%02X:%02X:%02X:%02X:%02X is not in let_proto.hpp "
                      "(NODE_1_MAC..NODE_3_MAC): node will NOT answer the panel",
                 sta_mac[0], sta_mac[1], sta_mac[2], sta_mac[3], sta_mac[4], sta_mac[5]);
    } else {
        ESP_LOGI(TAG, "STA MAC %02X:%02X:%02X:%02X:%02X:%02X -> node_id=%u (channel=%d)",
                 sta_mac[0], sta_mac[1], sta_mac[2], sta_mac[3], sta_mac[4], sta_mac[5],
                 node_id_, CHANNEL);
    }

    err = esp_now_init();
    if (err != ESP_OK) {
        return err;
    }

    ESP_ERROR_CHECK(esp_now_register_recv_cb(on_recv_cb));
    ESP_ERROR_CHECK(esp_now_register_send_cb(on_send_cb));

    static constexpr uint8_t kPanelMac[6] = PANEL_MAC;
    std::memcpy(panel_mac_, kPanelMac, 6);

    esp_now_peer_info_t peer = {};
    std::memcpy(peer.peer_addr, panel_mac_, 6);
    peer.channel = CHANNEL;
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = false;

    err = esp_now_add_peer(&peer);
    if (err != ESP_OK) {
        return err;
    }

    if (xTaskCreate(responder_task_entry, "espnow_resp", 4096, this, 5, nullptr) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

void EspNowNode::on_recv_cb(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (instance_ == nullptr || info == nullptr || data == nullptr || instance_->node_id_ == 0) {
        return;
    }
    if (len != static_cast<int>(sizeof(let_req_t))) {
        return;
    }
    if (std::memcmp(info->src_addr, instance_->panel_mac_, 6) != 0) {
        return;
    }

    let_req_t req;
    std::memcpy(&req, data, sizeof(req));

    if (req.hdr.magic != LET_MAGIC ||
        req.hdr.version != LET_VERSION ||
        req.hdr.type != LET_MSG_REQ ||
        req.hdr.team_id != LET_TEAM_ID ||
        req.hdr.node_id != instance_->node_id_) {
        return;
    }

    // Non-blocking enqueue from Wi-Fi task
    (void)xQueueSend(instance_->req_queue_, &req, 0);
}

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
void EspNowNode::on_send_cb(const esp_now_send_info_t *tx_info, esp_now_send_status_t status)
{
    (void)tx_info;
#else
void EspNowNode::on_send_cb(const uint8_t *mac_addr, esp_now_send_status_t status)
{
    (void)mac_addr;
#endif
    if (instance_ != nullptr && instance_->tx_done_sem_ != nullptr) {
        instance_->last_tx_ok_ = (status == ESP_NOW_SEND_SUCCESS);
        instance_->tx_done_count_ = instance_->tx_done_count_ + 1u;
        xSemaphoreGive(instance_->tx_done_sem_);
    }
}

void EspNowNode::responder_task_entry(void *arg)
{
    static_cast<EspNowNode *>(arg)->responder_loop();
}

bool EspNowNode::wait_tx_done(uint32_t target, uint32_t timeout_ms)
{
    const TickType_t start = xTaskGetTickCount();
    const TickType_t limit = pdMS_TO_TICKS(timeout_ms);
    while (static_cast<int32_t>(tx_done_count_ - target) < 0) {
        const TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= limit || xSemaphoreTake(tx_done_sem_, limit - elapsed) != pdTRUE) {
            // Callback mohl přijít těsně před vypršením
            return static_cast<int32_t>(tx_done_count_ - target) >= 0;
        }
    }
    return true;
}

bool EspNowNode::send_and_wait(const void *payload, size_t len)
{
    // Callback předchozího odeslání ještě nepřišel: chvíli na něj počkat, jinak ho
    // odepsat, aby se jeho pozdní příchod nepočítal jako potvrzení tohoto odeslání.
    if (tx_done_count_ != tx_sent_count_ && !wait_tx_done(tx_sent_count_, TX_WAIT_MS)) {
        ESP_LOGW(TAG, "previous esp_now_send callback lost");
        tx_sent_count_ = tx_done_count_;
    }
    (void)xSemaphoreTake(tx_done_sem_, 0);

    const esp_err_t err = esp_now_send(panel_mac_, static_cast<const uint8_t *>(payload), len);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_now_send failed: %s", esp_err_to_name(err));
        return false;
    }
    const uint32_t my_tx = ++tx_sent_count_;

    if (!wait_tx_done(my_tx, TX_WAIT_MS)) {
        ESP_LOGW(TAG, "esp_now_send callback timeout");
        return false;
    }
    return last_tx_ok_;
}

void EspNowNode::responder_loop()
{
    let_req_t req = {};
    while (true) {
        if (xQueueReceive(req_queue_, &req, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        const bool is_retry = has_cached_reply_ && same_request(req, cached_req_);
        if (!is_retry) {
            history_->build_reply(node_id_, req, uptime_sec(), cached_resp_, cached_hist_);
            cached_req_ = req;
            has_cached_reply_ = true;
        }

        ESP_LOGI(TAG, "REQ id=0x%04X%s -> RESP (co2=%u, delta15m=%d, chunks=%u, err=0x%04X)",
                 req.hdr.req_id,
                 is_retry ? " [RETRY]" : "",
                 cached_resp_.co2_ppm,
                 cached_resp_.co2_delta_15m,
                 cached_resp_.hist_chunks,
                 cached_resp_.err_flags);

        if (!send_and_wait(&cached_resp_, sizeof(cached_resp_))) {
            continue;
        }

        for (uint8_t i = 0; i < cached_resp_.hist_chunks; ++i) {
            const size_t chunk_len = LET_HIST_LEN(cached_hist_[i].count);
            if (!send_and_wait(&cached_hist_[i], chunk_len)) {
                break;
            }
        }
    }
}