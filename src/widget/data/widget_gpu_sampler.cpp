#include "widget_gpu_sampler.h"
#include "system/thermal_reader.h"
#include "widget_gpu_usage.h"
#include "widget_gpu_counter_buffer.h"
#include "widget_gpu_identity.h"
#include "diagnostics/performance_trace.h"
#include "diagnostics/performance_trace_control.h"
#include <windows.h>
#include <winternl.h> // NTSTATUS is required by the user-mode D3DKMT declarations.
#include <dxgi1_6.h>
#include <d3dkmthk.h>
#include <wrl/client.h>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>

namespace snowdesktop::widget_runtime
{
bool ApplyWidgetGpuMemory(std::vector<WidgetGpuAdapterDataSnapshot>& adapters,
    const WidgetGpuMemoryAccumulator& dedicated, const WidgetGpuMemoryAccumulator& shared)
{
    bool anyComplete = false;
    for (auto& adapter : adapters)
    {
        const auto local = dedicated.UsageBytes(adapter.luid), system = shared.UsageBytes(adapter.luid);
        adapter.dedicatedUsageAvailable = local.has_value(); adapter.dedicatedUsedBytes = local.value_or(0);
        adapter.sharedUsageAvailable = system.has_value(); adapter.sharedUsedBytes = system.value_or(0);
        anyComplete = anyComplete || (local.has_value() && system.has_value());
    }
    return anyComplete;
}
namespace
{
using Clock = std::chrono::steady_clock;
using Microsoft::WRL::ComPtr;
constexpr std::array<const wchar_t*, 5> Paths{
    L"\\GPU Engine(*)\\Utilization Percentage",
    L"\\GPU Adapter Memory(*)\\Dedicated Usage",
    L"\\GPU Adapter Memory(*)\\Shared Usage",
    L"\\GPU Process Memory(*)\\Dedicated Usage",
    L"\\GPU Process Memory(*)\\Shared Usage"};
std::string Utf8(std::wstring_view value)
{
    if (value.empty()) return {};
    const auto length = static_cast<int>(value.size());
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), length, nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), length, result.data(), size, nullptr, nullptr);
    return result;
}
bool Valid(DWORD status) { return status == PDH_CSTATUS_VALID_DATA || status == PDH_CSTATUS_NEW_DATA; }
std::uint64_t FileTime(const FILETIME& value)
{ return static_cast<std::uint64_t>(value.dwHighDateTime) << 32 | value.dwLowDateTime; }

class AdapterQuery
{
public:
    explicit AdapterQuery(LUID luid)
    {
        D3DKMT_OPENADAPTERFROMLUID open{};
        open.AdapterLuid = luid;
        if (D3DKMTOpenAdapterFromLuid(&open) >= 0) handle_ = open.hAdapter;
    }
    ~AdapterQuery()
    {
        if (!handle_) return;
        D3DKMT_CLOSEADAPTER close{handle_};
        D3DKMTCloseAdapter(&close);
    }
    AdapterQuery(const AdapterQuery&) = delete;
    AdapterQuery& operator=(const AdapterQuery&) = delete;

    bool Query(KMTQUERYADAPTERINFOTYPE type, auto& data) const
    {
        if (!handle_) return false;
        D3DKMT_QUERYADAPTERINFO info{};
        info.hAdapter = handle_; info.Type = type;
        info.pPrivateDriverData = &data; info.PrivateDriverDataSize = static_cast<UINT>(sizeof(data));
        return D3DKMTQueryAdapterInfo(&info) >= 0;
    }

private:
    D3DKMT_HANDLE handle_ = 0;
};

std::optional<double> QueryTemperature(std::uint64_t adapterLuid)
{
    const LUID luid{static_cast<DWORD>(adapterLuid), static_cast<LONG>(adapterLuid >> 32)};
    const AdapterQuery adapter(luid);
    D3DKMT_PHYSICAL_ADAPTER_COUNT count{};
    if (!adapter.Query(KMTQAITYPE_PHYSICALADAPTERCOUNT, count) || count.Count != 1)
        return std::nullopt;
    D3DKMT_ADAPTER_PERFDATA data{};
    // A zero reading is returned by some drivers with no temperature sensor.
    if (!adapter.Query(KMTQAITYPE_ADAPTERPERFDATA, data) ||
        data.Temperature == 0 || data.Temperature > 1500)
        return std::nullopt;
    return data.Temperature / 10.0;
}

// Load the installed driver's NVML ABI only while a telemetry consumer exists.
// The PCI layout is the published nvmlPciInfo_t used by GetPciInfo_v3.
class NvidiaTelemetry
{
    using Device = struct NvmlDevice*;
    using Shutdown = int (*)();
    using Power = int (*)(Device, unsigned*);
    using ClockInfo = int (*)(Device, unsigned, unsigned*);
    struct PciInfo
    {
        char legacyBusId[16];
        unsigned domain, bus, device, pciDeviceId, pciSubSystemId;
        char busId[32];
    };
    struct Adapter { Device device; PciInfo pci; };
public:
    ~NvidiaTelemetry()
    {
        if (initialized_) shutdown_();
        if (module_) FreeLibrary(module_);
    }
    explicit NvidiaTelemetry(const std::vector<WidgetGpuAdapterDataSnapshot>& topology)
    {
        module_ = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module_) return;
        const auto init = Resolve<int (*)()>("nvmlInit_v2");
        shutdown_ = Resolve<Shutdown>("nvmlShutdown");
        const auto count = Resolve<int (*)(unsigned*)>("nvmlDeviceGetCount_v2");
        const auto device = Resolve<int (*)(unsigned, Device*)>("nvmlDeviceGetHandleByIndex_v2");
        const auto pci = Resolve<int (*)(Device, PciInfo*)>("nvmlDeviceGetPciInfo_v3");
        power_ = Resolve<Power>("nvmlDeviceGetPowerUsage");
        clock_ = Resolve<ClockInfo>("nvmlDeviceGetClockInfo");
        if (!init || !shutdown_ || !count || !device || !pci || (!power_ && !clock_) || init() != 0) return;
        initialized_ = true;
        unsigned size = 0;
        if (count(&size) != 0) return;
        for (unsigned i = 0; i < size; ++i)
        {
            Adapter adapter{};
            if (device(i, &adapter.device) == 0 && pci(adapter.device, &adapter.pci) == 0)
                adapters_.push_back(adapter);
        }
        for (const auto& gpu : topology)
        {
            if (const auto matched = Match(gpu)) links_.emplace_back(gpu.id, matched);
        }
    }
    std::vector<WidgetGpuTelemetryReading> Read() const
    {
        std::vector<WidgetGpuTelemetryReading> readings;
        for (const auto& [id, device] : links_)
        {
            auto reading = ReadAdapter(id, device);
            if (reading.powerWatts || reading.frequencyMHz) readings.push_back(std::move(reading));
        }
        return readings;
    }
private:
    Device Match(const WidgetGpuAdapterDataSnapshot& gpu) const
    {
        if (gpu.vendor != 0x10de || adapters_.empty()) return nullptr;
        const AdapterQuery adapter({static_cast<DWORD>(gpu.luid), static_cast<LONG>(gpu.luid >> 32)});
        D3DKMT_PHYSICAL_ADAPTER_COUNT count{};
        D3DKMT_ADAPTERADDRESS address{};
        if (!adapter.Query(KMTQAITYPE_PHYSICALADAPTERCOUNT, count) || count.Count != 1 ||
            !adapter.Query(KMTQAITYPE_ADAPTERADDRESS, address)) return nullptr;

        Device match = nullptr;
        for (const auto& item : adapters_)
        {
            const auto& pci = item.pci;
            unsigned domain{}, bus{}, device{}, function{};
            if (pci.bus != address.BusNumber || pci.device != address.DeviceNumber ||
                pci.pciDeviceId != ((gpu.device << 16) | gpu.vendor) ||
                sscanf_s(pci.busId, "%x:%x:%x.%x", &domain, &bus, &device, &function) != 4 ||
                function != address.FunctionNumber) continue;
            // The Windows address has no PCI segment. Leave an ambiguous match unavailable.
            if (match) return nullptr;
            match = item.device;
        }
        return match;
    }
    WidgetGpuTelemetryReading ReadAdapter(std::string id, Device device) const
    {
        WidgetGpuTelemetryReading result{std::move(id), {}, {}};
        unsigned value = 0;
        if (power_ && power_(device, &value) == 0) result.powerWatts = value / 1000.0;
        constexpr unsigned GraphicsClock = 0;
        if (clock_ && clock_(device, GraphicsClock, &value) == 0 && value) result.frequencyMHz = value;
        return result;
    }
    template<class Fn> Fn Resolve(const char* name) const
    {
        // GetProcAddress yields an untyped entry point. Copy its representation
        // into the matching ABI signature without a function-pointer cast.
        const auto address = GetProcAddress(module_, name);
        return std::bit_cast<Fn>(address);
    }
    HMODULE module_ = nullptr;
    bool initialized_ = false;
    Shutdown shutdown_ = nullptr;
    Power power_ = nullptr;
    ClockInfo clock_ = nullptr;
    std::vector<Adapter> adapters_;
    std::vector<std::pair<std::string, Device>> links_;
};

WidgetGpuAdapterIdentity QueryIdentity(LUID luid)
{
    WidgetGpuAdapterIdentity result;
    const AdapterQuery adapter(luid);
    D3DKMT_ADAPTERTYPE type{};
    if (adapter.Query(KMTQAITYPE_ADAPTERTYPE, type))
    {
        result.typeKnown = true;
        result.renderSupported = type.RenderSupported != 0;
        result.indirectDisplay = type.IndirectDisplayDevice != 0;
    }
    D3DKMT_PHYSICAL_ADAPTER_COUNT count{};
    // A linked-adapter group may overlap a standalone physical device without
    // being its alias. Unknown or multi-GPU mappings remain separate records.
    if (!adapter.Query(KMTQAITYPE_PHYSICALADAPTERCOUNT, count) || count.Count != 1) return result;
    std::vector<wchar_t> key(512);
    UINT characters = static_cast<UINT>(key.size());
    D3DKMT_QUERY_PHYSICAL_ADAPTER_PNP_KEY pnp{};
    pnp.PnPKeyType = D3DKMT_PNP_KEY_HARDWARE;
    pnp.pDest = key.data(); pnp.pCchDest = &characters;
    bool read = adapter.Query(KMTQAITYPE_PHYSICALADAPTERPNPKEY, pnp);
    if (!read && characters > key.size() && characters <= 32768)
    {
        key.resize(characters); pnp.pDest = key.data();
        read = adapter.Query(KMTQAITYPE_PHYSICALADAPTERPNPKEY, pnp);
    }
    if (!read || characters < 2 || characters > key.size() || key[characters - 1] != L'\0') return result;
    const auto end = std::find(key.begin(), key.begin() + characters, L'\0');
    if (end != key.begin() + characters - 1) return result;
    // Registry keys are case-insensitive. Normalize the complete key, never a
    // hardware/model prefix; the instance portion distinguishes identical GPUs.
    result.physicalKey.resize(characters - 1);
    if (!LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, key.data(), static_cast<int>(characters - 1),
        result.physicalKey.data(), static_cast<int>(characters - 1), nullptr, nullptr, 0)) result.physicalKey.clear();
    return result;
}
}
struct WidgetGpuSampler::Impl
{
    struct Counter
    {
        HCOUNTER handle = nullptr;
        PDH_STATUS added = PDH_INVALID_HANDLE;
        WidgetGpuCounterBuffer formatted, raw;
    };
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIFactory7> notifications;
    HANDLE changed = nullptr;
    DWORD cookie = 0;
    bool registered = false;
    std::vector<WidgetGpuAdapterDataSnapshot> topology;
    ThermalReader thermalReader;
    WidgetGpuIdentityInventory identities;
    HRESULT topologyStatus = S_OK;
    HQUERY query = nullptr;
    std::array<Counter, 5> counters;
    bool primed = false;
    Clock::time_point nextCounterAttempt{}, previousSample{};
    struct TemperatureSample
    {
        Clock::time_point next{};
        std::optional<double> native;
    };
    std::vector<TemperatureSample> temperatures;
    std::uint64_t wall = 0, awake = 0;
    std::uint64_t profileGeneration = 0;
    WidgetGpuSamplingStatistics statistics;
    std::optional<WidgetGpuDiagnosticSample> diagnostic;
    std::unique_ptr<NvidiaTelemetry> nvidia;
    Clock::time_point nextTelemetryMatch{};
    ~Impl() { CloseQuery(); CloseTopology(); }
    void CloseQuery()
    {
        for (auto& counter : counters)
        {
            if (counter.handle) PdhRemoveCounter(counter.handle);
            counter.handle = nullptr;
        }
        if (query) PdhCloseQuery(query);
        query = nullptr; primed = false;
    }
    void CloseTopology()
    {
        if (registered) notifications->UnregisterAdaptersChangedEvent(cookie);
        registered = false; notifications.Reset();
        if (changed) CloseHandle(changed);
        changed = nullptr; factory.Reset(); topology.clear(); temperatures.clear();
    }
    bool RefreshTopology()
    {
        if (factory && factory->IsCurrent() && (!changed || WaitForSingleObject(changed, 0) != WAIT_OBJECT_0)) return false;
        CloseTopology();
        CloseQuery();
        nextCounterAttempt = {};
        ResetTelemetry();
        thermalReader.Reset();
        ++statistics.topologyRefreshes;
        topologyStatus = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(topologyStatus)) return true;
        std::vector<WidgetGpuTopologyEntry> entries;
        for (UINT index = 0; ; ++index)
        {
            ComPtr<IDXGIAdapter1> adapter;
            const auto result = factory->EnumAdapters1(index, &adapter);
            if (result == DXGI_ERROR_NOT_FOUND) break;
            if (FAILED(result) || !adapter) { topologyStatus = FAILED(result) ? result : E_UNEXPECTED; break; }
            DXGI_ADAPTER_DESC1 description{};
            if (FAILED(adapter->GetDesc1(&description)) || (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
            WidgetGpuAdapterDataSnapshot entry;
            entry.luid = static_cast<std::uint64_t>(static_cast<std::uint32_t>(description.AdapterLuid.HighPart)) << 32 |
                description.AdapterLuid.LowPart;
            entry.id = WidgetGpuAdapterId(entry.luid); entry.name = Utf8(description.Description);
            entry.vendor = description.VendorId; entry.device = description.DeviceId;
            entry.dedicatedMemoryBytes = description.DedicatedVideoMemory;
            entry.sharedMemoryBytes = description.SharedSystemMemory;
            entries.push_back({std::move(entry), QueryIdentity(description.AdapterLuid)});
        }
        if (FAILED(topologyStatus)) { CloseTopology(); return true; }
        topology = identities.Resolve(std::move(entries));
        temperatures.resize(topology.size());
        for (auto& gpu : topology)
            gpu.temperatureDemand = std::make_shared<WidgetGpuTemperatureDemand>();
        if (SUCCEEDED(factory.As(&notifications)))
        {
            changed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (changed) registered = SUCCEEDED(notifications->RegisterAdaptersChangedEvent(changed, &cookie));
            if (!registered && changed) { CloseHandle(changed); changed = nullptr; }
        }
        return true;
    }
    void ResetTelemetry()
    {
        nvidia.reset();
        nextTelemetryMatch = {};
    }
    WidgetGpuTelemetryDataSnapshot SampleTelemetry()
    {
        RefreshTopology();
        WidgetGpuTelemetryDataSnapshot result;
        result.timestampMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        const auto now = Clock::now();
        if (std::none_of(topology.begin(), topology.end(), [](const auto& gpu) { return gpu.vendor == 0x10de; }))
            return result;
        if (!nvidia && now >= nextTelemetryMatch)
        {
            nvidia = std::make_unique<NvidiaTelemetry>(topology);
            nextTelemetryMatch = now + std::chrono::seconds(30);
        }
        if (nvidia)
        {
            result.adapters = nvidia->Read();
            if (result.adapters.empty() && now >= nextTelemetryMatch) nvidia.reset();
        }
        return result;
    }
    void EnsureCounters(Clock::time_point now, bool profiling)
    {
        for (std::size_t i = 3; i < counters.size(); ++i)
            if (!profiling && counters[i].handle) { PdhRemoveCounter(counters[i].handle); counters[i].handle = nullptr; }
        const auto generation = performance::CaptureGeneration();
        if (generation != profileGeneration) { profileGeneration = generation; nextCounterAttempt = {}; }
        if (now < nextCounterAttempt) return;
        nextCounterAttempt = now + std::chrono::seconds(5);
        if (!query)
        {
            const auto status = PdhOpenQueryW(nullptr, 0, &query);
            if (status != ERROR_SUCCESS)
            { for (auto& counter : counters) counter.added = status; return; }
            ++statistics.queryCreations;
        }
        bool any = false;
        for (std::size_t index = 0; index < (profiling ? counters.size() : 3); ++index)
        {
            auto& counter = counters[index];
            if (!counter.handle)
            {
                counter.added = PdhAddEnglishCounterW(query, Paths[index], 0, &counter.handle);
                if (index == 0) primed = false;
            }
            any = any || counter.handle != nullptr;
        }
        if (!any) CloseQuery();
    }
    void SampleTemperatures(Clock::time_point now, bool reset)
    {
        if (thermalReader.RefreshAuthorization() || reset)
        {
            thermalReader.Reset();
            std::fill(temperatures.begin(), temperatures.end(), TemperatureSample{});
        }
        DWORD missing = 0;
        for (size_t i = 0; i < topology.size(); ++i)
        {
            auto& gpu = topology[i];
            auto& sample = temperatures[i];
            gpu.temperatureSource = TemperatureSource::Unknown;
            if (!gpu.temperatureDemand->Active(now))
            {
                gpu.temperatureCelsius.reset();
                sample = {};
                continue;
            }
            if (now >= sample.next)
            {
                sample.native = QueryTemperature(gpu.luid);
                sample.next = now + std::chrono::seconds(3);
            }
            // Never mistake a previous helper reading for a native result.
            gpu.temperatureCelsius = sample.native;
            if (sample.native) gpu.temperatureSource = TemperatureSource::WindowsGraphics;
            if (!sample.native && i < 32 &&
                (gpu.vendor == 0x10de || gpu.vendor == 0x8086 || gpu.vendor == 0x1002))
                missing |= DWORD{1} << i;
        }
        thermalReader.FillMissing(topology, missing);
    }
    WidgetGpuDataSnapshot Sample(bool resetBaseline, bool captureRaw, bool readTemperature)
    {
        const auto start = Clock::now();
        ++statistics.samples;
        diagnostic = captureRaw ? std::optional<WidgetGpuDiagnosticSample>(std::in_place) : std::nullopt;
        WidgetGpuDataSnapshot result;
        result.timestampMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        ULONGLONG awakeNow = 0;
        const bool haveAwake = QueryUnbiasedInterruptTime(&awakeNow) != FALSE;
        const auto wallNow = GetTickCount64();
        const bool resumed = haveAwake && WidgetGpuResumed(wall, awake, wallNow, awakeNow / 10000);
        wall = haveAwake ? wallNow : 0; awake = awakeNow / 10000;
        RefreshTopology();
        if (resetBaseline || resumed)
        { CloseQuery(); nextCounterAttempt = {}; }
        if (readTemperature) SampleTemperatures(start, resetBaseline || resumed);
        result.adapters = topology;
        LONGLONG collectedAt = 0;
        PDH_STATUS collected = PDH_NO_DATA;
        if (FAILED(topologyStatus))
        { result.error = "GPU adapter enumeration failed"; result.warmingUp = false; }
        else if (topology.empty())
        { result.error = "notPresent"; result.warmingUp = false; }
        else
        {
            const bool profiling = performance::CaptureGeneration() != 0;
            EnsureCounters(start, profiling);
            collected = query ? PdhCollectQueryDataWithTime(query, &collectedAt) : PDH_INVALID_HANDLE;
            const bool readUsage = primed;
            result.warmingUp = counters[0].handle && !primed && collected == ERROR_SUCCESS;
            WidgetGpuUsageAccumulator usage;
            WidgetGpuMemoryAccumulator dedicated, shared;
            const auto processPrefix = profiling ? L"pid_" + std::to_wstring(GetCurrentProcessId()) + L"_" : std::wstring{};
            std::array<unsigned, 5> processInstances{};
            for (std::size_t index = 0; index < (profiling ? counters.size() : 3); ++index)
            {
                auto& counter = counters[index];
                WidgetGpuCounterDiagnostic* detail = nullptr;
                if (diagnostic)
                {
                    detail = &diagnostic->counters.emplace_back();
                    detail->path = Paths[index]; detail->addStatus = static_cast<DWORD>(counter.added);
                }
                const auto before = counter.formatted.Growths() + counter.raw.Growths();
                PDH_STATUS formatted = counter.added;
                if (counter.handle && collected == ERROR_SUCCESS)
                {
                    const DWORD format = index == 0 ? PDH_FMT_DOUBLE | PDH_FMT_NOCAP100 : PDH_FMT_LARGE;
                    formatted = counter.formatted.ReadArray([&](DWORD* bytes, DWORD* count, void* values) {
                        return PdhGetFormattedCounterArrayW(counter.handle, format, bytes, count,
                            static_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(values));
                    });
                    if (formatted == ERROR_SUCCESS)
                    {
                        const auto* items = counter.formatted.Items<PDH_FMT_COUNTERVALUE_ITEM_W>();
                        for (DWORD row = 0; row < counter.formatted.Count(); ++row)
                        {
                            const auto& item = items[row];
                            if (detail) detail->formatted.push_back({item.szName ? item.szName : L"", item.FmtValue.CStatus,
                                index == 0 ? item.FmtValue.doubleValue : 0, index != 0 ? item.FmtValue.largeValue : 0});
                            if (!Valid(item.FmtValue.CStatus)) continue;
                            if (profiling && item.szName && std::wstring_view(item.szName).starts_with(processPrefix) &&
                                ((index == 0 && readUsage) || index >= 3))
                            {
                                performance::Value("process", index == 0 ? "gpu_engine_percent" :
                                    index == 3 ? "gpu_dedicated_bytes" : "gpu_shared_bytes", item.szName,
                                    index == 0 ? item.FmtValue.doubleValue : static_cast<double>(item.FmtValue.largeValue));
                                ++processInstances[index];
                            }
                            if (index == 0 && readUsage) usage.AddSample(item.szName, item.FmtValue.doubleValue);
                            else if (index == 1) dedicated.AddSample(item.szName, item.FmtValue.largeValue);
                            else if (index == 2) shared.AddSample(item.szName, item.FmtValue.largeValue);
                        }
                    }
                }
                else if (counter.handle) formatted = collected;
                if (detail)
                {
                    detail->formattedStatus = static_cast<DWORD>(formatted);
                    PDH_STATUS raw = counter.added;
                    if (counter.handle)
                    {
                        raw = counter.raw.ReadArray([&](DWORD* bytes, DWORD* count, void* values) {
                            return PdhGetRawCounterArrayW(counter.handle, bytes, count, static_cast<PDH_RAW_COUNTER_ITEM_W*>(values));
                        });
                        if (raw == ERROR_SUCCESS)
                        {
                            const auto* items = counter.raw.Items<PDH_RAW_COUNTER_ITEM_W>();
                            for (DWORD row = 0; row < counter.raw.Count(); ++row)
                            {
                                const auto& item = items[row];
                                detail->raw.push_back({item.szName ? item.szName : L"", item.RawValue.CStatus,
                                    item.RawValue.MultiCount, item.RawValue.FirstValue, item.RawValue.SecondValue, FileTime(item.RawValue.TimeStamp)});
                            }
                        }
                    }
                    detail->rawStatus = static_cast<DWORD>(raw);
                }
                statistics.bufferGrowths += counter.formatted.Growths() + counter.raw.Growths() - before;
            }
            bool anyUsage = false;
            if (profiling)
            {
                performance::Value("process", "gpu_query_available", {}, collected == ERROR_SUCCESS ? 1 : 0);
                performance::Value("process", "gpu_engine_instances", {}, processInstances[0]);
                performance::Value("process", "gpu_dedicated_instances", {}, processInstances[3]);
                performance::Value("process", "gpu_shared_instances", {}, processInstances[4]);
            }
            const bool anyCompleteMemory = ApplyWidgetGpuMemory(result.adapters, dedicated, shared);
            for (auto& adapter : result.adapters)
            {
                const auto percent = usage.UsagePercent(adapter.luid);
                adapter.usageAvailable = percent.has_value(); adapter.usagePercent = percent.value_or(0);
                for (const auto& engine : usage.Engines(adapter.luid))
                    adapter.engines.push_back({engine.physical, engine.index, Utf8(engine.type),
                        engine.usagePercent, engine.rawTotal, engine.samples});
                anyUsage = anyUsage || adapter.usageAvailable;
            }
            // Preserve the existing Lua envelope; native views use independent
            // validity above, even when one memory counter is unavailable.
            result.available = anyUsage && anyCompleteMemory;
            if (collected != ERROR_SUCCESS)
            {
                result.error = "GPU utilization sampling failed"; result.warmingUp = false;
                CloseQuery();
            }
            else
            {
                primed = counters[0].handle != nullptr;
                if (!anyUsage && !result.warmingUp) result.error = "GPU utilization sampling unavailable";
                else if (!anyCompleteMemory) result.error = "GPU memory sampling unavailable";
            }
        }
        if (diagnostic)
        {
            diagnostic->statistics = statistics;
            diagnostic->collectStatus = static_cast<DWORD>(collected);
            diagnostic->topologyStatus = static_cast<DWORD>(topologyStatus);
            diagnostic->fileTime = static_cast<std::uint64_t>(collectedAt);
            diagnostic->resumed = resumed;
            diagnostic->elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
            diagnostic->intervalUs = previousSample == Clock::time_point{} ? 0 :
                std::chrono::duration_cast<std::chrono::microseconds>(start - previousSample).count();
        }
        previousSample = start;
        return result;
    }
};
WidgetGpuSampler::WidgetGpuSampler() = default;
WidgetGpuSampler::~WidgetGpuSampler() = default;
WidgetGpuTelemetryDataSnapshot WidgetGpuSampler::SampleTelemetry()
{
    if (!impl_) impl_ = std::make_unique<Impl>();
    return impl_->SampleTelemetry();
}
void WidgetGpuSampler::ResetTelemetry()
{
    if (impl_) impl_->ResetTelemetry();
}
WidgetGpuDataSnapshot WidgetGpuSampler::Sample(bool resetBaseline, bool captureRaw, bool readTemperature)
{
    if (!impl_) impl_ = std::make_unique<Impl>();
    return impl_->Sample(resetBaseline, captureRaw, readTemperature);
}
void WidgetGpuSampler::Reset() { impl_.reset(); }
bool WidgetGpuSampler::Active() const noexcept { return impl_ && impl_->query != nullptr; }
const std::optional<WidgetGpuDiagnosticSample>& WidgetGpuSampler::Diagnostic() const
{
    static const std::optional<WidgetGpuDiagnosticSample> empty;
    return impl_ ? impl_->diagnostic : empty;
}
WidgetGpuSamplingStatistics WidgetGpuSampler::Statistics() const { return impl_ ? impl_->statistics : WidgetGpuSamplingStatistics{}; }
}
