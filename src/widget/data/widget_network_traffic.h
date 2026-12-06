#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace snowdesktop::widget_runtime
{
struct WidgetNetworkInterfaceCounters
{
    std::uint64_t luid = 0;
    std::uint64_t received = 0;
    std::uint64_t sent = 0;
    std::string name;
};

struct WidgetNetworkInterfaceTraffic
{
    std::uint64_t luid = 0;
    std::string name;
    std::optional<std::uint64_t> downloadBytesPerSecond;
    std::optional<std::uint64_t> uploadBytesPerSecond;
};

struct WidgetNetworkTrafficSample
{
    bool connected = false;
    bool warmingUp = true;
    std::uint64_t receivedBytes = 0;
    std::uint64_t sentBytes = 0;
    std::uint64_t downloadBytesPerSecond = 0;
    std::uint64_t uploadBytesPerSecond = 0;
    std::uint64_t observedReceivedBytes = 0;
    std::uint64_t observedSentBytes = 0;
    std::vector<WidgetNetworkInterfaceTraffic> interfaces;
};

class WidgetNetworkTrafficSampler
{
public:
    using Clock = std::chrono::steady_clock;

    WidgetNetworkTrafficSample Sample(
        std::span<const WidgetNetworkInterfaceCounters> interfaces,
        Clock::time_point now)
    {
        WidgetNetworkTrafficSample result;
        result.connected = !interfaces.empty();
        const double seconds = previousTime_
            ? std::chrono::duration<double>(now - *previousTime_).count() : 0.0;
        std::uint64_t receivedDelta = 0, sentDelta = 0;
        bool measured = false;
        std::unordered_map<std::uint64_t, WidgetNetworkInterfaceCounters> next;
        for (const auto& current : interfaces)
        {
            // Membership changes must never enter the byte delta. New and
            // reset interfaces establish their own baseline for the next tick.
            if (!next.emplace(current.luid, current).second) continue;
            result.receivedBytes += current.received;
            result.sentBytes += current.sent;
            auto& item = result.interfaces.emplace_back();
            item.luid = current.luid;
            item.name = current.name;
            const auto previous = previous_.find(current.luid);
            if (seconds <= 0.0 || previous == previous_.end()) continue;
            if (current.received < previous->second.received ||
                current.sent < previous->second.sent)
                continue;
            measured = true;
            const auto down = current.received - previous->second.received;
            const auto up = current.sent - previous->second.sent;
            receivedDelta += down;
            sentDelta += up;
            item.downloadBytesPerSecond = static_cast<std::uint64_t>(down / seconds);
            item.uploadBytesPerSecond = static_cast<std::uint64_t>(up / seconds);
        }
        observedReceived_ += receivedDelta;
        observedSent_ += sentDelta;
        result.observedReceivedBytes = observedReceived_;
        result.observedSentBytes = observedSent_;
        if (measured)
        {
            result.downloadBytesPerSecond =
                static_cast<std::uint64_t>(receivedDelta / seconds);
            result.uploadBytesPerSecond =
                static_cast<std::uint64_t>(sentDelta / seconds);
        }
        result.warmingUp = result.connected && !measured;
        previous_ = std::move(next);
        previousTime_ = now;
        return result;
    }

    void Reset()
    {
        previous_.clear();
        previousTime_.reset();
    }

private:
    std::unordered_map<std::uint64_t, WidgetNetworkInterfaceCounters> previous_;
    std::optional<Clock::time_point> previousTime_;
    std::uint64_t observedReceived_ = 0;
    std::uint64_t observedSent_ = 0;
};
}
