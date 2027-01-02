#pragma once
#include "system/controls/system_controls.h"
#include "system/controls/system_battery_details.h"
#include "system/system_cpu_telemetry.h"

#include "widget_data_semantic_debounce.h"
#include "widget_network_traffic.h"
#include "widget_gpu_sampler.h"
#include "widget/runtime/widget_runtime_image.h"
#include "widget/packages/widget_resource_history.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace snowdesktop::widget_runtime
{
struct WidgetCpuDataSnapshot
{
    bool available = false;
    bool warmingUp = true;
    double usagePercent = 0.0;
    unsigned int logicalProcessors = 0;
    std::string name;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
};

struct WidgetCpuTelemetryDataSnapshot
{
    SystemCpuTelemetry metrics;
    std::int64_t timestampMs = 0;
};

struct WidgetMemoryDataSnapshot
{
    bool available = false;
    std::uint64_t totalBytes = 0;
    std::uint64_t usedBytes = 0;
    std::uint64_t freeBytes = 0;
    std::uint64_t commitLimitBytes = 0;
    std::uint64_t commitUsedBytes = 0;
    std::uint64_t commitAvailableBytes = 0;
    double usagePercent = 0.0;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
};

struct WidgetProcessSummaryEntryDataSnapshot
{
    std::string id;
    std::string name;
    double cpuPercent = 0.0;
    std::uint64_t workingSetBytes = 0;
    std::uint64_t privateBytes = 0;
};

struct WidgetProcessSummaryDataSnapshot
{
    bool available = false;
    bool warmingUp = true;
    std::vector<WidgetProcessSummaryEntryDataSnapshot> processes;
    std::size_t observedCount = 0;
    bool truncated = false;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
};

struct WidgetScreenTimeAppDataSnapshot
{
    std::string name;
    std::int64_t seconds = 0;
    std::string iconToken;
    std::shared_ptr<const WidgetRuntimeImagePixels> icon;
};

WidgetScreenTimeAppDataSnapshot MakeScreenTimeAppSnapshot(
    std::string name, std::int64_t seconds, std::string_view identity);

struct WidgetScreenTimeDataSnapshot
{
    bool available = false;
    bool enabled = true;
    std::int64_t totalSeconds = 0;
    std::array<std::int64_t, 24> hours{};
    std::vector<WidgetScreenTimeAppDataSnapshot> apps;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
};

struct WidgetPowerDataSnapshot
{
    bool available = false;
    bool acPower = false;
    bool charging = false;
    bool saver = false;
    double batteryPercent = 0.0;
    std::int64_t estimatedRemainingSeconds = -1;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
    system_control::SystemBatteryDetails battery;
};

// Native hover metadata; the component network-status payload is unchanged.
struct WidgetNetworkConnectionDataSnapshot
{
    std::uint64_t interfaceId = 0;
    std::string name;
    std::string connectivity;
    bool operator==(const WidgetNetworkConnectionDataSnapshot&) const = default;
};

struct WidgetNetworkStatusDataSnapshot
{
    bool available = false;
    std::string connectivity = "none";
    std::string transport = "none";
    bool costKnown = false;
    bool metered = false;
    bool roaming = false;
    bool overLimit = false;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
    std::vector<WidgetNetworkConnectionDataSnapshot> connections;
};

class WidgetNetworkStatusDebouncer
{
public:
    static constexpr std::size_t RequiredConfirmations = 2;

    WidgetNetworkStatusDataSnapshot Push(
        WidgetNetworkStatusDataSnapshot snapshot);
    void Reset() noexcept;

private:
    static bool SemanticallyEqual(
        const WidgetNetworkStatusDataSnapshot& left,
        const WidgetNetworkStatusDataSnapshot& right) noexcept;

    std::optional<WidgetNetworkStatusDataSnapshot> stable_;
    std::optional<WidgetNetworkStatusDataSnapshot> pending_;
    std::size_t pendingConfirmations_ = 0;
};

struct WidgetNetworkTrafficDataSnapshot
{
    bool available = false;
    bool connected = false;
    bool warmingUp = true;
    std::uint64_t receivedBytes = 0;
    std::uint64_t sentBytes = 0;
    std::uint64_t downloadBytesPerSecond = 0;
    std::uint64_t uploadBytesPerSecond = 0;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
    std::uint64_t observedReceivedBytes = 0;
    std::uint64_t observedSentBytes = 0;
    std::vector<WidgetNetworkInterfaceTraffic> interfaces;
};

struct WidgetStorageVolumeDataSnapshot
{
    std::string id;
    std::string displayName;
    std::string mountPoint;
    std::string kind;
    std::uint64_t capacityBytes = 0;
    std::uint64_t freeBytes = 0;
    bool capacityAvailable = false;
    bool removable = false;
    bool readOnly = false;
};

struct WidgetStorageVolumesDataSnapshot
{
    bool available = false;
    std::vector<WidgetStorageVolumeDataSnapshot> volumes;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
};

struct WidgetPhysicalDiskDataSnapshot
{
    std::string id;
    std::string name;
    std::optional<std::uint64_t> readBytesPerSecond;
    std::optional<std::uint64_t> writeBytesPerSecond;
    std::optional<double> busyPercent;
    std::optional<double> temperatureCelsius;
    std::string model;
    std::optional<std::uint64_t> capacityBytes;
};

struct WidgetStorageIoDataSnapshot
{
    bool available = false;
    bool warmingUp = true;
    std::uint64_t readBytesPerSecond = 0;
    std::uint64_t writeBytesPerSecond = 0;
    double busyPercent = 0.0;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
    std::vector<WidgetPhysicalDiskDataSnapshot> disks;
    bool temperaturesSampled = false; // Internal. Do not turn cached readings into new history points.
};

struct WidgetDisplayRectDataSnapshot
{
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
};

struct WidgetDisplayPixelRectDataSnapshot
{
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

struct WidgetDisplayDataSnapshot
{
    std::string id;
    std::string name;
    bool primary = false;
    WidgetDisplayRectDataSnapshot bounds;
    WidgetDisplayRectDataSnapshot workArea;
    WidgetDisplayPixelRectDataSnapshot pixelBounds;
    WidgetDisplayPixelRectDataSnapshot pixelWorkArea;
    unsigned int dpiX = 96;
    unsigned int dpiY = 96;
    double scale = 1.0;
    double refreshHz = 0.0;
    std::string orientation;
    bool hdrKnown = false;
    bool hdrSupported = false;
    bool hdrEnabled = false;
};

struct WidgetDisplayTopologyDataSnapshot
{
    bool available = false;
    std::vector<WidgetDisplayDataSnapshot> displays;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
};

struct WidgetAudioOutputDefaultDataSnapshot
{
    bool available = false;
    std::string id;
    std::string name;
    std::string state;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
};

struct WidgetAudioOutputVolumeDataSnapshot
{
    bool available = false;
    std::string endpointId;
    double volume = 0.0;
    bool muted = false;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
};

struct WidgetMediaControlsDataSnapshot
{
    bool canPlay = false;
    bool canPause = false;
    bool canPlayPause = false;
    bool canStop = false;
    bool canNext = false;
    bool canPrevious = false;
    bool canSeek = false;
    bool canChangePlaybackRate = false;
    bool canToggleShuffle = false;
    bool canChangeRepeatMode = false;
};

struct WidgetMediaTimelineDataSnapshot
{
    bool available = false;
    std::string sessionId;
    std::int64_t positionMs = 0;
    std::int64_t durationMs = 0;
    std::int64_t minimumSeekMs = 0;
    std::int64_t maximumSeekMs = 0;
    std::int64_t updatedAtMs = 0;
    std::optional<double> playbackRate;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
};

struct WidgetMediaSessionDataSnapshot
{
    std::string id;
    std::string sourceName;
    std::string title;
    std::string artist;
    std::string album;
    std::string playbackStatus = "closed";
    bool current = false;
    std::optional<bool> shuffle;
    std::optional<std::string> repeatMode;
    std::optional<double> playbackRate;
    WidgetMediaControlsDataSnapshot controls;
    WidgetMediaTimelineDataSnapshot timeline;
};

struct WidgetMediaArtworkDataSnapshot
{
    bool available = false;
    std::string sessionId;
    std::string resourceToken;
    std::shared_ptr<const WidgetRuntimeImagePixels> pixels;
    std::uint64_t mediaIdentity = 0;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
};

struct WidgetMediaArtworkTransitionState
{
    std::uint64_t pendingIdentity = 0;
    std::string previousResourceToken;
    std::int64_t startedAtMs = 0;

    void Reset() noexcept
    {
        pendingIdentity = 0;
        previousResourceToken.clear();
        startedAtMs = 0;
    }
};

WidgetMediaArtworkDataSnapshot StabilizeMediaArtworkDataEnvelope(
    WidgetMediaArtworkDataSnapshot snapshot,
    const std::optional<WidgetMediaArtworkDataSnapshot>& previous,
    WidgetDataSemanticDebouncer& debouncer,
    WidgetMediaArtworkTransitionState& transition);

struct WidgetMediaSessionsDataSnapshot
{
    bool available = false;
    std::string currentSessionId;
    std::vector<WidgetMediaSessionDataSnapshot> sessions;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
    WidgetMediaArtworkDataSnapshot artwork;
};

struct WidgetMediaCurrentDataSnapshot
{
    bool available = false;
    WidgetMediaSessionDataSnapshot session;
    std::int64_t timestampMs = 0;
    std::uint64_t revision = 0;
    std::string error;
};

std::optional<WidgetDisplayDataSnapshot> MatchDisplayByPixelBounds(
    const WidgetDisplayTopologyDataSnapshot& topology,
    const WidgetDisplayPixelRectDataSnapshot& bounds);

class WidgetSystemDataProvider
{
public:
    using Clock = std::chrono::steady_clock;

    static constexpr std::chrono::milliseconds MinimumInterval{ 10 };
    static constexpr std::chrono::milliseconds MaximumInterval{
        24 * 60 * 60 * 1000 };
    static constexpr std::size_t MaximumProcessSummaryEntries = 12;

    WidgetSystemDataProvider() = default;
    // Replace the external GPU measurement source while retaining the shared
    // worker, publication and cache lifecycle (e.g. deterministic contract tests).
    using GpuSampleSource = std::function<WidgetGpuDataSnapshot(bool resetBaseline)>;
    explicit WidgetSystemDataProvider(GpuSampleSource gpuSampleSource);
    ~WidgetSystemDataProvider();

    WidgetSystemDataProvider(const WidgetSystemDataProvider&) = delete;
    WidgetSystemDataProvider& operator=(
        const WidgetSystemDataProvider&) = delete;

    bool StartTopic(std::string_view topic,
        std::chrono::milliseconds interval);
    bool StopTopic(std::string_view topic);
    // Host-internal consumers share one schedule per topic. The two-argument
    // overloads retain the widget broker's demand for existing callers.
    bool StartTopic(std::string_view consumer, std::string_view topic,
        std::chrono::milliseconds interval);
    bool StopTopic(std::string_view consumer, std::string_view topic);
    void RemoveConsumer(std::string_view consumer);
    std::optional<std::chrono::milliseconds> EffectiveInterval(
        std::string_view topic) const;
    void StopAll();
    std::shared_ptr<system_control::Service> Controls() const { return controls_; }

    static const std::string& CpuModelName();
    std::optional<WidgetCpuDataSnapshot> Cpu() const;
    std::optional<WidgetCpuTelemetryDataSnapshot> CpuTelemetry() const;
    std::optional<WidgetMemoryDataSnapshot> Memory() const;
    std::optional<WidgetProcessSummaryDataSnapshot> ProcessSummary() const;
    std::optional<WidgetPowerDataSnapshot> Power() const;
    std::optional<WidgetScreenTimeDataSnapshot> ScreenTime() const;
    using ScreenTimeSampleSource =
        std::function<WidgetScreenTimeDataSnapshot()>;
    void SetScreenTimeSampleSource(ScreenTimeSampleSource source);
    std::optional<WidgetNetworkStatusDataSnapshot> NetworkStatus() const;
    std::optional<WidgetNetworkTrafficDataSnapshot> NetworkTraffic() const;
    std::optional<WidgetGpuDataSnapshot> Gpu(bool includeDetails = false) const;
    std::optional<WidgetGpuTelemetryDataSnapshot> GpuTelemetry() const;
    std::vector<WidgetResourcePoint> ResourceHistory(std::string_view topic,
        std::string_view adapterId = {}, WidgetHistoryWindow window = {}) const;
    std::optional<WidgetStorageVolumesDataSnapshot> StorageVolumes() const;
    std::optional<WidgetStorageIoDataSnapshot> StorageIo() const;
    std::optional<WidgetDisplayTopologyDataSnapshot> DisplayTopology() const;
    std::optional<WidgetDisplayTopologyDataSnapshot> DisplayCurrent() const;
    std::optional<WidgetAudioOutputDefaultDataSnapshot>
        AudioOutputDefault() const;
    std::optional<WidgetAudioOutputVolumeDataSnapshot>
        AudioOutputVolume() const;
    std::optional<WidgetMediaSessionsDataSnapshot> MediaSessions() const;
    std::optional<WidgetMediaCurrentDataSnapshot> MediaCurrent() const;
    std::optional<WidgetMediaTimelineDataSnapshot> MediaTimeline() const;
    std::optional<WidgetMediaArtworkDataSnapshot> MediaArtwork() const;
    std::vector<std::string> DrainChangedTopics();

    bool Running() const noexcept;
    bool GpuResourcesActive() const noexcept;
    bool StorageIoResourcesActive() const noexcept;
    std::size_t ActiveTopicCount() const;
    static bool SupportsTopic(std::string_view topic) noexcept;

private:
    struct TopicSchedule
    {
        std::chrono::milliseconds interval{ 1000 };
        Clock::time_point due{};
    };

    void WorkerMain(std::stop_token stopToken);
    WidgetCpuDataSnapshot SampleCpu();
    WidgetMemoryDataSnapshot SampleMemory();
    WidgetProcessSummaryDataSnapshot SampleProcessSummary();
    WidgetPowerDataSnapshot SamplePower();
    WidgetNetworkStatusDataSnapshot SampleNetworkStatus();
    WidgetNetworkStatusDataSnapshot QueryNetworkStatus();
    WidgetNetworkTrafficDataSnapshot SampleNetworkTraffic();
    WidgetGpuDataSnapshot SampleGpu();
    WidgetStorageVolumesDataSnapshot SampleStorageVolumes();
    WidgetStorageIoDataSnapshot SampleStorageIo();
    WidgetDisplayTopologyDataSnapshot SampleDisplayTopology();
    struct MediaTopicsDue
    {
        bool sessions;
        bool current;
        bool timeline;
        bool artwork;
    };
    WidgetMediaSessionsDataSnapshot SampleMediaSessions(
        const MediaTopicsDue& topics, std::stop_token stopToken);
    void PublishCpu(WidgetCpuDataSnapshot snapshot);
    void PublishCpuTelemetry(WidgetCpuTelemetryDataSnapshot snapshot);
    void PublishMemory(WidgetMemoryDataSnapshot snapshot);
    void PublishProcessSummary(WidgetProcessSummaryDataSnapshot snapshot);
    void PublishPower(WidgetPowerDataSnapshot snapshot);
    void PublishScreenTime(WidgetScreenTimeDataSnapshot snapshot);
    WidgetScreenTimeDataSnapshot SampleScreenTime();
    void PublishNetworkStatus(WidgetNetworkStatusDataSnapshot snapshot);
    void PublishNetworkTraffic(WidgetNetworkTrafficDataSnapshot snapshot);
    void PublishGpu(WidgetGpuDataSnapshot snapshot);
    void PublishGpuTelemetry(WidgetGpuTelemetryDataSnapshot snapshot);
    void PublishStorageVolumes(WidgetStorageVolumesDataSnapshot snapshot);
    void PublishStorageIo(WidgetStorageIoDataSnapshot snapshot);
    void PublishDisplayTopology(WidgetDisplayTopologyDataSnapshot snapshot);
    void PublishDisplayCurrent(WidgetDisplayTopologyDataSnapshot snapshot);
    void PublishMediaSessions(WidgetMediaSessionsDataSnapshot snapshot);
    void PublishMediaCurrent(const WidgetMediaSessionsDataSnapshot& snapshot);
    void PublishMediaTimeline(const WidgetMediaSessionsDataSnapshot& snapshot);
    void PublishMediaArtwork(const WidgetMediaSessionsDataSnapshot& snapshot);
    void CloseGpuResources();
    bool InitializeStorageIoQuery();
    void CloseStorageIoQuery();

    mutable std::mutex mutex_;
    std::shared_ptr<system_control::Service> controls_ = std::make_shared<system_control::Service>();
    // Serializes worker creation/join without holding the snapshot mutex.
    mutable std::mutex lifecycleMutex_;
    std::condition_variable condition_;
    std::unordered_map<std::string, TopicSchedule> schedules_;
    std::unordered_map<std::string,
        std::unordered_map<std::string, std::chrono::milliseconds>> demands_;
    std::unordered_set<std::string> changedTopics_;
    std::unordered_map<std::string, WidgetDataSemanticDebouncer>
        semanticDebouncers_;
    std::optional<WidgetCpuDataSnapshot> cpu_;
    std::optional<WidgetCpuTelemetryDataSnapshot> cpuTelemetry_;
    std::optional<WidgetMemoryDataSnapshot> memory_;
    std::optional<WidgetProcessSummaryDataSnapshot> processSummary_;
    std::optional<WidgetPowerDataSnapshot> power_;
    std::optional<WidgetScreenTimeDataSnapshot> screenTime_;
    ScreenTimeSampleSource screenTimeSource_;
    std::optional<WidgetNetworkStatusDataSnapshot> networkStatus_;
    WidgetNetworkStatusDebouncer networkStatusDebouncer_;
    struct NetworkStatusCache;
    std::shared_ptr<NetworkStatusCache> networkStatusCache_;
    std::atomic<bool> closeNetworkStatusRequested_{ false };
    std::optional<WidgetNetworkTrafficDataSnapshot> networkTraffic_;
    std::optional<WidgetGpuDataSnapshot> gpu_;
    std::optional<WidgetGpuDataSnapshot> gpuDetails_;
    std::optional<WidgetGpuTelemetryDataSnapshot> gpuTelemetry_;
    WidgetResourceHistory resourceHistory_;
    std::optional<WidgetStorageVolumesDataSnapshot> storageVolumes_;
    std::optional<WidgetStorageIoDataSnapshot> storageIo_;
    std::optional<WidgetDisplayTopologyDataSnapshot> displayTopology_;
    std::optional<WidgetDisplayTopologyDataSnapshot> displayCurrent_;
    std::optional<WidgetMediaSessionsDataSnapshot> mediaSessions_;
    std::optional<WidgetMediaCurrentDataSnapshot> mediaCurrent_;
    std::optional<WidgetMediaTimelineDataSnapshot> mediaTimeline_;
    std::optional<WidgetMediaArtworkDataSnapshot> mediaArtwork_;
    WidgetMediaArtworkTransitionState mediaArtworkTransition_;
    std::uint64_t configurationGeneration_ = 0;
    std::jthread worker_;
    std::atomic<bool> resetCpuBaseline_{ true };
    std::atomic<bool> closeCpuTelemetryRequested_{ false };
    std::atomic<bool> closeGpuTelemetryRequested_{ false };
    std::atomic<bool> resetProcessBaseline_{ true };
    std::atomic<bool> resetNetworkBaseline_{ true };
    std::atomic<bool> resetGpuBaseline_{ true };
    std::atomic<bool> closeGpuRequested_{ false };
    std::atomic<bool> gpuResourcesActive_{ false };
    std::atomic<bool> resetStorageIoBaseline_{ true };
    std::atomic<bool> closeStorageIoRequested_{ false };
    std::atomic<bool> storageIoResourcesActive_{ false };

    std::uint64_t previousIdle_ = 0;
    std::uint64_t previousKernel_ = 0;
    std::uint64_t previousUser_ = 0;
    SystemCpuTelemetrySampler cpuTelemetrySampler_;
    std::unordered_map<std::string, std::uint64_t> previousProcessCpuTimes_;
    Clock::time_point previousProcessSample_{};
    WidgetNetworkTrafficSampler networkTrafficSampler_;
    WidgetGpuSampler gpuSampler_;
    const GpuSampleSource gpuSampleSource_;
    void* storageIoQuery_ = nullptr;
    void* storageReadCounter_ = nullptr;
    void* storageWriteCounter_ = nullptr;
    void* storageBusyCounter_ = nullptr;
    void* storagePerDiskReadCounter_ = nullptr;
    void* storagePerDiskWriteCounter_ = nullptr;
    Clock::time_point nextStorageTemperatureSample_{};
    struct DiskMetadata
    {
        std::string model;
        std::optional<std::uint64_t> capacityBytes;
        std::optional<double> temperature;
        Clock::time_point refresh{};
    };
    std::unordered_map<std::wstring, DiskMetadata> diskMetadata_;
};
}
