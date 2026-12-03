#include "espnow_manager.hpp"

#include <cinttypes>
#include <cstdio>

#include "esp_check.h"
#include "nvs.h"
#include "panel_clock.hpp"

EspNowManager::~EspNowManager()
{
    end();
}

esp_err_t EspNowManager::begin()
{
    if (instance != nullptr)
    {
        ESP_LOGE(TAG, "begin() failed: %s",
                 instance == this ? "already initialized"
                                  : "another instance is active");
        return ESP_ERR_INVALID_STATE;
    }

    const esp_err_t err = init();

    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Initialization failed: %s", esp_err_to_name(err));
        end(); // Uvolnění všeho, co se stihlo vytvořit
        return err;
    }

    ESP_LOGI(TAG, "Initialized on Wi-Fi channel %d", CHANNEL);

    return ESP_OK;
}

esp_err_t EspNowManager::init()
{
    // Inicializace NVS paměti
    esp_err_t err = nvs_flash_init();

    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_LOGW(TAG, "NVS partition must be erased: %s", esp_err_to_name(err));
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "nvs_flash_erase failed");
        err = nvs_flash_init();
    }

    ESP_RETURN_ON_ERROR(err, TAG, "nvs_flash_init failed");

    if (!stateLoaded)
    {
        loadState();
        stateLoaded = true;
    }

    // Inicializace TCP/IP stack
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "esp_netif_init failed");

    err = esp_event_loop_create_default();

    // ESP_ERR_INVALID_STATE = smyčka už existuje (vytvořil ji někdo jiný nebo předchozí begin())
    if (err != ESP_ERR_INVALID_STATE)
    {
        ESP_RETURN_ON_ERROR(err, TAG, "esp_event_loop_create_default failed");
    }

    rxQueue = xQueueCreate(RX_QUEUE_LENGTH, sizeof(rx_packet));

    if (rxQueue == nullptr)
    {
        ESP_LOGE(TAG, "Failed to create RX queue");
        return ESP_ERR_NO_MEM;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT(); // Inicializace Wi-Fi

    // Inicializace Wi-Fi s výchozí konfigurací
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "esp_wifi_init failed");
    wifiInitialized = true;

    // Nastavení Wi-Fi do režimu stanice (STA)
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "esp_wifi_set_mode failed");

    // Spuštění Wi-Fi
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "esp_wifi_start failed");
    wifiStarted = true;

    // Nastavení Wi-Fi kanálu pro ESP-NOW
    ESP_RETURN_ON_ERROR(esp_wifi_set_channel(CHANNEL, WIFI_SECOND_CHAN_NONE),
                        TAG, "esp_wifi_set_channel failed");

    // Inicializace ESP-NOW protokolu
    ESP_RETURN_ON_ERROR(esp_now_init(), TAG, "esp_now_init failed");
    espNowInitialized = true;

    instance = this; // Musí být nastaveno před registrací callbacku

    ESP_RETURN_ON_ERROR(esp_now_register_recv_cb(dataRecvHandler),
                        TAG, "esp_now_register_recv_cb failed");

    return initPeers();
}

void EspNowManager::end()
{
    // Chyby při uvolňování jen logujeme a pokračujeme dál
    const auto logIfFailed = [](const esp_err_t err, const char *what)
    {
        if (err != ESP_OK)
        {
            ESP_LOGW(TAG, "%s failed: %s", what, esp_err_to_name(err));
        }
    };

    // Pořadí je důležité: nejdřív zastavit příjem, až potom smazat frontu
    if (espNowInitialized)
    {
        logIfFailed(esp_now_unregister_recv_cb(), "esp_now_unregister_recv_cb");
        logIfFailed(esp_now_deinit(), "esp_now_deinit"); // odstraní i peery
        espNowInitialized = false;
    }

    if (wifiStarted)
    {
        logIfFailed(esp_wifi_stop(), "esp_wifi_stop");
        wifiStarted = false;
    }

    if (wifiInitialized)
    {
        logIfFailed(esp_wifi_deinit(), "esp_wifi_deinit");
        wifiInitialized = false;
    }

    // Cizí instanci (např. po neúspěšném begin() druhého objektu) neodpojujeme
    if (instance == this)
    {
        instance = nullptr;
    }

    if (rxQueue != nullptr)
    {
        vQueueDelete(rxQueue);
        rxQueue = nullptr;
    }
}

esp_err_t EspNowManager::sync(recv_data &data, const uint8_t flags)
{
    if (instance != this || rxQueue == nullptr)
    {
        ESP_LOGE(TAG, "sync() called without successful begin()");
        return ESP_ERR_INVALID_STATE;
    }

    // Kontrola podporovaných flags
    if (flags & ~(LET_F_WANT_HIST | LET_F_FULL_RESYNC))
    {
        ESP_LOGE(TAG, "Unsupported sync flags: 0x%02x", flags);
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t requestFlags = flags;

    // FULL_RESYNC automaticky aktivuje požadavek na historii
    if (requestFlags & LET_F_FULL_RESYNC)
    {
        requestFlags |= LET_F_WANT_HIST;
    }

    const bool wantHistory = (requestFlags & LET_F_WANT_HIST) != 0;
    const bool fullResync = (requestFlags & LET_F_FULL_RESYNC) != 0;

    const TickType_t timeout = pdMS_TO_TICKS(PACKET_TIMEOUT_MS);

    size_t responded = 0;

    // Inicializace výstupního stavu
    for (auto &node : nodes)
    {
        const size_t idx = node.node_id - 1;

        data.valid[idx] = false;
        data.history_valid[idx] = false;
        data.restarted[idx] = false;
        data.history[idx] = node.history;
        exportPrevious(node, data);
    }

    // Postupná synchronizace všech uzlů
    for (auto &node : nodes)
    {
        const size_t idx = node.node_id - 1;

        // Zahodit zbytky po předchozích dotazech, aby nezabíraly místo ve frontě
        xQueueReset(rxQueue);

        // Opakované pokusy musí posílat tentýž REQ se stejným req_id,
        // i když se mezitím změní stav uzlu v panelu
        const let_req_t request = buildRequest(node.node_id, requestFlags);

        // Dočasné úložiště odpovědi a historie, společné pro všechny pokusy
        let_resp_t resp{};
        let_hist_t chunks[2]{};
        bool chunkReceived[2]{};

        bool historyComplete = false;
        bool complete = false; // dorazilo vše, co jsme chtěli

        for (unsigned attempt = 1; attempt <= MAX_ATTEMPTS && !complete; attempt++)
        {
            if (attempt > 1)
            {
                ESP_LOGW(TAG, "Retrying node %d (attempt %u/%u)",
                         node.node_id, attempt, MAX_ATTEMPTS);
            }

            const esp_err_t err = sendRequest(request);

            if (err != ESP_OK)
            {
                ESP_LOGE(TAG,
                         "Failed to send request to node %d: %s",
                         node.node_id, esp_err_to_name(err));

                if (err == ESP_ERR_ESPNOW_NOT_INIT)
                {
                    saveState(); // Neztratit data od už zpracovaných uzlů
                    return err;
                }

                // Čekání níže dá rádiu čas před dalším pokusem
            }

            // Které zprávy už přišly v tomto pokusu; každá prodlouží čekání jen jednou
            bool respSeen = false;
            bool chunkSeen[2]{};

            TickType_t start = xTaskGetTickCount();

            // Příjem všech očekávaných paketů
            while (true)
            {
                const TickType_t elapsed = xTaskGetTickCount() - start;

                if (elapsed >= timeout)
                {
                    break;
                }

                rx_packet packet{};

                if (xQueueReceive(rxQueue, &packet,
                                  timeout - elapsed) != pdPASS)
                {
                    break;
                }

                // Kontrola MAC adresy
                if (memcmp(packet.mac, node.mac, sizeof(node.mac)) != 0)
                {
                    continue;
                }

                // Kontrola délky
                if (packet.len < sizeof(let_hdr_t) ||
                    packet.len > sizeof(packet.data))
                {
                    ESP_LOGW(TAG, "Invalid packet length %u from node %d",
                             static_cast<unsigned>(packet.len), node.node_id);
                    continue;
                }

                let_hdr_t header{};
                memcpy(&header, packet.data, sizeof(header));

                // Validace společné hlavičky
                if (header.magic != LET_MAGIC ||
                    header.version != LET_VERSION ||
                    header.team_id != LET_TEAM_ID ||
                    header.node_id != node.node_id ||
                    header.req_id != request.hdr.req_id)
                {
                    ESP_LOGW(TAG, "Header mismatch in packet from node %d",
                             node.node_id);
                    continue;
                }

                switch (header.type)
                {
                case LET_MSG_RESP:
                {
                    if (packet.len != sizeof(let_resp_t))
                    {
                        ESP_LOGW(TAG, "Invalid RESP length %u from node %d",
                                 static_cast<unsigned>(packet.len), node.node_id);
                        continue;
                    }

                    // Duplicitní RESP (typicky odpověď na opakovaný REQ):
                    // data už máme, jen počkáme na zbylé HIST
                    if (data.valid[idx])
                    {
                        if (!respSeen)
                        {
                            respSeen = true;
                            start = xTaskGetTickCount();
                        }
                        continue;
                    }

                    memcpy(&resp, packet.data, sizeof(resp));

                    // reset_reason (dřív reserved) se nekontroluje: neznámá
                    // hodnota se nahraje jako "other"
                    if (resp.boot_id == 0 ||
                        resp.hist_chunks > 2)
                    {
                        ESP_LOGW(TAG, "Invalid RESP content from node %d",
                                 node.node_id);
                        continue;
                    }

                    // Detekce restartu uzlu
                    if (node.boot_id != resp.boot_id)
                    {
                        if (node.boot_id != 0)
                        {
                            ESP_LOGI(TAG, "Node %d restarted (boot %08" PRIX32 " -> %08" PRIX32 ", reset reason %u)",
                                     node.node_id, node.boot_id, resp.boot_id,
                                     static_cast<unsigned>(resp.reset_reason));
                        }

                        // Historii starého běhu nezahodit: panel ji možná ještě
                        // nenahrál. Zařadí se na konec fronty předchozích běhů,
                        // nahraje se jako "prev" (nejstarší první, jedna za
                        // nahrání) a smaže až po potvrzení serverem
                        // (dropPrevious()). Aplikace podle restarted nahraje hned
                        // v tomto cyklu, takže fronta se obvykle vyprázdní dřív,
                        // než se uzel restartuje znovu.
                        if (node.boot_id != 0 && node.history.count != 0)
                        {
                            data.restarted[idx] = true;

                            if (node.prev_count >= PREV_QUEUE)
                            {
                                // Fronta je plná. Starší data mají přednost:
                                // čekající historie nepřepisovat, zahodit tu
                                // nejnovější (nemá kam).
                                ESP_LOGW(TAG, "Node %d: %u older histories still waiting for upload (oldest boot %08" PRIX32 "), "
                                              "dropping history of boot %08" PRIX32 " (%u slots, lost unless already uploaded)",
                                         node.node_id, static_cast<unsigned>(node.prev_count),
                                         node.prev[0].boot_id, node.boot_id,
                                         static_cast<unsigned>(node.history.count));
                            }
                            else
                            {
                                ESP_LOGI(TAG, "Node %d: keeping %u slots of boot %08" PRIX32
                                              " until the server confirms them (%u in queue)",
                                         node.node_id, static_cast<unsigned>(node.history.count),
                                         node.boot_id, static_cast<unsigned>(node.prev_count + 1));
                                prev_entry &slot = node.prev[node.prev_count++];
                                slot.history = node.history;
                                slot.boot_id = node.boot_id;
                                slot.hist_unix = node.hist_unix;
                                node.prev_dirty = true;

                                exportPrevious(node, data);
                            }
                        }

                        node.boot_id = resp.boot_id;
                        node.have_seq = 0;
                        node.history = {};
                        node.hist_unix = 0;
                        node.state_dirty = true;

                        data.history[idx] = {};
                    }

                    // Aktuální naměřené hodnoty
                    data.co2_ppm[idx] = resp.co2_ppm;
                    data.temp_c_x100[idx] = resp.temp_c_x100;
                    data.rh_x100[idx] = resp.rh_x100;
                    data.co2_delta_15m[idx] = resp.co2_delta_15m;
                    data.err_flags[idx] = resp.err_flags;
                    data.age_s[idx] = resp.age_s;
                    data.hist_last_seq[idx] = resp.hist_last_seq;
                    data.boot_id[idx] = resp.boot_id;
                    data.uptime_s[idx] = resp.uptime_s;
                    data.reset_reason[idx] = resp.reset_reason;
                    data.RSSI[idx] = packet.rssi;

                    data.valid[idx] = true;

                    respSeen = true;
                    start = xTaskGetTickCount();

                    break;
                }

                case LET_MSG_HIST:
                {
                    if (!wantHistory)
                    {
                        continue;
                    }

                    if (packet.len < LET_HIST_HDR_LEN)
                    {
                        ESP_LOGW(TAG, "HIST too short from node %d", node.node_id);
                        continue;
                    }

                    let_hist_t hist{};

                    // HIST má proměnnou délku
                    memcpy(&hist, packet.data, packet.len);

                    if (hist.count == 0 ||
                        hist.count > LET_HIST_PER_MSG ||
                        hist.chunk_total == 0 ||
                        hist.chunk_total > 2 ||
                        hist.chunk_idx >= hist.chunk_total ||
                        hist.boot_id == 0 ||
                        hist.first_seq == 0 ||
                        hist.reserved != 0)
                    {
                        ESP_LOGW(TAG, "Invalid HIST content from node %d",
                                 node.node_id);
                        continue;
                    }

                    if (packet.len != LET_HIST_LEN(hist.count))
                    {
                        ESP_LOGW(TAG, "HIST length does not match count from node %d",
                                 node.node_id);
                        continue;
                    }

                    // Pokud již máme RESP, ověříme návaznost
                    if (data.valid[idx])
                    {
                        if (hist.boot_id != resp.boot_id ||
                            hist.chunk_total != resp.hist_chunks)
                        {
                            continue;
                        }
                    }

                    // Uložení části historie podle jejího indexu
                    if (!chunkReceived[hist.chunk_idx])
                    {
                        chunks[hist.chunk_idx] = hist;
                        chunkReceived[hist.chunk_idx] = true;
                    }

                    if (!chunkSeen[hist.chunk_idx])
                    {
                        chunkSeen[hist.chunk_idx] = true;
                        start = xTaskGetTickCount();
                    }

                    break;
                }

                default:
                {
                    continue;
                }
                }

                // Nejdříve musíme mít platný RESP
                if (!data.valid[idx])
                {
                    continue;
                }

                // Režim bez historie
                if (!wantHistory)
                {
                    complete = true;
                    break;
                }

                // Kontrola všech očekávaných částí historie
                historyComplete = true;

                for (size_t i = 0; i < resp.hist_chunks; i++)
                {
                    // Ověření i těch HIST, které dorazily před RESP
                    if (chunkReceived[i] &&
                        (chunks[i].boot_id != resp.boot_id ||
                         chunks[i].chunk_total != resp.hist_chunks))
                    {
                        chunkReceived[i] = false;
                    }

                    if (!chunkReceived[i])
                    {
                        historyComplete = false;
                    }
                }

                if (historyComplete)
                {
                    complete = true;
                    break;
                }
            }
        }

        // Kontrola aktuálního měření
        if (!data.valid[idx])
        {
            ESP_LOGW(TAG,
                     "No response from node %d after %u attempts",
                     node.node_id, MAX_ATTEMPTS);

            continue;
        }

        responded++;

        // Historie nebyla požadována
        if (!wantHistory)
        {
            continue;
        }

        // Některé části historie nedorazily
        if (!historyComplete)
        {
            ESP_LOGW(TAG,
                     "Incomplete history from node %d",
                     node.node_id);

            continue;
        }

        // Uzel nemá žádnou novou historii
        if (resp.hist_chunks == 0)
        {
            if (resp.hist_last_seq == 0)
            {
                // Uzel zatím nemá žádný historický slot
                if (node.history.count != 0 || node.have_seq != 0)
                {
                    node.state_dirty = true;
                }

                node.history = {};
                node.have_seq = 0;

                data.history[idx] = node.history;
                data.history_valid[idx] = true;
            }
            else if (!fullResync &&
                     node.have_seq == resp.hist_last_seq)
            {
                // Panel již má aktuální historii
                data.history_valid[idx] = true;
            }
            else
            {
                ESP_LOGW(TAG,
                         "Unexpected empty history from node %d "
                         "(have_seq %" PRIu32 ", last_seq %" PRIu32 ")",
                         node.node_id, node.have_seq,
                         static_cast<uint32_t>(resp.hist_last_seq));
            }

            continue;
        }

        // Validace návaznosti všech přijatých částí historie
        const uint32_t firstSeq = chunks[0].first_seq;

        uint64_t expectedSeq = firstSeq;
        size_t incomingCount = 0;
        bool sequenceValid = true;

        for (size_t i = 0; i < resp.hist_chunks; i++)
        {
            if (chunks[i].first_seq != expectedSeq)
            {
                sequenceValid = false;
                break;
            }

            expectedSeq += chunks[i].count;
            incomingCount += chunks[i].count;
        }

        // Historie musí končit posledním slotem z RESP
        if (!sequenceValid ||
            incomingCount > LET_HIST_SLOTS ||
            expectedSeq - 1 != resp.hist_last_seq)
        {
            ESP_LOGW(TAG,
                     "Invalid history sequence from node %d",
                     node.node_id);

            continue;
        }

        // Počet starých slotů, které můžeme zachovat
        size_t keep = 0;

        if (!fullResync &&
            node.history.count != 0 &&
            firstSeq >= node.history.first_seq &&
            static_cast<uint64_t>(firstSeq) <=
                static_cast<uint64_t>(node.history.first_seq) + node.history.count)
        {
            keep = firstSeq - node.history.first_seq;
        }

        // Omezení historie na maximálně 144 slotů
        const size_t total = keep + incomingCount;

        const size_t drop = total > LET_HIST_SLOTS
                                ? total - LET_HIST_SLOTS
                                : 0;

        history_data merged{};

        merged.first_seq =
            firstSeq - static_cast<uint32_t>(keep - drop);

        // Zachování potřebných starších hodnot
        for (size_t i = drop; i < keep; i++)
        {
            merged.co2_avg[merged.count++] =
                node.history.co2_avg[i];
        }

        // Přidání nově přijatých hodnot
        for (size_t i = 0; i < resp.hist_chunks; i++)
        {
            for (size_t j = 0; j < chunks[i].count; j++)
            {
                merged.co2_avg[merged.count++] =
                    chunks[i].co2_avg[j];
            }
        }

        // Teprve nyní aktualizujeme historii uzlu
        node.history = merged;
        node.have_seq = resp.hist_last_seq;
        node.hist_unix = panel_clock::now(); // 0 bez platných hodin
        node.state_dirty = true;

        data.history[idx] = node.history;
        data.history_valid[idx] = true;
    }

    saveState();

    ESP_LOGI(TAG, "Sync finished: %u/%u nodes responded",
             static_cast<unsigned>(responded),
             static_cast<unsigned>(NODE_COUNT));

    return ESP_OK;
}

void EspNowManager::dataRecvHandler(const esp_now_recv_info_t *recv_info, const uint8_t *data, int len)
{
    // Běží ve Wi-Fi tasku: nesmí blokovat
    if (instance == nullptr || instance->rxQueue == nullptr)
    {
        ESP_LOGW(TAG, "Packet dropped: manager is not initialized");
        return;
    }

    if (recv_info == nullptr || data == nullptr || recv_info->src_addr == nullptr || recv_info->rx_ctrl == nullptr)
    {
        ESP_LOGE(TAG, "Packet dropped: receive info or data is null");
        return;
    }

    // Cizí ESP-NOW provoz nesmí zaplnit frontu; není to chyba, proto jen debug
    if (!instance->isNodeMac(recv_info->src_addr))
    {
        ESP_LOGD(TAG, "Packet from unknown sender ignored");
        return;
    }

    if (len < static_cast<int>(sizeof(let_hdr_t)) || len > static_cast<int>(sizeof(let_hist_t)))
    {
        ESP_LOGW(TAG, "Packet dropped: invalid length %d", len);
        return;
    }

    rx_packet packet{};

    memcpy(packet.mac, recv_info->src_addr, sizeof(packet.mac));
    packet.len = static_cast<uint16_t>(len);
    memcpy(packet.data, data, len);
    packet.rssi = recv_info->rx_ctrl->rssi;

    if (xQueueSend(instance->rxQueue, &packet, 0) != pdPASS)
    {
        ESP_LOGW(TAG, "Packet dropped: RX queue is full");
    }
}

bool EspNowManager::isNodeMac(const uint8_t *mac) const
{
    // MAC adresy se za běhu nemění, takže je lze číst i z Wi-Fi tasku
    for (const auto &node : nodes)
    {
        if (memcmp(mac, node.mac, sizeof(node.mac)) == 0)
        {
            return true;
        }
    }

    return false;
}

esp_err_t EspNowManager::initPeers()
{
    esp_now_peer_info_t peerInfo{};

    peerInfo.channel = CHANNEL;
    peerInfo.ifidx = WIFI_IF_STA;
    peerInfo.encrypt = false;

    for (const auto &node : nodes)
    {
        memcpy(peerInfo.peer_addr, node.mac, 6);

        esp_err_t err = esp_now_add_peer(&peerInfo);

        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "Failed to add peer for node %d: %s",
                     node.node_id, esp_err_to_name(err));
            return err;
        }
    }

    return ESP_OK;
}

let_req_t EspNowManager::buildRequest(const uint8_t node_id, const uint8_t flags)
{
    auto &node = nodes[node_id - 1];

    node.request_id++;

    // Uložit ještě před odesláním: po restartu se request_id nesmí opakovat,
    // jinak by uzel mohl znovu poslat starou odpověď
    saveRequestId(node);

    let_req_t req{};

    req.hdr = headerBuilder(node_id);
    req.flags = flags;
    req.reserved = 0;
    req.known_boot_id = node.boot_id;
    req.have_seq = node.have_seq;

    return req;
}

esp_err_t EspNowManager::sendRequest(const let_req_t &req)
{
    const uint8_t node_id = req.hdr.node_id;

    if (node_id == 0 || node_id > NODE_COUNT)
    {
        ESP_LOGE(TAG, "Invalid node id: %d", node_id);
        return ESP_ERR_INVALID_ARG;
    }

    return esp_now_send(
        nodes[node_id - 1].mac,
        reinterpret_cast<const uint8_t *>(&req),
        sizeof(req));
}

let_hdr_t EspNowManager::headerBuilder(const uint8_t node_id) const
{
    let_hdr_t header{};

    header.magic = LET_MAGIC;
    header.version = LET_VERSION;
    header.type = LET_MSG_REQ;
    header.team_id = LET_TEAM_ID;
    header.node_id = node_id;
    header.req_id = nodes[node_id - 1].request_id;

    return header;
}

void EspNowManager::loadState()
{
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);

    if (err != ESP_OK)
    {
        if (err == ESP_ERR_NVS_NOT_FOUND)
        {
            ESP_LOGI(TAG, "No saved state in NVS");
        }
        else
        {
            ESP_LOGW(TAG, "Failed to open NVS for reading: %s", esp_err_to_name(err));
        }
        return;
    }

    for (auto &node : nodes)
    {
        char key[NVS_KEY_NAME_MAX_SIZE];

        // Při chybě zůstane request_id beze změny
        snprintf(key, sizeof(key), "n%u_req", static_cast<unsigned>(node.node_id));
        err = nvs_get_u16(handle, key, &node.request_id);

        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND)
        {
            ESP_LOGW(TAG, "Failed to load request id of node %d: %s",
                     node.node_id, esp_err_to_name(err));
        }

        stored_state state{};
        size_t size = sizeof(state);

        snprintf(key, sizeof(key), "n%u_state", static_cast<unsigned>(node.node_id));
        err = nvs_get_blob(handle, key, &state, &size);

        if (err == ESP_ERR_NVS_NOT_FOUND)
        {
            continue;
        }

        if (err != ESP_OK)
        {
            ESP_LOGW(TAG, "Failed to load state of node %d: %s",
                     node.node_id, esp_err_to_name(err));
            continue;
        }

        if (!isStateValid(state, size, node))
        {
            ESP_LOGW(TAG, "Ignoring invalid saved state of node %d", node.node_id);
            continue;
        }

        node.boot_id = state.boot_id;
        node.have_seq = state.have_seq;
        node.history.first_seq = state.first_seq;
        node.history.count = state.count;
        memcpy(node.history.co2_avg, state.co2_avg, sizeof(node.history.co2_avg));
        node.hist_unix = state.version >= 2 ? state.hist_unix : 0;

        ESP_LOGI(TAG, "Loaded state of node %d (%u history slots)",
                 node.node_id, static_cast<unsigned>(node.history.count));
    }

    // Historie předchozích běhů uzlů, které server ještě nepotvrdil
    for (auto &node : nodes)
    {
        loadPrevious(handle, node);
    }

    nvs_close(handle);
}

void EspNowManager::loadPrevious(nvs_handle_t handle, node &target)
{
    static stored_prev prev; // static: hlavní task má malý zásobník
    char key[NVS_KEY_NAME_MAX_SIZE];

    // Od nejstarší: nejdřív starý jediný klíč n<id>_prev (verze 1, zbyde po
    // aktualizaci firmwaru; savePrevious() ho pak smaže), potom fronta n<id>_prev0/1
    for (size_t k = 0; k <= PREV_QUEUE; k++)
    {
        const bool legacy = k == 0;
        if (legacy)
        {
            snprintf(key, sizeof(key), "n%u_prev", static_cast<unsigned>(target.node_id));
        }
        else
        {
            snprintf(key, sizeof(key), "n%u_prev%u", static_cast<unsigned>(target.node_id),
                     static_cast<unsigned>(k - 1));
        }

        prev = {};
        size_t size = sizeof(prev);
        const esp_err_t err = nvs_get_blob(handle, key, &prev, &size);

        if (err == ESP_ERR_NVS_NOT_FOUND)
        {
            continue;
        }
        if (err != ESP_OK)
        {
            ESP_LOGW(TAG, "Failed to load previous history of node %d (%s): %s",
                     target.node_id, key, esp_err_to_name(err));
            continue;
        }
        if (!isPrevValid(prev, size, target, legacy ? 1 : PREV_VERSION))
        {
            // Smaže ji příští zápis fronty (jinak by se hlásila v každém cyklu)
            ESP_LOGW(TAG, "Ignoring invalid saved previous history of node %d (%s)", target.node_id, key);
            target.prev_dirty = true;
            continue;
        }

        // Starý klíč přepsat do fronty; položka na jiné pozici, než byla
        // uložená, nebo duplicitní (zápis fronty přerušený výpadkem
        // napájení, viz savePrevious()) = uložit frontu znovu
        if (legacy || target.prev_count != k - 1)
        {
            target.prev_dirty = true;
        }

        bool duplicate = false;
        for (size_t i = 0; i < target.prev_count; i++)
        {
            duplicate = duplicate || target.prev[i].boot_id == prev.boot_id;
        }
        if (duplicate)
        {
            target.prev_dirty = true;
            continue;
        }
        if (target.prev_count >= PREV_QUEUE)
        {
            ESP_LOGW(TAG, "Node %d: previous history queue full, dropping saved history of boot %08" PRIX32,
                     target.node_id, prev.boot_id);
            target.prev_dirty = true;
            continue;
        }

        prev_entry &slot = target.prev[target.prev_count++];
        slot.history.first_seq = prev.first_seq;
        slot.history.count = prev.count;
        memcpy(slot.history.co2_avg, prev.co2_avg, sizeof(slot.history.co2_avg));
        slot.boot_id = prev.boot_id;
        slot.hist_unix = prev.hist_unix;

        ESP_LOGI(TAG, "Node %d: %u slots of boot %08" PRIX32 " waiting for upload",
                 target.node_id, static_cast<unsigned>(slot.history.count), slot.boot_id);
    }
}

bool EspNowManager::isPrevValid(const stored_prev &prev, size_t size, const node &target,
                                uint32_t version)
{
    return size == sizeof(prev) &&
           prev.version == version &&
           memcmp(prev.mac, target.mac, sizeof(prev.mac)) == 0 &&
           prev.boot_id != 0 &&
           prev.first_seq != 0 &&
           prev.count != 0 && prev.count <= LET_HIST_SLOTS &&
           static_cast<uint64_t>(prev.first_seq) + prev.count - 1 <= UINT32_MAX;
}

bool EspNowManager::isStateValid(const stored_state &state, size_t size, const node &target)
{
    // Verze 1 je o hist_unix kratší, jinak stejná (načte se s hist_unix = 0)
    const bool v1 = state.version == 1 && size == STORED_STATE_V1_SIZE;
    const bool current = state.version == STATE_VERSION && size == sizeof(state);
    if ((!v1 && !current) ||
        memcmp(state.mac, target.mac, sizeof(state.mac)) != 0)
    {
        return false;
    }

    // Prázdná historie
    if (state.count == 0)
    {
        return state.have_seq == 0;
    }

    // count se používá jako index do pole, have_seq musí být poslední uložený slot
    return state.count <= LET_HIST_SLOTS &&
           state.boot_id != 0 &&
           state.first_seq != 0 &&
           static_cast<uint64_t>(state.first_seq) + state.count - 1 == state.have_seq;
}

void EspNowManager::saveState()
{
    // Nejdřív předchozí historii: kdyby se po uložení nového stavu (nové
    // boot_id) zápis prev nepovedl a panel přišel o RAM, stará data by zmizela.
    for (auto &node : nodes)
    {
        if (node.prev_dirty)
        {
            savePrevious(node);
        }
    }

    for (auto &node : nodes)
    {
        if (!node.state_dirty)
        {
            continue;
        }

        stored_state state{};

        state.version = STATE_VERSION;
        state.boot_id = node.boot_id;
        state.have_seq = node.have_seq;
        state.first_seq = node.history.first_seq;
        state.count = node.history.count;
        state.hist_unix = node.hist_unix;
        memcpy(state.mac, node.mac, sizeof(state.mac));
        memcpy(state.co2_avg, node.history.co2_avg, sizeof(state.co2_avg));

        char key[NVS_KEY_NAME_MAX_SIZE];
        snprintf(key, sizeof(key), "n%u_state", static_cast<unsigned>(node.node_id));

        nvs_handle_t handle = 0;
        esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);

        if (err == ESP_OK)
        {
            err = nvs_set_blob(handle, key, &state, sizeof(state));

            if (err == ESP_OK)
            {
                err = nvs_commit(handle);
            }

            nvs_close(handle);
        }

        if (err != ESP_OK)
        {
            // state_dirty zůstává, zkusí se to při dalším sync()
            ESP_LOGW(TAG, "Failed to save state of node %d: %s",
                     node.node_id, esp_err_to_name(err));
            continue;
        }

        node.state_dirty = false;
    }
}

void EspNowManager::savePrevious(node &target)
{
    char key[NVS_KEY_NAME_MAX_SIZE];

    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);

    if (err == ESP_OK)
    {
        // Po pozicích od nejstarší, prázdné pozice smazat. Při výpadku napájení
        // uprostřed (např. posun fronty po potvrzení: prev0 = B, pak smazat
        // prev1 = B) zůstane nanejvýš duplicitní položka, loadPrevious() ji vynechá.
        for (size_t k = 0; err == ESP_OK && k < PREV_QUEUE; k++)
        {
            snprintf(key, sizeof(key), "n%u_prev%u", static_cast<unsigned>(target.node_id),
                     static_cast<unsigned>(k));

            if (k >= target.prev_count)
            {
                err = nvs_erase_key(handle, key);
                if (err == ESP_ERR_NVS_NOT_FOUND)
                {
                    err = ESP_OK;
                }
                continue;
            }

            const prev_entry &entry = target.prev[k];
            static stored_prev prev; // static: hlavní task má malý zásobník
            prev = {};
            prev.version = PREV_VERSION;
            prev.boot_id = entry.boot_id;
            prev.first_seq = entry.history.first_seq;
            prev.hist_unix = entry.hist_unix;
            prev.count = entry.history.count;
            memcpy(prev.mac, target.mac, sizeof(prev.mac));
            memcpy(prev.co2_avg, entry.history.co2_avg, sizeof(prev.co2_avg));
            err = nvs_set_blob(handle, key, &prev, sizeof(prev));
        }

        // Starý klíč z PREV_VERSION 1; jeho obsah už je ve frontě (loadPrevious())
        if (err == ESP_OK)
        {
            snprintf(key, sizeof(key), "n%u_prev", static_cast<unsigned>(target.node_id));
            err = nvs_erase_key(handle, key);
            if (err == ESP_ERR_NVS_NOT_FOUND)
            {
                err = ESP_OK;
            }
        }

        if (err == ESP_OK)
        {
            err = nvs_commit(handle);
        }

        nvs_close(handle);
    }

    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "Failed to save previous history of node %d: %s",
                 target.node_id, esp_err_to_name(err));
        return;
    }

    target.prev_dirty = false;
}

void EspNowManager::dropPrevious(uint8_t node_id, uint32_t boot_id)
{
    if (node_id < 1 || node_id > NODE_COUNT || boot_id == 0)
    {
        return;
    }

    node &target = nodes[node_id - 1];
    for (size_t i = 0; i < target.prev_count; i++)
    {
        if (target.prev[i].boot_id != boot_id)
        {
            continue;
        }

        // Zbytek fronty posunout dopředu (nejstarší zůstává první)
        for (size_t j = i + 1; j < target.prev_count; j++)
        {
            target.prev[j - 1] = target.prev[j];
        }
        target.prev[--target.prev_count] = {};
        target.prev_dirty = true;

        ESP_LOGI(TAG, "Node %d: history of boot %08" PRIX32 " confirmed by server, dropping it (%u still waiting)",
                 target.node_id, boot_id, static_cast<unsigned>(target.prev_count));
        savePrevious(target);
        return;
    }
}

void EspNowManager::exportPrevious(const node &source, recv_data &data)
{
    const size_t idx = source.node_id - 1;

    if (source.prev_count == 0)
    {
        data.prev_history[idx] = {};
        data.prev_boot_id[idx] = 0;
        data.prev_hist_unix[idx] = 0;
    }
    else
    {
        data.prev_history[idx] = source.prev[0].history;
        data.prev_boot_id[idx] = source.prev[0].boot_id;
        data.prev_hist_unix[idx] = source.prev[0].hist_unix;
    }
    data.prev_queued[idx] = source.prev_count;
}

void EspNowManager::saveRequestId(const node &target)
{
    char key[NVS_KEY_NAME_MAX_SIZE];
    snprintf(key, sizeof(key), "n%u_req", static_cast<unsigned>(target.node_id));

    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);

    if (err == ESP_OK)
    {
        err = nvs_set_u16(handle, key, target.request_id);

        if (err == ESP_OK)
        {
            err = nvs_commit(handle);
        }

        nvs_close(handle);
    }

    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "Failed to save request id of node %d: %s",
                 target.node_id, esp_err_to_name(err));
    }
}
