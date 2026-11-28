#pragma once

#include <cstdint>

/**
 * Hodiny panelu.
 *
 * Panel nemá vlastní zdroj času. Systémový čas (time(), gettimeofday()) drží
 * ESP-IDF v RTC a ten běží i v deep sleepu a přežije softwarový reset. Ztratí
 * se jen při úplném odpojení napájení (power-on reset), pak ukazuje rok 1970.
 *
 * Čas se nastavuje ze `server_unix` z odpovědi cloudu (CloudUploader to dělá
 * sám po úspěšném nahrání). Mezi nahráními čas jen běží dál v RTC.
 *
 * Čas je platný, když je aspoň kMinValidUnix (1. 1. 2024). Před první
 * synchronizací po zapnutí tedy platný není.
 */
namespace panel_clock
{

/** Unixové časy pod touto hodnotou (1. 1. 2024) se berou jako neplatné. */
inline constexpr uint32_t kMinValidUnix = 1704067200;

/** Unixové časy nad touto hodnotou (1. 1. 2100) se berou jako neplatné. */
inline constexpr uint32_t kMaxValidUnix = 4102444800u;

/** Délka slotu historie uzlu [s] (10 min). */
inline constexpr uint32_t kSlotSeconds = 600;

/** true, pokud je unixový čas v rozumném rozsahu. */
inline constexpr bool isValidUnix(uint32_t unix)
{
    return unix >= kMinValidUnix && unix < kMaxValidUnix;
}

/** true, pokud jsou hodiny synchronizované (systémový čas je platný). */
bool isValid();

/** Aktuální unixový čas (UTC), nebo 0, když hodiny nejsou synchronizované. */
uint32_t now();

/**
 * Nastaví systémový čas. Neplatný čas (isValidUnix) odmítne a vrátí false.
 * Zaloguje, o kolik se hodiny posunuly (drift RTC od minulé synchronizace).
 */
bool set(uint32_t unix);

/**
 * Kdy proběhla poslední synchronizace (unixový čas), 0 = od zapnutí ještě ne.
 * Drží se v RTC paměti: přežije deep sleep, ne reset.
 */
uint32_t lastSyncUnix();

/** Zaokrouhlí čas dolů na celý slot (…:00, …:10, …:20 …). */
inline constexpr uint32_t floorToSlot(uint32_t unix)
{
    return unix - unix % kSlotSeconds;
}

} // namespace panel_clock
