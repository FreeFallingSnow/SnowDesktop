#pragma once
#include <cstdint>
#include <string>

namespace snowdesktop
{
enum class ThermalReading : std::uint32_t { Unknown, Checking, Available, Incomplete, DriverMissing, SomeAvailable };
// The source follows the successful sample. Authorization alone never proves
// that a helper or a particular low-level driver supplied a temperature.
enum class TemperatureSource : std::uint8_t { Unknown, IntelIpf, WindowsGraphics, LibreHardwareMonitor };

struct ThermalProbeResult
{
    ThermalReading state = ThermalReading::Unknown;
    std::string cpuName, gpuName;
    TemperatureSource cpuSource = TemperatureSource::Unknown;
    TemperatureSource gpuSource = TemperatureSource::Unknown;
};
}
