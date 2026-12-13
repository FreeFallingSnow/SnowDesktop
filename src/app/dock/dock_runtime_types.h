#pragma once

#include "dock/dock_app_identity_rules.h"
#include "dock/dock_running_animation.h"
#include <windows.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace snowdesktop::dock_window_thumbnail { class Thumbnail; }

enum class DockWindowVisualState
{
    Closed,
    Running,
    Foreground,
    Minimized,
};

enum class FloatingDockCloseFocusPolicy
{
    RestorePrevious,
    PreserveCurrent,
};

struct DockAppIdentity
{
    DockAppIdentityKind kind = DockAppIdentityKind::None;
    std::wstring sourceParsingName;
    std::wstring executablePath;
    std::wstring appUserModelId;
    std::wstring steamAppId;
    std::wstring steamInstallDirectory;
    std::vector<std::wstring> validatedPayloadPaths;
};

struct DockWindowPreviewTarget
{
    DockAppIdentity identity;
    std::wstring identityKey;
    std::wstring targetToken;
    RECT anchorScreen{};
    RECT actionAnchorScreen{};
    HWND hoveredTitleWindow = nullptr;
    bool floatingLayer = false;
    bool windowTitleCapsule = false;
    HMONITOR runningAreaMonitor = nullptr;
    // Borrowed from the running snapshot for synchronous toolbar prefetch.
    std::span<const HWND> trackedWindows;
};

struct DockWindowInfo
{
    HWND window = nullptr;
    bool minimized = false;
    bool running = false;
    bool foreground = false;
    // All identity-matched task windows, including non-representative siblings.
    std::vector<HWND> trackedWindows;
    std::vector<HWND> documentWindows;
};

struct DockRunningAppInfo
{
    snowdesktop::dock_running_animation::Presence presence;
    std::wstring identityKey;
    std::wstring title;
    std::wstring executablePath;
    std::wstring appUserModelId;
    std::vector<std::wstring>
        ancestorExecutablePaths;
    HWND window = nullptr;
    HBITMAP iconBitmap = nullptr;
    SIZE iconBitmapSize{};
    int iconRequestedSize = 0;
    bool minimized = false;
    bool foreground = false;
    bool selected = false;
    // A per-window task retains this thumbnail across show-state changes.
    std::shared_ptr<snowdesktop::dock_window_thumbnail::Thumbnail> minimizedThumbnail;
    struct ThumbnailMotion
    {
        bool restoring;
        float fromAmount;
    };
    std::optional<ThumbnailMotion> thumbnailMotion;
    std::vector<HWND> trackedWindows;
    std::vector<HWND> documentWindows;
    std::vector<std::pair<HWND, HMONITOR>> windowMonitors;
};
