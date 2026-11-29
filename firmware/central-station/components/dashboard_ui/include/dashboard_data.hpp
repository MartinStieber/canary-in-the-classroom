/**
 * @file dashboard_data.hpp
 * @brief Hodnoty zobrazované na dashboardu.
 *
 * Bez závislostí na ESP-IDF, aby šlo data i vykreslování přeložit na PC.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace dash {

/** Počet učeben (sloupců na displeji). */
inline constexpr std::size_t kRoomCount = 3;

/** Velikost bufferu pro název učebny v bajtech (UTF-8, včetně koncové nuly). */
inline constexpr std::size_t kRoomNameSize = 24;

/** Počet vzorků v grafu: 24 h po 10 minutách. */
inline constexpr std::size_t kHistoryLength = 144;

/** Od této koncentrace CO2 [ppm] je dlaždice žlutá ("VYVĚTRAT"). */
inline constexpr int kCo2WarnPpm = 1000;

/** Od této koncentrace CO2 [ppm] je dlaždice červená ("NAD LIMITEM"). */
inline constexpr int kCo2LimitPpm = 1500;

/**
 * Hystereze pro rozhodnutí "kategorie se změnila" [ppm]. Nahoru se kategorie
 * mění hned na prahu, dolů až o tolik pod ním (950 ppm, 1450 ppm). Displej
 * tak neblikne kvůli šumu kolem prahu.
 */
inline constexpr int kCo2HysteresisPpm = 50;

/** Jazyk textů na displeji. */
enum class Language : std::uint8_t {
    Cs,     /**< čeština (výchozí) */
    En,     /**< angličtina */
};

/** Hodnota RSSI "neznámo" (skutečné RSSI je vždy záporné). */
inline constexpr std::int8_t kRssiUnknown = 0;

/**
 * Unixové časy menší než tato hodnota (1. 1. 2024) se berou jako neznámé:
 * hodiny ESP32 bez synchronizace začínají v roce 1970.
 */
inline constexpr std::uint32_t kMinValidUnixTime = 1704067200;

/** Aktuální měření jedné učebny. */
struct Measurement {
    std::uint16_t co2Ppm = 0;       /**< Koncentrace CO2 [ppm] */
    std::int16_t co2TrendPpm = 0;   /**< Změna CO2 za posledních 15 min [ppm] */
    float temperatureC = 0.0f;      /**< Teplota [°C] */
    float humidityPct = 0.0f;       /**< Relativní vlhkost [%] */
};

/** Stav baterie panelu. */
struct Battery {
    float voltageV = 0.0f;
    int percent = 0;
};

/** Počítadla výměn zpráv s čidlovými uzly. */
struct ExchangeStats {
    std::uint32_t ok = 0;
    std::uint32_t failed = 0;
};

/** Jedna učebna: název, stav, aktuální měření a historie CO2. */
class Room {
public:
    enum class Status : std::uint8_t {
        Offline,        /**< Uzel neodpovídá ("odpojeno") */
        SensorError,    /**< Uzel odpovídá, ale nemá platné měření ("chyba čidla") */
        Ok,             /**< Platné měření */
    };

    /** CO2 [ppm], nejstarší hodnota první, 0 = bez dat. */
    using History = std::array<std::uint16_t, kHistoryLength>;

    /**
     * @brief Nastaví název. Řetězec se kopíruje, delší než kRoomNameSize - 1
     *        bajtů se ořízne. nullptr název smaže.
     */
    void setName(const char *name);

    /**
     * @brief Nastaví aktuální měření a přepne učebnu do stavu Ok.
     * @param rssiDbm  síla signálu odpovědi uzlu [dBm], kRssiUnknown = nezobrazovat
     */
    void setMeasurement(const Measurement &measurement, std::int8_t rssiDbm = kRssiUnknown);

    /**
     * @brief Přepne do stavu SensorError (uzel odpovídá, čidlo ne).
     * @param rssiDbm  síla signálu odpovědi uzlu [dBm], kRssiUnknown = nezobrazovat
     */
    void setSensorError(std::int8_t rssiDbm = kRssiUnknown);

    /**
     * @brief Přepne do stavu Offline (výchozí stav).
     * @param lastSeenUnix  kdy uzel naposledy odpověděl (unixový čas, UTC);
     *                      0 nebo cokoli pod kMinValidUnixTime = neznámo, nezobrazí se
     */
    void setOffline(std::uint32_t lastSeenUnix = 0);

    /**
     * @brief Nahradí celou historii pro graf.
     *
     * Hodnoty jsou 10min průměry seřazené od nejstarší po nejnovější. Kratší
     * pole se zarovná doprava ("teď"), z delšího se použije jen konec.
     * Historie se nemění s novým měřením ani se změnou stavu.
     *
     * @param co2Ppm  pole hodnot, kopíruje se; nullptr historii smaže
     * @param count   počet hodnot; 0 historii smaže
     */
    void setHistory(const std::uint16_t *co2Ppm, std::size_t count);

    const char *name() const { return name_.data(); }
    Status status() const { return status_; }
    /** Platí jen ve stavu Ok. */
    const Measurement &measurement() const { return measurement_; }
    /** Platí jen ve stavech Ok a SensorError; jinak kRssiUnknown. */
    std::int8_t rssiDbm() const { return rssiDbm_; }
    /** Platí jen ve stavu Offline; 0 = neznámo. */
    std::uint32_t lastSeenUnix() const { return lastSeenUnix_; }
    const History &history() const { return history_; }

private:
    std::array<char, kRoomNameSize> name_{};
    Status status_ = Status::Offline;
    Measurement measurement_{};
    std::int8_t rssiDbm_ = kRssiUnknown;
    std::uint32_t lastSeenUnix_ = 0;
    History history_{};
};

/**
 * Kategorie učebny tak, jak ji ukazuje dlaždice: stav uzlu, a když je měření
 * platné, pásmo CO2 (V POŘÁDKU / VYVĚTRAT / NAD LIMITEM).
 */
enum class Category : std::uint8_t {
    Offline,
    SensorError,
    Ok,
    Warn,
    Limit,
};

/** Kategorie podle aktuálních dat učebny (stejné prahy jako dlaždice). */
Category categoryOf(const Room &room);

/**
 * Kategorie s hysterezí vůči té, která je právě na displeji (@p shown).
 * Do horšího pásma přejde hned na prahu, do lepšího až kCo2HysteresisPpm pod
 * ním. Změna stavu uzlu (odpojeno, chyba čidla) se projeví vždy.
 * Slouží k rozhodnutí, jestli překreslit; kreslí se vždy categoryOf().
 */
Category categoryWithHysteresis(const Room &room, Category shown);

/** Všechno, co dashboard zobrazuje. */
struct DashboardData {
    std::array<Room, kRoomCount> rooms;     /**< Sloupce zleva doprava */
    Battery battery;
    ExchangeStats exchanges;
    Language language = Language::Cs;       /**< Jazyk textů na displeji */
    /**
     * Čas, ke kterému data platí (unixový čas, UTC). Podle něj se vypíše čas
     * v záhlaví a hodiny pod časovou osou grafu. 0 nebo cokoli pod
     * kMinValidUnixTime = hodiny nejsou synchronizované, osa je jen relativní.
     */
    std::uint32_t nowUnix = 0;
};

}  // namespace dash
