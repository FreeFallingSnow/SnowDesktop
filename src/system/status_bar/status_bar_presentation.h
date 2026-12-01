#pragma once
#include "status_bar_settings_types.h"
#include "ui/render/native_tooltip_state.h"
#include "widget/data/widget_gpu_sampler.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace snowdesktop
{
inline std::wstring StatusBarHardwareQuantity(std::optional<double> value, const wchar_t* unit, int precision)
{
    if (!value || !std::isfinite(*value)) return L"—";
    wchar_t text[48]{};
    swprintf_s(text, L"%.*f %ls", precision, *value, unit);
    return text;
}

inline const widget_runtime::WidgetGpuAdapterDataSnapshot* StatusBarPrimaryGpu(
    std::span<const widget_runtime::WidgetGpuAdapterDataSnapshot> adapters)
{
    const auto found = std::max_element(adapters.begin(), adapters.end(), [](const auto& left, const auto& right) {
        return left.dedicatedMemoryBytes < right.dedicatedMemoryBytes;
    });
    return found == adapters.end() ? nullptr : &*found;
}

inline std::string_view StatusBarGpuPreferenceKey(const widget_runtime::WidgetGpuAdapterDataSnapshot& adapter)
{
    return adapter.persistentId.empty() ? adapter.id : adapter.persistentId;
}

inline const widget_runtime::WidgetGpuAdapterDataSnapshot* StatusBarPreferredGpu(
    std::span<const widget_runtime::WidgetGpuAdapterDataSnapshot> adapters, const StatusBarSettings& settings)
{
    if (!settings.gpuAdapterId.empty())
    {
        const auto selected = std::find_if(adapters.begin(), adapters.end(), [&](const auto& adapter) {
            return adapter.id == settings.gpuAdapterId || StatusBarGpuPreferenceKey(adapter) == settings.gpuAdapterId;
        });
        if (selected != adapters.end()) return &*selected;
    }
    if (!settings.gpuAdapterId.empty() || settings.ShowsGpuDetails()) return StatusBarPrimaryGpu(adapters);
    return nullptr;
}

inline std::wstring StatusBarClockText(const SYSTEMTIME& localTime, bool showSeconds,
    const wchar_t* locale = LOCALE_NAME_USER_DEFAULT)
{
    wchar_t time[64]{}, date[96]{};
    GetTimeFormatEx(locale, showSeconds ? 0 : TIME_NOSECONDS, &localTime, nullptr, time, 64);
    GetDateFormatEx(locale, DATE_SHORTDATE, &localTime, nullptr, date, 96, nullptr);
    return std::wstring(date) + L"   " + time;
}

// Icon slots keep their width independently of the current label or sample.
inline float StatusBarFixedWidth(std::string_view key)
{
    if (key == "controlCenter") return 84.f;
    if (key == "inputMethod" || key == "inputMethodLayout") return 28.f;
    return 0.f;
}
inline std::wstring StatusBarRate(std::uint64_t bytes)
{
    constexpr const wchar_t* units[]{L"B/s", L"KiB/s", L"MiB/s", L"GiB/s", L"TiB/s"};
    double value = static_cast<double>(bytes);
    unsigned unit = 0;
    while (value >= 1024 && unit < 4) { value /= 1024; ++unit; }
    const auto tenths = static_cast<unsigned long long>(std::llround(std::min(value, 999.9) * 10));
    return std::to_wstring(tenths / 10) + L"." + std::to_wstring(tenths % 10) + L" " + units[unit];
}
// Accumulate high-resolution wheel deltas and rapid steps against the pending
// target, not against a stale asynchronous device sample.
struct StatusBarVolumeWheel
{
    int remainder = 0;
    std::optional<double> pending;
    std::uint64_t task = 0;
    std::string endpoint;
    std::optional<double> Move(int delta, double sampled)
    {
        remainder += delta;
        const int steps = remainder / 120;
        remainder %= 120;
        if (!steps || !std::isfinite(sampled)) return {};
        pending = std::clamp(pending.value_or(sampled) + steps * .02, 0., 1.);
        return pending;
    }
    void Started(std::uint64_t id, std::string device)
    {
        task = id; endpoint = std::move(device);
        if (!id) Reset();
    }
    bool Complete(std::uint64_t id)
    {
        if (!task || id != task) return false;
        Reset(); return true;
    }
    void Reset() { remainder = 0; pending.reset(); task = 0; endpoint.clear(); }
};
using StatusBarTooltipState = NativeTooltipState;
}
