#pragma once
#include <algorithm>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace snowdesktop::widget_runtime
{
struct WidgetResourcePoint
{
    std::int64_t timestampMs = 0;
    std::optional<double> primary, secondary;
    bool operator==(const WidgetResourcePoint&) const = default;
};

// Each stream stores at most two co-sampled channels. Selecting a named metric
// projects one channel to value without duplicating the default history.
enum class HistorySeries { Default, Thermal, Electrical, Capacity, Bytes, Commit, Clock, Busy };
struct WidgetHistoryMetric
{
    const char* name;
    HistorySeries series = HistorySeries::Default;
    bool secondary = false;
    bool deviceOnly = false;
};

struct WidgetHistoryQuery
{
    std::string_view deviceKey;
    std::string_view deviceId;
    std::string_view metric;
};

// Native readers anchor to the latest sample. Lua may instead use the read
// time and can request one real predecessor for clipping a line at the edge.
struct WidgetHistoryWindow
{
    std::int64_t asOfMs = 0;
    bool anchorLatest = true;
    bool includePrevious = false;
    const WidgetHistoryMetric* metric = nullptr;
};

// The Lua read path and the authoring CLI resolve the same stream. Channel
// names include units and follow the order passed to Append by the provider.
struct WidgetResourceHistoryContract
{
    std::string_view topic;
    const char* value;
    const char* secondary;
    std::span<const WidgetHistoryMetric> metrics;
    const char* deviceKey = nullptr;
    bool requiresAdapterId = false;
    bool requiresIncludeDetails = false;
    const char* topicHistoryFeature = nullptr;
};

inline const WidgetResourceHistoryContract* FindResourceHistoryContract(std::string_view topic) noexcept
{
    using S = HistorySeries;
    static constexpr WidgetHistoryMetric cpu[] = {{"usagePercent"}};
    static constexpr WidgetHistoryMetric cpuInfo[] = {
        {"packagePowerWatts"}, {"temperatureCelsius", S::Default, true}, {"frequencyMHz", S::Clock}};
    static constexpr WidgetHistoryMetric memory[] = {
        {"usagePercent"}, {"usedBytes", S::Bytes}, {"freeBytes", S::Bytes, true},
        {"commitUsedBytes", S::Commit}, {"commitAvailableBytes", S::Commit, true}};
    static constexpr WidgetHistoryMetric gpu[] = {
        {"usagePercent"}, {"dedicatedMemoryUsedPercent", S::Default, true},
        {"temperatureCelsius", S::Thermal}, {"dedicatedUsedBytes", S::Bytes}, {"sharedUsedBytes", S::Bytes, true}};
    static constexpr WidgetHistoryMetric gpuInfo[] = {{"powerWatts"}, {"frequencyMHz", S::Default, true}};
    static constexpr WidgetHistoryMetric traffic[] = {{"downloadBytesPerSecond"}, {"uploadBytesPerSecond", S::Default, true}};
    static constexpr WidgetHistoryMetric io[] = {
        {"readBytesPerSecond"}, {"writeBytesPerSecond", S::Default, true},
        {"busyPercent", S::Busy}, {"temperatureCelsius", S::Thermal, false, true}};
    static constexpr WidgetHistoryMetric volumes[] = {
        {"usedCapacityPercent"}, {"freeBytes", S::Bytes, false, true}, {"capacityBytes", S::Bytes, true, true}};
    static constexpr WidgetHistoryMetric power[] = {
        {"batteryPercent"}, {"temperatureCelsius", S::Thermal},
        {"powerWatts", S::Electrical}, {"currentAmps", S::Electrical, true},
        {"voltageVolts", S::Capacity}, {"remainingMilliwattHours", S::Capacity, true}};
    static constexpr WidgetResourceHistoryContract streams[] = {
        {"system.cpu", "cpuUsagePercent", nullptr, cpu},
        {"system.cpu.telemetry", "packagePowerWatts", "temperatureCelsius", cpuInfo},
        {"system.memory", "physicalMemoryUsedPercent", nullptr, memory, nullptr, false, false, "data.system.memory.history"},
        {"system.gpu", "gpuUsagePercent", "dedicatedMemoryUsedPercent", gpu, "adapterId", true, true, "data.system.gpu.history"},
        {"system.gpu.telemetry", "powerWatts", "frequencyMHz", gpuInfo, "adapterId", true},
        {"system.network.traffic", "aggregateDownloadBytesPerSecond", "aggregateUploadBytesPerSecond", traffic, "interfaceId"},
        {"system.storage.io", "aggregateReadBytesPerSecond", "aggregateWriteBytesPerSecond", io, "diskId"},
        {"system.storage.volumes", "aggregateUsedCapacityPercent", nullptr, volumes, "volumeId"},
        {"system.power", "batteryPercent", nullptr, power},
    };
    for (const auto& stream : streams)
        if (stream.topic == topic) return &stream;
    return nullptr;
}

// Host-internal history, fed by the existing shared sampling worker.
class WidgetResourceHistory
{
public:
    static constexpr std::int64_t WindowMs = 60000;
    static constexpr std::int64_t BucketMs = 1000;
    static constexpr std::size_t MaxPoints = WindowMs / BucketMs + 1;
    void Append(std::string_view topic, std::string_view identity, WidgetResourcePoint point,
        HistorySeries series = HistorySeries::Default)
    {
        if (point.timestampMs <= 0) return;
        const bool signedValues = series == HistorySeries::Thermal || series == HistorySeries::Electrical;
        const auto sanitize = [](auto& value, bool allowNegative) {
            if (value && (!std::isfinite(*value) || (!allowNegative && *value < 0))) value.reset();
        };
        sanitize(point.primary, signedValues);
        sanitize(point.secondary, signedValues || (topic == "system.cpu.telemetry" && series == HistorySeries::Default));
        Key key{std::string(topic), std::string(identity), series};
        // Never allocate extra curves for unsupported or idle sensors.
        const auto found = streams_.find(key);
        if (found == streams_.end() && series != HistorySeries::Default && !point.primary && !point.secondary)
            return;
        auto& stream = found == streams_.end() ? streams_[std::move(key)] : found->second;
        if (!stream.empty() && point.timestampMs < stream.back().timestampMs) stream.clear();
        if (!stream.empty() && point.timestampMs / BucketMs == stream.back().timestampMs / BucketMs) stream.back() = point;
        else stream.push_back(point);
        const auto start = point.timestampMs - WindowMs;
        // Keep at most one sample before the window, never from a prior long outage.
        auto first = stream.begin();
        while (first + 1 != stream.end() && (first[1].timestampMs < start ||
            first->timestampMs < start - WindowMs || stream.end() - first > static_cast<std::ptrdiff_t>(MaxPoints + 1)))
            ++first;
        stream.erase(stream.begin(), first);
    }
    std::vector<WidgetResourcePoint> Read(std::string_view topic, std::string_view identity = {},
        WidgetHistoryWindow window = {}) const
    {
        const auto found = streams_.find({std::string(topic), std::string(identity),
            window.metric ? window.metric->series : HistorySeries::Default});
        if (found == streams_.end()) return {};
        const auto& stream = found->second;
        auto end = stream.end();
        if (window.asOfMs > 0)
            while (end != stream.begin() && (end - 1)->timestampMs > window.asOfMs) --end;
        if (end == stream.begin()) return {};
        const auto latest = (end - 1)->timestampMs;
        if (latest < window.asOfMs - WindowMs) return {};
        const auto finish = window.anchorLatest || !window.asOfMs ? latest : window.asOfMs;
        auto first = stream.begin();
        while (first != end && first->timestampMs < finish - WindowMs) ++first;
        if (window.includePrevious && first != stream.begin() && first != end) --first;
        std::vector<WidgetResourcePoint> result(first, end);
        if (window.metric)
        {
            for (auto& point : result)
            {
                if (window.metric->secondary) point.primary = point.secondary;
                point.secondary.reset();
            }
        }
        return result;
    }
    void Clear(std::string_view topic)
    {
        std::erase_if(streams_, [&](const auto& item) { return item.first.topic == topic; });
    }
    void Retain(std::string_view topic, const std::vector<std::string>& identities)
    {
        std::erase_if(streams_, [&](const auto& item) {
            return item.first.topic == topic && !item.first.identity.empty() &&
                std::find(identities.begin(), identities.end(), item.first.identity) == identities.end();
        });
    }
    void Clear() { streams_.clear(); }
private:
    struct Key
    {
        std::string topic, identity;
        HistorySeries series;
        auto operator<=>(const Key&) const = default;
    };
    std::map<Key, std::vector<WidgetResourcePoint>> streams_;
};
}
