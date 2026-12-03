#pragma once

#include <cstdint>
#include <cstddef>
#include <cstring>

#include "esp_err.h"
#include "let_proto.hpp"

#include "esp_wifi.h"
#include "esp_now.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"

/**
 * Komunikace panelu s čidlovými uzly přes ESP-NOW (protokol viz let_proto.hpp).
 *
 * Použití: begin() -> sync() (opakovaně) -> end() (volá ho i destruktor).
 *
 * Stav uzlů (boot_id, have_seq, request_id, historie) se ukládá do NVS,
 * takže přežije deep sleep, restart i výpadek napájení.
 *
 * - Funkční může být jen jedna instance najednou.
 * - Třída není thread-safe: begin(), sync() a end() volejte z jednoho tasku.
 * - Objekt má kolem 2,9 kB a recv_data kolem 2 kB, proto je deklarujte jako
 *   static, ne na zásobníku.
 */
class EspNowManager
{
public:
    static constexpr size_t NODE_COUNT = 3; // počet čidlových uzlů (node_id 1 až NODE_COUNT)
    static constexpr size_t PREV_QUEUE = 2; // kolik historií předchozích běhů panel drží na uzel

    EspNowManager() = default;
    ~EspNowManager(); // uvolní vše, co begin() vytvořil

    EspNowManager(const EspNowManager &) = delete;
    EspNowManager &operator=(const EspNowManager &) = delete;

    /** Historie CO2 jednoho uzlu. */
    struct history_data
    {
        uint32_t first_seq = 0;             // pořadové číslo nejstaršího slotu historie, který panel má; 0 = žádný
        uint16_t count = 0;                 // počet platných slotů historie, které panel má; 0 = žádný
        uint16_t co2_avg[LET_HIST_SLOTS]{}; // 10min průměry [ppm], nejstarší první; 0 = slot bez platného měření
    };

    /** Výstup sync(). Všechna pole se indexují node_id - 1. */
    struct recv_data
    {
        uint16_t co2_ppm[NODE_COUNT]{};       // CO2 [ppm]
        int16_t temp_c_x100[NODE_COUNT]{};    // teplota x 100 [°C]
        uint16_t rh_x100[NODE_COUNT]{};       // relativní vlhkost x 100 [%]
        int16_t co2_delta_15m[NODE_COUNT]{};  // změna CO2 za 15 min [ppm]
        uint16_t err_flags[NODE_COUNT]{};     // LET_E_* / LET_I_*, 0 = v pořádku
        uint16_t age_s[NODE_COUNT]{};         // sekundy od posledního platného měření uzlu
        uint32_t hist_last_seq[NODE_COUNT]{}; // nejnovější uzavřený slot historie na uzlu (z RESP)
        uint32_t boot_id[NODE_COUNT]{};       // boot_id uzlu z RESP (historie patří k tomuto boot_id)
        uint32_t uptime_s[NODE_COUNT]{};      // sekundy od startu uzlu (RESP.uptime_s)
        uint8_t reset_reason[NODE_COUNT]{};   // proč uzel nastartoval (LET_RST_*), 0 = neuvedeno
        int8_t RSSI[NODE_COUNT]{};            // síla signálu odpovědi [dBm]
        bool valid[NODE_COUNT]{};             // true = uzel odpověděl; jinak hodnoty výše neplatí
        history_data history[NODE_COUNT]{};   // poslední historie, kterou panel zná (i starší)
        bool history_valid[NODE_COUNT]{};     // true = historie byla v tomto sync() potvrzena jako aktuální

        // Historie PŘEDCHOZÍHO běhu uzlu (před jeho restartem), kterou ještě
        // nepotvrdil server. Panel jich drží až PREV_QUEUE (fronta, nejstarší
        // první); tady je vždy ta NEJSTARŠÍ, protože se nahrává jako první.
        // Platí i pro uzly, které teď neodpověděly.
        history_data prev_history[NODE_COUNT]{}; // prázdná (count 0) = žádná
        uint32_t prev_boot_id[NODE_COUNT]{};     // boot_id předchozího běhu; 0 = žádná
        uint32_t prev_hist_unix[NODE_COUNT]{};   // kdy panel viděl její nejnovější slot (unix); 0 = neví
        uint8_t prev_queued[NODE_COUNT]{};       // kolik historií předchozích běhů čeká (0 až PREV_QUEUE)

        // true = v tomto sync() se zjistilo, že se uzel restartoval (jiné boot_id
        // než minule) a panel měl historii jeho předchozího běhu. Ta je teď
        // na konci fronty předchozích běhů (nebo se zahodila, když byla fronta plná).
        // Aplikace podle toho nahraje na server hned, viz UploadSchedule::expedite().
        bool restarted[NODE_COUNT]{};
    };

    /**
     * Inicializuje NVS, Wi-Fi (STA, kanál CHANNEL), ESP-NOW, přijímací frontu
     * a zaregistruje uzly jako peery. Při prvním volání načte stav uzlů z NVS;
     * chybějící nebo neplatný stav není chyba, jen se stáhne znovu.
     *
     * Při chybě se vše dosud vytvořené zase uvolní, takže lze volat znovu.
     * Pokud je NVS plná nebo má jinou verzi, oddíl se SMAŽE a inicializuje znovu.
     *
     * @return ESP_OK, ESP_ERR_INVALID_STATE (už běží tato nebo jiná instance),
     *         ESP_ERR_NO_MEM, nebo chyba z ESP-IDF.
     */
    esp_err_t begin();

    /**
     * Zruší ESP-NOW, vypne Wi-Fi a smaže přijímací frontu. Bezpečné volat
     * opakovaně i bez předchozího begin(). Cache historie uzlů zůstává.
     *
     * NVS, esp_netif a výchozí event loop zůstávají inicializované, protože
     * je mohou používat i jiné části aplikace.
     */
    void end();

    /**
     * Postupně se dotáže všech uzlů a naplní data. Blokuje. Když od uzlu
     * nedorazí vše, pošle stejný REQ znovu, celkem až MAX_ATTEMPTS pokusů.
     * Na RESP i na každou další zprávu čeká nejvýše PACKET_TIMEOUT_MS. Změny stavu uzlů ukládá do NVS; když se zápis
     * nepovede, jen se zaloguje a zkusí se znovu při dalším sync().
     *
     * @param data  výstup; před použitím hodnot zkontrolujte valid / history_valid
     * @param flags LET_F_WANT_HIST, LET_F_FULL_RESYNC (ten zahrnuje i WANT_HIST)
     * @return ESP_OK, i když některý nebo žádný uzel neodpověděl;
     *         ESP_ERR_INVALID_STATE (neproběhl begin()),
     *         ESP_ERR_INVALID_ARG (neznámý flag),
     *         ESP_ERR_ESPNOW_NOT_INIT (ESP-NOW někdo mezitím ukončil).
     */
    esp_err_t sync(recv_data &data, const uint8_t flags = 0);

    /**
     * Zahodí z fronty uloženou historii předchozího běhu uzlu s tímto boot_id
     * (obvykle recv_data::prev_history, tedy nejstarší). Volá se, když ji
     * potvrdil server; další ve frontě se posune na začátek. Zapíše do NVS;
     * funguje i po end(), Wi-Fi nepotřebuje.
     */
    void dropPrevious(uint8_t node_id, uint32_t boot_id);

private:
    static constexpr const char *TAG = "EspNowManager";
    static constexpr UBaseType_t RX_QUEUE_LENGTH = 5;    // RESP + 2x HIST a rezerva na duplikáty
    static constexpr uint32_t PACKET_TIMEOUT_MS = 100;    // čekání na RESP a pak na každou další zprávu
    static constexpr unsigned MAX_ATTEMPTS = 3;           // počet odeslání jednoho REQ
    static constexpr const char *NVS_NAMESPACE = "espnow_mgr";
    static constexpr uint32_t STATE_VERSION = 2; // zvýšit při změně stored_state (1 = bez hist_unix)
    // Zvýšit při změně stored_prev. 1 = jediný prev pod klíčem n<id>_prev
    // (stejný obsah; při startu se převezme do fronty), 2 = fronta n<id>_prev0/1.
    static constexpr uint32_t PREV_VERSION = 2;

    inline static EspNowManager *instance = nullptr; // instance, které patří přijímací callback
    QueueHandle_t rxQueue = nullptr;                 // pakety z callbacku pro sync()

    // Co už je inicializované, aby end() uvolnil právě to
    bool wifiInitialized = false;
    bool wifiStarted = false;
    bool espNowInitialized = false;

    bool stateLoaded = false; // stav z NVS se čte jen jednou, pak platí ten v RAM

    /** Přijatý paket předávaný frontou z Wi-Fi tasku. */
    struct rx_packet
    {
        uint8_t mac[6];
        uint16_t len;
        int8_t rssi;
        uint8_t data[sizeof(let_hist_t)]; // HIST je nejdelší zpráva protokolu
    };

    /** ESP-NOW callback (běží ve Wi-Fi tasku): zkontroluje paket a vloží ho do fronty. */
    static void dataRecvHandler(const esp_now_recv_info_t *recv_info, const uint8_t *data, int len);

    /** Vlastní inicializace pro begin(); při chybě po ní begin() zavolá end(). */
    esp_err_t init();
    /** Zaregistruje všechny uzly jako nešifrované ESP-NOW peery. */
    esp_err_t initPeers();
    /**
     * Zvýší a uloží request_id uzlu a sestaví nový REQ. Opakované pokusy
     * posílají tentýž REQ. node_id musí být v rozsahu 1 až NODE_COUNT.
     */
    let_req_t buildRequest(const uint8_t node_id, const uint8_t flags);
    /** Odešle REQ uzlu uvedenému v hlavičce. */
    esp_err_t sendRequest(const let_req_t &req);
    /** Sestaví hlavičku REQ; node_id musí být v rozsahu 1 až NODE_COUNT. */
    let_hdr_t headerBuilder(const uint8_t node_id) const;
    /** true, pokud MAC adresa patří některému z uzlů. */
    bool isNodeMac(const uint8_t *mac) const;

    /** Historie jednoho předchozího běhu uzlu, která čeká na server. */
    struct prev_entry
    {
        history_data history{};
        uint32_t boot_id = 0;   // boot_id toho běhu
        uint32_t hist_unix = 0; // kdy panel viděl její nejnovější slot (unix); 0 = neví
    };

    /** Co si panel pamatuje o jednom uzlu. */
    struct node
    {
        uint8_t node_id;
        uint8_t mac[6];
        uint32_t boot_id = 0;    // boot_id uzlu, který panel zná; 0 = nezná
        uint32_t have_seq = 0;   // poslední slot historie, který panel má
        uint16_t request_id = 0; // poslední request_id, který panel poslal uzlu
        history_data history{};
        uint32_t hist_unix = 0;   // kdy se historie naposledy rozšířila (unix); 0 = neví (bez hodin)
        bool state_dirty = false; // true = stav se liší od uloženého v NVS

        // Historie předchozích běhů uzlu, dokud je nepotvrdí server (NVS klíče
        // n<id>_prev0/1). Fronta, nejstarší první; plná fronta se nepřepisuje,
        // zahodí se nejnovější historie (viz sync()).
        prev_entry prev[PREV_QUEUE]{};
        uint8_t prev_count = 0;  // platné položky prev[0 .. prev_count - 1]
        bool prev_dirty = false; // fronta se liší od uložené v NVS
    };

    /**
     * Stav uzlu tak, jak je uložený v NVS (klíč n<id>_state). request_id se
     * ukládá zvlášť (n<id>_req), protože se mění při každém dotazu.
     * Pole jsou seřazená tak, aby mezi nimi nevznikla výplň.
     */
    struct stored_state
    {
        uint32_t version; // STATE_VERSION
        uint32_t boot_id;
        uint32_t have_seq;
        uint32_t first_seq;
        uint16_t count;
        uint8_t mac[6]; // stav patří jen desce s touto MAC
        uint16_t co2_avg[LET_HIST_SLOTS];
        uint32_t hist_unix; // od verze 2; verze 1 končí před ním (STORED_STATE_V1_SIZE)
    };
    static_assert(sizeof(stored_state) == 28 + 2 * LET_HIST_SLOTS, "stored_state size");
    static constexpr size_t STORED_STATE_V1_SIZE = 24 + 2 * LET_HIST_SLOTS;

    /**
     * Historie předchozího běhu uzlu v NVS (klíče n<id>_prev0 = nejstarší,
     * n<id>_prev1; dřív jediný n<id>_prev s verzí 1 a stejným rozložením).
     */
    struct stored_prev
    {
        uint32_t version; // PREV_VERSION
        uint32_t boot_id;
        uint32_t first_seq;
        uint32_t hist_unix;
        uint16_t count;
        uint8_t mac[6]; // patří jen desce s touto MAC
        uint16_t co2_avg[LET_HIST_SLOTS];
    };
    static_assert(sizeof(stored_prev) == 24 + 2 * LET_HIST_SLOTS, "stored_prev size");

    /** Načte uložený stav všech uzlů; neplatný stav ignoruje. */
    void loadState();
    /** Uloží stav uzlů, u kterých se změnil. */
    void saveState();
    /** Uloží request_id uzlu. */
    void saveRequestId(const node &target);
    /** true, pokud jde načtený stav bezpečně použít pro daný uzel. */
    static bool isStateValid(const stored_state &state, size_t size, const node &target);
    /** true, pokud jde načtenou předchozí historii s danou verzí bezpečně použít pro daný uzel. */
    static bool isPrevValid(const stored_prev &prev, size_t size, const node &target, uint32_t version);
    /** Načte frontu předchozích historií uzlu z NVS (i starý klíč n<id>_prev). */
    void loadPrevious(nvs_handle_t handle, node &target);
    /** Uloží frontu předchozích historií uzlu (prázdné pozice smaže); při chybě zůstane prev_dirty. */
    void savePrevious(node &target);
    /** Zkopíruje začátek fronty (nejstarší) a její délku do výstupu sync(). */
    static void exportPrevious(const node &source, recv_data &data);

    node nodes[NODE_COUNT] = {
        {1, NODE_1_MAC},
        {2, NODE_2_MAC},
        {3, NODE_3_MAC}};
};
