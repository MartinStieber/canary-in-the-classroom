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

}  // namespace dash
