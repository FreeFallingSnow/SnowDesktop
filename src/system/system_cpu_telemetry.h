#pragma once

#include <memory>
#include <optional>

namespace snowdesktop
{
struct SystemCpuTelemetry
{
    std::optional<double> temperatureCelsius;
    std::optional<double> frequencyMHz;
    std::optional<double> packagePowerWatts;
};

class SystemCpuTelemetrySampler
{
public:
    SystemCpuTelemetrySampler();
    ~SystemCpuTelemetrySampler();
    SystemCpuTelemetry Sample();
    void Reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
