#include "widget_system_data_provider.h"
#include "system/controls/system_control_windows.h"
#include "widget_gpu_usage.h"
#include "widget_network_status_refresh.h"
#include "system/controls/system_power_status.h"
#include "system/screen_time/screen_time_tracker.h"
#include "widget/storage/widget_storage_usage.h"
#include "diagnostics/performance_trace.h"
#include "widget/runtime/widget_media_session_registry.h"

#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <dxgi1_6.h>
#include <endpointvolume.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <propvarutil.h>
#include <shellscalingapi.h>
#include <wrl/client.h>
#include <ws2def.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <winioctl.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Networking.Connectivity.h>
#include <winrt/Windows.Storage.Streams.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <limits>
#include <map>
#include <unordered_map>
#include <utility>

namespace snowdesktop::widget_runtime
{
namespace
{
constexpr std::string_view CpuTopic = "system.cpu";
constexpr std::string_view CpuTelemetryTopic = "system.cpu.telemetry";
constexpr std::string_view MemoryTopic = "system.memory";
constexpr std::string_view ProcessSummaryTopic = "process.summary";
constexpr std::string_view PowerTopic = "system.power";
constexpr std::string_view ScreenTimeTopic = "system.screenTime";
constexpr std::string_view NetworkStatusTopic = "system.network.status";
constexpr std::string_view NetworkTrafficTopic = "system.network.traffic";
constexpr std::string_view GpuTopic = "system.gpu";
constexpr std::string_view GpuTelemetryTopic = "system.gpu.telemetry";
constexpr std::string_view StorageVolumesTopic = "system.storage.volumes";
constexpr std::string_view StorageIoTopic = "system.storage.io";
constexpr std::string_view DisplayTopologyTopic = "system.display.topology";
constexpr std::string_view DisplayCurrentTopic = "system.display.current";
constexpr std::string_view AudioOutputDefaultTopic = "audio.output.default";
constexpr std::string_view AudioOutputVolumeTopic = "audio.output.volume";
constexpr std::string_view MediaSessionsTopic = "media.sessions";
constexpr std::string_view MediaCurrentTopic = "media.current";
constexpr std::string_view MediaTimelineTopic = "media.timeline";
constexpr std::string_view MediaArtworkTopic = "media.artwork";
constexpr std::size_t MaximumMediaStringBytes = 4096;
constexpr std::uint64_t MaximumArtworkEncodedBytes = 4ull * 1024 * 1024;
constexpr UINT MaximumArtworkSourceDimension = 16384;
constexpr UINT MaximumArtworkOutputDimension = 512;

std::uint64_t FileTimeValue(const FILETIME& value)
{
    ULARGE_INTEGER integer{};
    integer.LowPart = value.dwLowDateTime;
    integer.HighPart = value.dwHighDateTime;
    return integer.QuadPart;
}

std::int64_t TimestampMilliseconds()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string CpuName()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
            L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
            0, KEY_READ, &key) != ERROR_SUCCESS)
        return {};
    wchar_t value[256]{};
    DWORD size = sizeof(value);
    const LONG result = RegQueryValueExW(key,
        L"ProcessorNameString", nullptr, nullptr,
        reinterpret_cast<LPBYTE>(value), &size);
    RegCloseKey(key);
    if (result != ERROR_SUCCESS) return {};
    const int length = WideCharToMultiByte(
        CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return {};
    std::string name(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value, -1,
        name.data(), length, nullptr, nullptr);
    name.resize(static_cast<std::size_t>(length - 1));
    return name;
}

std::string ConnectivityName(
    winrt::Windows::Networking::Connectivity::NetworkConnectivityLevel level)
{
    using Level = winrt::Windows::Networking::Connectivity::
        NetworkConnectivityLevel;
    switch (level)
    {
    case Level::InternetAccess:
        return "internet";
    case Level::LocalAccess:
    case Level::ConstrainedInternetAccess:
        return "local";
    default:
        return "none";
    }
}

int ConnectivityRank(
    winrt::Windows::Networking::Connectivity::NetworkConnectivityLevel level)
{
    const std::string name = ConnectivityName(level);
    if (name == "internet") return 2;
    if (name == "local") return 1;
    return 0;
}

std::string TransportName(std::uint32_t ianaType)
{
    switch (ianaType)
    {
    case IF_TYPE_ETHERNET_CSMACD:
        return "ethernet";
    case IF_TYPE_IEEE80211:
        return "wifi";
    case 243:
    case 244:
        return "cellular";
    case 0:
        return "none";
    default:
        return "other";
    }
}

std::string WideToUtf8(const wchar_t* value)
{
    if (!value || !*value) return {};
    const int length = WideCharToMultiByte(
        CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return {};
    std::string result(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value, -1,
        result.data(), length, nullptr, nullptr);
    result.resize(static_cast<std::size_t>(length - 1));
    return result;
}

std::string OpaqueProcessId(DWORD processId,
    std::uint64_t creationTime)
{
    std::uint64_t hash = 14695981039346656037ull;
    const auto mix = [&hash](std::uint64_t value) {
        for (unsigned int shift = 0; shift < 64; shift += 8)
        {
            hash ^= static_cast<std::uint8_t>(value >> shift);
            hash *= 1099511628211ull;
        }
    };
    mix(processId);
    mix(creationTime);
    return "process-" + std::to_string(hash);
}

std::string OpaqueVolumeId(const wchar_t* root, bool resolveVolumeName)
{
    wchar_t volumeName[MAX_PATH + 1]{};
    const wchar_t* identity = root;
    if (resolveVolumeName && GetVolumeNameForVolumeMountPointW(
            root, volumeName, static_cast<DWORD>(std::size(volumeName))))
    {
        identity = volumeName;
    }
    constexpr std::uint64_t offset = 14695981039346656037ull;
    constexpr std::uint64_t prime = 1099511628211ull;
    std::uint64_t hash = offset;
    for (const wchar_t* cursor = identity; cursor && *cursor; ++cursor)
    {
        const wchar_t normalized = static_cast<wchar_t>(
            towlower(static_cast<wint_t>(*cursor)));
        hash ^= static_cast<std::uint16_t>(normalized);
        hash *= prime;
    }
    return "volume-" + std::to_string(hash);
}

std::string DriveKind(UINT type)
{
    switch (type)
    {
    case DRIVE_REMOVABLE: return "removable";
    case DRIVE_FIXED: return "fixed";
    case DRIVE_REMOTE: return "network";
    case DRIVE_CDROM: return "optical";
    case DRIVE_RAMDISK: return "ramdisk";
    default: return "unknown";
    }
}

bool IsMappedNetworkRoot(const wchar_t* root)
{
    if (!root || !root[0] || root[1] != L':') return false;
    wchar_t driveName[3]{ root[0], L':', L'\0' };
    wchar_t targets[2048]{};
    const DWORD length = QueryDosDeviceW(
        driveName, targets, static_cast<DWORD>(std::size(targets)));
    if (length == 0) return false;
    for (const wchar_t* target = targets; *target;
        target += wcslen(target) + 1)
    {
        const std::wstring_view path(target);
        if (path.starts_with(L"\\Device\\Mup") ||
            path.find(L"Redirector") != std::wstring_view::npos)
            return true;
    }
    return false;
}

std::wstring LowerWide(std::wstring value)
{
    std::transform(value.begin(), value.end(), value.begin(),
        [](wchar_t character) {
            return static_cast<wchar_t>(
                towlower(static_cast<wint_t>(character)));
        });
    return value;
}

std::string OpaqueDisplayId(std::wstring_view deviceName)
{
    constexpr std::uint64_t offset = 14695981039346656037ull;
    constexpr std::uint64_t prime = 1099511628211ull;
    std::uint64_t hash = offset;
    for (const wchar_t character : deviceName)
    {
        hash ^= static_cast<std::uint16_t>(
            towlower(static_cast<wint_t>(character)));
        hash *= prime;
    }
    return "display-" + std::to_string(hash);
}

std::string BoundedMediaString(std::wstring_view value)
{
    const std::wstring copy(value);
    std::string result = WideToUtf8(copy.c_str());
    if (result.size() <= MaximumMediaStringBytes) return result;
    std::size_t end = MaximumMediaStringBytes;
    while (end > 0 &&
        (static_cast<unsigned char>(result[end]) & 0xc0) == 0x80)
    {
        --end;
    }
    result.resize(end);
    return result;
}

std::uint64_t MediaArtworkIdentity(std::string_view sessionId,
    std::string_view title, std::string_view artist, std::string_view album)
{
    constexpr std::uint64_t offset = 1469598103934665603ull;
    constexpr std::uint64_t prime = 1099511628211ull;
    std::uint64_t hash = offset;
    const auto mix = [&](std::string_view value) {
        for (const unsigned char character : value)
        {
            hash ^= character;
            hash *= prime;
        }
        hash ^= 0xffu;
        hash *= prime;
    };
    mix(sessionId);
    mix(title);
    mix(artist);
    mix(album);
    return hash;
}

WidgetMediaArtworkDataSnapshot DecodeMediaArtwork(
    const winrt::Windows::Storage::Streams::IRandomAccessStreamReference&
        reference,
    std::string sessionId, std::int64_t timestampMs,
    const system_control::Cancellation& cancel)
{
    using namespace winrt::Windows::Storage::Streams;
    WidgetMediaArtworkDataSnapshot snapshot;
    snapshot.sessionId = std::move(sessionId);
    snapshot.timestampMs = timestampMs;
    if (!reference)
    {
        snapshot.error = "notPresent";
        return snapshot;
    }
    try
    {
        if (cancel.Stop()) throw winrt::hresult_canceled();
        const auto stream = system_control::windows::Await(reference.OpenReadAsync(), cancel);
        if (!stream)
        {
            snapshot.error = "artworkReadFailed";
            return snapshot;
        }
        const std::uint64_t encodedSize = stream.Size();
        if (encodedSize == 0)
        {
            snapshot.error = "notPresent";
            return snapshot;
        }
        if (encodedSize > MaximumArtworkEncodedBytes ||
            encodedSize > (std::numeric_limits<std::uint32_t>::max)())
        {
            snapshot.error = "artworkTooLarge";
            return snapshot;
        }
        const auto input = stream.GetInputStreamAt(0);
        if (!input)
        {
            snapshot.error = "artworkReadFailed";
            return snapshot;
        }
        DataReader reader(input);
        const std::uint32_t expected =
            static_cast<std::uint32_t>(encodedSize);
        if (cancel.Stop()) throw winrt::hresult_canceled();
        if (system_control::windows::Await(reader.LoadAsync(expected), cancel) != expected)
        {
            snapshot.error = "artworkReadFailed";
            return snapshot;
        }
        std::vector<std::uint8_t> encoded(expected);
        reader.ReadBytes(encoded);
        reader.Close();
        if (cancel.Stop()) throw winrt::hresult_canceled();

        Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) || !factory)
        {
            snapshot.error = "artworkDecodeFailed";
            return snapshot;
        }
        Microsoft::WRL::ComPtr<IWICStream> wicStream;
        Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
        Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(factory->CreateStream(&wicStream)) || !wicStream ||
            FAILED(wicStream->InitializeFromMemory(encoded.data(), expected)) ||
            FAILED(factory->CreateDecoderFromStream(wicStream.Get(), nullptr,
                WICDecodeMetadataCacheOnLoad, &decoder)) || !decoder ||
            FAILED(decoder->GetFrame(0, &frame)) || !frame)
        {
            snapshot.error = "artworkDecodeFailed";
            return snapshot;
        }
        UINT sourceWidth = 0;
        UINT sourceHeight = 0;
        if (FAILED(frame->GetSize(&sourceWidth, &sourceHeight)) ||
            sourceWidth == 0 || sourceHeight == 0 ||
            sourceWidth > MaximumArtworkSourceDimension ||
            sourceHeight > MaximumArtworkSourceDimension)
        {
            snapshot.error = "artworkDimensionsInvalid";
            return snapshot;
        }

        const double scale = std::min(1.0,
            static_cast<double>(MaximumArtworkOutputDimension) /
                static_cast<double>(std::max(sourceWidth, sourceHeight)));
        const UINT width = std::max<UINT>(1,
            static_cast<UINT>(std::lround(sourceWidth * scale)));
        const UINT height = std::max<UINT>(1,
            static_cast<UINT>(std::lround(sourceHeight * scale)));
        Microsoft::WRL::ComPtr<IWICBitmapSource> source;
        if (width != sourceWidth || height != sourceHeight)
        {
            Microsoft::WRL::ComPtr<IWICBitmapScaler> scaler;
            if (FAILED(factory->CreateBitmapScaler(&scaler)) || !scaler ||
                FAILED(scaler->Initialize(frame.Get(), width, height,
                    WICBitmapInterpolationModeFant)) ||
                FAILED(scaler.As(&source)))
            {
                snapshot.error = "artworkDecodeFailed";
                return snapshot;
            }
        }
        else if (FAILED(frame.As(&source)))
        {
            snapshot.error = "artworkDecodeFailed";
            return snapshot;
        }

        Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
        if (FAILED(factory->CreateFormatConverter(&converter)) || !converter ||
            FAILED(converter->Initialize(source.Get(),
                GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                nullptr, 0.0, WICBitmapPaletteTypeMedianCut)))
        {
            snapshot.error = "artworkDecodeFailed";
            return snapshot;
        }
        auto pixels = std::make_shared<WidgetRuntimeImagePixels>();
        pixels->width = width;
        pixels->height = height;
        pixels->stride = width * 4;
        pixels->bgraPremultiplied.resize(
            static_cast<std::size_t>(pixels->stride) * height);
        if (FAILED(converter->CopyPixels(nullptr, pixels->stride,
                static_cast<UINT>(pixels->bgraPremultiplied.size()),
                pixels->bgraPremultiplied.data())))
        {
            snapshot.error = "artworkDecodeFailed";
            return snapshot;
        }
        snapshot.resourceToken = MakeWidgetRuntimeImageToken(
            "media", *pixels);
        snapshot.pixels = std::move(pixels);
        snapshot.available = true;
    }
    catch (...)
    {
        if (cancel.Stop()) throw;
        snapshot.error = "artworkReadFailed";
    }
    return snapshot;
}

std::string MediaPlaybackStatus(
    winrt::Windows::Media::Control::
        GlobalSystemMediaTransportControlsSessionPlaybackStatus status)
{
    using Status = winrt::Windows::Media::Control::
        GlobalSystemMediaTransportControlsSessionPlaybackStatus;
    switch (status)
    {
    case Status::Opened: return "open";
    case Status::Changing: return "changing";
    case Status::Stopped: return "stopped";
    case Status::Playing: return "playing";
    case Status::Paused: return "paused";
    default: return "closed";
    }
}

std::int64_t TimeSpanMilliseconds(winrt::Windows::Foundation::TimeSpan value)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(value).count();
}

struct DisplayTargetMetadata
{
    std::wstring friendlyName;
    bool hdrKnown = false;
    bool hdrSupported = false;
    bool hdrEnabled = false;
};

std::unordered_map<std::wstring, DisplayTargetMetadata>
LoadDisplayTargetMetadata()
{
    std::unordered_map<std::wstring, DisplayTargetMetadata> result;
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        UINT32 pathCount = 0;
        UINT32 modeCount = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,
                &pathCount, &modeCount) != ERROR_SUCCESS)
            return result;
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        const LONG query = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,
            &pathCount, paths.data(), &modeCount, modes.data(), nullptr);
        if (query == ERROR_INSUFFICIENT_BUFFER) continue;
        if (query != ERROR_SUCCESS) return result;
        paths.resize(pathCount);
        for (const auto& path : paths)
        {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
            source.header.type =
                DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            source.header.size = sizeof(source);
            source.header.adapterId = path.sourceInfo.adapterId;
            source.header.id = path.sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS)
                continue;

            DisplayTargetMetadata metadata;
            DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
            target.header.type =
                DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
            target.header.size = sizeof(target);
            target.header.adapterId = path.targetInfo.adapterId;
            target.header.id = path.targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS)
                metadata.friendlyName = target.monitorFriendlyDeviceName;

            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 color2{};
            color2.header.type =
                DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2;
            color2.header.size = sizeof(color2);
            color2.header.adapterId = path.targetInfo.adapterId;
            color2.header.id = path.targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&color2.header) == ERROR_SUCCESS)
            {
                metadata.hdrKnown = true;
                metadata.hdrSupported =
                    color2.highDynamicRangeSupported != 0;
                metadata.hdrEnabled =
                    color2.highDynamicRangeUserEnabled != 0;
            }
            else
            {
                DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color{};
                color.header.type =
                    DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
                color.header.size = sizeof(color);
                color.header.adapterId = path.targetInfo.adapterId;
                color.header.id = path.targetInfo.id;
                if (DisplayConfigGetDeviceInfo(
                        &color.header) == ERROR_SUCCESS)
                {
                    metadata.hdrKnown = true;
                    metadata.hdrSupported =
                        color.advancedColorSupported != 0;
                    metadata.hdrEnabled =
                        color.advancedColorEnabled != 0;
                }
            }
            result[LowerWide(source.viewGdiDeviceName)] =
                std::move(metadata);
        }
        return result;
    }
    return result;
}

std::string DisplayOrientation(DWORD orientation)
{
    switch (orientation)
    {
    case DMDO_DEFAULT: return "landscape";
    case DMDO_90: return "portrait";
    case DMDO_180: return "landscapeFlipped";
    case DMDO_270: return "portraitFlipped";
    default: return "unknown";
    }
}
}

std::optional<WidgetDisplayDataSnapshot> MatchDisplayByPixelBounds(
    const WidgetDisplayTopologyDataSnapshot& topology,
    const WidgetDisplayPixelRectDataSnapshot& bounds)
{
    const auto display = std::find_if(
        topology.displays.begin(), topology.displays.end(),
        [&](const auto& candidate) {
            return candidate.pixelBounds.x == bounds.x &&
                candidate.pixelBounds.y == bounds.y &&
                candidate.pixelBounds.width == bounds.width &&
                candidate.pixelBounds.height == bounds.height;
        });
    return display == topology.displays.end()
        ? std::nullopt
        : std::optional<WidgetDisplayDataSnapshot>(*display);
}

WidgetMediaArtworkDataSnapshot StabilizeMediaArtworkDataEnvelope(
    WidgetMediaArtworkDataSnapshot snapshot,
    const std::optional<WidgetMediaArtworkDataSnapshot>& previous,
    WidgetDataSemanticDebouncer& debouncer,
    WidgetMediaArtworkTransitionState& transition)
{
    constexpr std::int64_t SameArtworkConfirmationWindowMs = 1000;
    const bool mediaChanged = previous && previous->available &&
        previous->mediaIdentity != 0 && snapshot.mediaIdentity != 0 &&
        previous->mediaIdentity != snapshot.mediaIdentity;
    if (mediaChanged)
    {
        transition.pendingIdentity = snapshot.mediaIdentity;
        transition.previousResourceToken = previous->resourceToken;
        transition.startedAtMs = snapshot.timestampMs;
    }
    else if (transition.pendingIdentity != 0 &&
        snapshot.mediaIdentity != 0 &&
        transition.pendingIdentity != snapshot.mediaIdentity)
    {
        // The track changed again before its thumbnail settled. Keep comparing
        // against the last confirmed image, but restart the bounded wait.
        transition.pendingIdentity = snapshot.mediaIdentity;
        transition.startedAtMs = snapshot.timestampMs;
    }

    bool rejectRepeatedPreviousArtwork = false;
    if (transition.pendingIdentity != 0 &&
        transition.pendingIdentity == snapshot.mediaIdentity &&
        snapshot.available && !transition.previousResourceToken.empty() &&
        snapshot.resourceToken == transition.previousResourceToken)
    {
        const std::int64_t elapsed = std::max<std::int64_t>(0,
            snapshot.timestampMs - transition.startedAtMs);
        rejectRepeatedPreviousArtwork =
            elapsed < SameArtworkConfirmationWindowMs;
    }

    if (rejectRepeatedPreviousArtwork)
    {
        // GSMTC may expose new metadata for several samples before replacing
        // the old thumbnail. Release the previous handle and keep sampling.
        // The bounded window still permits consecutive tracks that genuinely
        // share the same album artwork.
        snapshot.available = false;
        snapshot.resourceToken.clear();
        snapshot.pixels.reset();
        if (snapshot.error.empty()) snapshot.error = "notPresent";
        debouncer.Reset();
    }
    else if (transition.pendingIdentity != 0 &&
        transition.pendingIdentity == snapshot.mediaIdentity &&
        snapshot.available)
    {
        transition.Reset();
    }
    else if (!previous && snapshot.mediaIdentity == 0)
    {
        transition.Reset();
    }
    return StabilizeWidgetDataEnvelope(
        std::move(snapshot), previous, debouncer);
}

bool WidgetNetworkStatusDebouncer::SemanticallyEqual(
    const WidgetNetworkStatusDataSnapshot& left,
    const WidgetNetworkStatusDataSnapshot& right) noexcept
{
    return left.available == right.available &&
        left.connectivity == right.connectivity &&
        left.transport == right.transport &&
        left.costKnown == right.costKnown &&
        left.metered == right.metered &&
        left.roaming == right.roaming &&
        left.overLimit == right.overLimit &&
        left.connections == right.connections &&
        left.error == right.error;
}

WidgetNetworkStatusDataSnapshot WidgetNetworkStatusDebouncer::Push(
    WidgetNetworkStatusDataSnapshot snapshot)
{
    if (!stable_)
    {
        stable_ = snapshot;
        pending_.reset();
        pendingConfirmations_ = 0;
        return snapshot;
    }

    if (SemanticallyEqual(*stable_, snapshot))
    {
        stable_ = snapshot;
        pending_.reset();
        pendingConfirmations_ = 0;
        return snapshot;
    }

    if (pending_ && SemanticallyEqual(*pending_, snapshot))
    {
        ++pendingConfirmations_;
    }
    else
    {
        pending_ = snapshot;
        pendingConfirmations_ = 1;
    }

    if (pendingConfirmations_ >= RequiredConfirmations)
    {
        stable_ = snapshot;
        pending_.reset();
        pendingConfirmations_ = 0;
        return snapshot;
    }

    WidgetNetworkStatusDataSnapshot held = *stable_;
    held.timestampMs = snapshot.timestampMs;
    held.revision = snapshot.revision;
    return held;
}

void WidgetNetworkStatusDebouncer::Reset() noexcept
{
    stable_.reset();
    pending_.reset();
    pendingConfirmations_ = 0;
}

struct WidgetSystemDataProvider::NetworkStatusCache
{
    std::shared_ptr<std::atomic<std::uint64_t>> generation =
        std::make_shared<std::atomic<std::uint64_t>>(0);
    winrt::event_token token{};
    bool notificationsAvailable = false;
    WidgetNetworkStatusRefresh refresh;
    std::optional<WidgetNetworkStatusDataSnapshot> snapshot;

    NetworkStatusCache()
    {
        try
        {
            std::weak_ptr<std::atomic<std::uint64_t>> weak = generation;
            token = winrt::Windows::Networking::Connectivity::NetworkInformation::NetworkStatusChanged(
                [weak](const winrt::Windows::Foundation::IInspectable&) {
                    if (const auto state = weak.lock())
                        state->fetch_add(1, std::memory_order_release);
                });
            notificationsAvailable = true;
        }
        catch (...) { /* Keep the original requested-period query fallback. */ }
    }
    ~NetworkStatusCache()
    {
        if (notificationsAvailable)
            try { winrt::Windows::Networking::Connectivity::NetworkInformation::NetworkStatusChanged(token); }
            catch (...) { /* A late callback owns only the weak generation. */ }
    }
};

WidgetSystemDataProvider::WidgetSystemDataProvider(GpuSampleSource gpuSampleSource)
    : gpuSampleSource_(std::move(gpuSampleSource))
{
}

WidgetSystemDataProvider::~WidgetSystemDataProvider()
{
    StopAll();
}

bool WidgetSystemDataProvider::SupportsTopic(
    std::string_view topic) noexcept
{
    return system_control::SupportsTopic(topic) || topic == CpuTopic || topic == CpuTelemetryTopic || topic == MemoryTopic ||
        topic == ProcessSummaryTopic ||
        topic == PowerTopic || topic == ScreenTimeTopic ||
        topic == NetworkStatusTopic ||
        topic == NetworkTrafficTopic || topic == GpuTopic || topic == GpuTelemetryTopic ||
        topic == StorageVolumesTopic || topic == StorageIoTopic ||
        topic == DisplayTopologyTopic || topic == DisplayCurrentTopic ||
        topic == AudioOutputDefaultTopic || topic == AudioOutputVolumeTopic ||
        topic == MediaSessionsTopic || topic == MediaCurrentTopic ||
        topic == MediaTimelineTopic || topic == MediaArtworkTopic;
}

bool WidgetSystemDataProvider::StartTopic(
    std::string_view topic, std::chrono::milliseconds interval)
{
    return StartTopic("widgets", topic, interval);
}

bool WidgetSystemDataProvider::StartTopic(std::string_view consumer,
    std::string_view topic, std::chrono::milliseconds interval)
{
    if (consumer.empty() || !SupportsTopic(topic) || interval < MinimumInterval ||
        interval > MaximumInterval)
        return false;

    std::scoped_lock lifecycleLock(lifecycleMutex_);
    if (system_control::SupportsTopic(topic))
        return controls_->Subscribe(std::string(consumer), std::string(topic), interval);
    bool startWorker = false;
    {
        std::scoped_lock lock(mutex_);
        const auto now = Clock::now();
        const std::string key(topic);
        auto& consumers = demands_[key];
        consumers.insert_or_assign(std::string(consumer), interval);
        for (const auto& [id, demand] : consumers)
        {
            (void)id;
            interval = std::min(interval, demand);
        }
        auto existing = schedules_.find(key);
        if (existing == schedules_.end())
        {
            schedules_.emplace(key, TopicSchedule{ interval, now });
            resourceHistory_.Clear(topic);
            if (topic == CpuTopic) resetCpuBaseline_.store(true);
            if (topic == ProcessSummaryTopic)
                resetProcessBaseline_.store(true);
            if (topic == NetworkTrafficTopic)
                resetNetworkBaseline_.store(true);
            if (topic == GpuTopic)
            {
                resetGpuBaseline_.store(true);
                closeGpuRequested_.store(false);
            }
            if (topic == StorageIoTopic)
            {
                resetStorageIoBaseline_.store(true);
                closeStorageIoRequested_.store(false);
            }
        }
        else
        {
            existing->second.interval = interval;
            existing->second.due = std::min(
                existing->second.due, now + interval);
        }
        ++configurationGeneration_;
        startWorker = !worker_.joinable();
    }
    if (startWorker)
    {
        worker_ = std::jthread([this](std::stop_token token) {
            WorkerMain(token);
        });
    }
    condition_.notify_all();
    return true;
}

bool WidgetSystemDataProvider::StopTopic(std::string_view topic)
{
    return StopTopic("widgets", topic);
}

bool WidgetSystemDataProvider::StopTopic(
    std::string_view consumer, std::string_view topic)
{
    std::scoped_lock lifecycleLock(lifecycleMutex_);
    if (system_control::SupportsTopic(topic)) return controls_->Unsubscribe(consumer, topic);
    bool removed = false;
    bool stopWorker = false;
    {
        std::scoped_lock lock(mutex_);
        const auto demand = demands_.find(std::string(topic));
        if (demand == demands_.end() ||
            demand->second.erase(std::string(consumer)) == 0)
            return false;
        if (!demand->second.empty())
        {
            auto interval = MaximumInterval;
            for (const auto& [id, value] : demand->second)
            {
                (void)id;
                interval = std::min(interval, value);
            }
            // Removing a consumer can only keep or lengthen the interval. Keep
            // the pending sample on time and use the new interval after it.
            schedules_.at(demand->first).interval = interval;
            return true;
        }
        demands_.erase(demand);
        removed = schedules_.erase(std::string(topic)) > 0;
        if (!removed) return false;
        semanticDebouncers_.erase(std::string(topic));
        resourceHistory_.Clear(topic);
        if (topic == MediaArtworkTopic) mediaArtwork_.reset();
        if (topic == ProcessSummaryTopic) processSummary_.reset();
        if (topic == CpuTopic) resetCpuBaseline_.store(true);
        if (topic == CpuTelemetryTopic)
        {
            cpuTelemetry_.reset();
            closeCpuTelemetryRequested_.store(true);
        }
        if (topic == ProcessSummaryTopic)
            resetProcessBaseline_.store(true);
        if (topic == NetworkTrafficTopic)
            resetNetworkBaseline_.store(true);
        if (topic == NetworkStatusTopic)
        {
            networkStatusDebouncer_.Reset();
            closeNetworkStatusRequested_.store(true);
        }
        if (topic == GpuTopic)
        {
            gpuDetails_.reset();
            closeGpuRequested_.store(true);
        }
        if (topic == GpuTelemetryTopic)
        {
            gpuTelemetry_.reset();
            closeGpuTelemetryRequested_.store(true);
            if (!schedules_.contains(std::string(GpuTopic))) closeGpuRequested_.store(true);
        }
        if (topic == StorageIoTopic)
            closeStorageIoRequested_.store(true);
        ++configurationGeneration_;
        stopWorker = schedules_.empty();
    }
    condition_.notify_all();
    if (stopWorker && worker_.joinable())
    {
        worker_.request_stop();
        condition_.notify_all();
        worker_.join();
    }
    return true;
}

void WidgetSystemDataProvider::RemoveConsumer(std::string_view consumer)
{
    controls_->RemoveConsumer(consumer);
    std::vector<std::string> topics;
    {
        std::scoped_lock lock(mutex_);
        for (const auto& [topic, consumers] : demands_)
            if (consumers.contains(std::string(consumer))) topics.push_back(topic);
    }
    for (const auto& topic : topics) (void)StopTopic(consumer, topic);
}

std::optional<std::chrono::milliseconds>
WidgetSystemDataProvider::EffectiveInterval(std::string_view topic) const
{
    if (system_control::SupportsTopic(topic)) return controls_->EffectiveInterval(topic);
    std::scoped_lock lock(mutex_);
    const auto schedule = schedules_.find(std::string(topic));
    if (schedule == schedules_.end()) return std::nullopt;
    return schedule->second.interval;
}

void WidgetSystemDataProvider::StopAll()
{
    std::scoped_lock lifecycleLock(lifecycleMutex_);
    controls_->StopAll();
    {
        std::scoped_lock lock(mutex_);
        schedules_.clear();
        resourceHistory_.Clear();
        demands_.clear();
        changedTopics_.clear();
        semanticDebouncers_.clear();
        networkStatusDebouncer_.Reset();
        mediaArtwork_.reset();
        processSummary_.reset();
        gpuDetails_.reset();
        gpuTelemetry_.reset();
        cpuTelemetry_.reset();
        ++configurationGeneration_;
    }
    resetCpuBaseline_.store(true);
    closeCpuTelemetryRequested_.store(true);
    resetProcessBaseline_.store(true);
    resetNetworkBaseline_.store(true);
    resetGpuBaseline_.store(true);
    closeGpuRequested_.store(true);
    resetStorageIoBaseline_.store(true);
    closeStorageIoRequested_.store(true);
    if (worker_.joinable())
    {
        worker_.request_stop();
        condition_.notify_all();
        worker_.join();
    }
    previousIdle_ = 0;
    previousKernel_ = 0;
    previousUser_ = 0;
    cpuTelemetrySampler_.Reset();
    previousProcessCpuTimes_.clear();
    previousProcessSample_ = {};
    networkTrafficSampler_.Reset();
    CloseGpuResources();
    CloseStorageIoQuery();
}

std::vector<WidgetResourcePoint> WidgetSystemDataProvider::ResourceHistory(
    std::string_view topic, std::string_view adapterId, WidgetHistoryWindow window) const
{
    std::scoped_lock lock(mutex_);
    return resourceHistory_.Read(topic, adapterId, window);
}

std::optional<WidgetCpuDataSnapshot>
WidgetSystemDataProvider::Cpu() const
{
    std::scoped_lock lock(mutex_);
    return cpu_;
}

std::optional<WidgetCpuTelemetryDataSnapshot> WidgetSystemDataProvider::CpuTelemetry() const
{
    std::scoped_lock lock(mutex_);
    return cpuTelemetry_;
}

std::optional<WidgetMemoryDataSnapshot>
WidgetSystemDataProvider::Memory() const
{
    std::scoped_lock lock(mutex_);
    return memory_;
}

std::optional<WidgetProcessSummaryDataSnapshot>
WidgetSystemDataProvider::ProcessSummary() const
{
    std::scoped_lock lock(mutex_);
    return processSummary_;
}

std::optional<WidgetPowerDataSnapshot>
WidgetSystemDataProvider::Power() const
{
    std::scoped_lock lock(mutex_);
    return power_;
}

std::optional<WidgetScreenTimeDataSnapshot>
WidgetSystemDataProvider::ScreenTime() const
{
    std::scoped_lock lock(mutex_);
    return screenTime_;
}

void WidgetSystemDataProvider::SetScreenTimeSampleSource(
    ScreenTimeSampleSource source)
{
    std::scoped_lock lock(mutex_);
    screenTimeSource_ = std::move(source);
}

WidgetScreenTimeAppDataSnapshot MakeScreenTimeAppSnapshot(
    std::string name, std::int64_t seconds, std::string_view identity)
{
    WidgetScreenTimeAppDataSnapshot result;
    result.name = std::move(name);
    result.seconds = seconds;
    if (const auto source = screen_time::LoadAppIcon(identity))
    {
        auto icon = std::make_shared<WidgetRuntimeImagePixels>();
        icon->width = source->width;
        icon->height = source->height;
        icon->stride = source->width * 4;
        icon->bgraPremultiplied = source->bgraPremultiplied;
        result.iconToken = MakeWidgetRuntimeImageToken("screen-time", *icon);
        result.icon = std::move(icon);
    }
    return result;
}

WidgetScreenTimeDataSnapshot WidgetSystemDataProvider::SampleScreenTime()
{
    ScreenTimeSampleSource source;
    {
        std::scoped_lock lock(mutex_);
        source = screenTimeSource_;
    }
    WidgetScreenTimeDataSnapshot snapshot;
    if (source) snapshot = source();
    else snapshot.error = "unavailable";
    snapshot.timestampMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    if (source) snapshot.available = true;
    return snapshot;
}

std::optional<WidgetNetworkStatusDataSnapshot>
WidgetSystemDataProvider::NetworkStatus() const
{
    std::scoped_lock lock(mutex_);
    return networkStatus_;
}

std::optional<WidgetNetworkTrafficDataSnapshot>
WidgetSystemDataProvider::NetworkTraffic() const
{
    std::scoped_lock lock(mutex_);
    return networkTraffic_;
}

std::optional<WidgetGpuDataSnapshot>
WidgetSystemDataProvider::Gpu(bool includeDetails) const
{
    std::scoped_lock lock(mutex_);
    return includeDetails ? gpuDetails_ : gpu_;
}

std::optional<WidgetGpuTelemetryDataSnapshot> WidgetSystemDataProvider::GpuTelemetry() const
{
    std::scoped_lock lock(mutex_);
    return gpuTelemetry_;
}

std::optional<WidgetStorageVolumesDataSnapshot>
WidgetSystemDataProvider::StorageVolumes() const
{
    std::scoped_lock lock(mutex_);
    return storageVolumes_;
}

std::optional<WidgetStorageIoDataSnapshot>
WidgetSystemDataProvider::StorageIo() const
{
    std::scoped_lock lock(mutex_);
    return storageIo_;
}

std::optional<WidgetDisplayTopologyDataSnapshot>
WidgetSystemDataProvider::DisplayTopology() const
{
    std::scoped_lock lock(mutex_);
    return displayTopology_;
}

std::optional<WidgetDisplayTopologyDataSnapshot>
WidgetSystemDataProvider::DisplayCurrent() const
{
    std::scoped_lock lock(mutex_);
    return displayCurrent_;
}

std::optional<WidgetAudioOutputDefaultDataSnapshot>
WidgetSystemDataProvider::AudioOutputDefault() const
{
    const auto state = controls_->Current(AudioOutputDefaultTopic); if (!state) return {};
    WidgetAudioOutputDefaultDataSnapshot result;
    result.available = state->available; result.error = state->error; result.timestampMs = state->timestampMs; result.revision = state->revision;
    result.id = system_control::json::String(state->value, "id"); result.name = system_control::json::String(state->value, "name");
    result.state = system_control::json::String(state->value, "state"); return result;
}

std::optional<WidgetAudioOutputVolumeDataSnapshot>
WidgetSystemDataProvider::AudioOutputVolume() const
{
    const auto state = controls_->Current(AudioOutputVolumeTopic); if (!state) return {};
    WidgetAudioOutputVolumeDataSnapshot result;
    result.available = state->available; result.error = state->error; result.timestampMs = state->timestampMs; result.revision = state->revision;
    result.endpointId = system_control::json::String(state->value, "endpointId"); result.volume = system_control::json::Numeric(state->value, "volume");
    result.muted = system_control::json::Flag(state->value, "muted"); return result;
}

std::optional<WidgetMediaSessionsDataSnapshot>
WidgetSystemDataProvider::MediaSessions() const
{
    std::scoped_lock lock(mutex_);
    return mediaSessions_;
}

std::optional<WidgetMediaCurrentDataSnapshot>
WidgetSystemDataProvider::MediaCurrent() const
{
    std::scoped_lock lock(mutex_);
    return mediaCurrent_;
}

std::optional<WidgetMediaTimelineDataSnapshot>
WidgetSystemDataProvider::MediaTimeline() const
{
    std::scoped_lock lock(mutex_);
    return mediaTimeline_;
}

std::optional<WidgetMediaArtworkDataSnapshot>
WidgetSystemDataProvider::MediaArtwork() const
{
    std::scoped_lock lock(mutex_);
    return mediaArtwork_;
}

std::vector<std::string>
WidgetSystemDataProvider::DrainChangedTopics()
{
    std::scoped_lock lock(mutex_);
    std::vector<std::string> result(
        changedTopics_.begin(), changedTopics_.end());
    changedTopics_.clear();
    const auto controls = controls_->DrainChangedTopics(); result.insert(result.end(), controls.begin(), controls.end());
    std::sort(result.begin(), result.end());
    return result;
}

bool WidgetSystemDataProvider::Running() const noexcept
{
    std::scoped_lock lock(lifecycleMutex_);
    return worker_.joinable() || controls_->ActiveTopicCount() != 0;
}

bool WidgetSystemDataProvider::GpuResourcesActive() const noexcept
{
    return gpuResourcesActive_.load();
}

bool WidgetSystemDataProvider::StorageIoResourcesActive() const noexcept
{
    return storageIoResourcesActive_.load();
}

std::size_t WidgetSystemDataProvider::ActiveTopicCount() const
{
    std::scoped_lock lock(mutex_);
    return schedules_.size() + controls_->ActiveTopicCount();
}

void WidgetSystemDataProvider::WorkerMain(std::stop_token stopToken)
{
    bool apartmentInitialized = false;
    try
    {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        apartmentInitialized = true;
    }
    catch (...)
    {
    }
    while (!stopToken.stop_requested())
    {
        if (closeCpuTelemetryRequested_.exchange(false))
            cpuTelemetrySampler_.Reset();
        if (closeGpuRequested_.exchange(false))
            CloseGpuResources();
        if (closeGpuTelemetryRequested_.exchange(false))
            gpuSampler_.ResetTelemetry();
        if (closeStorageIoRequested_.exchange(false))
            CloseStorageIoQuery();
        if (closeNetworkStatusRequested_.exchange(false))
            networkStatusCache_.reset();
        std::vector<std::string> dueTopics;
        {
            std::unique_lock lock(mutex_);
            while (schedules_.empty() && !stopToken.stop_requested())
            {
                const auto generation = configurationGeneration_;
                condition_.wait(lock, [&] {
                    return stopToken.stop_requested() ||
                        configurationGeneration_ != generation;
                });
            }
            if (stopToken.stop_requested()) break;

            const auto now = Clock::now();
            auto nextDue = Clock::time_point::max();
            for (auto& [topic, schedule] : schedules_)
            {
                if (now >= schedule.due)
                {
                    dueTopics.push_back(topic);
                    schedule.due = now + schedule.interval;
                }
                nextDue = std::min(nextDue, schedule.due);
            }
            if (dueTopics.empty())
            {
                const auto generation = configurationGeneration_;
                condition_.wait_until(lock, nextDue, [&] {
                    return stopToken.stop_requested() ||
                        configurationGeneration_ != generation;
                });
                continue;
            }
        }

        MediaTopicsDue media{};
        for (const std::string& topic : dueTopics)
        {
            if (stopToken.stop_requested()) break;
            if (topic == CpuTopic)
                PublishCpu(SampleCpu());
            else if (topic == CpuTelemetryTopic)
                PublishCpuTelemetry({cpuTelemetrySampler_.Sample(), TimestampMilliseconds()});
            else if (topic == MemoryTopic)
                PublishMemory(SampleMemory());
            else if (topic == ProcessSummaryTopic)
                PublishProcessSummary(SampleProcessSummary());
            else if (topic == PowerTopic)
                PublishPower(SamplePower());
            else if (topic == ScreenTimeTopic)
                PublishScreenTime(SampleScreenTime());
            else if (topic == NetworkStatusTopic)
                PublishNetworkStatus(SampleNetworkStatus());
            else if (topic == NetworkTrafficTopic)
                PublishNetworkTraffic(SampleNetworkTraffic());
            else if (topic == GpuTopic)
                PublishGpu(SampleGpu());
            else if (topic == GpuTelemetryTopic)
                PublishGpuTelemetry(gpuSampler_.SampleTelemetry());
            else if (topic == StorageVolumesTopic)
                PublishStorageVolumes(SampleStorageVolumes());
            else if (topic == StorageIoTopic)
                PublishStorageIo(SampleStorageIo());
            else if (topic == DisplayTopologyTopic)
                PublishDisplayTopology(SampleDisplayTopology());
            else if (topic == DisplayCurrentTopic)
                PublishDisplayCurrent(SampleDisplayTopology());
            else if (topic == MediaSessionsTopic)
                media.sessions = true;
            else if (topic == MediaCurrentTopic)
                media.current = true;
            else if (topic == MediaTimelineTopic)
                media.timeline = true;
            else if (topic == MediaArtworkTopic)
                media.artwork = true;
        }
        if ((media.sessions || media.current || media.timeline || media.artwork) && !stopToken.stop_requested())
        {
            const auto snapshot = SampleMediaSessions(media, stopToken);
            if (stopToken.stop_requested()) break;
            if (media.sessions)
                PublishMediaSessions(snapshot);
            if (media.current)
                PublishMediaCurrent(snapshot);
            if (media.timeline)
                PublishMediaTimeline(snapshot);
            if (media.artwork)
                PublishMediaArtwork(snapshot);
        }
    }
    cpuTelemetrySampler_.Reset();
    CloseGpuResources();
    CloseStorageIoQuery();
    networkStatusCache_.reset();
    if (apartmentInitialized)
        winrt::uninit_apartment();
}

const std::string& WidgetSystemDataProvider::CpuModelName()
{
    static const std::string name = CpuName();
    return name;
}

WidgetCpuDataSnapshot WidgetSystemDataProvider::SampleCpu()
{
    performance::Scope performanceScope("shared.system", "SampleCpu");
    WidgetCpuDataSnapshot snapshot;
    snapshot.timestampMs = TimestampMilliseconds();
    SYSTEM_INFO systemInfo{};
    GetNativeSystemInfo(&systemInfo);
    snapshot.logicalProcessors = systemInfo.dwNumberOfProcessors;
    snapshot.name = CpuModelName();

    if (resetCpuBaseline_.exchange(false))
    {
        previousIdle_ = 0;
        previousKernel_ = 0;
        previousUser_ = 0;
    }
    FILETIME idle{}, kernel{}, user{};
    if (!GetSystemTimes(&idle, &kernel, &user))
    {
        snapshot.error = "CPU sampling failed";
        return snapshot;
    }
    const auto idleValue = FileTimeValue(idle);
    const auto kernelValue = FileTimeValue(kernel);
    const auto userValue = FileTimeValue(user);
    if (previousKernel_ != 0)
    {
        const auto totalDelta =
            (kernelValue - previousKernel_) +
            (userValue - previousUser_);
        const auto idleDelta = idleValue - previousIdle_;
        if (totalDelta > 0 && totalDelta >= idleDelta)
        {
            snapshot.available = true;
            snapshot.warmingUp = false;
            snapshot.usagePercent = std::clamp(
                100.0 * static_cast<double>(totalDelta - idleDelta) /
                    static_cast<double>(totalDelta),
                0.0, 100.0);
        }
    }
    previousIdle_ = idleValue;
    previousKernel_ = kernelValue;
    previousUser_ = userValue;
    return snapshot;
}

WidgetMemoryDataSnapshot WidgetSystemDataProvider::SampleMemory()
{
    performance::Scope performanceScope("shared.system", "SampleMemory");
    WidgetMemoryDataSnapshot snapshot;
    snapshot.timestampMs = TimestampMilliseconds();
    MEMORYSTATUSEX status{ sizeof(status) };
    if (!GlobalMemoryStatusEx(&status))
    {
        snapshot.error = "Memory sampling failed";
        return snapshot;
    }
    snapshot.totalBytes = status.ullTotalPhys;
    snapshot.freeBytes = status.ullAvailPhys;
    snapshot.usedBytes = snapshot.totalBytes - snapshot.freeBytes;
    PERFORMANCE_INFORMATION performance{};
    performance.cb = sizeof(performance);
    if (!K32GetPerformanceInfo(&performance, sizeof(performance)))
    {
        snapshot.error = "Memory commit sampling failed";
        return snapshot;
    }
    const std::uint64_t pageSize = static_cast<std::uint64_t>(
        performance.PageSize);
    snapshot.commitLimitBytes = static_cast<std::uint64_t>(
        performance.CommitLimit) * pageSize;
    snapshot.commitUsedBytes = static_cast<std::uint64_t>(
        performance.CommitTotal) * pageSize;
    snapshot.commitAvailableBytes = snapshot.commitLimitBytes >=
            snapshot.commitUsedBytes
        ? snapshot.commitLimitBytes - snapshot.commitUsedBytes : 0;
    snapshot.usagePercent = static_cast<double>(status.dwMemoryLoad);
    snapshot.available = true;
    return snapshot;
}

WidgetProcessSummaryDataSnapshot
WidgetSystemDataProvider::SampleProcessSummary()
{
    performance::Scope performanceScope("shared.system", "SampleProcessSummary");
    WidgetProcessSummaryDataSnapshot snapshot;
    snapshot.timestampMs = TimestampMilliseconds();
    const auto sampleTime = Clock::now();
    if (resetProcessBaseline_.exchange(false))
    {
        previousProcessCpuTimes_.clear();
        previousProcessSample_ = {};
    }

    const HANDLE processSnapshot = CreateToolhelp32Snapshot(
        TH32CS_SNAPPROCESS, 0);
    if (processSnapshot == INVALID_HANDLE_VALUE)
    {
        snapshot.warmingUp = false;
        snapshot.error = "processEnumerationFailed";
        return snapshot;
    }

    SYSTEM_INFO systemInfo{};
    GetNativeSystemInfo(&systemInfo);
    const double logicalProcessors = static_cast<double>(
        std::max<DWORD>(1, systemInfo.dwNumberOfProcessors));
    const bool hasBaseline =
        previousProcessSample_.time_since_epoch().count() != 0 &&
        sampleTime > previousProcessSample_;
    const double elapsedHundredNanoseconds = hasBaseline
        ? std::chrono::duration<double>(
            sampleTime - previousProcessSample_).count() *
            10000000.0 * logicalProcessors
        : 0.0;
    std::unordered_map<std::string, std::uint64_t> nextCpuTimes;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(processSnapshot, &entry))
    {
        CloseHandle(processSnapshot);
        snapshot.warmingUp = false;
        snapshot.error = "processEnumerationFailed";
        return snapshot;
    }
    do
    {
        const HANDLE process = OpenProcess(
            PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ,
            FALSE, entry.th32ProcessID);
        if (!process) continue;

        FILETIME creation{}, exit{}, kernel{}, user{};
        PROCESS_MEMORY_COUNTERS_EX memory{};
        memory.cb = sizeof(memory);
        const bool timesAvailable = GetProcessTimes(process, &creation,
            &exit, &kernel, &user) != FALSE;
        const bool memoryAvailable = K32GetProcessMemoryInfo(process,
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
            sizeof(memory)) != FALSE;
        CloseHandle(process);
        if (!timesAvailable || !memoryAvailable) continue;

        const std::string name = WideToUtf8(entry.szExeFile);
        if (name.empty()) continue;
        const std::uint64_t creationValue = FileTimeValue(creation);
        const std::string id = OpaqueProcessId(
            entry.th32ProcessID, creationValue);
        const std::uint64_t cpuTime =
            FileTimeValue(kernel) + FileTimeValue(user);
        double cpuPercent = 0.0;
        if (hasBaseline && elapsedHundredNanoseconds > 0.0)
        {
            const auto previous = previousProcessCpuTimes_.find(id);
            if (previous != previousProcessCpuTimes_.end() &&
                cpuTime >= previous->second)
            {
                cpuPercent = std::clamp(
                    100.0 * static_cast<double>(
                        cpuTime - previous->second) /
                        elapsedHundredNanoseconds,
                    0.0, 100.0);
            }
        }
        nextCpuTimes.emplace(id, cpuTime);
        snapshot.processes.push_back({ id, name, cpuPercent,
            static_cast<std::uint64_t>(memory.WorkingSetSize),
            static_cast<std::uint64_t>(memory.PrivateUsage) });
    } while (Process32NextW(processSnapshot, &entry));
    CloseHandle(processSnapshot);

    previousProcessCpuTimes_ = std::move(nextCpuTimes);
    previousProcessSample_ = sampleTime;
    snapshot.observedCount = snapshot.processes.size();
    std::sort(snapshot.processes.begin(), snapshot.processes.end(),
        [](const auto& left, const auto& right) {
            if (left.cpuPercent != right.cpuPercent)
                return left.cpuPercent > right.cpuPercent;
            if (left.privateBytes != right.privateBytes)
                return left.privateBytes > right.privateBytes;
            if (left.workingSetBytes != right.workingSetBytes)
                return left.workingSetBytes > right.workingSetBytes;
            return left.id < right.id;
        });
    if (snapshot.processes.size() > MaximumProcessSummaryEntries)
    {
        snapshot.processes.resize(MaximumProcessSummaryEntries);
        snapshot.truncated = true;
    }
    snapshot.available = true;
    snapshot.warmingUp = !hasBaseline;
    return snapshot;
}

WidgetPowerDataSnapshot WidgetSystemDataProvider::SamplePower()
{
    performance::Scope performanceScope("shared.system", "SamplePower");
    WidgetPowerDataSnapshot snapshot;
    snapshot.timestampMs = TimestampMilliseconds();
    SYSTEM_POWER_STATUS status{};
    if (!GetSystemPowerStatus(&status))
    {
        snapshot.error = "Power sampling failed";
        return snapshot;
    }
    const auto state = DecodeSystemPowerStatus(status.BatteryFlag,
        status.ACLineStatus, status.BatteryLifePercent, status.SystemStatusFlag);
    snapshot.acPower = state.onAC.value_or(false);
    snapshot.charging = state.charging.value_or(false);
    snapshot.saver = state.saver;
    if (state.batteryPresent == false)
    {
        snapshot.error = "notPresent";
        return snapshot;
    }
    if (!state.batteryPercent)
    {
        snapshot.error = "temporarilyUnavailable";
        return snapshot;
    }
    snapshot.available = true;
    snapshot.batteryPercent = *state.batteryPercent;
    if (status.BatteryLifeTime != static_cast<DWORD>(-1))
    {
        snapshot.estimatedRemainingSeconds =
            static_cast<std::int64_t>(status.BatteryLifeTime);
    }
    snapshot.battery = system_control::ReadSystemBatteryDetails();
    return snapshot;
}

WidgetNetworkStatusDataSnapshot
WidgetSystemDataProvider::SampleNetworkStatus()
{
    performance::Scope performanceScope("shared.system", "SampleNetworkStatus");
    if (!networkStatusCache_)
        networkStatusCache_ = std::make_shared<NetworkStatusCache>();
    auto& cache = *networkStatusCache_;
    const auto generation = cache.generation->load(std::memory_order_acquire);
    if (!cache.snapshot || cache.refresh.Due(Clock::now(), generation, cache.notificationsAvailable))
    {
        cache.snapshot = QueryNetworkStatus();
        cache.refresh.Complete(Clock::now(), generation,
            cache.snapshot->available && cache.snapshot->error.empty());
        performance::Value("shared.system", "network.status.query", {}, 1);
    }
    else
        performance::Value("shared.system", "network.status.cached", {}, 1);
    // Sampling/delivery cadence, timestamps and the two-sample state debounce
    // remain unchanged. Only the expensive OS query uses the event cache.
    auto snapshot = *cache.snapshot;
    snapshot.timestampMs = TimestampMilliseconds();
    return snapshot;
}

WidgetNetworkStatusDataSnapshot WidgetSystemDataProvider::QueryNetworkStatus()
{
    performance::Scope performanceScope("shared.system", "network.status.query");
    using namespace winrt::Windows::Networking::Connectivity;
    WidgetNetworkStatusDataSnapshot snapshot;
    snapshot.timestampMs = TimestampMilliseconds();
    try
    {
        ConnectionProfile selected{ nullptr };
        int selectedRank = -1;
        NetworkConnectivityLevel selectedConnectivity = NetworkConnectivityLevel::None;
        std::string selectedTransport = "unknown";
        struct ProfileDetails
        {
            winrt::guid adapterId;
            int rank;
            std::string connectivity, name;
        };
        std::vector<ProfileDetails> profileDetails;
        const auto profiles = NetworkInformation::GetConnectionProfiles();
        for (const auto& profile : profiles)
        {
            // WinRT properties can cross a service boundary. Read each once,
            // rather than repeating them for every IP Helper interface.
            const auto level = profile.GetNetworkConnectivityLevel();
            const int rank = ConnectivityRank(level);
            const auto adapter = profile.NetworkAdapter();
            if (adapter)
                profileDetails.push_back({adapter.NetworkAdapterId(), rank,
                    ConnectivityName(level), winrt::to_string(profile.ProfileName())});
            if (rank > selectedRank)
            {
                selected = profile;
                selectedRank = rank;
                selectedConnectivity = level;
                selectedTransport = adapter ? TransportName(adapter.IanaInterfaceType()) : "unknown";
            }
        }
        snapshot.available = true;
        // Hover details describe connected network profiles, as the system
        // tray does. The interface table also contains every NDIS filter and
        // miniport; those driver layers are not independent user connections.
        for (const auto& profile : profileDetails)
        {
            if (profile.name.empty()) continue;
            NET_LUID luid{};
            const GUID& adapterId = profile.adapterId;
            if (ConvertInterfaceGuidToLuid(&adapterId, &luid) != NO_ERROR) continue;
            const auto existing = std::find_if(snapshot.connections.begin(), snapshot.connections.end(),
                [&](const auto& connection) { return connection.interfaceId == luid.Value; });
            if (existing == snapshot.connections.end())
                snapshot.connections.push_back({luid.Value, profile.name, profile.connectivity});
            else if (profile.rank > (existing->connectivity == "internet" ? 2 : existing->connectivity == "local" ? 1 : 0))
                *existing = {luid.Value, profile.name, profile.connectivity};
        }
        std::stable_sort(snapshot.connections.begin(), snapshot.connections.end(),
            [](const auto& left, const auto& right) {
                const int leftRank = left.connectivity == "internet" ? 2 : left.connectivity == "local" ? 1 : 0;
                const int rightRank = right.connectivity == "internet" ? 2 : right.connectivity == "local" ? 1 : 0;
                return leftRank > rightRank;
            });
        if (!selected)
            return snapshot;

        snapshot.connectivity = ConnectivityName(selectedConnectivity);
        snapshot.transport = std::move(selectedTransport);
        const auto cost = selected.GetConnectionCost();
        if (cost)
        {
            const auto type = cost.NetworkCostType();
            snapshot.costKnown = type != NetworkCostType::Unknown;
            snapshot.metered = type == NetworkCostType::Fixed ||
                type == NetworkCostType::Variable;
            snapshot.roaming = cost.Roaming();
            snapshot.overLimit = cost.OverDataLimit();
        }
    }
    catch (const winrt::hresult_error& error)
    {
        snapshot.error = "Network status sampling failed: " +
            winrt::to_string(error.message());
    }
    catch (...)
    {
        snapshot.error = "Network status sampling failed";
    }
    return snapshot;
}

WidgetNetworkTrafficDataSnapshot
WidgetSystemDataProvider::SampleNetworkTraffic()
{
    performance::Scope performanceScope("shared.system", "SampleNetworkTraffic");
    WidgetNetworkTrafficDataSnapshot snapshot;
    snapshot.timestampMs = TimestampMilliseconds();
    const auto sampleTime = Clock::now();
    if (resetNetworkBaseline_.exchange(false))
        networkTrafficSampler_.Reset();

    PMIB_IF_TABLE2 table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR || !table)
    {
        networkTrafficSampler_.Reset();
        snapshot.error = "Network traffic sampling failed";
        return snapshot;
    }
    std::vector<WidgetNetworkInterfaceCounters> interfaces;
    interfaces.reserve(table->NumEntries);
    for (ULONG index = 0; index < table->NumEntries; ++index)
    {
        const auto& row = table->Table[index];
        if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK ||
            row.InterfaceAndOperStatusFlags.FilterInterface ||
            row.OperStatus != IfOperStatusUp ||
            row.MediaConnectState != MediaConnectStateConnected)
            continue;
        interfaces.push_back({ row.InterfaceLuid.Value,
            row.InOctets, row.OutOctets, WideToUtf8(row.Alias) });
    }
    FreeMibTable(table);

    auto traffic = networkTrafficSampler_.Sample(interfaces, sampleTime);
    snapshot.available = !traffic.warmingUp;
    snapshot.connected = traffic.connected;
    snapshot.warmingUp = traffic.warmingUp;
    snapshot.receivedBytes = traffic.receivedBytes;
    snapshot.sentBytes = traffic.sentBytes;
    snapshot.downloadBytesPerSecond = traffic.downloadBytesPerSecond;
    snapshot.uploadBytesPerSecond = traffic.uploadBytesPerSecond;
    snapshot.observedReceivedBytes = traffic.observedReceivedBytes;
    snapshot.observedSentBytes = traffic.observedSentBytes;
    snapshot.interfaces = std::move(traffic.interfaces);
    return snapshot;
}

void WidgetSystemDataProvider::CloseGpuResources()
{
    gpuSampler_.Reset();
    gpuResourcesActive_.store(false);
}

WidgetGpuDataSnapshot WidgetSystemDataProvider::SampleGpu()
{
    performance::Scope performanceScope("shared.system", "SampleGpu");
    if (gpuSampleSource_) return gpuSampleSource_(resetGpuBaseline_.exchange(false));
    auto snapshot = gpuSampler_.Sample(resetGpuBaseline_.exchange(false), false, true);
    gpuResourcesActive_.store(gpuSampler_.Active());
    return snapshot;
}

WidgetStorageVolumesDataSnapshot
WidgetSystemDataProvider::SampleStorageVolumes()
{
    performance::Scope performanceScope("shared.system", "SampleStorageVolumes");
    WidgetStorageVolumesDataSnapshot snapshot;
    snapshot.timestampMs = TimestampMilliseconds();
    const DWORD required = GetLogicalDriveStringsW(0, nullptr);
    if (required == 0)
    {
        snapshot.error = "volume enumeration failed";
        return snapshot;
    }
    std::vector<wchar_t> roots(static_cast<std::size_t>(required) + 1, L'\0');
    const DWORD copied = GetLogicalDriveStringsW(
        static_cast<DWORD>(roots.size()), roots.data());
    if (copied == 0 || copied >= roots.size())
    {
        snapshot.error = "volume enumeration failed";
        return snapshot;
    }

    for (const wchar_t* root = roots.data(); *root;
        root += wcslen(root) + 1)
    {
        // GetDriveTypeW can synchronously wait for a disconnected mapped
        // network drive. QueryDosDevice is local-only, so identify redirector
        // mappings before asking the filesystem for any drive metadata.
        const UINT driveType = IsMappedNetworkRoot(root)
            ? DRIVE_REMOTE : GetDriveTypeW(root);
        if (driveType == DRIVE_NO_ROOT_DIR)
            continue;
        ULARGE_INTEGER available{};
        ULARGE_INTEGER capacity{};
        ULARGE_INTEGER free{};
        const bool queryCapacity = driveType != DRIVE_REMOTE &&
            driveType != DRIVE_CDROM && driveType != DRIVE_UNKNOWN;
        const bool capacityAvailable = queryCapacity &&
            GetDiskFreeSpaceExW(root, &available, &capacity, &free) != FALSE;

        wchar_t label[MAX_PATH + 1]{};
        DWORD fileSystemFlags = 0;
        const bool volumeInfoAvailable = capacityAvailable &&
            GetVolumeInformationW(
            root, label, static_cast<DWORD>(std::size(label)), nullptr,
            nullptr, &fileSystemFlags, nullptr, 0) != FALSE;
        std::wstring displayName = label;
        if (displayName.empty())
        {
            displayName = root;
            while (!displayName.empty() &&
                (displayName.back() == L'\\' || displayName.back() == L'/'))
            {
                displayName.pop_back();
            }
        }
        WidgetStorageVolumeDataSnapshot volume;
        volume.id = OpaqueVolumeId(root, capacityAvailable);
        volume.displayName = WideToUtf8(displayName.c_str());
        volume.mountPoint = WideToUtf8(root);
        volume.kind = DriveKind(driveType);
        volume.capacityBytes = capacity.QuadPart;
        volume.freeBytes = available.QuadPart;
        volume.capacityAvailable = capacityAvailable;
        volume.removable = driveType == DRIVE_REMOVABLE;
        volume.readOnly = driveType == DRIVE_CDROM ||
            (volumeInfoAvailable &&
                (fileSystemFlags & FILE_READ_ONLY_VOLUME) != 0);
        snapshot.volumes.push_back(std::move(volume));
    }
    snapshot.available = true;
    return snapshot;
}

namespace
{
void ReadDiskCounters(void* counter, const auto& consume)
{
    if (!counter) return;
    DWORD bytes = 0, count = 0;
    const auto handle = reinterpret_cast<HCOUNTER>(counter);
    if (PdhGetFormattedCounterArrayW(handle, PDH_FMT_DOUBLE, &bytes, &count, nullptr) != PDH_MORE_DATA ||
        bytes == 0 || bytes > 1024 * 1024)
        return;
    std::vector<std::byte> buffer(bytes);
    auto* items = reinterpret_cast<PPDH_FMT_COUNTERVALUE_ITEM_W>(buffer.data());
    if (PdhGetFormattedCounterArrayW(handle, PDH_FMT_DOUBLE, &bytes, &count, items) != ERROR_SUCCESS)
        return;
    for (DWORD index = 0; index < count; ++index)
    {
        const auto& item = items[index];
        if (item.szName && (item.FmtValue.CStatus == PDH_CSTATUS_VALID_DATA ||
                item.FmtValue.CStatus == PDH_CSTATUS_NEW_DATA) &&
            std::isfinite(item.FmtValue.doubleValue) && item.FmtValue.doubleValue >= 0.0)
            consume(std::wstring_view(item.szName), item.FmtValue.doubleValue);
    }
}

// Read display metadata through the same query-only handle as the sensor.
// A physical disk may host several volumes. Never infer its size from drive letters.
void ReadDiskIdentity(HANDLE device, std::string& model, std::optional<std::uint64_t>& capacity)
{
    DWORD bytes = 0;
    DISK_GEOMETRY_EX geometry{};
    if (DeviceIoControl(device, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &geometry, sizeof(geometry),
            &bytes, nullptr) && bytes >= offsetof(DISK_GEOMETRY_EX, Data) && geometry.DiskSize.QuadPart > 0)
        capacity = static_cast<std::uint64_t>(geometry.DiskSize.QuadPart);
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    alignas(STORAGE_DEVICE_DESCRIPTOR) std::array<std::byte, 4096> buffer{};
    if (!DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
            buffer.data(), static_cast<DWORD>(buffer.size()), &bytes, nullptr) ||
        bytes < offsetof(STORAGE_DEVICE_DESCRIPTOR, RawDeviceProperties)) return;
    const auto& descriptor = *reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buffer.data());
    const auto limit = std::min<std::size_t>({bytes, descriptor.Size, buffer.size()});
    const auto offset = descriptor.ProductIdOffset;
    if (offset < offsetof(STORAGE_DEVICE_DESCRIPTOR, RawDeviceProperties) || offset >= limit) return;
    auto product = std::string_view(reinterpret_cast<const char*>(buffer.data() + offset), limit - offset);
    const auto end = product.find('\0');
    if (end == product.npos) return;
    product = product.substr(0, end);
    while (!product.empty() && product.front() == ' ') product.remove_prefix(1);
    while (!product.empty() && product.back() == ' ') product.remove_suffix(1);
    if (std::all_of(product.begin(), product.end(), [](unsigned char c) { return c >= 32 && c < 127; }))
        model.assign(product);
}

std::optional<double> ReadDiskTemperature(std::wstring_view instance, bool refreshIdentity,
    std::string& model, std::optional<std::uint64_t>& capacity)
{
    const auto end = instance.find_first_not_of(L"0123456789");
    if (instance.empty() || end == 0 || (end != instance.npos && instance[end] != L' '))
        return std::nullopt;
    const std::wstring path = L"\\\\.\\PhysicalDrive" + std::wstring(instance.substr(0, end));
    const auto device = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (device == INVALID_HANDLE_VALUE) return std::nullopt;
    struct HandleCloser { HANDLE value; ~HandleCloser() { CloseHandle(value); } } closer{device};
    if (refreshIdentity) ReadDiskIdentity(device, model, capacity);
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceTemperatureProperty;
    query.QueryType = PropertyStandardQuery;
    alignas(STORAGE_TEMPERATURE_DATA_DESCRIPTOR) std::array<std::byte, 4096> buffer{};
    DWORD bytes = 0;
    const bool read = DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
        buffer.data(), static_cast<DWORD>(buffer.size()), &bytes, nullptr) != FALSE;
    constexpr auto headerBytes = offsetof(STORAGE_TEMPERATURE_DATA_DESCRIPTOR, TemperatureInfo);
    if (!read || bytes < headerBytes) return std::nullopt;
    const auto* result = reinterpret_cast<const STORAGE_TEMPERATURE_DATA_DESCRIPTOR*>(buffer.data());
    const auto count = std::min<std::size_t>(result->InfoCount,
        (bytes - headerBytes) / sizeof(STORAGE_TEMPERATURE_INFO));
    std::optional<double> temperature;
    for (std::size_t index = 0; index < count; ++index)
    {
        const auto& sensor = result->TemperatureInfo[index];
        if (sensor.Temperature < -50 || sensor.Temperature > 150) continue;
        if (sensor.Index == 0) return sensor.Temperature;
        if (!temperature) temperature = sensor.Temperature;
    }
    return temperature;
}
}

bool WidgetSystemDataProvider::InitializeStorageIoQuery()
{
    CloseStorageIoQuery();
    HQUERY query = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS)
        return false;
    HCOUNTER readCounter = nullptr;
    HCOUNTER writeCounter = nullptr;
    HCOUNTER busyCounter = nullptr;
    const bool countersAdded =
        PdhAddEnglishCounterW(query,
            L"\\PhysicalDisk(_Total)\\Disk Read Bytes/sec",
            0, &readCounter) == ERROR_SUCCESS &&
        PdhAddEnglishCounterW(query,
            L"\\PhysicalDisk(_Total)\\Disk Write Bytes/sec",
            0, &writeCounter) == ERROR_SUCCESS &&
        PdhAddEnglishCounterW(query,
            L"\\PhysicalDisk(*)\\% Idle Time",
            0, &busyCounter) == ERROR_SUCCESS;
    HCOUNTER diskReadCounter = nullptr;
    HCOUNTER diskWriteCounter = nullptr;
    if (countersAdded)
    {
        PdhAddEnglishCounterW(query, L"\\PhysicalDisk(*)\\Disk Read Bytes/sec", 0, &diskReadCounter);
        PdhAddEnglishCounterW(query, L"\\PhysicalDisk(*)\\Disk Write Bytes/sec", 0, &diskWriteCounter);
    }
    if (!countersAdded || PdhCollectQueryData(query) != ERROR_SUCCESS)
    {
        if (busyCounter) PdhRemoveCounter(busyCounter);
        if (writeCounter) PdhRemoveCounter(writeCounter);
        if (readCounter) PdhRemoveCounter(readCounter);
        PdhCloseQuery(query);
        return false;
    }
    storageIoQuery_ = query;
    storageReadCounter_ = readCounter;
    storageWriteCounter_ = writeCounter;
    storageBusyCounter_ = busyCounter;
    storagePerDiskReadCounter_ = diskReadCounter;
    storagePerDiskWriteCounter_ = diskWriteCounter;
    storageIoResourcesActive_.store(true);
    return true;
}

void WidgetSystemDataProvider::CloseStorageIoQuery()
{
    if (storageBusyCounter_)
    {
        PdhRemoveCounter(reinterpret_cast<HCOUNTER>(storageBusyCounter_));
        storageBusyCounter_ = nullptr;
    }
    if (storageWriteCounter_)
    {
        PdhRemoveCounter(reinterpret_cast<HCOUNTER>(storageWriteCounter_));
        storageWriteCounter_ = nullptr;
    }
    if (storageReadCounter_)
    {
        PdhRemoveCounter(reinterpret_cast<HCOUNTER>(storageReadCounter_));
        storageReadCounter_ = nullptr;
    }
    if (storageIoQuery_)
    {
        PdhCloseQuery(reinterpret_cast<HQUERY>(storageIoQuery_));
        storageIoQuery_ = nullptr;
    }
    storagePerDiskReadCounter_ = nullptr;
    storagePerDiskWriteCounter_ = nullptr;
    diskMetadata_.clear();
    nextStorageTemperatureSample_ = {};
    storageIoResourcesActive_.store(false);
}

WidgetStorageIoDataSnapshot WidgetSystemDataProvider::SampleStorageIo()
{
    performance::Scope performanceScope("shared.system", "SampleStorageIo");
    WidgetStorageIoDataSnapshot snapshot;
    snapshot.timestampMs = TimestampMilliseconds();
    const bool initializeQuery = resetStorageIoBaseline_.exchange(false) ||
        !storageIoQuery_ || !storageReadCounter_ ||
        !storageWriteCounter_ || !storageBusyCounter_;
    if (initializeQuery)
    {
        if (!InitializeStorageIoQuery())
        {
            snapshot.available = false;
            snapshot.warmingUp = false;
            snapshot.error = "storage I/O sampling unavailable";
        }
        return snapshot;
    }
    if (PdhCollectQueryData(
            reinterpret_cast<HQUERY>(storageIoQuery_)) != ERROR_SUCCESS)
    {
        snapshot.available = false;
        snapshot.warmingUp = false;
        snapshot.error = "storage I/O sampling failed";
        return snapshot;
    }

    const auto readCounter = [](void* handle, double& value) {
        PDH_FMT_COUNTERVALUE formatted{};
        DWORD type = 0;
        if (PdhGetFormattedCounterValue(reinterpret_cast<HCOUNTER>(handle),
                PDH_FMT_DOUBLE, &type, &formatted) != ERROR_SUCCESS ||
            (formatted.CStatus != PDH_CSTATUS_VALID_DATA &&
                formatted.CStatus != PDH_CSTATUS_NEW_DATA))
            return false;
        value = formatted.doubleValue;
        return std::isfinite(value) && value >= 0.0;
    };
    double readBytes = 0.0;
    double writeBytes = 0.0;
    WidgetStorageBusyAccumulator busy;
    std::map<std::wstring, WidgetPhysicalDiskDataSnapshot, std::less<>> disks;
    const auto isDisk = [](std::wstring_view name) {
        return !name.empty() && name.front() >= L'0' && name.front() <= L'9';
    };
    ReadDiskCounters(storageBusyCounter_, [&](std::wstring_view name, double value) {
        busy.AddIdleSample(name, value);
        if (isDisk(name)) disks[std::wstring(name)].busyPercent = 100.0 - std::min(value, 100.0);
    });
    ReadDiskCounters(storagePerDiskReadCounter_, [&](std::wstring_view name, double value) {
        if (isDisk(name) && value < static_cast<double>((std::numeric_limits<std::int64_t>::max)()))
            disks[std::wstring(name)].readBytesPerSecond = static_cast<std::uint64_t>(value);
    });
    ReadDiskCounters(storagePerDiskWriteCounter_, [&](std::wstring_view name, double value) {
        if (isDisk(name) && value < static_cast<double>((std::numeric_limits<std::int64_t>::max)()))
            disks[std::wstring(name)].writeBytesPerSecond = static_cast<std::uint64_t>(value);
    });
    const auto now = Clock::now();
    std::erase_if(diskMetadata_, [&](const auto& item) { return !disks.contains(item.first); });
    snapshot.temperaturesSampled = now >= nextStorageTemperatureSample_ ||
        std::any_of(disks.begin(), disks.end(), [&](const auto& item) { return !diskMetadata_.contains(item.first); });
    if (snapshot.temperaturesSampled)
    {
        for (const auto& entry : disks)
        {
            auto& metadata = diskMetadata_[entry.first];
            const bool refresh = now >= metadata.refresh;
            if (refresh)
            {
                metadata = {};
                metadata.refresh = now + std::chrono::minutes(1);
            }
            metadata.temperature = ReadDiskTemperature(entry.first, refresh, metadata.model, metadata.capacityBytes);
        }
        nextStorageTemperatureSample_ = now + std::chrono::seconds(10);
    }
    for (auto& [name, disk] : disks)
    {
        disk.name = WideToUtf8(name.c_str());
        disk.id = disk.name.substr(0, disk.name.find_first_not_of("0123456789"));
        const auto& metadata = diskMetadata_.at(name);
        disk.temperatureCelsius = metadata.temperature;
        disk.model = metadata.model;
        disk.capacityBytes = metadata.capacityBytes;
        snapshot.disks.push_back(std::move(disk));
    }
    const auto busyPercent = busy.BusyPercent();
    if (!readCounter(storageReadCounter_, readBytes) ||
        !readCounter(storageWriteCounter_, writeBytes) ||
        !busyPercent)
    {
        snapshot.available = false;
        snapshot.warmingUp = false;
        snapshot.error = "storage I/O counters unavailable";
        return snapshot;
    }
    snapshot.readBytesPerSecond = static_cast<std::uint64_t>(
        std::max(0.0, readBytes));
    snapshot.writeBytesPerSecond = static_cast<std::uint64_t>(
        std::max(0.0, writeBytes));
    snapshot.busyPercent = *busyPercent;
    snapshot.available = true;
    snapshot.warmingUp = false;
    return snapshot;
}

WidgetDisplayTopologyDataSnapshot
WidgetSystemDataProvider::SampleDisplayTopology()
{
    performance::Scope performanceScope("shared.system", "SampleDisplayTopology");
    struct EnumContext
    {
        WidgetDisplayTopologyDataSnapshot* snapshot = nullptr;
        const std::unordered_map<std::wstring,
            DisplayTargetMetadata>* metadata = nullptr;
    };

    WidgetDisplayTopologyDataSnapshot snapshot;
    snapshot.timestampMs = TimestampMilliseconds();
    const auto metadata = LoadDisplayTargetMetadata();
    EnumContext context{ &snapshot, &metadata };
    const auto callback = [](HMONITOR monitor, HDC, LPRECT,
                              LPARAM parameter) -> BOOL {
        auto* context = reinterpret_cast<EnumContext*>(parameter);
        if (!context || !context->snapshot) return FALSE;
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) return TRUE;

        WidgetDisplayDataSnapshot display;
        display.id = OpaqueDisplayId(info.szDevice);
        display.name = WideToUtf8(info.szDevice);
        display.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
        display.pixelBounds = { info.rcMonitor.left, info.rcMonitor.top,
            info.rcMonitor.right - info.rcMonitor.left,
            info.rcMonitor.bottom - info.rcMonitor.top };
        display.pixelWorkArea = { info.rcWork.left, info.rcWork.top,
            info.rcWork.right - info.rcWork.left,
            info.rcWork.bottom - info.rcWork.top };
        UINT dpiX = 96;
        UINT dpiY = 96;
        if (FAILED(GetDpiForMonitor(
                monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)))
        {
            dpiX = dpiY = 96;
        }
        display.dpiX = dpiX;
        display.dpiY = dpiY;
        display.scale = static_cast<double>(dpiX) / 96.0;
        const double xScale = std::max(
            0.01, static_cast<double>(dpiX) / 96.0);
        const double yScale = std::max(
            0.01, static_cast<double>(dpiY) / 96.0);
        display.bounds = {
            static_cast<double>(info.rcMonitor.left) / xScale,
            static_cast<double>(info.rcMonitor.top) / yScale,
            static_cast<double>(display.pixelBounds.width) / xScale,
            static_cast<double>(display.pixelBounds.height) / yScale };
        display.workArea = {
            static_cast<double>(info.rcWork.left) / xScale,
            static_cast<double>(info.rcWork.top) / yScale,
            static_cast<double>(display.pixelWorkArea.width) / xScale,
            static_cast<double>(display.pixelWorkArea.height) / yScale };

        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (EnumDisplaySettingsExW(
                info.szDevice, ENUM_CURRENT_SETTINGS, &mode, 0))
        {
            display.refreshHz = mode.dmDisplayFrequency > 1
                ? static_cast<double>(mode.dmDisplayFrequency) : 0.0;
            display.orientation = DisplayOrientation(
                mode.dmDisplayOrientation);
        }
        else
        {
            display.orientation = "unknown";
        }

        const auto found = context->metadata->find(
            LowerWide(info.szDevice));
        if (found != context->metadata->end())
        {
            if (!found->second.friendlyName.empty())
                display.name = WideToUtf8(
                    found->second.friendlyName.c_str());
            display.hdrKnown = found->second.hdrKnown;
            display.hdrSupported = found->second.hdrSupported;
            display.hdrEnabled = found->second.hdrEnabled;
        }
        context->snapshot->displays.push_back(std::move(display));
        return TRUE;
    };
    if (!EnumDisplayMonitors(nullptr, nullptr, callback,
            reinterpret_cast<LPARAM>(&context)))
    {
        snapshot.error = "display enumeration failed";
        return snapshot;
    }
    if (snapshot.displays.empty())
    {
        snapshot.error = "notPresent";
        return snapshot;
    }
    std::sort(snapshot.displays.begin(), snapshot.displays.end(),
        [](const auto& left, const auto& right) {
            if (left.primary != right.primary) return left.primary;
            if (left.pixelBounds.x != right.pixelBounds.x)
                return left.pixelBounds.x < right.pixelBounds.x;
            if (left.pixelBounds.y != right.pixelBounds.y)
                return left.pixelBounds.y < right.pixelBounds.y;
            return left.id < right.id;
        });
    snapshot.available = true;
    return snapshot;
}

WidgetMediaSessionsDataSnapshot
WidgetSystemDataProvider::SampleMediaSessions(const MediaTopicsDue& topics, std::stop_token stopToken)
{
    performance::Scope performanceScope("shared.system", "SampleMediaSessions");
    using namespace winrt::Windows::Media::Control;
    WidgetMediaSessionsDataSnapshot snapshot;
    snapshot.timestampMs = TimestampMilliseconds();
    snapshot.artwork.timestampMs = snapshot.timestampMs;
    // All metadata and artwork reads share one deadline. StopTopic's worker
    // join must not wait for a stalled player's outstanding WinRT operation.
    const system_control::Cancellation cancel{
        std::make_shared<std::atomic_bool>(false), Clock::now() + std::chrono::seconds(5)};
    std::stop_callback stopped(stopToken, [flag = cancel.canceled] { flag->store(true); });
    try
    {
        if (cancel.Stop()) throw winrt::hresult_canceled();
        const auto manager = AcquireMediaSessionManager(cancel);
        if (!manager)
        {
            snapshot.error = "mediaSessionManagerUnavailable";
            return snapshot;
        }

        const auto currentSession = manager.GetCurrentSession();
        // Reconcile every session for stable control IDs. Only the session-list
        // topic consumes playback properties from background players.
        const auto sessions = SnapshotMediaSessionInventory(manager, currentSession);
        const auto appendSession = [&](const auto& entry, bool current) {
            const auto& session = entry.session;
            if (cancel.Stop()) throw winrt::hresult_canceled();
            if (!session || snapshot.sessions.size() >=
                    MaximumExposedMediaSessions)
                return;
            WidgetMediaSessionDataSnapshot value;
            const std::wstring sourceId =
                session.SourceAppUserModelId().c_str();
            value.id = entry.id;
            value.sourceName = BoundedMediaString(sourceId);
            value.current = current;

            // A live session can return success with a null WinRT object.
            const auto playback = session.GetPlaybackInfo();
            if (!playback) return;
            value.playbackStatus = MediaPlaybackStatus(
                playback.PlaybackStatus());
            if (const auto controls = playback.Controls())
            {
                value.controls.canPlay = controls.IsPlayEnabled();
                value.controls.canPause = controls.IsPauseEnabled();
                value.controls.canPlayPause =
                    controls.IsPlayPauseToggleEnabled();
                value.controls.canStop = controls.IsStopEnabled();
                value.controls.canNext = controls.IsNextEnabled();
                value.controls.canPrevious = controls.IsPreviousEnabled();
                value.controls.canSeek = controls.IsPlaybackPositionEnabled();
                value.controls.canChangePlaybackRate =
                    controls.IsPlaybackRateEnabled();
                value.controls.canToggleShuffle = controls.IsShuffleEnabled();
                value.controls.canChangeRepeatMode = controls.IsRepeatEnabled();
            }
            // Nullable SMTC properties are independent of the control flags.
            // Preserve unknown values instead of inventing an inactive mode.
            try
            {
                if (const auto shuffle = playback.IsShuffleActive())
                    value.shuffle = shuffle.Value();
            }
            catch (...) { /* One unavailable optional property must not hide the session. */ }
            try
            {
                if (const auto repeat = playback.AutoRepeatMode())
                {
                    using winrt::Windows::Media::MediaPlaybackAutoRepeatMode;
                    switch (repeat.Value())
                    {
                    case MediaPlaybackAutoRepeatMode::None: value.repeatMode = "none"; break;
                    case MediaPlaybackAutoRepeatMode::Track: value.repeatMode = "track"; break;
                    case MediaPlaybackAutoRepeatMode::List: value.repeatMode = "list"; break;
                    default: break;
                    }
                }
            }
            catch (...) { /* Preserve unknown repeat state. */ }
            try
            {
                if (const auto rate = playback.PlaybackRate();
                    rate && std::isfinite(rate.Value()) && rate.Value() > 0)
                {
                    value.playbackRate = rate.Value();
                    value.timeline.playbackRate = value.playbackRate;
                }
            }
            catch (...) { /* Preserve unknown rate. */ }

            if (const auto timeline = session.GetTimelineProperties())
            {
                const std::int64_t start = TimeSpanMilliseconds(
                    timeline.StartTime());
                const std::int64_t end = TimeSpanMilliseconds(
                    timeline.EndTime());
                const std::int64_t position = TimeSpanMilliseconds(
                    timeline.Position());
                value.timeline.available = true;
                value.timeline.sessionId = value.id;
                value.timeline.durationMs = std::max<std::int64_t>(0, end - start);
                value.timeline.positionMs = std::clamp<std::int64_t>(
                    position - start, 0, value.timeline.durationMs);
                value.timeline.minimumSeekMs = std::max<std::int64_t>(0,
                    TimeSpanMilliseconds(timeline.MinSeekTime()) - start);
                value.timeline.maximumSeekMs = std::max<std::int64_t>(
                    value.timeline.minimumSeekMs,
                    TimeSpanMilliseconds(timeline.MaxSeekTime()) - start);
                value.timeline.updatedAtMs =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        winrt::clock::to_sys(timeline.LastUpdatedTime())
                            .time_since_epoch()).count();
                value.timeline.timestampMs = snapshot.timestampMs;
            }
            else
            {
                // Seeking needs the session's start time even for a relative position.
                value.controls.canSeek = false;
            }

            if (topics.sessions || topics.current || topics.artwork)
            {
                try
                {
                    if (cancel.Stop()) throw winrt::hresult_canceled();
                    const auto properties = system_control::windows::Await(
                        session.TryGetMediaPropertiesAsync(), cancel);
                    if (properties)
                    {
                        value.title = BoundedMediaString(properties.Title());
                        value.artist = BoundedMediaString(properties.Artist());
                        value.album = BoundedMediaString(properties.AlbumTitle());
                    }
                    if (properties && current && topics.artwork)
                    {
                        if (cancel.Stop()) throw winrt::hresult_canceled();
                        const std::uint64_t mediaIdentity = MediaArtworkIdentity(
                            value.id, value.title, value.artist, value.album);
                        const auto previous = MediaArtwork();
                        if (previous && previous->available &&
                            previous->mediaIdentity == mediaIdentity)
                        {
                            snapshot.artwork = *previous;
                            snapshot.artwork.timestampMs = snapshot.timestampMs;
                        }
                        else
                        {
                            snapshot.artwork = DecodeMediaArtwork(
                                properties.Thumbnail(), value.id,
                                snapshot.timestampMs, cancel);
                            snapshot.artwork.mediaIdentity = mediaIdentity;
                        }
                    }
                }
                catch (...)
                {
                    if (cancel.Stop()) throw;
                    // A source may withhold metadata while its controls and timeline remain usable.
                    if (current && topics.artwork)
                    {
                        snapshot.artwork.sessionId = value.id;
                        snapshot.artwork.timestampMs = snapshot.timestampMs;
                        snapshot.artwork.error = "artworkQueryFailed";
                    }
                }
            }
            if (current) snapshot.currentSessionId = value.id;
            snapshot.sessions.push_back(std::move(value));
        };

        for (const auto& entry : sessions)
        {
            if (snapshot.sessions.size() >=
                MaximumExposedMediaSessions) break;
            const bool current = SameMediaSession(entry.session, currentSession);
            if (!topics.sessions && !current) continue;
            try
            {
                appendSession(entry, current);
            }
            catch (const winrt::hresult_error&)
            {
                // A player can disappear during sampling. Keep the other sessions.
                if (cancel.Stop()) throw;
            }
        }
        if (cancel.Stop()) throw winrt::hresult_canceled();
        snapshot.available = true;
        if (topics.artwork && snapshot.artwork.error.empty() &&
            !snapshot.artwork.available)
            snapshot.artwork.error = "notPresent";
    }
    catch (...)
    {
        snapshot.error = "mediaSessionQueryFailed";
        if (topics.artwork)
            snapshot.artwork.error = "mediaSessionQueryFailed";
    }
    return snapshot;
}

void WidgetSystemDataProvider::PublishCpu(
    WidgetCpuDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(CpuTopic))) return;
    resourceHistory_.Append(CpuTopic, {}, {snapshot.timestampMs,
        snapshot.available && !snapshot.warmingUp ? std::optional<double>(snapshot.usagePercent) : std::nullopt, {}});
    snapshot = StabilizeWidgetDataEnvelope(std::move(snapshot), cpu_,
        semanticDebouncers_[std::string(CpuTopic)]);
    snapshot.revision = cpu_ ? cpu_->revision + 1 : 1;
    cpu_ = std::move(snapshot);
    changedTopics_.insert(std::string(CpuTopic));
}

void WidgetSystemDataProvider::PublishCpuTelemetry(WidgetCpuTelemetryDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(CpuTelemetryTopic))) return;
    resourceHistory_.Append(CpuTelemetryTopic, {}, {snapshot.timestampMs,
        snapshot.metrics.packagePowerWatts, snapshot.metrics.temperatureCelsius});
    resourceHistory_.Append(CpuTelemetryTopic, {}, {snapshot.timestampMs,
        snapshot.metrics.frequencyMHz, {}}, HistorySeries::Clock);
    cpuTelemetry_ = std::move(snapshot);
    changedTopics_.insert(std::string(CpuTelemetryTopic));
}

void WidgetSystemDataProvider::PublishMemory(
    WidgetMemoryDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(MemoryTopic))) return;
    resourceHistory_.Append(MemoryTopic, {}, {snapshot.timestampMs,
        snapshot.available && snapshot.totalBytes ? std::optional<double>(100. * snapshot.usedBytes / snapshot.totalBytes) : std::nullopt, {}});
    if (snapshot.available)
    {
        resourceHistory_.Append(MemoryTopic, {}, {snapshot.timestampMs, static_cast<double>(snapshot.usedBytes),
            static_cast<double>(snapshot.freeBytes)}, HistorySeries::Bytes);
        resourceHistory_.Append(MemoryTopic, {}, {snapshot.timestampMs, static_cast<double>(snapshot.commitUsedBytes),
            static_cast<double>(snapshot.commitAvailableBytes)}, HistorySeries::Commit);
    }
    snapshot = StabilizeWidgetDataEnvelope(std::move(snapshot), memory_,
        semanticDebouncers_[std::string(MemoryTopic)]);
    snapshot.revision = memory_ ? memory_->revision + 1 : 1;
    memory_ = std::move(snapshot);
    changedTopics_.insert(std::string(MemoryTopic));
}

void WidgetSystemDataProvider::PublishProcessSummary(
    WidgetProcessSummaryDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(ProcessSummaryTopic))) return;
    snapshot = StabilizeWidgetDataEnvelope(std::move(snapshot),
        processSummary_,
        semanticDebouncers_[std::string(ProcessSummaryTopic)]);
    snapshot.revision = processSummary_
        ? processSummary_->revision + 1 : 1;
    processSummary_ = std::move(snapshot);
    changedTopics_.insert(std::string(ProcessSummaryTopic));
}

void WidgetSystemDataProvider::PublishScreenTime(
    WidgetScreenTimeDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(ScreenTimeTopic))) return;
    snapshot = StabilizeWidgetDataEnvelope(std::move(snapshot), screenTime_,
        semanticDebouncers_[std::string(ScreenTimeTopic)]);
    snapshot.revision = screenTime_ ? screenTime_->revision + 1 : 1;
    screenTime_ = std::move(snapshot);
    changedTopics_.insert(std::string(ScreenTimeTopic));
}

void WidgetSystemDataProvider::PublishPower(
    WidgetPowerDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(PowerTopic))) return;
    resourceHistory_.Append(PowerTopic, {}, {snapshot.timestampMs,
        snapshot.available ? std::optional<double>(snapshot.batteryPercent) : std::nullopt, {}});
    const auto& pack = snapshot.battery;
    resourceHistory_.Append(PowerTopic, {}, {snapshot.timestampMs, pack.temperatureCelsius, {}}, HistorySeries::Thermal);
    resourceHistory_.Append(PowerTopic, {}, {snapshot.timestampMs, pack.powerWatts, pack.currentAmps}, HistorySeries::Electrical);
    resourceHistory_.Append(PowerTopic, {}, {snapshot.timestampMs, pack.voltageVolts,
        pack.remainingMilliwattHours ? std::optional<double>(static_cast<double>(*pack.remainingMilliwattHours)) : std::nullopt},
        HistorySeries::Capacity);
    snapshot = StabilizeWidgetDataEnvelope(std::move(snapshot), power_,
        semanticDebouncers_[std::string(PowerTopic)]);
    snapshot.revision = power_ ? power_->revision + 1 : 1;
    power_ = std::move(snapshot);
    changedTopics_.insert(std::string(PowerTopic));
}

void WidgetSystemDataProvider::PublishNetworkStatus(
    WidgetNetworkStatusDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(NetworkStatusTopic))) return;
    snapshot = networkStatusDebouncer_.Push(std::move(snapshot));
    snapshot.revision = networkStatus_ ? networkStatus_->revision + 1 : 1;
    networkStatus_ = std::move(snapshot);
    changedTopics_.insert(std::string(NetworkStatusTopic));
}

void WidgetSystemDataProvider::PublishNetworkTraffic(
    WidgetNetworkTrafficDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(NetworkTrafficTopic))) return;
    const bool valid = snapshot.available && !snapshot.warmingUp;
    resourceHistory_.Append(NetworkTrafficTopic, {}, {snapshot.timestampMs,
        valid ? std::optional<double>(static_cast<double>(snapshot.downloadBytesPerSecond)) : std::nullopt,
        valid ? std::optional<double>(static_cast<double>(snapshot.uploadBytesPerSecond)) : std::nullopt});
    std::vector<std::string> identities;
    for (const auto& item : snapshot.interfaces)
    {
        const auto& id = identities.emplace_back(std::to_string(item.luid));
        resourceHistory_.Append(NetworkTrafficTopic, id, {snapshot.timestampMs,
            item.downloadBytesPerSecond ? std::optional<double>(static_cast<double>(*item.downloadBytesPerSecond)) : std::nullopt,
            item.uploadBytesPerSecond ? std::optional<double>(static_cast<double>(*item.uploadBytesPerSecond)) : std::nullopt});
    }
    if (snapshot.available) resourceHistory_.Retain(NetworkTrafficTopic, identities);
    snapshot = StabilizeWidgetDataEnvelope(std::move(snapshot),
        networkTraffic_,
        semanticDebouncers_[std::string(NetworkTrafficTopic)]);
    snapshot.revision = networkTraffic_ ? networkTraffic_->revision + 1 : 1;
    networkTraffic_ = std::move(snapshot);
    changedTopics_.insert(std::string(NetworkTrafficTopic));
}

void WidgetSystemDataProvider::PublishGpu(
    WidgetGpuDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(GpuTopic))) return;
    std::vector<std::string> identities;
    for (const auto& adapter : snapshot.adapters)
    {
        identities.push_back(adapter.id);
        resourceHistory_.Append(GpuTopic, adapter.id, {snapshot.timestampMs,
            adapter.usageAvailable && !snapshot.warmingUp ? std::optional<double>(adapter.usagePercent) : std::nullopt,
            adapter.dedicatedUsageAvailable && !snapshot.warmingUp && adapter.dedicatedMemoryBytes &&
                adapter.dedicatedUsedBytes <= adapter.dedicatedMemoryBytes
                ? std::optional<double>(100. * adapter.dedicatedUsedBytes / adapter.dedicatedMemoryBytes) : std::nullopt});
        // Recording a published sample must never call ReadTemperature() and renew demand.
        resourceHistory_.Append(GpuTopic, adapter.id, {snapshot.timestampMs,
            adapter.temperatureCelsius, {}}, HistorySeries::Thermal);
        resourceHistory_.Append(GpuTopic, adapter.id, {snapshot.timestampMs,
            adapter.dedicatedUsageAvailable && !snapshot.warmingUp
                ? std::optional<double>(static_cast<double>(adapter.dedicatedUsedBytes)) : std::nullopt,
            adapter.sharedUsageAvailable && !snapshot.warmingUp
                ? std::optional<double>(static_cast<double>(adapter.sharedUsedBytes)) : std::nullopt}, HistorySeries::Bytes);
    }
    resourceHistory_.Retain(GpuTopic, identities);
    // Detailed consumers must see this sample's validity, including the first
    // failed read. Preserve the legacy envelope debounce for old subscribers.
    snapshot.revision = gpu_ ? gpu_->revision + 1 : 1;
    gpuDetails_ = snapshot;
    snapshot = StabilizeWidgetDataEnvelope(std::move(snapshot), gpu_,
        semanticDebouncers_[std::string(GpuTopic)]);
    snapshot.revision = gpu_ ? gpu_->revision + 1 : 1;
    gpu_ = std::move(snapshot);
    changedTopics_.insert(std::string(GpuTopic));
}

void WidgetSystemDataProvider::PublishGpuTelemetry(WidgetGpuTelemetryDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(GpuTelemetryTopic))) return;
    std::vector<std::string> identities;
    for (const auto& adapter : snapshot.adapters)
    {
        identities.push_back(adapter.id);
        resourceHistory_.Append(GpuTelemetryTopic, adapter.id,
            {snapshot.timestampMs, adapter.powerWatts, adapter.frequencyMHz});
    }
    if (!identities.empty()) resourceHistory_.Retain(GpuTelemetryTopic, identities);
    gpuTelemetry_ = std::move(snapshot);
    changedTopics_.insert(std::string(GpuTelemetryTopic));
}

void WidgetSystemDataProvider::PublishStorageVolumes(
    WidgetStorageVolumesDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(StorageVolumesTopic))) return;
    double capacity = 0., used = 0.;
    std::vector<std::string> identities;
    for (const auto& volume : snapshot.volumes)
    {
        if (!snapshot.available || !volume.capacityAvailable || !volume.capacityBytes ||
            volume.freeBytes > volume.capacityBytes) continue;
        identities.push_back(volume.id);
        resourceHistory_.Append(StorageVolumesTopic, volume.id, {snapshot.timestampMs,
            100. * static_cast<double>(volume.capacityBytes - volume.freeBytes) / static_cast<double>(volume.capacityBytes), {}});
        resourceHistory_.Append(StorageVolumesTopic, volume.id, {snapshot.timestampMs,
            static_cast<double>(volume.freeBytes), static_cast<double>(volume.capacityBytes)}, HistorySeries::Bytes);
        capacity += static_cast<double>(volume.capacityBytes);
        used += static_cast<double>(volume.capacityBytes - volume.freeBytes);
    }
    if (snapshot.available) resourceHistory_.Retain(StorageVolumesTopic, identities);
    resourceHistory_.Append(StorageVolumesTopic, {}, {snapshot.timestampMs,
        capacity > 0. ? std::optional<double>(100. * used / capacity) : std::nullopt, {}});
    snapshot = StabilizeWidgetDataEnvelope(std::move(snapshot),
        storageVolumes_,
        semanticDebouncers_[std::string(StorageVolumesTopic)]);
    snapshot.revision = storageVolumes_ ? storageVolumes_->revision + 1 : 1;
    storageVolumes_ = std::move(snapshot);
    changedTopics_.insert(std::string(StorageVolumesTopic));
}

void WidgetSystemDataProvider::PublishStorageIo(
    WidgetStorageIoDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(StorageIoTopic))) return;
    const bool valid = snapshot.available && !snapshot.warmingUp;
    resourceHistory_.Append(StorageIoTopic, {}, {snapshot.timestampMs,
        valid ? std::optional<double>(static_cast<double>(snapshot.readBytesPerSecond)) : std::nullopt,
        valid ? std::optional<double>(static_cast<double>(snapshot.writeBytesPerSecond)) : std::nullopt});
    resourceHistory_.Append(StorageIoTopic, {}, {snapshot.timestampMs,
        valid ? std::optional<double>(snapshot.busyPercent) : std::nullopt, {}}, HistorySeries::Busy);
    std::vector<std::string> identities;
    for (const auto& disk : snapshot.disks)
    {
        identities.push_back(disk.id);
        resourceHistory_.Append(StorageIoTopic, disk.id, {snapshot.timestampMs,
            disk.readBytesPerSecond ? std::optional<double>(static_cast<double>(*disk.readBytesPerSecond)) : std::nullopt,
            disk.writeBytesPerSecond ? std::optional<double>(static_cast<double>(*disk.writeBytesPerSecond)) : std::nullopt});
        resourceHistory_.Append(StorageIoTopic, disk.id, {snapshot.timestampMs, disk.busyPercent, {}}, HistorySeries::Busy);
        if (snapshot.temperaturesSampled)
            resourceHistory_.Append(StorageIoTopic, disk.id, {snapshot.timestampMs,
                disk.temperatureCelsius, {}}, HistorySeries::Thermal);
    }
    if (valid) resourceHistory_.Retain(StorageIoTopic, identities);
    snapshot = StabilizeWidgetDataEnvelope(std::move(snapshot), storageIo_,
        semanticDebouncers_[std::string(StorageIoTopic)]);
    snapshot.revision = storageIo_ ? storageIo_->revision + 1 : 1;
    storageIo_ = std::move(snapshot);
    changedTopics_.insert(std::string(StorageIoTopic));
}

void WidgetSystemDataProvider::PublishDisplayTopology(
    WidgetDisplayTopologyDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(DisplayTopologyTopic))) return;
    snapshot = StabilizeWidgetDataEnvelope(std::move(snapshot),
        displayTopology_,
        semanticDebouncers_[std::string(DisplayTopologyTopic)]);
    snapshot.revision = displayTopology_
        ? displayTopology_->revision + 1 : 1;
    displayTopology_ = std::move(snapshot);
    changedTopics_.insert(std::string(DisplayTopologyTopic));
}

void WidgetSystemDataProvider::PublishDisplayCurrent(
    WidgetDisplayTopologyDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(DisplayCurrentTopic))) return;
    snapshot = StabilizeWidgetDataEnvelope(std::move(snapshot),
        displayCurrent_,
        semanticDebouncers_[std::string(DisplayCurrentTopic)]);
    snapshot.revision = displayCurrent_
        ? displayCurrent_->revision + 1 : 1;
    displayCurrent_ = std::move(snapshot);
    changedTopics_.insert(std::string(DisplayCurrentTopic));
}

void WidgetSystemDataProvider::PublishMediaSessions(
    WidgetMediaSessionsDataSnapshot snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(MediaSessionsTopic))) return;
    snapshot = StabilizeWidgetDataEnvelope(std::move(snapshot),
        mediaSessions_,
        semanticDebouncers_[std::string(MediaSessionsTopic)]);
    snapshot.revision = mediaSessions_ ? mediaSessions_->revision + 1 : 1;
    mediaSessions_ = std::move(snapshot);
    changedTopics_.insert(std::string(MediaSessionsTopic));
}

void WidgetSystemDataProvider::PublishMediaCurrent(
    const WidgetMediaSessionsDataSnapshot& snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(MediaCurrentTopic))) return;
    WidgetMediaCurrentDataSnapshot current;
    current.timestampMs = snapshot.timestampMs;
    if (!snapshot.available)
    {
        current.error = snapshot.error.empty()
            ? "mediaSessionQueryFailed" : snapshot.error;
    }
    else
    {
        const auto match = std::find_if(snapshot.sessions.begin(),
            snapshot.sessions.end(), [](const auto& session) {
                return session.current;
            });
        if (match == snapshot.sessions.end())
            current.error = "notPresent";
        else
        {
            current.available = true;
            current.session = *match;
        }
    }
    current = StabilizeWidgetDataEnvelope(std::move(current), mediaCurrent_,
        semanticDebouncers_[std::string(MediaCurrentTopic)]);
    current.revision = mediaCurrent_ ? mediaCurrent_->revision + 1 : 1;
    mediaCurrent_ = std::move(current);
    changedTopics_.insert(std::string(MediaCurrentTopic));
}

void WidgetSystemDataProvider::PublishMediaTimeline(
    const WidgetMediaSessionsDataSnapshot& snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(MediaTimelineTopic))) return;
    WidgetMediaTimelineDataSnapshot timeline;
    timeline.timestampMs = snapshot.timestampMs;
    if (!snapshot.available)
    {
        timeline.error = snapshot.error.empty()
            ? "mediaSessionQueryFailed" : snapshot.error;
    }
    else
    {
        const auto match = std::find_if(snapshot.sessions.begin(),
            snapshot.sessions.end(), [](const auto& session) {
                return session.current;
            });
        if (match == snapshot.sessions.end() ||
            !match->timeline.available)
        {
            timeline.error = "notPresent";
        }
        else
        {
            timeline = match->timeline;
            timeline.timestampMs = snapshot.timestampMs;
        }
    }
    timeline = StabilizeWidgetDataEnvelope(std::move(timeline),
        mediaTimeline_,
        semanticDebouncers_[std::string(MediaTimelineTopic)]);
    timeline.revision = mediaTimeline_ ? mediaTimeline_->revision + 1 : 1;
    mediaTimeline_ = std::move(timeline);
    changedTopics_.insert(std::string(MediaTimelineTopic));
}

void WidgetSystemDataProvider::PublishMediaArtwork(
    const WidgetMediaSessionsDataSnapshot& snapshot)
{
    std::scoped_lock lock(mutex_);
    if (!schedules_.contains(std::string(MediaArtworkTopic))) return;
    WidgetMediaArtworkDataSnapshot artwork = snapshot.artwork;
    artwork.timestampMs = snapshot.timestampMs;
    if (!snapshot.available && artwork.error.empty())
        artwork.error = snapshot.error.empty()
            ? "mediaSessionQueryFailed" : snapshot.error;
    artwork = StabilizeMediaArtworkDataEnvelope(
        std::move(artwork), mediaArtwork_,
        semanticDebouncers_[std::string(MediaArtworkTopic)],
        mediaArtworkTransition_);
    artwork.revision = mediaArtwork_ ? mediaArtwork_->revision + 1 : 1;
    mediaArtwork_ = std::move(artwork);
    changedTopics_.insert(std::string(MediaArtworkTopic));
}
}
