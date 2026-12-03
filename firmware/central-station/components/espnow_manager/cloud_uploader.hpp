#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "cloud_payload.hpp"
#include "espnow_manager.hpp"

/**
 * Nahrání dat z uzlů na server (POST CLOUD_PATH_INGEST) přes Wi-Fi a HTTPS.
 * Formát zpráv: firmware/common/cloud_proto.hpp.
 *
 * Použití: po EspNowManager::sync() a end() (Wi-Fi musí být vypnutá)
 * zavolat upload(). Ten připojí Wi-Fi, pošle JSON, zpracuje odpověď,
 * nastaví hodiny ze server_unix (panel_clock) a Wi-Fi zase vypne.
 *
 * - Nahrávají se jen sloty historie, které server ještě nepotvrdil ("ack").
 *   Co server potvrdil, se ukládá do NVS (namespace "cloud").
 * - Jazyk panelu ("lang" v odpovědi) ukládá do NVS, čte ho language().
 * - Přihlašovací údaje jsou v secrets.h (mimo git, viz secrets.example.h).
 * - Jedna instance, volat z jednoho tasku. Síť a TLS běží v pomocném tasku
 *   s vlastním zásobníkem, hlavní task (3,5 kB) by na TLS nestačil.
 * - Objekt má kolem 6 kB (buffer na JSON): deklarujte ho jako static.
 */
class CloudUploader
{
public:
    /** Výsledek jednoho pokusu o nahrání. */
    enum class Result : uint8_t
    {
        Ok,            // server data přijal (200, "ok": true)
        NotConfigured, // prázdné SSID nebo URL v secrets.h, nic se nedělo
        Retry,         // dočasná chyba: Wi-Fi, síť, timeout, 429, 5xx, nečitelná odpověď
        Rejected,      // 400/401/403 nebo "ok": false: opakování nepomůže
        TooLarge,      // 413: zkusit poslat uzly po jednom
    };

    static const char *resultName(Result result);

    CloudUploader() = default;
    CloudUploader(const CloudUploader &) = delete;
    CloudUploader &operator=(const CloudUploader &) = delete;

    /** true, pokud secrets.h obsahuje SSID a URL. */
    static bool configured();

    /**
     * Jazyk panelu uložený v NVS (poslední "lang" ze serveru), bez uložené
     * hodnoty Lang::Cs. NVS si v případě potřeby inicializuje sám.
     */
    static cloud::Lang language();

    /**
     * Nahraje data. Blokuje, typicky jednotky sekund, nejvýše HARD_TIMEOUT_MS.
     *
     * @param rx        výstup EspNowManager::sync(); při synced == false se
     *                  všechny uzly pošlou jako "online": false
     * @param synced    true, pokud sync() proběhl
     * @param panel     stav panelu
     * @param nodeMask  které uzly poslat (bit 0 = uzel 1); pro dělení po 413
     */
    Result upload(const EspNowManager::recv_data &rx, bool synced,
                  const cloud::PanelStatus &panel, uint8_t nodeMask = 0x07);

    /** HTTP status posledního pokusu, 0 = požadavek se nepovedl odeslat. */
    int lastHttpStatus() const { return httpStatus; }

    /** Server čas z posledního úspěšného nahrání, 0 = žádný. */
    uint32_t lastServerUnix() const { return serverUnix; }

    /**
     * true = server má celou historii předchozího běhu uzlu (index node_id - 1,
     * recv_data::prev_history) a panel ji může zahodit (EspNowManager::dropPrevious).
     * Platí po posledním upload().
     */
    bool previousConfirmed(size_t idx) const { return idx < EspNowManager::NODE_COUNT && prevConfirmed[idx]; }

    /**
     * true = poslední upload() místo historie některého uzlu poslal jeho
     * předchozí běh (nebo ve frontě předchozích běhů čeká další), takže
     * aktuální historie čeká na další nahrání (stačí hned v příštím cyklu).
     * Zůstává true, dokud je ve frontě co posílat: jedna historie za nahrání.
     */
    bool morePending() const { return pending; }

    static constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 10000; // připojení k AP a DHCP
    static constexpr int HTTP_TIMEOUT_MS = 10000;              // každá síťová operace HTTP
    static constexpr uint32_t HARD_TIMEOUT_MS = 60000;         // pojistka na celé nahrání
    static constexpr uint32_t CANCEL_TIMEOUT_MS = 15000;       // po zrušení čekat na úklid pomocného tasku

private:
    static constexpr const char *TAG = "CloudUploader";
    static constexpr const char *NVS_NAMESPACE = "cloud";
    static constexpr uint32_t TASK_STACK_SIZE = 10240;  // TLS handshake potřebuje kolem 6-8 kB
    static constexpr size_t JSON_BUFFER_SIZE = 5120;     // plná dávka (3 × 144 slotů) má kolem 3,5 kB
    static constexpr size_t RESPONSE_BUFFER_SIZE = 768;
    static_assert(JSON_BUFFER_SIZE <= CLOUD_MAX_BODY_BYTES, "server by plnou dávku odmítl (413)");

    /** Co server naposledy potvrdil pro jeden uzel (NVS klíč n<id>_up). */
    struct uploaded_mark
    {
        uint32_t boot_id;
        uint32_t last_seq;
    };

    /** Co se v tomto pokusu posílá za jeden uzel (pro zpracování ack). */
    struct sent_history
    {
        bool sent = false;
        uint32_t boot_id = 0;
        uint32_t first_seq = 0;
        uint32_t last_seq = 0;
        bool prev = false; // posílá se historie předchozího běhu ("prev")
    };

    // Data předávaná pomocnému tasku
    char json[JSON_BUFFER_SIZE];
    size_t jsonLength = 0;
    char response[RESPONSE_BUFFER_SIZE];
    size_t responseLength = 0;
    int httpStatus = 0;
    esp_err_t taskError = ESP_OK;

    uint32_t serverUnix = 0;
    bool prevConfirmed[EspNowManager::NODE_COUNT]{};
    bool pending = false;
    bool busy = false; // pomocný task ještě běží (jen po vypršení HARD_TIMEOUT_MS)
    volatile bool cancelRequested = false; // po HARD_TIMEOUT_MS: pomocný task už nemá zapínat Wi-Fi ani posílat

    SemaphoreHandle_t done = nullptr;
    StaticSemaphore_t doneBuffer{};

    /** Načte, co server potvrdil; při chybě vrátí {0, 0}. */
    static uploaded_mark loadMark(uint8_t node_id);
    /** Uloží potvrzení uzlu, když se změnilo. */
    static void saveMark(uint8_t node_id, const uploaded_mark &mark);
    /** Uloží jazyk, když se liší od uloženého. */
    static void saveLanguage(cloud::Lang lang);

    /**
     * Doplní do r historii předchozího běhu uzlu i, pokud ji server ještě
     * nemá celou. Vrací true, když se posílá (pak se aktuální historie uzlu
     * v této dávce neposílá).
     */
    bool addPrevious(cloud::NodeReport &r, const EspNowManager::recv_data &rx, size_t i,
                     sent_history &sent);

    /** Tělo pomocného tasku: Wi-Fi, HTTP, úklid. */
    static void taskMain(void *arg);
    /** Připojí Wi-Fi a pošle požadavek; vrací chybu sítě. */
    esp_err_t transfer();
    /** HTTP POST json -> response, nastaví httpStatus. */
    esp_err_t post();
};

/**
 * Kdy nahrávat. Stav je malá struktura nul, aby šla mít v RTC paměti
 * (RTC_DATA_ATTR) a přežila deep sleep. Po zapnutí je nahrání na řadě hned
 * (panel potřebuje čas ze serveru).
 *
 * Každý cyklus: [expedite()] → tick() → když due(), nahrát s nodeMask() → onResult().
 */
struct UploadSchedule
{
    uint16_t cyclesLeft;  // za kolik cyklů je další pokus; 0 = teď
    uint8_t failures;     // dočasná selhání v řadě (pro prodlužování pauzy)
    uint8_t splitNode;    // 0 = posílat vše; 1-3 = po 413 se posílá jen tento uzel

    /** Na začátku cyklu: posune odpočet. */
    void tick()
    {
        if (cyclesLeft > 0)
        {
            cyclesLeft--;
        }
    }

    /**
     * Přesune běžně naplánované nahrání na nejbližší tick(): zavolané na
     * začátku cyklu před tick() = nahrát v tomto cyklu, po onResult() =
     * v příštím cyklu. Použití: uzel se restartoval a jeho starou historii
     * ("prev") je potřeba dostat na server dřív, než se restartuje znovu;
     * nebo upload poslal "prev" a aktuální historie čeká (morePending()).
     *
     * Nic nezmění, když je nahrání na řadě stejně (cyclesLeft <= 1), nebo po
     * chybách běží prodlužovaná pauza (failures > 0): tu nepřebíjet, jinak by
     * nedostupný server vybíjel baterii.
     *
     * @return true, když nahrání přesunul
     */
    bool expedite()
    {
        if (cyclesLeft <= 1 || failures != 0)
        {
            return false;
        }
        cyclesLeft = 1; // tick() ho sníží na 0 = nahrát v tomto cyklu
        return true;
    }

    /** Je v tomto cyklu nahrání na řadě? */
    bool due() const { return cyclesLeft == 0; }

    /** Uzly pro upload(). */
    uint8_t nodeMask() const
    {
        return splitNode == 0 ? 0x07 : static_cast<uint8_t>(1u << (splitNode - 1));
    }

    /**
     * Naplánuje další pokus podle výsledku.
     * @param intervalCycles  běžná pauza mezi nahráními (a strop pro opakování)
     */
    void onResult(CloudUploader::Result result, uint16_t intervalCycles);
};
