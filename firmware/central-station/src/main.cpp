// Zobrazovací panel (ESPink v3.6).
//
// Jeden běh app_main() = jeden cyklus:
//   1. změřit baterii (při kritickém napětí jen výzva k nabití a spánek),
//   2. ESP-NOW: stáhnout měření a historii z uzlů, vypnout Wi-Fi,
//   3. přepsat výsledek do dashboardu a překreslit e-paper, když je potřeba
//      (každých 30 min, nebo hned při změně kategorie učebny či jazyka),
//   4. když je na řadě, nahrát data na server (Wi-Fi + HTTPS) a podle
//      odpovědi srovnat hodiny; bez platných hodin se nahrává už před
//      krokem 3, aby displej hned ukázal čas; běžně jednou za 6 h, po
//      zjištěném restartu uzlu hned (aby se neztratila jeho stará historie),
//   5. deep sleep do dalšího cyklu (po probuzení start znovu od app_main).
//
// Co má přežít deep sleep, je v RTC paměti (RTC_DATA_ATTR). Stav uzlů
// a historii si EspNowManager drží sám v NVS, potvrzení ze serveru
// CloudUploader taky. Systémový čas běží v RTC i během spánku.
// Protokol: ../../common/let_proto.hpp.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <ctime>

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_sleep.h"
#include "esp_timer.h"

#include "cloud_uploader.hpp"
#include "dashboard_ui.hpp"
#include "espnow_manager.hpp"
#include "let_proto.hpp"
#include "panel_clock.hpp"

namespace {

constexpr char TAG[] = "central-station";

// ---------------------------------------------------------------- nastavení

/** Perioda cyklu. 10 min = jeden slot historie na uzlu. */
constexpr uint64_t kCyclePeriodUs = 10ULL * 60 * 1000 * 1000;

/** Nejkratší spánek, kdyby se cyklus protáhl přes celou periodu. */
constexpr uint64_t kMinSleepUs = 30ULL * 1000 * 1000;

/**
 * Překreslení displeje (~77 % spotřeby panelu). Pravidelně každé 3 cykly
 * (30 min, data na displeji tedy nejvýš 30 min stará), dřív jen když se
 * změní kategorie některé učebny (V POŘÁDKU / VYVĚTRAT / NAD LIMITEM,
 * odpojeno, chyba čidla; dolů s hysterezí dash::kCo2HysteresisPpm), jazyk,
 * nebo se poprvé nastaví hodiny. Každé překreslení je plné (bez ghostingu).
 */
constexpr uint8_t kRedrawEveryCycles = 3;

/** Názvy učeben, index = node_id - 1. Stejné jsou v ROOM_NAMES ve wrangler.toml serveru. */
constexpr const char *kRoomNames[dash::kRoomCount] = {
    "SE3.142",
    "SE3.146",
    "SE3.147",
};

/** Časová zóna pro výpis data a času na displeji (SEČ/SELČ s automatickým přechodem). */
constexpr char kTimeZone[] = "CET-1CEST,M3.5.0,M10.5.0/3";

/**
 * Příznaky z RESP.err_flags, při kterých se měření nedá zobrazit.
 * LET_E_STALE (poslední platné měření je starší než 60 s, čidlo přestalo
 * měřit) taky: jinak by displej ukazoval zamrzlou hodnotu jako platnou.
 * Webový dashboard ho bere stejně. LET_I_HIST_PARTIAL je jen informativní.
 */
constexpr uint16_t kFatalSensorFlags =
    LET_E_SENSOR_NO_RESP | LET_E_CRC | LET_E_NOT_READY | LET_E_OUT_OF_RANGE | LET_E_STALE;

/** Měření starší než tohle [s] se nezobrazí, i kdyby uzel nenastavil LET_E_STALE. */
constexpr uint16_t kMaxMeasurementAgeS = 120;

// Baterie. Ověřeno podle schématu ESPink v3.6 (LaskaKit/ESPink, HW/ESPink_v3_6.pdf):
// V_BATT -> R20 1M -> IO9_ADC -> R21 1M3 -> GND, na IO9 je C24 100 nF.
// Poměr (1M + 1M3) / 1M3 = 1,7692 (LaskaKit v příkladech uvádí 1,7694, rozdíl
// 0,01 % je pod přesností ADC). Dělič je trvale připojený (asi 1,8 uA).
constexpr adc_unit_t kBatteryAdcUnit = ADC_UNIT_1;            // ADC1: funguje i se zapnutou Wi-Fi (ADC2 ne)
constexpr adc_channel_t kBatteryAdcChannel = ADC_CHANNEL_8;   // GPIO9 na ESP32-S3
constexpr float kBatteryDividerRatio = 1.7693877551f;         // napětí baterie / napětí na pinu
constexpr int kBatterySamples = 16;                           // počet vzorků pro průměr (potlačí šum)
// Hrubý převod bez kalibrace z eFuse: 12bitový ADC ESP32-S3 s útlumem 12 dB
// měří zhruba 0 až 3,1 V. Jen záloha, když kalibrace selže.
constexpr int kAdcMaxRaw = 4095;
constexpr int kUncalibratedFullScaleMv = 3100;

/** Pod tímto napětím [V] se místo dashboardu zobrazí výzva k nabití. */
constexpr float kBatteryCriticalV = 3.40f;
/** Výzva k nabití zmizí až nad tímto napětím [V] (hystereze). */
constexpr float kBatteryRecoveredV = 3.60f;
/** Mimo tento rozsah [V] je měření nesmyslné (špatný pin, chybí baterie). */
constexpr float kBatteryPlausibleMinV = 2.50f;
constexpr float kBatteryPlausibleMaxV = 4.50f;

// Cloud. Nahrání stojí odhadem 0,2 mAh, proto ne v každém cyklu.
/** Běžná pauza mezi nahráními [cyklů]: 36 × 10 min = 6 h (uzel drží 24 h historie). */
constexpr uint16_t kUploadEveryCycles = 36;
/** Pod tímto napětím baterie [V] se nenahrává (nahrání počká na nabití). */
constexpr float kUploadMinBatteryV = 3.60f;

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

/** Co je teď na displeji; podle toho se rozhoduje, jestli překreslit. */
struct ShownDashboard {
    bool valid;            // false = na displeji dashboard není (po zapnutí, výzva k nabití, chyba)
    uint8_t cyclesSince;   // cyklů od posledního překreslení
    uint8_t language;      // dash::Language
    bool clock;            // kreslilo se s platnými hodinami
    uint8_t category[dash::kRoomCount];  // dash::Category
};
RTC_DATA_ATTR ShownDashboard s_shown = {};

/** Kdy nahrávat na server. Po zapnutí (samé nuly) je nahrání na řadě hned. */
RTC_DATA_ATTR UploadSchedule s_upload = {};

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
    bool calibrated = false;
    err = adc_oneshot_config_channel(unit, kBatteryAdcChannel, &chanCfg);
    if (err == ESP_OK) { // kanál nastaven -> vytvořit kalibraci
        const esp_err_t caliErr = adc_cali_create_scheme_curve_fitting(&caliCfg, &cali);
        calibrated = caliErr == ESP_OK;
        if (!calibrated) { // bez kalibrace (např. chybí v eFuse) aspoň hrubý převod, jinak by nefungovala ochrana baterie
            ESP_LOGW(TAG, "kalibrace ADC: %s, měřím bez kalibrace (přesnost asi ±10 %%)",
                     esp_err_to_name(caliErr));
            cali = nullptr;
        }
    }
    if (err == ESP_OK) { // vše připraveno -> naměřit několik vzorků a sečíst je
        for (int i = 0; i < kBatterySamples; i++) {
            int mv = 0;
            if (calibrated) {
                if (adc_oneshot_get_calibrated_result(unit, cali, kBatteryAdcChannel, &mv) != ESP_OK) continue; // vadný vzorek přeskočit
            } else {
                int raw = 0;
                if (adc_oneshot_read(unit, kBatteryAdcChannel, &raw) != ESP_OK) continue;
                mv = raw * kUncalibratedFullScaleMv / kAdcMaxRaw;
            }
            sumMv += mv;
            samples++;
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

/**
 * Historie pro graf učebny, jejíž uzel odpověděl. Poslední slot grafu je
 * vždy "teď" (hist_last_seq uzlu). Když nová historie nedorazila celá,
 * chybějící nejnovější sloty se doplní nulami (v grafu mezera), aby starší
 * data nebyla posunutá.
 */
void setRoomHistory(dash::Room &room, const EspNowManager::recv_data &rx, size_t i)
{
    const EspNowManager::history_data &hist = rx.history[i];
    if (rx.history_valid[i]) {
        room.setHistory(hist.co2_avg, hist.count);
        return;
    }

    ESP_LOGW(TAG, "uzel %u: historie není aktuální", static_cast<unsigned>(i + 1));
    // Historie v cache patří ke stejnému boot_id (při restartu uzlu se maže),
    // takže seq jdou porovnat.
    const uint32_t lastHave = hist.count ? hist.first_seq + hist.count - 1u : 0;
    if (hist.count == 0 || rx.hist_last_seq[i] < lastHave ||
        rx.hist_last_seq[i] - lastHave >= LET_HIST_SLOTS) {
        room.setHistory(nullptr, 0); // nedá se zarovnat, radši nic než posunutý graf
        return;
    }

    static uint16_t padded[2 * LET_HIST_SLOTS]; // static: hlavní task má malý zásobník
    const size_t missing = rx.hist_last_seq[i] - lastHave;
    std::copy_n(hist.co2_avg, hist.count, padded);
    std::fill_n(padded + hist.count, missing, uint16_t{0});
    room.setHistory(padded, hist.count + missing); // setHistory si vezme posledních 144
}

/** Přepíše výsledek sync() do dat dashboardu a aktualizuje počítadla. */
void applySync(dash::DashboardData &data, const EspNowManager::recv_data &rx, bool synced)
{
    // 0 = hodiny nejsou synchronizované; dashboard pak čas nevypíše
    // a "naposledy viděn" zůstane neznámé.
    const uint32_t now = panel_clock::now();
    data.nowUnix = now;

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
        if (now != 0) s_lastSeenUnix[i] = now; // bez hodin ponechat poslední známý čas

        setRoomHistory(room, rx, i);

        if ((rx.err_flags[i] & kFatalSensorFlags) || rx.age_s[i] > kMaxMeasurementAgeS) { // měření nedává smysl
            ESP_LOGW(TAG, "uzel %u: chyba čidla, err_flags 0x%04x, stáří %u s",
                     static_cast<unsigned>(i + 1), rx.err_flags[i],
                     static_cast<unsigned>(rx.age_s[i]));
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

// ---------------------------------------------------------------- překreslení

dash::Language toDashLanguage(cloud::Lang lang)
{
    return lang == cloud::Lang::En ? dash::Language::En : dash::Language::Cs;
}

/** Proč překreslit (pro log), nebo nullptr, když displej může zůstat. */
const char *redrawReason(const dash::DashboardData &data)
{
    if (!s_shown.valid) return "na displeji není dashboard";
    if (static_cast<uint8_t>(data.language) != s_shown.language) return "změna jazyka";
    if ((data.nowUnix != 0) != s_shown.clock) return "hodiny";
    for (size_t i = 0; i < dash::kRoomCount; i++) {
        const auto shown = static_cast<dash::Category>(s_shown.category[i]);
        if (dash::categoryWithHysteresis(data.rooms[i], shown) != shown) return "změna kategorie";
    }
    if (s_shown.cyclesSince + 1 >= kRedrawEveryCycles) return "pravidelně";
    return nullptr;
}

/** Zapamatuje si, co je po úspěšném překreslení na displeji. */
void rememberShown(const dash::DashboardData &data)
{
    s_shown.valid = true;
    s_shown.cyclesSince = 0;
    s_shown.language = static_cast<uint8_t>(data.language);
    s_shown.clock = data.nowUnix != 0;
    for (size_t i = 0; i < dash::kRoomCount; i++) {
        s_shown.category[i] = static_cast<uint8_t>(dash::categoryOf(data.rooms[i]));
    }
}

// --------------------------------------------------------------------- cloud

/** Textový důvod posledního resetu pro stav panelu na serveru. */
const char *resetReasonName()
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return "poweron";
    case ESP_RST_EXT:       return "external";
    case ESP_RST_SW:        return "software";
    case ESP_RST_PANIC:     return "panic";
    case ESP_RST_INT_WDT:   return "int_wdt";
    case ESP_RST_TASK_WDT:  return "task_wdt";
    case ESP_RST_WDT:       return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT:  return "brownout";
    case ESP_RST_USB:       return "usb";
    default:                return "other";
    }
}

/**
 * Nahraje data na server a naplánuje další pokus (s_upload). Volat jen
 * s vypnutou Wi-Fi (po espnow.end()) a nejvýš jednou za cyklus.
 */
void uploadToCloud(CloudUploader &uploader, EspNowManager &espnow, const EspNowManager::recv_data &rx,
                   bool synced, bool batteryKnown, float batteryV)
{
    cloud::PanelStatus panel;
    panel.fw = esp_app_get_description()->version;
    panel.cycle = s_cycle;
    if (batteryKnown) {
        panel.battery_mv = static_cast<int>(batteryV * 1000.0f + 0.5f);
        panel.battery_pct = batteryPercent(batteryV);
    }
    panel.exch_ok = s_exchangesOk;
    panel.exch_fail = s_exchangesFailed;
    panel.reset_reason = resetReasonName();

    const CloudUploader::Result result = uploader.upload(rx, synced, panel, s_upload.nodeMask());
    s_upload.onResult(result, kUploadEveryCycles);

    // Historii předchozího běhu uzlu (po jeho restartu), kterou server potvrdil, zahodit z NVS
    for (size_t i = 0; i < EspNowManager::NODE_COUNT; i++) {
        if (uploader.previousConfirmed(i)) {
            espnow.dropPrevious(static_cast<uint8_t>(i + 1), rx.prev_boot_id[i]);
        }
    }
    // Místo aktuální historie šla stará: aktuální poslat hned v příštím cyklu, ne za 6 h
    if (result == CloudUploader::Result::Ok && uploader.morePending()) {
        s_upload.expedite();
    }

    ESP_LOGI(TAG, "nahrání: %s, další za %u cyklů",
             CloudUploader::resultName(result), static_cast<unsigned>(s_upload.cyclesLeft));
}

/**
 * Restart uzlu: historie jeho předchozího běhu je teď jen v NVS panelu
 * ("prev", fronta až EspNowManager::PREV_QUEUE na uzel). Nahrát ji hned
 * v tomto cyklu, ne až za ≤ 6 h: při plné frontě by další restart uzlu
 * před nahráním svou historii zahodil. Další položky fronty a aktuální
 * historie jdou v dalších cyklech (morePending() -> expedite()).
 * Reaguje jen na nově zjištěný restart (rx.restarted), ne na pouhou existenci
 * "prev": kdyby ji server opakovaně odmítal, panel by nahrával každý cyklus.
 * Volat po syncNodes() a před s_upload.tick().
 */
void expediteUploadAfterRestart(const EspNowManager::recv_data &rx, bool synced)
{
    if (!synced) return; // bez sync() v rx nic neplatí
    for (size_t i = 0; i < EspNowManager::NODE_COUNT; i++) {
        if (!rx.restarted[i]) continue;
        const unsigned nodeId = static_cast<unsigned>(i + 1);
        const unsigned long bootId = static_cast<unsigned long>(rx.boot_id[i]);
        if (s_upload.expedite()) {
            ESP_LOGI(TAG, "Node %u restarted (boot %08lX), upload moved to this cycle", nodeId, bootId);
        } else if (s_upload.failures != 0) {
            ESP_LOGI(TAG, "Node %u restarted (boot %08lX), upload waits for retry after %u failures",
                     nodeId, bootId, static_cast<unsigned>(s_upload.failures));
        } else {
            ESP_LOGI(TAG, "Node %u restarted (boot %08lX), upload already due", nodeId, bootId);
        }
    }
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
    static CloudUploader uploader;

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
                dashboard.data.language = toDashLanguage(CloudUploader::language());
                s_shown.valid = false; // dashboard přepíše výzva, po nabití ho nakreslit hned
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

    // Nahrání je na řadě podle plánu v RTC paměti (po restartu uzlu hned)
    // a jen s dostatečně nabitou baterií (neznámé napětí nahrání neblokuje).
    // Wi-Fi je už vypnutá.
    expediteUploadAfterRestart(rx, synced);
    s_upload.tick();
    const bool uploadDue = s_upload.due() && CloudUploader::configured() &&
                           (!batteryKnown || batteryV >= kUploadMinBatteryV);
    bool uploaded = false;

    // Bez platných hodin (po zapnutí) nahrát hned: odpověď serveru nastaví
    // čas a displej ho ukáže už v tomto cyklu.
    if (uploadDue && !panel_clock::isValid()) {
        uploadToCloud(uploader, espnow, rx, synced, batteryKnown, batteryV);
        uploaded = true;
    }

    // 3. Dashboard. Deep sleep smazal všechno, takže se plní celý znovu.
    //    Počítadla výměn se zvýší až tady, nahrání před překreslením je tedy
    //    pošle o cyklus starší.
    applySync(dashboard.data, rx, synced);
    if (batteryKnown) { // neznámé napětí nepřepisovat, zůstane 0 V / 0 %
        dashboard.data.battery.voltageV = batteryV;
        dashboard.data.battery.percent = batteryPercent(batteryV);
    }

    // Jazyk z NVS (poslední "lang" ze serveru). Když ho změní až nahrání
    // v kroku 4, liší se v příštím cyklu od zobrazeného a displej se překreslí.
    dashboard.data.language = toDashLanguage(CloudUploader::language());

    // Překreslit jen když je důvod (viz kRedrawEveryCycles).
    const char *reason = redrawReason(dashboard.data);
    if (reason != nullptr) {
        ESP_LOGI(TAG, "překresluji: %s", reason);
        // Displej se zapíná až teď, aby neběžel souběžně s Wi-Fi
        esp_err_t err = dashboard.begin(epdCfg);
        if (err == ESP_OK) err = dashboard.refresh(); // displej připraven -> vykreslit (12 až 20 s)
        if (err == ESP_OK) {
            rememberShown(dashboard.data);
        } else { // selhalo zapnutí nebo překreslení, na displeji zůstane starý obraz
            ESP_LOGE(TAG, "displej: %s", esp_err_to_name(err));
            s_shown.valid = false; // zkusit znovu v příštím cyklu
        }
    } else {
        s_shown.cyclesSince++;
        ESP_LOGI(TAG, "displej beze změny (%u. cyklus od překreslení)",
                 static_cast<unsigned>(s_shown.cyclesSince));
    }

    // 4. Cloud. Až po překreslení a s vypnutým displejem, aby Wi-Fi neběžela
    //    souběžně s displejem (end() je možné volat znovu v goToSleep()).
    if (uploadDue && !uploaded) {
        dashboard.end();
        uploadToCloud(uploader, espnow, rx, synced, batteryKnown, batteryV);
    }

    // 5. Spánek. Při chybě se nerestartuje (vybíjelo by to baterii),
    //    další pokus proběhne v příštím cyklu.
    goToSleep(dashboard);
}
