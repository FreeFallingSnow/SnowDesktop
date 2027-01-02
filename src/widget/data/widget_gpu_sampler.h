#pragma once
#include "system/thermal_reading.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace snowdesktop::widget_runtime
{
// Snapshots share only the last read time with the sampler, never driver state.
// A new topology gets new tokens, so a retained Lua value cannot select a
// different device after a hot plug or restart.
struct WidgetGpuTemperatureDemand
{
    using Clock = std::chrono::steady_clock;
    std::atomic<Clock::rep> lastRead{0};

    void Request() noexcept
    {
        lastRead.store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed);
    }
    bool Active(Clock::time_point now) const noexcept
    {
        const auto tick = lastRead.load(std::memory_order_relaxed);
        return tick && now - Clock::time_point{Clock::duration{tick}} < std::chrono::seconds(6);
    }
};

struct WidgetGpuEngineDataSnapshot
{
    std::uint32_t physical = 0, engine = 0;
    std::string type;
    double usagePercent = 0, rawTotal = 0;
    std::uint32_t samples = 0;
};
struct WidgetGpuAdapterDataSnapshot
{
    std::string id;
    std::string name;
    double usagePercent = 0.0;
    std::uint64_t dedicatedMemoryBytes = 0;
    std::uint64_t dedicatedUsedBytes = 0;
    std::uint64_t sharedMemoryBytes = 0;
    std::uint64_t sharedUsedBytes = 0;
    // Per-channel validity is opt-in through data.system.gpu.details.
    bool usageAvailable = false;
    bool dedicatedUsageAvailable = false;
    bool sharedUsageAvailable = false;
    std::uint64_t luid = 0;
    std::uint32_t vendor = 0, device = 0;
    std::vector<WidgetGpuEngineDataSnapshot> engines;
    // Proven logical-adapter aliases for selection migration, not PnP paths.
    std::vector<std::string> aliasIds;
    std::optional<double> temperatureCelsius;
    // Host-only selection key derived from a proven physical PnP identity.
    std::string persistentId;
    std::shared_ptr<WidgetGpuTemperatureDemand> temperatureDemand;
    TemperatureSource temperatureSource = TemperatureSource::Unknown;

    std::optional<double> ReadTemperature() const noexcept
    {
        if (temperatureDemand) temperatureDemand->Request();
        return temperatureCelsius;
    }
};
struct WidgetGpuDataSnapshot
{
    bool available = false;
    bool warmingUp = true;
    std::vector<WidgetGpuAdapterDataSnapshot> adapters;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
};
struct WidgetGpuTelemetryReading
{
    std::string id;
    std::optional<double> powerWatts;
    std::optional<double> frequencyMHz;
};
struct WidgetGpuTelemetryDataSnapshot
{
    std::vector<WidgetGpuTelemetryReading> adapters;
    std::int64_t timestampMs = 0;
};
class WidgetGpuMemoryAccumulator;
bool ApplyWidgetGpuMemory(std::vector<WidgetGpuAdapterDataSnapshot>& adapters,
    const WidgetGpuMemoryAccumulator& dedicated, const WidgetGpuMemoryAccumulator& shared);
struct WidgetGpuRawCounter
{
    std::wstring instance;
    std::uint32_t status = 0, multiCount = 0;
    std::int64_t first = 0, second = 0;
    std::uint64_t fileTime = 0;
};
struct WidgetGpuFormattedCounter
{
    std::wstring instance;
    std::uint32_t status = 0;
    double percent = 0;
    std::int64_t bytes = 0;
};
struct WidgetGpuCounterDiagnostic
{
    std::wstring path;
    std::uint32_t addStatus = 0, formattedStatus = 0, rawStatus = 0;
    std::vector<WidgetGpuFormattedCounter> formatted;
    std::vector<WidgetGpuRawCounter> raw;
};
struct WidgetGpuSamplingStatistics
{
    std::uint64_t samples = 0, queryCreations = 0, topologyRefreshes = 0, bufferGrowths = 0;
};
struct WidgetGpuDiagnosticSample
{
    WidgetGpuSamplingStatistics statistics;
    std::uint32_t collectStatus = 0, topologyStatus = 0;
    std::uint64_t fileTime = 0, elapsedUs = 0, intervalUs = 0;
    bool resumed = false;
    std::vector<WidgetGpuCounterDiagnostic> counters;
};
// Owned exclusively by the shared sampling worker. The optional diagnostic
// path uses the same collected interval; it does not start a second query.
class WidgetGpuSampler
{
public:
    WidgetGpuSampler();
    ~WidgetGpuSampler();
    WidgetGpuSampler(const WidgetGpuSampler&) = delete;
    WidgetGpuSampler& operator=(const WidgetGpuSampler&) = delete;
    WidgetGpuDataSnapshot Sample(bool resetBaseline = false, bool captureRaw = false,
        bool readTemperature = false);
    WidgetGpuTelemetryDataSnapshot SampleTelemetry();
    void ResetTelemetry();
    void Reset();
    bool Active() const noexcept;
    const std::optional<WidgetGpuDiagnosticSample>& Diagnostic() const;
    WidgetGpuSamplingStatistics Statistics() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
