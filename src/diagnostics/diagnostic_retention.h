#pragma once

#include <atomic>
#include <cstdint>

namespace snowdesktop::diagnostics
{
// The exception filter must not acquire settings locks or reload JSON.
struct Retention
{
    static constexpr int MaxCount = 1000;
    static constexpr int MaxMiB = 16384;
    static constexpr int MaxDays = 3650;
    static constexpr int MaxLogMiB = 128;

    std::uint16_t dumpCount = 5;
    std::uint16_t dumpMiB = 128;
    std::uint16_t dumpDays = 0;
    std::uint8_t logMiB = 1;
    bool automatic = true;

    constexpr bool Valid() const noexcept
    {
        return dumpCount >= 1 && dumpCount <= MaxCount && dumpMiB >= 1 && dumpMiB <= MaxMiB &&
            dumpDays <= MaxDays && logMiB >= 1 && logMiB <= MaxLogMiB;
    }
    bool operator==(const Retention&) const = default;
};

static_assert(std::atomic<Retention>::is_always_lock_free);
inline std::atomic<Retention> activeRetention{Retention{}};
}
