#include "system_cpu_telemetry.h"

#include "intel_cpu_temperature.h"
#include "thermal_reader.h"

#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <vector>

namespace snowdesktop
{
namespace
{
using Clock = std::chrono::steady_clock;

bool ValidCounter(const PDH_FMT_COUNTERVALUE& value)
{
    return (value.CStatus == PDH_CSTATUS_VALID_DATA || value.CStatus == PDH_CSTATUS_NEW_DATA) &&
        std::isfinite(value.doubleValue) && value.doubleValue >= 0.0;
}

std::optional<double> Frequency(HCOUNTER counter)
{
    PDH_FMT_COUNTERVALUE value{};
    if (!counter || PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100,
            nullptr, &value) != ERROR_SUCCESS || !ValidCounter(value) || value.doubleValue <= 0.0)
        return std::nullopt;
    return value.doubleValue;
}

bool IsRaplPackage(std::wstring_view name)
{
    // PDH can return canonical counter instance names in lower case.
    constexpr std::wstring_view prefix = L"RAPL_Package", suffix = L"_PKG";
    if (name.size() <= prefix.size() + suffix.size() ||
        CompareStringOrdinal(name.data(), static_cast<int>(prefix.size()), prefix.data(),
            static_cast<int>(prefix.size()), TRUE) != CSTR_EQUAL ||
        CompareStringOrdinal(name.data() + name.size() - suffix.size(), static_cast<int>(suffix.size()),
            suffix.data(), static_cast<int>(suffix.size()), TRUE) != CSTR_EQUAL)
        return false;
    return name.substr(prefix.size(), name.size() - prefix.size() - suffix.size())
        .find_first_not_of(L"0123456789") == name.npos;
}

std::optional<double> PackagePower(HCOUNTER counter, std::vector<std::byte>& buffer)
{
    DWORD bytes = static_cast<DWORD>(buffer.size());
    DWORD count = 0;
    const auto read = [&]() {
        return PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100,
            &bytes, &count, buffer.empty() ? nullptr :
                reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data()));
    };
    if (!counter) return std::nullopt;
    auto status = read();
    if (status == PDH_MORE_DATA && bytes && bytes <= 1024 * 1024)
    {
        buffer.resize(bytes);
        status = read();
    }
    if (status != ERROR_SUCCESS) return std::nullopt;

    const auto* items = reinterpret_cast<const PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
    std::optional<double> total;
    for (DWORD index = 0; index < count; ++index)
    {
        const auto& item = items[index];
        if (!item.szName || !IsRaplPackage(item.szName)) continue;
        if (!ValidCounter(item.FmtValue)) return std::nullopt;
        // The Windows Power counter for an energy meter is in mW.
        total = total.value_or(0.0) + item.FmtValue.doubleValue / 1000.0;
    }
    return total;
}
}

struct SystemCpuTelemetrySampler::Impl
{
    ~Impl() { if (query) PdhCloseQuery(query); }

    SystemCpuTelemetry Sample()
    {
        const auto now = Clock::now();
        if (!fallback.RefreshAuthorization() && now < nextSample) return metrics;
        nextSample = now + std::chrono::seconds(2);
        metrics = {};
        if (!query && now >= nextQueryAttempt)
        {
            nextQueryAttempt = now + std::chrono::seconds(30);
            if (PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS)
            {
                PdhAddEnglishCounterW(query, L"\\Processor Information(_Total)\\Processor Frequency", 0, &frequency);
                PdhAddEnglishCounterW(query, L"\\Energy Meter(*)\\Power", 0, &power);
                if (!frequency && !power) CloseQuery();
            }
        }
        if (query)
        {
            if (PdhCollectQueryData(query) == ERROR_SUCCESS)
            {
                metrics.frequencyMHz = Frequency(frequency);
                metrics.packagePowerWatts = PackagePower(power, counterBuffer);
            }
            else
                CloseQuery();
        }
        metrics.temperatureCelsius = intelTemperature.Sample();
        if (metrics.temperatureCelsius)
            metrics.temperatureSource = TemperatureSource::IntelIpf;
        else if (const auto value = fallback.Cpu())
        {
            metrics.temperatureCelsius = value;
            metrics.temperatureSource = TemperatureSource::LibreHardwareMonitor;
        }
        return metrics;
    }

    void CloseQuery()
    {
        PdhCloseQuery(query);
        query = nullptr;
        frequency = nullptr;
        power = nullptr;
    }

    ThermalReader fallback;
    IntelCpuTemperature intelTemperature;
    HQUERY query = nullptr;
    HCOUNTER frequency = nullptr;
    HCOUNTER power = nullptr;
    std::vector<std::byte> counterBuffer;
    Clock::time_point nextSample{};
    Clock::time_point nextQueryAttempt{};
    SystemCpuTelemetry metrics;
};

SystemCpuTelemetrySampler::SystemCpuTelemetrySampler() = default;
SystemCpuTelemetrySampler::~SystemCpuTelemetrySampler() = default;

SystemCpuTelemetry SystemCpuTelemetrySampler::Sample()
{
    if (!impl_) impl_ = std::make_unique<Impl>();
    return impl_->Sample();
}

void SystemCpuTelemetrySampler::Reset()
{
    impl_.reset();
}
}
