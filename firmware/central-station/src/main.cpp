// Zobrazovací panel (ESPink v3.6).
//
// Jeden běh app_main() = jeden cyklus:
//   1. změřit baterii (při kritickém napětí jen výzva k nabití a spánek),
//   2. ESP-NOW: stáhnout měření a historii z uzlů, vypnout Wi-Fi,
//   3. přepsat výsledek do dashboardu a překreslit e-paper,
//   4. deep sleep do dalšího cyklu (po probuzení start znovu od app_main).
//
// Co má přežít deep sleep, je v RTC paměti (RTC_DATA_ATTR). Stav uzlů
// a historii si EspNowManager drží sám v NVS. Protokol: ../../common/let_proto.hpp.

#include <cstdint>
#include <cstdlib>
#include <ctime>

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"

#include "dashboard_ui.hpp"
#include "espnow_manager.hpp"
#include "let_proto.hpp"

namespace {

constexpr char TAG[] = "central-station";

// ---------------------------------------------------------------- nastavení

/** Perioda cyklu. 10 min = jeden slot historie na uzlu. */
constexpr uint64_t kCyclePeriodUs = 10ULL * 60 * 1000 * 1000;

/** Nejkratší spánek, kdyby se cyklus protáhl přes celou periodu. */
constexpr uint64_t kMinSleepUs = 30ULL * 1000 * 1000;

/** Názvy učeben, index = node_id - 1. TODO: doplnit skutečné učebny. */
constexpr const char *kRoomNames[dash::kRoomCount] = {
    "Učebna 1",
    "Učebna 2",
    "Učebna 3",
};

/** Časová zóna pro výpis data a času na displeji (SEČ/SELČ s automatickým přechodem). */
constexpr char kTimeZone[] = "CET-1CEST,M3.5.0,M10.5.0/3";

/**
 * Příznaky z RESP.err_flags, při kterých se měření nedá zobrazit.
 * LET_E_STALE a LET_I_HIST_PARTIAL hodnoty nezneplatňují.
 */
constexpr uint16_t kFatalSensorFlags =
    LET_E_SENSOR_NO_RESP | LET_E_CRC | LET_E_NOT_READY | LET_E_OUT_OF_RANGE;

// Baterie. TODO: ověřit pin a dělič podle schématu ESPink v3.6.
// Podle příkladů LaskaKit: GPIO9 (ADC1_CH8), dělič 1M3 / 1M -> poměr 1,769.
constexpr adc_unit_t kBatteryAdcUnit = ADC_UNIT_1;            // ADC1: funguje i se zapnutou Wi-Fi (ADC2 ne)
constexpr adc_channel_t kBatteryAdcChannel = ADC_CHANNEL_8;   // GPIO9 na ESP32-S3
constexpr float kBatteryDividerRatio = 1.7693877551f;         // napětí baterie / napětí na pinu
constexpr int kBatterySamples = 16;                           // počet vzorků pro průměr (potlačí šum)

/** Pod tímto napětím [V] se místo dashboardu zobrazí výzva k nabití. */
constexpr float kBatteryCriticalV = 3.40f;
/** Výzva k nabití zmizí až nad tímto napětím [V] (hystereze). */
constexpr float kBatteryRecoveredV = 3.60f;
/** Mimo tento rozsah [V] je měření nesmyslné (špatný pin, chybí baterie). */
constexpr float kBatteryPlausibleMinV = 2.50f;
constexpr float kBatteryPlausibleMaxV = 4.50f;

// ---------------------------------------------------------- stav v RTC paměti
// Přežije deep sleep, ne reset ani výpadek napájení.

/** Počet cyklů od zapnutí. */
RTC_DATA_ATTR uint32_t s_cycle = 0;

/** Kdy uzel naposledy odpověděl (unixový čas), index = node_id - 1. */
RTC_DATA_ATTR uint32_t s_lastSeenUnix[dash::kRoomCount] = {};

/** Počítadla výměn zpráv (jedna výměna = jeden uzel v jednom sync()). */
RTC_DATA_ATTR uint32_t s_exchangesOk = 0;
RTC_DATA_ATTR uint32_t s_exchangesFailed = 0;

/** true = na displeji je výzva k nabití, není potřeba ji kreslit znovu. */
RTC_DATA_ATTR bool s_lowBatteryShown = false;

// Pole recv_data i učebny dashboardu se indexují stejně (node_id - 1),
// takže musí mít stejnou délku. Jinak by se přepis dat rozjel.
static_assert(EspNowManager::NODE_COUNT == dash::kRoomCount,
              "počet uzlů a počet učeben na dashboardu se musí shodovat");

// ------------------------------------------------------------------- baterie

/**
 * Změří napětí baterie [V]. Vrací false, když měření selhalo nebo vyšla
 * nesmyslná hodnota.
 */
bool readBatteryVoltage(float &voltageV)
{
    // Inicializace ADC jednotky v režimu "oneshot" (jedno měření na požádání)
    adc_oneshot_unit_handle_t unit = nullptr;
    adc_oneshot_unit_init_cfg_t unitCfg = {};
    unitCfg.unit_id = kBatteryAdcUnit;
    unitCfg.ulp_mode = ADC_ULP_MODE_DISABLE;
    esp_err_t err = adc_oneshot_new_unit(&unitCfg, &unit);
    if (err != ESP_OK) { // ADC se nepodařilo spustit -> napětí neznáme
        ESP_LOGE(TAG, "ADC init: %s", esp_err_to_name(err));
        return false;
    }

    // Útlum 12 dB = rozsah zhruba 0 až 3,1 V na pinu (za děličem stačí)
    adc_oneshot_chan_cfg_t chanCfg = {};
    chanCfg.atten = ADC_ATTEN_DB_12;
    chanCfg.bitwidth = ADC_BITWIDTH_DEFAULT;

    // Kalibrace z eFuse: převádí surovou hodnotu ADC na milivolty
    adc_cali_curve_fitting_config_t caliCfg = {};
    caliCfg.unit_id = kBatteryAdcUnit;
    caliCfg.chan = kBatteryAdcChannel;
    caliCfg.atten = chanCfg.atten;
    caliCfg.bitwidth = chanCfg.bitwidth;
    adc_cali_handle_t cali = nullptr;

    int sumMv = 0;
    int samples = 0;
    err = adc_oneshot_config_channel(unit, kBatteryAdcChannel, &chanCfg);
    if (err == ESP_OK) err = adc_cali_create_scheme_curve_fitting(&caliCfg, &cali); // kanál nastaven -> vytvořit kalibraci
    if (err == ESP_OK) { // vše připraveno -> naměřit několik vzorků a sečíst je
        for (int i = 0; i < kBatterySamples; i++) {
            int mv = 0;
            if (adc_oneshot_get_calibrated_result(unit, cali, kBatteryAdcChannel, &mv) == ESP_OK) { // vadný vzorek přeskočit
                sumMv += mv;
                samples++;
            }
        }
    }

    // Uvolnění ADC, ať nebere proud a jde ho příště znovu inicializovat
    if (cali) adc_cali_delete_scheme_curve_fitting(cali);
    adc_oneshot_del_unit(unit);

    if (err != ESP_OK || samples == 0) { // selhala konfigurace, nebo nevyšel ani jeden vzorek
        ESP_LOGE(TAG, "měření baterie selhalo: %s", esp_err_to_name(err));
        return false;
    }

    // Průměr [mV] -> volty na pinu -> přepočet přes dělič na napětí baterie
    voltageV = (static_cast<float>(sumMv) / samples) / 1000.0f * kBatteryDividerRatio;
    if (voltageV < kBatteryPlausibleMinV || voltageV > kBatteryPlausibleMaxV) { // hodnota mimo možný rozsah Li-Pol
        ESP_LOGW(TAG, "nesmyslné napětí baterie %.2f V, ignoruji", voltageV);
        return false;
    }
    return true;
}

/** Hrubý odhad nabití Li-Pol článku z napětí naprázdno [%]. */
int batteryPercent(float voltageV)
{
    // Vybíjecí křivka Li-Pol: body (napětí, procenta), seřazené sestupně.
    // Mezi body se lineárně interpoluje.
    struct Point { float v; int pct; };
    static constexpr Point kCurve[] = {
        {4.20f, 100}, {4.10f, 90}, {4.00f, 80}, {3.90f, 65}, {3.80f, 50},
        {3.75f, 40},  {3.70f, 30}, {3.65f, 20}, {3.60f, 12}, {3.50f, 5},
        {3.30f, 0},
    };

    if (voltageV >= kCurve[0].v) return 100; // nad horním bodem = plně nabito
    for (size_t i = 1; i < sizeof(kCurve) / sizeof(kCurve[0]); i++) {
        const Point &hi = kCurve[i - 1];
        const Point &lo = kCurve[i];
        if (voltageV >= lo.v) { // napětí leží mezi body lo a hi -> interpolace
            const float t = (voltageV - lo.v) / (hi.v - lo.v); // 0 = na lo, 1 = na hi
            return lo.pct + static_cast<int>(t * (hi.pct - lo.pct) + 0.5f); // +0,5 = zaokrouhlení
        }
    }
    return 0; // pod posledním bodem = vybito
}

// ------------------------------------------------------------------- ESP-NOW

/**
 * Zapne ESP-NOW, stáhne data ze všech uzlů a Wi-Fi zase vypne (před
 * překreslením displeje, které trvá i 20 s). Vrací false, když se sync
 * vůbec nepodařilo spustit; pak v rx nic neplatí.
 */
bool syncNodes(EspNowManager &espnow, EspNowManager::recv_data &rx)
{
    esp_err_t err = espnow.begin(); // NVS, Wi-Fi, ESP-NOW, peery
    if (err != ESP_OK) { // bez ESP-NOW se na uzly nedá zeptat -> všechny budou "odpojeno"
        ESP_LOGE(TAG, "ESP-NOW begin: %s", esp_err_to_name(err));
        return false;
    }

    // Dotaz na všechny uzly: aktuální měření + chybějící část historie.
    // Blokuje, nedostupný uzel zdrží asi o 0,3 s.
    err = espnow.sync(rx, LET_F_WANT_HIST);
    espnow.end(); // Wi-Fi hned vypnout, je nejvyšší odběr

    if (err != ESP_OK) { // sync vůbec neproběhl (ESP_OK vrací i když uzly neodpověděly)
        ESP_LOGE(TAG, "ESP-NOW sync: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

/** Přepíše výsledek sync() do dat dashboardu a aktualizuje počítadla. */
void applySync(dash::DashboardData &data, const EspNowManager::recv_data &rx, bool synced)
{
    // Bez synchronizovaných hodin je to čas od zapnutí (rok 1970),
    // dashboard ho pak jako "naposledy viděn" nevypíše.
    const uint32_t now = static_cast<uint32_t>(time(nullptr));

    // pole recv_data se indexují node_id - 1, stejně jako učebny
    for (size_t i = 0; i < dash::kRoomCount; i++) {
        dash::Room &room = data.rooms[i]; // reference: zapisuje se přímo do dashboardu
        room.setName(kRoomNames[i]);      // deep sleep data smazal, název se nastavuje pokaždé

        if (!synced || !rx.valid[i]) { // sync neproběhl, nebo uzel neodpověděl ani na 3. pokus
            s_exchangesFailed++;
            room.setOffline(s_lastSeenUnix[i]);
            // Uložená historie by se zarovnala k "teď" a byla by posunutá.
            room.setHistory(nullptr, 0);
            continue;
        }

        // Uzel odpověděl -> započítat úspěšnou výměnu a zapamatovat čas kontaktu
        s_exchangesOk++;
        s_lastSeenUnix[i] = now;

        // Uzel odpověděl. Když nedorazila celá nová historie, zobrazí se
        // poslední známá (chybí v ní jen nejnovější sloty).
        const EspNowManager::history_data &hist = rx.history[i];
        room.setHistory(hist.co2_avg, hist.count);
        if (!rx.history_valid[i]) { // historie se v tomto cyklu nepotvrdila (neúplná nebo nenavazuje)
            ESP_LOGW(TAG, "uzel %u: historie není aktuální", static_cast<unsigned>(i + 1));
        }

        if (rx.err_flags[i] & kFatalSensorFlags) { // uzel hlásí chybu, kvůli které měření nedává smysl
            ESP_LOGW(TAG, "uzel %u: chyba čidla, err_flags 0x%04x",
                     static_cast<unsigned>(i + 1), rx.err_flags[i]);
            room.setSensorError(rx.RSSI[i]); // dlaždice "chyba čidla", signál se ale zobrazí
            continue;
        }

        // Platné měření: převod z formátu protokolu (x100) na jednotky dashboardu
        dash::Measurement m;
        m.co2Ppm = rx.co2_ppm[i];
        m.co2TrendPpm = rx.co2_delta_15m[i];
        m.temperatureC = rx.temp_c_x100[i] / 100.0f;
        m.humidityPct = rx.rh_x100[i] / 100.0f;
        room.setMeasurement(m, rx.RSSI[i]); // přepne učebnu do stavu Ok

        ESP_LOGI(TAG, "uzel %u: %u ppm, %.2f °C, %.1f %%, RSSI %d dBm",
                 static_cast<unsigned>(i + 1), m.co2Ppm, m.temperatureC,
                 m.humidityPct, rx.RSSI[i]);
    }

    // Počítadla jsou v RTC paměti, do dashboardu se jen zkopírují
    data.exchanges.ok = s_exchangesOk;
    data.exchanges.failed = s_exchangesFailed;
}

// --------------------------------------------------------------------- spánek

/** Vypne displej a uspí čip tak, aby perioda cyklu zůstala kCyclePeriodUs. */
[[noreturn]] void goToSleep(dash::Dashboard &dashboard)
{
    dashboard.end();  // napájení displeje vypnuté a držené i ve spánku

    // esp_timer běží od probuzení, takže udává, jak dlouho tenhle cyklus trval.
    // Spánek se o tuto dobu zkrátí, aby se panel budil pravidelně po 10 min.
    const uint64_t elapsedUs = static_cast<uint64_t>(esp_timer_get_time());
    uint64_t sleepUs = kCyclePeriodUs > elapsedUs ? kCyclePeriodUs - elapsedUs : 0; // ochrana před podtečením
    if (sleepUs < kMinSleepUs) sleepUs = kMinSleepUs; // cyklus se protáhl -> aspoň krátce spát

    ESP_LOGI(TAG, "cyklus trval %llu ms, spím %llu s",
             elapsedUs / 1000, sleepUs / 1000000);
    esp_deep_sleep(sleepUs); // nevrací se, po probuzení začíná znovu app_main()
}

}  // namespace

extern "C" void app_main(void)
{
    s_cycle++; // RTC proměnná: po resetu 1, po každém probuzení o 1 víc
    ESP_LOGI(TAG, "canary panel, protokol v%d, cyklus %lu",
             LET_VERSION, static_cast<unsigned long>(s_cycle));

    // Časová zóna pro výpis data a času na displeji (jinak by byl v UTC)
    setenv("TZ", kTimeZone, 1);
    tzset();

    // static: objekty mají přes 1 kB a hlavní task má jen 3,5 kB zásobníku
    static dash::Dashboard dashboard;
    static EspNowManager espnow;
    static EspNowManager::recv_data rx;

    const epd_config_t epdCfg = EPD_CONFIG_ESPINK_V3(); // piny displeje pro ESPink v3.x

    // 1. Baterie. Měří se před Wi-Fi a displejem, tedy skoro bez zátěže.
    float batteryV = 0.0f;
    const bool batteryKnown = readBatteryVoltage(batteryV);
    if (batteryKnown) { // jen se známým napětím má smysl rozhodovat o vybité baterii
        ESP_LOGI(TAG, "baterie %.2f V (%d %%)", batteryV, batteryPercent(batteryV));

        // Hystereze: když už výzva svítí, zmizí až po nabití nad kBatteryRecoveredV.
        // Jinak by se při napětí kolem prahu střídala s dashboardem.
        const float threshold = s_lowBatteryShown ? kBatteryRecoveredV : kBatteryCriticalV;
        if (batteryV < threshold) { // baterie je (stále) kriticky vybitá
            if (!s_lowBatteryShown) { // výzva ještě není na displeji -> nakreslit ji (jen jednou)
                ESP_LOGW(TAG, "kritické napětí baterie, zobrazuji výzvu k nabití");
                esp_err_t err = dashboard.begin(epdCfg);
                if (err == ESP_OK) err = dashboard.showLowBattery(batteryV); // displej připraven -> kreslit
                if (err == ESP_OK) { // povedlo se -> příště už nepřekreslovat
                    s_lowBatteryShown = true;
                } else { // nepovedlo se -> zkusí se znovu v dalším cyklu
                    ESP_LOGE(TAG, "výzva k nabití: %s", esp_err_to_name(err));
                }
            }
            goToSleep(dashboard);  // bez Wi-Fi a bez dalšího překreslení
        }
    }
    s_lowBatteryShown = false; // baterie v pořádku (nebo neznámá) -> zase normální dashboard

    // 2. Data z uzlů (Wi-Fi je zapnutá jen po dobu sync()).
    const bool synced = syncNodes(espnow, rx);

    // 3. Dashboard. Deep sleep smazal všechno, takže se plní celý znovu.
    applySync(dashboard.data, rx, synced);
    if (batteryKnown) { // neznámé napětí nepřepisovat, zůstane 0 V / 0 %
        dashboard.data.battery.voltageV = batteryV;
        dashboard.data.battery.percent = batteryPercent(batteryV);
    }

    // Displej se zapíná až teď, aby neběžel souběžně s Wi-Fi
    esp_err_t err = dashboard.begin(epdCfg);
    if (err == ESP_OK) err = dashboard.refresh(); // displej připraven -> vykreslit (12 až 20 s)
    if (err != ESP_OK) { // selhalo zapnutí nebo překreslení, na displeji zůstane starý obraz
        ESP_LOGE(TAG, "displej: %s", esp_err_to_name(err));
    }

    // 4. Spánek. Při chybě se nerestartuje (vybíjelo by to baterii),
    //    další pokus proběhne v příštím cyklu.
    goToSleep(dashboard);
}
