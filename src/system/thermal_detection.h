#pragma once

#include "thermal_authorization.h"
#include "thermal_reader.h"
#include "system/status_bar/status_bar_presentation.h"
#include "widget/data/widget_system_data_provider.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <memory>
#include <string>
#include <thread>

namespace snowdesktop
{
// A settings visit borrows the regular telemetry schedules, including the
// single Intel IPF session. No permanent demand survives a closed settings UI.
class ThermalDetection
{
    using Provider = widget_runtime::WidgetSystemDataProvider;
    std::atomic<ThermalReading> result_{ThermalReading::Unknown};
    std::jthread worker_;

    static bool MissingPawnIo()
    {
        wchar_t vendor[64]{};
        DWORD bytes = sizeof(vendor);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                L"VendorIdentifier", RRF_RT_REG_SZ, nullptr, vendor, &bytes) != ERROR_SUCCESS ||
            (wcscmp(vendor, L"AuthenticAMD") != 0 && wcscmp(vendor, L"GenuineIntel") != 0))
            return false;
        const auto missing = [](const wchar_t* path, REGSAM view) {
            HKEY key{};
            const auto error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_QUERY_VALUE | view, &key);
            if (key) RegCloseKey(key);
            return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
        };
        constexpr auto uninstall = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PawnIO";
        return missing(L"SYSTEM\\CurrentControlSet\\Services\\PawnIO", 0) &&
            missing(uninstall, KEY_WOW64_64KEY) && missing(uninstall, KEY_WOW64_32KEY);
    }

    static ThermalReading Read(const Provider& provider, const StatusBarSettings& preference, bool settled,
        std::int64_t after)
    {
        using namespace std::chrono;
        const auto cpu = provider.CpuTelemetry();
        const auto gpu = provider.Gpu(true);
        const auto now = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        const auto fresh = [now, after](auto stamp) { return stamp > after && stamp <= now && now - stamp <= 4000; };
        const auto* selected = gpu && fresh(gpu->timestampMs)
            ? StatusBarPreferredGpu(gpu->adapters, preference) : nullptr;
        const bool hasCpu = cpu && fresh(cpu->timestampMs);
        const bool hasGpu = selected && !gpu->warmingUp &&
            (selected->vendor == 0x1002 || selected->vendor == 0x10de || selected->vendor == 0x8086);
        const bool cpuOk = hasCpu && cpu->metrics.temperatureCelsius.has_value();
        const bool gpuOk = selected && selected->ReadTemperature().has_value() && hasGpu;
        if (cpuOk && gpuOk) return ThermalReading::Available;
        if (!settled) return ThermalReading::Checking;
        if (hasCpu && !cpuOk && MissingPawnIo()) return ThermalReading::DriverMissing;
        if ((hasCpu && !cpuOk) || (hasGpu && !gpuOk)) return ThermalReading::Incomplete;
        // The other sampler may be warming up or have no supported sensor.
        // A valid reading alone does not establish whether elevation would help.
        if (cpuOk || gpuOk) return ThermalReading::SomeAvailable;
        return ThermalReading::Unknown;
    }

public:
    std::uint32_t Query(const std::shared_ptr<Provider>& provider, const std::string& gpuId,
        bool start, bool authorizationChanged)
    {
        if (authorizationChanged)
        {
            // A settings visit may still be probing the previous authorization.
            worker_ = std::jthread{};
            result_ = ThermalReading::Unknown;
            ThermalReader::AuthorizationChanged();
        }
        if (start && provider && result_.load() != ThermalReading::Checking)
        {
            result_ = ThermalReading::Checking;
            worker_ = std::jthread([this, provider, gpuId, authorizationChanged](std::stop_token stop) {
                using namespace std::chrono_literals;
                constexpr auto consumer = "settings.thermal";
                ThermalReading sample = ThermalReading::Unknown;
                try
                {
                    StatusBarSettings preference;
                    preference.gpu = true;
                    preference.gpuAdapterId = gpuId;
                    const auto after = authorizationChanged ? std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count() : 0;
                    provider->StartTopic(consumer, "system.cpu.telemetry", 1000ms);
                    provider->StartTopic(consumer, "system.gpu", 1000ms);
                    // Allow a second CPU (2 s) and GPU (3 s) read after the
                    // fallback worker has started. Missing data is not zero.
                    const auto deadline = std::chrono::steady_clock::now() + (authorizationChanged ? 6500ms : 4500ms);
                    std::condition_variable_any wake;
                    std::mutex mutex;
                    std::unique_lock lock(mutex);
                    while (!stop.stop_requested())
                    {
                        sample = Read(*provider, preference, std::chrono::steady_clock::now() >= deadline, after);
                        if (sample != ThermalReading::Checking) break;
                        wake.wait_for(lock, stop, 500ms, [] { return false; });
                    }
                }
                catch (...) { sample = ThermalReading::Unknown; }
                provider->RemoveConsumer(consumer);
                result_ = sample;
            });
        }
        return static_cast<std::uint32_t>(result_.load());
    }
};
}
