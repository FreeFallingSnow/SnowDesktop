#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include "../theme/panel_gradient.h"
#include "../theme/edge_light_settings.h"
#include "taskbar_autohide_trace.h"

namespace snowdesktop::taskbar_hook
{
inline constexpr std::uint32_t kSharedStateMagic = 0x53445442; // "SDTB"
inline constexpr std::uint32_t kSharedStateVersion = 17;
inline constexpr std::size_t kMaximumTaskbarTargets = 32;

inline constexpr wchar_t kSharedStateName[] =
    L"Local\\SnowDesktop.TaskbarBackdrop.State.v17";
inline constexpr wchar_t kReadyEventName[] =
    L"Local\\SnowDesktop.TaskbarBackdrop.Ready.v17";
inline constexpr wchar_t kApplyMessageName[] =
    L"SnowDesktop.TaskbarBackdrop.Apply.v17";
inline constexpr wchar_t kTaskViewStateMessageName[] =
    L"SnowDesktop.Taskbar.Dynamic.TaskView.v1";
inline constexpr wchar_t kRegistryQueryMessageName[] =
    L"SnowDesktop.RegistryOperation.Apply.v2";
inline constexpr wchar_t kRegistryQueryMappingPrefix[] =
    L"Local\\SnowDesktop.RegistryOperation.State.v2";

inline constexpr std::uint32_t kRegistryQueryMagic = 0x53445251; // "SDRQ"
inline constexpr std::uint32_t kRegistryQueryVersion = 2;
inline constexpr std::size_t kMaximumRegistrySubKeyLength = 512;
inline constexpr std::size_t kMaximumRegistryValueNameLength = 128;
inline constexpr std::size_t kMaximumRegistryValueBytes = 1024;
inline constexpr LONG kRegistryQueryPending = 0;
inline constexpr LONG kRegistryQueryCompleted = 1;

enum class RegistryOperation : std::uint32_t
{
    Query = 0,
    DeleteValue = 1,
    SetValue = 2,
};

inline constexpr LONG kStatusIdle = 0;
inline constexpr LONG kStatusInjecting = 1;
inline constexpr LONG kStatusConnected = 2;
inline constexpr LONG kStatusApplied = 3;
inline constexpr LONG kStatusFailed = -1;
inline constexpr LRESULT kMinimizeApplyAcknowledged = 0x53444d50; // "SDMP"
inline constexpr LPARAM kStartMenuBeginCommand = 0x5344534d; // "SDSM"

inline constexpr LONG kStyleGlassBackdrop = 1 << 0;
inline constexpr LONG kStyleAcrylicBackdrop = 1 << 1;

// Fixed-size values only: this structure crosses the Explorer process boundary.
struct Gradient
{
    std::uint32_t count = 0;
    double angle = 90, start = 0, end = 1;
    PanelGradientStop stops[5]{};
    friend bool operator==(const Gradient&, const Gradient&) = default;
};
inline Gradient EncodeGradient(const PanelGradient& value)
{
    Gradient result;
    if (!value.enabled || !ValidatePanelGradient(value)) return result;
    result.count = static_cast<std::uint32_t>(value.stops.size());
    result.angle = value.angle; result.start = value.start; result.end = value.end;
    std::copy(value.stops.begin(), value.stops.end(), result.stops);
    return result;
}
inline PanelGradient DecodeGradient(const Gradient& value)
{
    PanelGradient result;
    if (value.count < 2 || value.count > 5) return result;
    result.angle = value.angle; result.start = value.start; result.end = value.end;
    result.stops.assign(value.stops, value.stops + value.count);
    result.enabled = ValidatePanelGradient(result);
    return result.enabled ? result : PanelGradient{};
}

struct EdgeAppearance
{
    float borderWidth = 1.f;
    LONG highlightEnabled = FALSE;
    float highlightWidth = 1.5f;
    float highlightStrength = .5f;
    EdgeLightSettings light;
    friend bool operator==(const EdgeAppearance&, const EdgeAppearance&) = default;
};

struct TargetAppearance
{
    friend bool operator==(const TargetAppearance&, const TargetAppearance&) = default;
    std::uintptr_t taskbar = 0;
    std::uintptr_t monitor = 0;
    LONG enabled = FALSE;
    LONG style = 0;
    LONG contentTheme = 0;
    float red = 0.08f;
    float green = 0.10f;
    float blue = 0.13f;
    float alpha = 0.36f;
    float blurAmount = 24.0f;
    float borderRed = 1.0f;
    float borderGreen = 1.0f;
    float borderBlue = 1.0f;
    float borderAlpha = 0.40f;
    Gradient gradient;
    EdgeAppearance edge;
    LONG protectAutoHideActivation = FALSE;
    LONG shellPanelVisible = FALSE;
    LONG suppressTaskbar = FALSE;
};

struct SharedState
{
    std::uint32_t magic = kSharedStateMagic;
    std::uint32_t version = kSharedStateVersion;
    std::uint32_t size = sizeof(SharedState);
    volatile LONG generation = 0;
    // enabled controls hook lifetime; appearanceEnabled controls visual
    // ownership; defaultEnabled is the unmatched-taskbar visual fallback.
    volatile LONG enabled = FALSE;
    volatile LONG defaultEnabled = FALSE;
    volatile LONG appearanceEnabled = FALSE;
    volatile LONG suppressTaskbar = FALSE;
    volatile LONG suppressionStatus = kStatusIdle;
    // Explorer owns this reversible override. Keep the original preference in
    // the mapping so a replacement Explorer can resume the same host session.
    volatile LONG autoHideRestore = -1; // -1=no override, 0=off, 1=on
    volatile LONG autoHideStatus = kStatusIdle;
    std::uintptr_t primaryTaskbar = 0;
    DWORD recoverySequence = 0;
    volatile LONG style = 0;
    volatile LONG contentTheme = 0; // 0=dark(white text), 1=light(black text)
    volatile LONG systemUsesLightTheme = TRUE; // 1=system light, 0=system dark
    DWORD ownerProcessId = 0;
    DWORD explorerProcessId = 0;
    float red = 0.08f;
    float green = 0.10f;
    float blue = 0.13f;
    float alpha = 0.36f;
    float blurAmount = 24.0f;
    float borderRed = 1.0f;
    float borderGreen = 1.0f;
    float borderBlue = 1.0f;
    float borderAlpha = 0.40f;
    Gradient gradient;
    EdgeAppearance edge;
    volatile LONG targetCount = 0;
    TargetAppearance targets[kMaximumTaskbarTargets]{};
    volatile LONG status = kStatusIdle;
    volatile LONG lastError = ERROR_SUCCESS;
    volatile LONG diagnosticStage = 0;
    AutoHideTraceBuffer autoHideTrace;
    // Host-owned request; Explorer may cancel this sequence for explicit input.
    LONG minimizeSequence = 0;
    ULONGLONG minimizeStarted = 0;
    std::uintptr_t minimizeSource = 0;
    volatile LONG minimizeCancelled = 0;
    ULONGLONG dockStartMenuUntil = 0;
};

struct SharedRegistryQueryState
{
    std::uint32_t magic = kRegistryQueryMagic;
    std::uint32_t version = kRegistryQueryVersion;
    std::uint32_t size = sizeof(SharedRegistryQueryState);
    DWORD ownerProcessId = 0;
    RegistryOperation operation = RegistryOperation::Query;
    wchar_t subKey[kMaximumRegistrySubKeyLength]{};
    wchar_t valueName[kMaximumRegistryValueNameLength]{};
    volatile LONG status = kRegistryQueryPending;
    LONG operationResult = ERROR_GEN_FAILURE;
    DWORD valueType = REG_NONE;
    DWORD valueSize = 0;
    BYTE value[kMaximumRegistryValueBytes]{};
};

struct Snapshot
{
    LONG generation = 0;
    std::uintptr_t primaryTaskbar = 0;
    DWORD recoverySequence = 0;
    bool enabled = false;
    bool defaultEnabled = false;
    bool appearanceEnabled = false;
    bool suppressTaskbar = false;
    LONG style = 0;
    LONG contentTheme = 0;
    LONG systemUsesLightTheme = TRUE;
    DWORD ownerProcessId = 0;
    float red = 0.08f;
    float green = 0.10f;
    float blue = 0.13f;
    float alpha = 0.36f;
    float blurAmount = 24.0f;
    float borderRed = 1.0f;
    float borderGreen = 1.0f;
    float borderBlue = 1.0f;
    float borderAlpha = 0.40f;
    Gradient gradient;
    EdgeAppearance edge;
    LONG targetCount = 0;
    TargetAppearance targets[kMaximumTaskbarTargets]{};
    LONG minimizeSequence = 0;
    ULONGLONG minimizeStarted = 0;
    std::uintptr_t minimizeSource = 0;
    LONG minimizeCancelled = 0;
    ULONGLONG dockStartMenuUntil = 0;
};
inline bool HasMinimizeProtection(const Snapshot& snapshot) noexcept
{
    if (!snapshot.enabled) return false;
    return std::any_of(snapshot.targets, snapshot.targets + snapshot.targetCount,
        [](const TargetAppearance& target) { return target.protectAutoHideActivation != FALSE; });
}

inline bool ProtectsTaskbarMinimize(const Snapshot& snapshot, std::uintptr_t taskbar) noexcept
{
    if (!snapshot.enabled) return false;
    for (LONG index = 0; index < snapshot.targetCount; ++index)
        if (snapshot.targets[index].taskbar == taskbar)
            return snapshot.targets[index].protectAutoHideActivation != FALSE &&
                snapshot.targets[index].shellPanelVisible == FALSE;
    return false;
}
inline bool ShouldSuppressTaskbar(const Snapshot& snapshot, std::uintptr_t taskbar,
    ULONGLONG now = GetTickCount64(), bool protectStart = true) noexcept
{
    if (!snapshot.enabled) return false;
    for (LONG index = 0; index < snapshot.targetCount; ++index)
        if (snapshot.targets[index].taskbar == taskbar)
            return (protectStart && snapshot.dockStartMenuUntil > now &&
                    snapshot.dockStartMenuUntil - now <= 3000 &&
                    snapshot.targets[index].protectAutoHideActivation != FALSE) ||
                (snapshot.suppressTaskbar && snapshot.targets[index].suppressTaskbar != FALSE &&
                    snapshot.targets[index].shellPanelVisible == FALSE);
    // An unknown/recreated taskbar has no confirmed Dock on its monitor yet.
    return false;
}

inline bool ReadSharedSnapshot(const SharedState* state, Snapshot& snapshot)
{
    if (!state || state->magic != kSharedStateMagic ||
        state->version != kSharedStateVersion || state->size != sizeof(SharedState))
        return false;
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        const LONG generation = state->generation;
        if ((generation & 1) != 0)
        {
            YieldProcessor();
            continue;
        }
        MemoryBarrier();
        snapshot.generation = generation;
        snapshot.primaryTaskbar = state->primaryTaskbar;
        snapshot.recoverySequence = state->recoverySequence;
        snapshot.enabled = state->enabled != FALSE;
        snapshot.defaultEnabled =
            state->defaultEnabled != FALSE;
        snapshot.appearanceEnabled = state->appearanceEnabled != FALSE;
        snapshot.suppressTaskbar = state->suppressTaskbar != FALSE;
        snapshot.style = state->style;
        snapshot.contentTheme = state->contentTheme;
        snapshot.systemUsesLightTheme = state->systemUsesLightTheme;
        snapshot.ownerProcessId = state->ownerProcessId;
        snapshot.red = state->red;
        snapshot.green = state->green;
        snapshot.blue = state->blue;
        snapshot.alpha = state->alpha;
        snapshot.blurAmount = state->blurAmount;
        snapshot.borderRed = state->borderRed;
        snapshot.borderGreen = state->borderGreen;
        snapshot.borderBlue = state->borderBlue;
        snapshot.borderAlpha = state->borderAlpha;
        snapshot.gradient = state->gradient;
        snapshot.edge = state->edge;
        snapshot.targetCount = std::clamp<LONG>(
            static_cast<LONG>(state->targetCount), 0,
            static_cast<LONG>(kMaximumTaskbarTargets));
        std::copy_n(state->targets, snapshot.targetCount,
            snapshot.targets);
        snapshot.minimizeSequence = state->minimizeSequence;
        snapshot.minimizeStarted = state->minimizeStarted;
        snapshot.minimizeSource = state->minimizeSource;
        snapshot.minimizeCancelled = state->minimizeCancelled;
        snapshot.dockStartMenuUntil = state->dockStartMenuUntil;
        MemoryBarrier();
        if (generation == state->generation &&
            (generation & 1) == 0)
            return true;
    }
    return false;
}

}
