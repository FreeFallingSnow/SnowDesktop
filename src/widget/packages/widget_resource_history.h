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

// Native readers anchor to the latest sample. Lua may instead use the read
// time and can request one real predecessor for clipping a line at the edge.
struct WidgetHistoryWindow
{
    std::int64_t asOfMs = 0;
    bool anchorLatest = true;
    bool includePrevious = false;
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
        const auto start = point.timestampMs - WindowMs;
        // Keep at most one sample before the window, never from a prior long outage.
        while (stream.size() > 1 && (stream[1].timestampMs < start ||
            stream.front().timestampMs < start - WindowMs || stream.size() > MaxPoints + 1))
            stream.pop_front();
    }
    std::vector<WidgetResourcePoint> Read(std::string_view topic, std::string_view identity = {},
        WidgetHistoryWindow window = {}) const
    {
        const auto found = streams_.find(Key(topic, identity));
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
        return {first, end};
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
