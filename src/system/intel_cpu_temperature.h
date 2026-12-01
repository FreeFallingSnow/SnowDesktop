#pragma once

#include <memory>
#include <optional>

namespace snowdesktop
{
// The sample and close operations belong to the CPU telemetry worker.
class IntelCpuTemperature
{
public:
    IntelCpuTemperature();
    ~IntelCpuTemperature();
    std::optional<double> Sample();
    void Reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
