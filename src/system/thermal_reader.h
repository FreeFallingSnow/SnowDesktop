#pragma once
#include "thermal_reading.h"
#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace snowdesktop
{
// One reader per sampler. No driver calls or waits on the sampling thread.
// The worker exits after 12 s without demand, including after a host crash.
class ThermalReader
{
    struct Slot
    {
        DWORD vendor, vendorCount;
        wchar_t name[64];
        LONG64 sample;
        BYTE reserved[16];
    };
    struct Page
    {
        LONG heartbeat;
        LONG gpuMask; // formerly reserved, zero means legacy all-GPU mode
        Slot slots[32];
    };
    static_assert(sizeof(Slot) == 160 && offsetof(Slot, sample) == 136);
    static_assert(offsetof(Page, slots) == 8);
    // One failed adapter must neither keep a useless worker alive nor evict a
    // healthy peer. Time out even if the library never matched a sensor slot.
    struct Probe
    {
        ULONGLONG deadline = 0, retryAt = 0;

        bool Expired(ULONGLONG now)
        {
            if (!deadline) deadline = now + 12000;
            if (now < deadline) return false;
            deadline = 0;
            retryAt = now + (retryAt ? 1800000 : 300000);
            return true;
        }
    };
    std::array<Probe, 32> probes_{};
    HANDLE mapping_ = nullptr, process_ = nullptr;
    Page* page_ = nullptr;
    ULONGLONG retry_ = 0;
    inline static std::atomic<unsigned> authorizationRevision_{0};
    unsigned revision_ = authorizationRevision_.load();

    template<class Initialize>
    bool Ensure(bool cpu, Initialize initialize)
    {
        const auto now = GetTickCount64();
        if (process_ && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT)
        {
            InterlockedExchange(&page_->heartbeat, static_cast<LONG>(now));
            return true;
        }
        Disconnect();
        if (now < retry_) return false;
        retry_ = now + 30000;
        GUID id{};
        wchar_t token[40]{};
        if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, token, 40)) return false;
        std::wstring path(32768, L'\0');
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size()) return false;
        path.resize(length);
        path.resize(path.find_last_of(L'\\') + 1);
        path += L"thermal\\SnowDesktop.Thermal.exe";
        const auto name = std::wstring(L"Local\\SnowThermal-") + token;
        mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Page), name.c_str());
        if (!mapping_ || GetLastError() == ERROR_ALREADY_EXISTS) return false;
        page_ = static_cast<Page*>(MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Page)));
        if (!page_) return false;
        initialize(*page_);
        InterlockedExchange(&page_->heartbeat, static_cast<LONG>(now));
        auto command = L"\"" + path + L"\" " + token + (cpu ? L" cpu" : L" gpu");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child)) return false;
        CloseHandle(child.hThread);
        process_ = child.hProcess;
        return true;
    }

    std::optional<double> Read(size_t index) const
    {
        const auto sample = static_cast<ULONGLONG>(InterlockedCompareExchange64(&page_->slots[index].sample, 0, 0));
        const DWORD tenths = static_cast<DWORD>(sample);
        if (!tenths || tenths > 1500 || static_cast<DWORD>(GetTickCount64()) - static_cast<DWORD>(sample >> 32) > 6000)
            return std::nullopt;
        return tenths / 10.0;
    }

public:
    ThermalReader() = default;
    ThermalReader(const ThermalReader&) = delete;
    ThermalReader& operator=(const ThermalReader&) = delete;
    ~ThermalReader() { Reset(); }
    // Settings only signals the change. Each sampler owns its mapping and
    // process handles and retires them on its own thread before using caches.
    static void AuthorizationChanged() { ++authorizationRevision_; }
    bool RefreshAuthorization()
    {
        const auto revision = authorizationRevision_.load();
        if (revision == revision_) return false;
        revision_ = revision;
        Reset();
        return true;
    }
private:
    void Disconnect()
    {
        if (page_)
        {
            InterlockedExchange(&page_->heartbeat, static_cast<LONG>(GetTickCount64() - 12000));
            UnmapViewOfFile(page_);
        }
        if (mapping_) CloseHandle(mapping_);
        if (process_) CloseHandle(process_);
        page_ = nullptr;
        mapping_ = process_ = nullptr;
    }
public:
    void Reset()
    {
        Disconnect();
        retry_ = 0;
        probes_ = {};
    }
    std::optional<double> Cpu()
    {
        return Ensure(true, [](Page&) {}) ? Read(0) : std::nullopt;
    }
    template<class Adapter>
    void FillMissing(std::vector<Adapter>& adapters, DWORD missing)
    {
        const auto now = GetTickCount64();
        const auto count = (std::min)(adapters.size(), probes_.size());
        DWORD mask = 0;
        for (size_t i = 0; i < count; ++i)
        {
            const DWORD bit = DWORD{1} << i;
            auto& probe = probes_[i];
            if (!(missing & bit))
            {
                probe.deadline = 0;
                if (adapters[i].temperatureCelsius) probe = {};
            }
            else if (now >= probe.retryAt) mask |= bit;
        }
        const bool running = mask && Ensure(false, [&](Page& page) {
            page.gpuMask = static_cast<LONG>(mask);
            for (size_t i = 0; i < count; ++i)
            {
                auto& slot = page.slots[i];
                const auto& gpu = adapters[i];
                slot.vendor = gpu.vendor;
                slot.vendorCount = static_cast<DWORD>(std::count_if(adapters.begin(), adapters.end(),
                    [&](const auto& a) { return a.vendor == gpu.vendor; }));
                MultiByteToWideChar(CP_UTF8, 0, gpu.name.c_str(), -1, slot.name, 64);
            }
        });
        const DWORD previous = running ? static_cast<DWORD>(page_->gpuMask) : 0;
        for (size_t i = 0; i < count && mask; ++i)
        {
            const DWORD bit = DWORD{1} << i;
            if (!(mask & bit)) continue;
            if (running)
            {
                // Do not reuse a sample from a previous demand period.
                if (!(previous & bit)) InterlockedExchange64(&page_->slots[i].sample, 0);
                if (const auto value = Read(i))
                {
                    adapters[i].temperatureCelsius = value;
                    adapters[i].temperatureSource = TemperatureSource::LibreHardwareMonitor;
                    probes_[i] = {};
                    continue;
                }
            }
            if (probes_[i].Expired(now)) mask &= ~bit;
        }
        if (running && mask != 0 && mask != previous)
            InterlockedExchange(&page_->gpuMask, static_cast<LONG>(mask));
        if (!mask && (process_ || mapping_))
        {
            Disconnect();
            retry_ = 0;
        }
    }
};
}
