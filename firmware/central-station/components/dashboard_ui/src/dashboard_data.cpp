#include "dashboard_data.hpp"

#include <algorithm>
#include <cstdio>

namespace dash {

void Room::setName(const char *name)
{
    std::snprintf(name_.data(), name_.size(), "%s", name ? name : "");
}

void Room::setMeasurement(const Measurement &measurement, std::int8_t rssiDbm)
{
    measurement_ = measurement;
    rssiDbm_ = rssiDbm;
    lastSeenUnix_ = 0;
    status_ = Status::Ok;
}

void Room::setSensorError(std::int8_t rssiDbm)
{
    measurement_ = {};
    rssiDbm_ = rssiDbm;
    lastSeenUnix_ = 0;
    status_ = Status::SensorError;
}

void Room::setOffline(std::uint32_t lastSeenUnix)
{
    measurement_ = {};
    rssiDbm_ = kRssiUnknown;
    lastSeenUnix_ = lastSeenUnix >= kMinValidUnixTime ? lastSeenUnix : 0;
    status_ = Status::Offline;
}

void Room::setHistory(const std::uint16_t *co2Ppm, std::size_t count)
{
    history_.fill(0);
    if (!co2Ppm) return;

    /* delší pole: zajímá nás jen nejnovější konec; kratší: zarovnat doprava */
    const std::size_t used = std::min(count, history_.size());
    std::copy_n(co2Ppm + (count - used), used, history_.end() - used);
}

Category categoryOf(const Room &room)
{
    switch (room.status()) {
    case Room::Status::Offline:     return Category::Offline;
    case Room::Status::SensorError: return Category::SensorError;
    case Room::Status::Ok:          break;
    }
    const int co2 = room.measurement().co2Ppm;
    if (co2 >= kCo2LimitPpm) return Category::Limit;
    if (co2 >= kCo2WarnPpm) return Category::Warn;
    return Category::Ok;
}

Category categoryWithHysteresis(const Room &room, Category shown)
{
    const Category now = categoryOf(room);
    if (room.status() != Room::Status::Ok) return now;

    /* zhoršení (i ze stavu bez dat) platí hned */
    const bool shownBand = shown == Category::Ok || shown == Category::Warn || shown == Category::Limit;
    if (!shownBand || now >= shown) return now;

    /* zlepšení: až když je hodnota pod prahem zobrazeného pásma o hysterezi */
    const int co2 = room.measurement().co2Ppm;
    const int threshold = shown == Category::Limit ? kCo2LimitPpm : kCo2WarnPpm;
    if (co2 >= threshold - kCo2HysteresisPpm) return shown;
    return now;
}

}  // namespace dash
