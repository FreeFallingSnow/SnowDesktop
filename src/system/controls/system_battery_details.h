#pragma once

#include <cstdint>
#include <optional>

namespace snowdesktop::system_control
{
struct SystemBatteryDetails
{
    std::optional<double> powerWatts;
    std::optional<double> voltageVolts;
    std::optional<double> currentAmps;
    std::optional<double> temperatureCelsius;
    std::optional<std::uint64_t> remainingMilliwattHours;
    std::optional<std::uint64_t> fullMilliwattHours;
    std::optional<std::uint64_t> designMilliwattHours;
    std::optional<std::uint32_t> cycleCount;
};

// Per-pack details are shown when Windows exposes a single system battery.
SystemBatteryDetails ReadSystemBatteryDetails();
}
