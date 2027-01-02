#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

enum class LuaWidgetPreviewDataState
{
    Ready,
    Empty,
    Loading,
    Error,
    Stale,
    PermissionDenied,
};

namespace snowdesktop::widget_runtime
{
using StorageMap = std::unordered_map<std::string, std::string>;

bool IsDryLoad() noexcept;
bool IsPreviewExecution() noexcept;
StorageMap* CurrentStorageOverlay() noexcept;
bool HasStorageOverlay() noexcept;
StorageMap& ActiveStorage(StorageMap& persistentStorage) noexcept;
std::int64_t CurrentWallClockMilliseconds() noexcept;
std::int64_t CurrentMonotonicMilliseconds() noexcept;

inline constexpr std::int64_t PreviewWallClockMilliseconds =
    1'785'663'000'000LL; // 2026-08-02T09:30:00Z
inline constexpr std::int64_t PreviewMonotonicMilliseconds =
    123'456'789LL;

// The sampled frame follows the initial, unmodified hit-test/layout pass.
struct PreviewFrameInput
{
    std::string_view surface;
    std::optional<int> elapsedMs;
    int x = -1;
    int y = -1;
    bool pressed = false;
    std::string_view targetKey;
};

const PreviewFrameInput* CurrentPreviewFrame(std::string_view surface) noexcept;

class PreviewFrameScope final
{
public:
    explicit PreviewFrameScope(const PreviewFrameInput& input) noexcept;
    ~PreviewFrameScope();
    PreviewFrameScope(const PreviewFrameScope&) = delete;
    PreviewFrameScope& operator=(const PreviewFrameScope&) = delete;
private:
    const PreviewFrameInput* previous_;
};

class PreviewWallClockScope final
{
public:
    explicit PreviewWallClockScope(std::int64_t milliseconds) noexcept;
    ~PreviewWallClockScope();

    PreviewWallClockScope(const PreviewWallClockScope&) = delete;
    PreviewWallClockScope& operator=(const PreviewWallClockScope&) = delete;

private:
    std::int64_t previous_;
};

class StorageOverlayScope final
{
public:
    explicit StorageOverlayScope(StorageMap* storageOverlay) noexcept;
    ~StorageOverlayScope();

    StorageOverlayScope(const StorageOverlayScope&) = delete;
    StorageOverlayScope& operator=(const StorageOverlayScope&) = delete;

private:
    StorageMap* previousOverlay_ = nullptr;
};

class DryLoadScope final
{
public:
    explicit DryLoadScope(bool dryLoad = true) noexcept;
    ~DryLoadScope();

    DryLoadScope(const DryLoadScope&) = delete;
    DryLoadScope& operator=(const DryLoadScope&) = delete;

private:
    bool previousDryLoad_ = false;
};

class PreviewExecutionScope final
{
public:
    explicit PreviewExecutionScope(StorageMap* previewStorage) noexcept;
    ~PreviewExecutionScope();

    PreviewExecutionScope(const PreviewExecutionScope&) = delete;
    PreviewExecutionScope& operator=(const PreviewExecutionScope&) = delete;

private:
    StorageMap* previousOverlay_ = nullptr;
    bool previousDryLoad_ = false;
    bool previousPreviewExecution_ = false;
    bool active_ = false;
};
}
