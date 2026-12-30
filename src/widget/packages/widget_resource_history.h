#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace snowdesktop::widget_runtime
{
struct WidgetResourcePoint
{
    std::int64_t timestampMs = 0;
    std::optional<double> primary, secondary;
    bool operator==(const WidgetResourcePoint&) const = default;
};

// The Lua read path and the authoring CLI resolve the same stream. Channel
// names include units and follow the order passed to Append by the provider.
struct WidgetResourceHistoryContract
{
    std::string_view topic;
    const char* value;
    const char* secondary = nullptr;
    bool requiresAdapterId = false;
    bool requiresIncludeDetails = false;
    const char* topicHistoryFeature = nullptr;
};

inline const WidgetResourceHistoryContract* FindResourceHistoryContract(std::string_view topic) noexcept
{
    static constexpr WidgetResourceHistoryContract streams[] = {
        {"system.cpu", "cpuUsagePercent"},
        {"system.cpu.telemetry", "packagePowerWatts", "temperatureCelsius"},
        {"system.memory", "physicalMemoryUsedPercent", nullptr, false, false, "data.system.memory.history"},
        {"system.gpu", "gpuUsagePercent", "dedicatedMemoryUsedPercent", true, true, "data.system.gpu.history"},
        {"system.gpu.telemetry", "powerWatts", "frequencyMHz", true},
        {"system.network.traffic", "aggregateDownloadBytesPerSecond", "aggregateUploadBytesPerSecond"},
        {"system.storage.io", "aggregateReadBytesPerSecond", "aggregateWriteBytesPerSecond"},
        {"system.storage.volumes", "aggregateUsedCapacityPercent"},
        {"system.power", "batteryPercent"},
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
    void Append(std::string_view topic, std::string_view identity, WidgetResourcePoint point)
    {
        if (point.timestampMs <= 0) return;
        for (auto* value : {&point.primary, &point.secondary})
            if (*value && (!std::isfinite(**value) || **value < 0)) value->reset();
        auto& stream = streams_[Key(topic, identity)];
        if (!stream.empty() && point.timestampMs < stream.back().timestampMs) stream.clear();
        if (!stream.empty() && point.timestampMs / BucketMs == stream.back().timestampMs / BucketMs) stream.back() = point;
        else stream.push_back(point);
        while (!stream.empty() && (stream.front().timestampMs < point.timestampMs - WindowMs || stream.size() > MaxPoints))
            stream.pop_front();
    }
    std::vector<WidgetResourcePoint> Read(std::string_view topic, std::string_view identity = {}) const
    {
        const auto found = streams_.find(Key(topic, identity));
        return found == streams_.end() ? std::vector<WidgetResourcePoint>{} :
            std::vector<WidgetResourcePoint>(found->second.begin(), found->second.end());
    }
    void Clear(std::string_view topic)
    {
        const auto prefix = Key(topic, {});
        std::erase_if(streams_, [&](const auto& item) { return item.first.starts_with(prefix); });
    }
    void Retain(std::string_view topic, const std::vector<std::string>& identities)
    {
        const auto prefix = Key(topic, {});
        std::erase_if(streams_, [&](const auto& item) {
            return item.first.starts_with(prefix) && std::find(identities.begin(), identities.end(),
                item.first.substr(prefix.size())) == identities.end();
        });
    }
    void Clear() { streams_.clear(); }
private:
    static std::string Key(std::string_view topic, std::string_view identity) { return std::string(topic) + '\n' + std::string(identity); }
    std::map<std::string, std::deque<WidgetResourcePoint>> streams_;
};
}
