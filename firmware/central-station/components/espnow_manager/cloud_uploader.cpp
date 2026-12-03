#include "cloud_uploader.hpp"

#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "cloud_proto.hpp"
#include "let_proto.hpp"
#include "panel_clock.hpp"
#include "secrets.h"

namespace
{

constexpr EventBits_t GOT_IP_BIT = BIT0;

StaticEventGroup_t s_wifiEventsBuffer;
EventGroupHandle_t s_wifiEvents = nullptr;

/** true = už se nepřipojovat znovu (úklid nebo vypršel čas). */
volatile bool s_stopReconnecting = false;

void wifiEventHandler(void *, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
    {
        const auto *info = static_cast<const wifi_event_sta_disconnected_t *>(data);
        ESP_LOGW("CloudUploader", "Wi-Fi disconnected, reason %d", info != nullptr ? info->reason : -1);

        if (!s_stopReconnecting)
        {
            esp_wifi_connect(); // zkoušet znovu, dokud nevyprší WIFI_CONNECT_TIMEOUT_MS
        }
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
        const auto *info = static_cast<const ip_event_got_ip_t *>(data);
        ESP_LOGI("CloudUploader", "Got IP " IPSTR, IP2STR(&info->ip_info.ip));
        xEventGroupSetBits(s_wifiEvents, GOT_IP_BIT);
    }
}

} // namespace

const char *CloudUploader::resultName(Result result)
{
    switch (result)
    {
    case Result::Ok:
        return "ok";
    case Result::NotConfigured:
        return "not configured";
    case Result::Retry:
        return "retry";
    case Result::Rejected:
        return "rejected";
    case Result::TooLarge:
        return "too large";
    }
    return "?";
}

bool CloudUploader::configured()
{
    return CLOUD_WIFI_SSID[0] != '\0' && CLOUD_URL[0] != '\0';
}

CloudUploader::Result CloudUploader::upload(const EspNowManager::recv_data &rx, bool synced,
                                            const cloud::PanelStatus &panel, uint8_t nodeMask)
{
    httpStatus = 0;
    pending = false;
    for (bool &c : prevConfirmed)
    {
        c = false;
    }

    if (!configured())
    {
        ESP_LOGW(TAG, "Upload skipped: CLOUD_WIFI_SSID or CLOUD_URL is empty (secrets.h)");
        return Result::NotConfigured;
    }

    if (busy)
    {
        ESP_LOGE(TAG, "Upload skipped: previous upload task is still running");
        return Result::Retry;
    }

    // NVS (potvrzení serveru, kalibrace rádia). Obvykle už ho inicializoval EspNowManager.
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "nvs_flash_init: %s", esp_err_to_name(err));
    }

    // ------------------------------------------------------- sestavení dávky

    static_assert(EspNowManager::NODE_COUNT == cloud::kMaxNodes, "počet uzlů a ack se musí shodovat");

    cloud::NodeReport reports[EspNowManager::NODE_COUNT];
    sent_history sent[EspNowManager::NODE_COUNT];
    size_t reportCount = 0;
    size_t slotCount = 0;

    for (size_t i = 0; i < EspNowManager::NODE_COUNT; i++)
    {
        if ((nodeMask & (1u << i)) == 0)
        {
            continue;
        }

        cloud::NodeReport &r = reports[reportCount++];
        r.node_id = static_cast<uint8_t>(i + 1);
        r.online = synced && rx.valid[i];

        // Historie předchozího běhu uzlu (po jeho restartu) má přednost:
        // aktuální historie na panelu i uzlu ještě vydrží, ta stará už jen v NVS panelu.
        // Posílá se jen nejstarší z fronty (rx.prev_history), jedna za nahrání.
        const bool sendingPrev = addPrevious(r, rx, i, sent[i]);
        if (sendingPrev)
        {
            slotCount += r.prev_count;
            pending = true;
        }
        else if (prevConfirmed[i] && rx.prev_queued[i] > 1)
        {
            pending = true; // nejstarší už server měl, ve frontě čeká další
        }

        if (!r.online)
        {
            continue;
        }

        r.boot_id = rx.boot_id[i];
        r.rssi = rx.RSSI[i];
        r.err = rx.err_flags[i];
        r.uptime_s = rx.uptime_s[i];
        r.reset_reason = cloud::resetReasonName(rx.reset_reason[i]);
        r.co2 = rx.co2_ppm[i];
        r.t_x100 = rx.temp_c_x100[i];
        r.rh_x100 = rx.rh_x100[i];
        r.d15 = rx.co2_delta_15m[i];
        r.age_s = rx.age_s[i];

        // Historii posílat jen potvrzenou v tomto cyklu: server bere její
        // poslední slot jako "teď" a podle něj počítá časy slotů
        const EspNowManager::history_data &hist = rx.history[i];
        if (sendingPrev || !rx.history_valid[i] || hist.count == 0 || hist.first_seq == 0)
        {
            continue;
        }

        const uint32_t histLast = hist.first_seq + hist.count - 1;
        uint32_t start = hist.first_seq;

        const uploaded_mark mark = loadMark(r.node_id);
        if (mark.boot_id == r.boot_id && mark.last_seq >= hist.first_seq)
        {
            if (mark.last_seq >= histLast)
            {
                continue; // všechno už server má
            }
            start = mark.last_seq + 1;
        }

        r.hist_first_seq = start;
        r.hist = &hist.co2_avg[start - hist.first_seq];
        r.hist_count = static_cast<uint16_t>(histLast - start + 1);
        slotCount += r.hist_count;

        sent[i] = {true, r.boot_id, start, histLast, false};
    }

    jsonLength = cloud::buildIngestJson(json, sizeof(json), LET_TEAM_ID, panel, reports, reportCount);

    if (jsonLength == 0)
    {
        ESP_LOGE(TAG, "Payload does not fit into %u B", static_cast<unsigned>(sizeof(json)));
        return Result::TooLarge;
    }

    ESP_LOGI(TAG, "Uploading %u nodes, %u history slots, %u B",
             static_cast<unsigned>(reportCount), static_cast<unsigned>(slotCount),
             static_cast<unsigned>(jsonLength));

    // ------------------------------------------------- přenos v pomocném tasku

    if (done == nullptr)
    {
        done = xSemaphoreCreateBinaryStatic(&doneBuffer);
    }

    busy = true;
    cancelRequested = false;
    taskError = ESP_FAIL;
    responseLength = 0;

    if (xTaskCreate(taskMain, "cloud_upload", TASK_STACK_SIZE, this, 5, nullptr) != pdPASS)
    {
        busy = false;
        ESP_LOGE(TAG, "Failed to create upload task");
        return Result::Retry;
    }

    if (xSemaphoreTake(done, pdMS_TO_TICKS(HARD_TIMEOUT_MS)) != pdTRUE)
    {
        // Zrušit: Wi-Fi vypnout odsud, rozběhnuté síťové operace pomocného tasku
        // pak rychle selžou a task uklidí. Jinak by Wi-Fi běžela souběžně
        // s následujícím překreslením displeje (špička odběru).
        ESP_LOGE(TAG, "Upload did not finish in %" PRIu32 " ms, cancelling", HARD_TIMEOUT_MS);
        cancelRequested = true;
        s_stopReconnecting = true;
        esp_wifi_disconnect();
        esp_wifi_stop();
        if (xSemaphoreTake(done, pdMS_TO_TICKS(CANCEL_TIMEOUT_MS)) == pdTRUE)
        {
            busy = false;
        }
        else
        {
            // Task necháváme doběhnout (data jsou statická), panel stejně brzy usne
            ESP_LOGE(TAG, "Upload task still running after cancel");
        }
        return Result::Retry;
    }

    busy = false;

    if (taskError != ESP_OK)
    {
        ESP_LOGW(TAG, "Upload failed: %s", esp_err_to_name(taskError));
        return Result::Retry;
    }

    // --------------------------------------------------- zpracování odpovědi

    if (httpStatus == CLOUD_HTTP_BAD_REQUEST || httpStatus == CLOUD_HTTP_UNAUTHORIZED ||
        httpStatus == CLOUD_HTTP_FORBIDDEN)
    {
        ESP_LOGE(TAG, "Server rejected upload: HTTP %d: %.*s", httpStatus,
                 static_cast<int>(responseLength), response);
        return Result::Rejected;
    }

    if (httpStatus == CLOUD_HTTP_TOO_LARGE)
    {
        ESP_LOGW(TAG, "Server says payload is too large (HTTP %d)", httpStatus);
        return Result::TooLarge;
    }

    if ((httpStatus >= 300 && httpStatus < 400) || httpStatus == 404 || httpStatus == 405)
    {
        // Redirect je vypnutý; 3xx/404/405 skoro jistě znamená špatnou adresu, ne výpadek sítě
        ESP_LOGE(TAG, "Upload failed: HTTP %d, check CLOUD_URL in secrets.h (%s)", httpStatus,
                 CLOUD_URL);
        return Result::Retry;
    }

    if (httpStatus != CLOUD_HTTP_OK)
    {
        ESP_LOGW(TAG, "Upload failed: HTTP %d", httpStatus);
        return Result::Retry;
    }

    cloud::IngestResponse resp;

    if (!cloud::parseIngestResponse(response, responseLength, resp))
    {
        ESP_LOGW(TAG, "Unreadable response: %.*s", static_cast<int>(responseLength), response);
        return Result::Retry;
    }

    if (!resp.ok)
    {
        ESP_LOGE(TAG, "Server answered ok=false: %.*s", static_cast<int>(responseLength), response);
        return Result::Rejected;
    }

    if (panel_clock::isValidUnix(resp.server_unix))
    {
        serverUnix = resp.server_unix;
        panel_clock::set(resp.server_unix);
    }
    else
    {
        ESP_LOGW(TAG, "Response has no valid server_unix, clock not set");
    }

    // Jazyk posílá server v každé odpovědi, pokud je nastavený. Do NVS jen při
    // změně (šetří flash). Panel podle language() pozná, že má překreslit.
    if (resp.lang != cloud::Lang::Unknown)
    {
        saveLanguage(resp.lang);
    }

    // Posunout "odesláno do" jen u uzlů, které server potvrdil a k odeslaným datům
    for (size_t i = 0; i < EspNowManager::NODE_COUNT; i++)
    {
        const cloud::Ack &ack = resp.ack[i];
        const sent_history &s = sent[i];

        if (!s.sent)
        {
            continue;
        }

        if (!ack.present || ack.boot_id != s.boot_id ||
            ack.last_seq < s.first_seq || ack.last_seq > s.last_seq)
        {
            ESP_LOGW(TAG, "Node %u: history not acknowledged, will be sent again",
                     static_cast<unsigned>(i + 1));
            continue;
        }

        if (s.prev)
        {
            // Předchozí běh je na serveru celý; značku pro aktuální boot_id neměnit
            prevConfirmed[i] = ack.last_seq == s.last_seq;
            continue;
        }

        saveMark(static_cast<uint8_t>(i + 1), {ack.boot_id, ack.last_seq});
    }

    ESP_LOGI(TAG, "Upload ok: %" PRIu32 " inserted, %" PRIu32 " duplicates",
             resp.inserted, resp.duplicates);

    return Result::Ok;
}

bool CloudUploader::addPrevious(cloud::NodeReport &r, const EspNowManager::recv_data &rx, size_t i,
                                sent_history &sent)
{
    const EspNowManager::history_data &prev = rx.prev_history[i];
    const uint32_t bootId = rx.prev_boot_id[i];
    if (prev.count == 0 || prev.first_seq == 0 || bootId == 0)
    {
        return false;
    }

    const uint32_t last = prev.first_seq + prev.count - 1;
    uint32_t start = prev.first_seq;

    // Část (nebo všechno) mohl server potvrdit ještě před restartem uzlu
    const uploaded_mark mark = loadMark(r.node_id);
    if (mark.boot_id == bootId && mark.last_seq >= prev.first_seq)
    {
        if (mark.last_seq >= last)
        {
            prevConfirmed[i] = true; // server ji má celou, jen ji zahodit
            return false;
        }
        start = mark.last_seq + 1;
    }

    r.prev_boot_id = bootId;
    r.prev_first_seq = start;
    r.prev = &prev.co2_avg[start - prev.first_seq];
    r.prev_count = static_cast<uint16_t>(last - start + 1);

    // Kdy panel nejnovější slot naposledy viděl; server podle toho dopočítá čas,
    // když na tuto řadu nemá na co navázat
    const uint32_t now = panel_clock::now();
    if (now != 0 && rx.prev_hist_unix[i] != 0 && now >= rx.prev_hist_unix[i])
    {
        r.prev_age_s = now - rx.prev_hist_unix[i];
    }

    sent = {true, bootId, start, last, true};
    ESP_LOGI(TAG, "Node %u: uploading %u slots of previous boot %08" PRIX32,
             static_cast<unsigned>(r.node_id), static_cast<unsigned>(r.prev_count), bootId);
    return true;
}

void CloudUploader::taskMain(void *arg)
{
    auto *self = static_cast<CloudUploader *>(arg);

    self->taskError = self->transfer();

    xSemaphoreGive(self->done);
    vTaskDelete(nullptr);
}

esp_err_t CloudUploader::transfer()
{
    // esp_netif a event loop mohl inicializovat už EspNowManager, opakované volání nevadí
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK)
    {
        return err;
    }

    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
    {
        return err;
    }

    if (s_wifiEvents == nullptr)
    {
        s_wifiEvents = xEventGroupCreateStatic(&s_wifiEventsBuffer);
    }
    xEventGroupClearBits(s_wifiEvents, GOT_IP_BIT);
    s_stopReconnecting = false;

    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    if (netif == nullptr)
    {
        return ESP_FAIL;
    }

    bool wifiInitialized = false;
    bool wifiStarted = false;
    esp_event_handler_instance_t wifiHandler = nullptr;
    esp_event_handler_instance_t ipHandler = nullptr;

    // Jednotlivé kroky; první chyba přeskočí zbytek až na úklid
    wifi_init_config_t initCfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&initCfg);
    wifiInitialized = err == ESP_OK;

    if (err == ESP_OK)
    {
        err = esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                                                  wifiEventHandler, nullptr, &wifiHandler);
    }
    if (err == ESP_OK)
    {
        err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                  wifiEventHandler, nullptr, &ipHandler);
    }
    if (err == ESP_OK)
    {
        // Přihlašovací údaje nezapisovat do flash při každém nahrání
        err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    }
    if (err == ESP_OK)
    {
        err = esp_wifi_set_mode(WIFI_MODE_STA);
    }
    if (err == ESP_OK)
    {
        wifi_config_t cfg{};
        strlcpy(reinterpret_cast<char *>(cfg.sta.ssid), CLOUD_WIFI_SSID, sizeof(cfg.sta.ssid));
        strlcpy(reinterpret_cast<char *>(cfg.sta.password), CLOUD_WIFI_PASSWORD,
                sizeof(cfg.sta.password));
        cfg.sta.threshold.authmode = CLOUD_WIFI_PASSWORD[0] != '\0' ? WIFI_AUTH_WPA2_PSK
                                                                    : WIFI_AUTH_OPEN;
        cfg.sta.pmf_cfg.capable = true;
        cfg.sta.pmf_cfg.required = false;
        err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    }
    if (err == ESP_OK && cancelRequested)
    {
        err = ESP_ERR_TIMEOUT;
    }
    if (err == ESP_OK)
    {
        err = esp_wifi_start();
        wifiStarted = err == ESP_OK;
    }
    if (err == ESP_OK)
    {
        err = esp_wifi_connect();
    }
    if (err == ESP_OK)
    {
        const EventBits_t bits = xEventGroupWaitBits(s_wifiEvents, GOT_IP_BIT, pdFALSE, pdTRUE,
                                                     pdMS_TO_TICKS(WIFI_CONNECT_TIMEOUT_MS));
        if ((bits & GOT_IP_BIT) == 0)
        {
            ESP_LOGW(TAG, "Wi-Fi \"%s\" not connected within %" PRIu32 " ms",
                     CLOUD_WIFI_SSID, WIFI_CONNECT_TIMEOUT_MS);
            err = ESP_ERR_TIMEOUT;
        }
    }
    if (err == ESP_OK && cancelRequested)
    {
        err = ESP_ERR_TIMEOUT;
    }
    if (err == ESP_OK)
    {
        err = post();
    }

    // ------------------------------------------------------------------ úklid
    s_stopReconnecting = true;

    if (ipHandler != nullptr)
    {
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, ipHandler);
    }
    if (wifiHandler != nullptr)
    {
        esp_event_handler_instance_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, wifiHandler);
    }
    if (wifiStarted)
    {
        esp_wifi_disconnect();
        esp_wifi_stop();
    }
    if (wifiInitialized)
    {
        esp_wifi_deinit();
    }
    esp_netif_destroy_default_wifi(netif);

    return err;
}

esp_err_t CloudUploader::post()
{
    if (strncmp(CLOUD_URL, "https://", 8) != 0)
    {
        ESP_LOGW(TAG, "CLOUD_URL is not https, token is sent unencrypted");
    }

    constexpr size_t urlLen = sizeof(CLOUD_URL) - 1;
    constexpr size_t pathLen = sizeof(CLOUD_PATH_INGEST) - 1;
    if (urlLen < pathLen || strcmp(CLOUD_URL + urlLen - pathLen, CLOUD_PATH_INGEST) != 0)
    {
        ESP_LOGW(TAG, "CLOUD_URL does not end with " CLOUD_PATH_INGEST);
    }

    esp_http_client_config_t cfg{};
    cfg.url = CLOUD_URL;
    cfg.method = HTTP_METHOD_POST;
    cfg.timeout_ms = HTTP_TIMEOUT_MS;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.disable_auto_redirect = true; // token neposílat jinam
    cfg.keep_alive_enable = false;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr)
    {
        return ESP_ERR_NO_MEM;
    }

    esp_http_client_set_header(client, "Content-Type", CLOUD_CONTENT_TYPE);
    esp_http_client_set_header(client, CLOUD_AUTH_HEADER, CLOUD_AUTH_PREFIX CLOUD_TOKEN);

    esp_err_t err = cancelRequested ? ESP_ERR_TIMEOUT
                                    : esp_http_client_open(client, static_cast<int>(jsonLength));

    // Zápis těla (může se rozdělit do více volání)
    size_t written = 0;
    while (err == ESP_OK && written < jsonLength)
    {
        const int n = esp_http_client_write(client, json + written,
                                            static_cast<int>(jsonLength - written));
        if (n <= 0)
        {
            err = ESP_FAIL;
            break;
        }
        written += static_cast<size_t>(n);
    }

    if (err == ESP_OK && cancelRequested)
    {
        err = ESP_ERR_TIMEOUT;
    }
    if (err == ESP_OK && esp_http_client_fetch_headers(client) < 0)
    {
        err = ESP_FAIL;
    }

    if (err == ESP_OK)
    {
        httpStatus = esp_http_client_get_status_code(client);

        // Zvládne i chunked odpověď; delší odpověď se ořízne (a pak neprojde parserem)
        const int n = esp_http_client_read_response(client, response, sizeof(response) - 1);
        if (n < 0)
        {
            err = ESP_FAIL;
        }
        else
        {
            responseLength = static_cast<size_t>(n);
            response[responseLength] = '\0';
        }
    }

    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "HTTP POST failed: %s", esp_err_to_name(err));
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return err;
}

CloudUploader::uploaded_mark CloudUploader::loadMark(uint8_t node_id)
{
    uploaded_mark mark{0, 0};

    nvs_handle_t handle = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK)
    {
        return mark; // namespace zatím neexistuje = nic nebylo potvrzeno
    }

    char key[NVS_KEY_NAME_MAX_SIZE];
    snprintf(key, sizeof(key), "n%u_up", static_cast<unsigned>(node_id));

    uploaded_mark stored{};
    size_t size = sizeof(stored);
    if (nvs_get_blob(handle, key, &stored, &size) == ESP_OK && size == sizeof(stored))
    {
        mark = stored;
    }

    nvs_close(handle);
    return mark;
}

void CloudUploader::saveMark(uint8_t node_id, const uploaded_mark &mark)
{
    const uploaded_mark old = loadMark(node_id);
    if (old.boot_id == mark.boot_id && old.last_seq == mark.last_seq)
    {
        return;
    }

    char key[NVS_KEY_NAME_MAX_SIZE];
    snprintf(key, sizeof(key), "n%u_up", static_cast<unsigned>(node_id));

    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);

    if (err == ESP_OK)
    {
        err = nvs_set_blob(handle, key, &mark, sizeof(mark));
        if (err == ESP_OK)
        {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }

    if (err != ESP_OK)
    {
        // Nevadí: data se pošlou znovu a server duplicity zahodí
        ESP_LOGW(TAG, "Failed to save upload mark of node %u: %s",
                 static_cast<unsigned>(node_id), esp_err_to_name(err));
    }
}

namespace
{
constexpr const char *kLangKey = "lang";
} // namespace

cloud::Lang CloudUploader::language()
{
    uint8_t value = static_cast<uint8_t>(cloud::Lang::Cs);

    nvs_flash_init(); // obvykle už proběhl v EspNowManager::begin(), opakování nevadí

    nvs_handle_t handle = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK)
    {
        nvs_get_u8(handle, kLangKey, &value); // chybí = zůstane výchozí čeština
        nvs_close(handle);
    }

    const auto lang = static_cast<cloud::Lang>(value);
    return lang == cloud::Lang::En ? cloud::Lang::En : cloud::Lang::Cs;
}

void CloudUploader::saveLanguage(cloud::Lang lang)
{
    if (lang == language())
    {
        return;
    }

    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK)
    {
        err = nvs_set_u8(handle, kLangKey, static_cast<uint8_t>(lang));
        if (err == ESP_OK)
        {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }

    if (err != ESP_OK)
    {
        // Nevadí: server jazyk pošle i při příštím nahrání
        ESP_LOGW(TAG, "Failed to save language: %s", esp_err_to_name(err));
        return;
    }

    ESP_LOGI(TAG, "Panel language changed to %s",
             lang == cloud::Lang::En ? CLOUD_LANG_EN : CLOUD_LANG_CS);
}

// --------------------------------------------------------------- UploadSchedule

void UploadSchedule::onResult(CloudUploader::Result result, uint16_t intervalCycles)
{
    using Result = CloudUploader::Result;

    if (intervalCycles == 0)
    {
        intervalCycles = 1;
    }

    switch (result)
    {
    case Result::Ok:
        failures = 0;
        if (splitNode != 0 && splitNode < EspNowManager::NODE_COUNT)
        {
            splitNode++; // další uzel hned v příštím cyklu
            cyclesLeft = 1;
        }
        else
        {
            splitNode = 0;
            cyclesLeft = intervalCycles;
        }
        break;

    case Result::Retry:
    {
        // Pauza 2^selhání cyklů, nejvýše intervalCycles
        if (failures < 15)
        {
            failures++;
        }
        const uint32_t wait = 1u << failures;
        cyclesLeft = static_cast<uint16_t>(wait < intervalCycles ? wait : intervalCycles);
        break;
    }

    case Result::TooLarge:
        failures = 0;
        if (splitNode == 0)
        {
            splitNode = 1; // od příštího cyklu po jednom uzlu
            cyclesLeft = 1;
        }
        else
        {
            // Nevejde se ani jeden uzel: přeskočit ho, jinak by se zaseklo
            onResult(Result::Ok, intervalCycles);
        }
        break;

    case Result::Rejected:
    case Result::NotConfigured:
        // Opakování nepomůže, zkusit to až v běžném intervalu
        failures = 0;
        splitNode = 0;
        cyclesLeft = intervalCycles;
        break;
    }
}
