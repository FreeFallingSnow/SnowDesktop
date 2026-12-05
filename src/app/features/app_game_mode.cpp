#include "app/app.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "app/dock/dock_platform_helpers.h"
#include "dock/dock_fullscreen_policy.h"
#include "platform/foreground_fullscreen.h"
#include "system/status_bar/status_bar.h"
#include "ui/render/native_tooltip.h"
#include "widget/runtime/widget_engine.h"

#include <algorithm>

void DesktopApp::ApplyGameModeSettings()
{
    const auto& settings = generalSettings_.gameMode;
    if (controlHwnd_ && (!gameMode_.hotkeyRegistered ||
            gameMode_.hotkeyModifiers != settings.hotkeyModifiers ||
            gameMode_.hotkeyVirtualKey != settings.hotkeyVirtualKey))
    {
        if (gameMode_.hotkeyRegistered)
            UnregisterHotKey(controlHwnd_, kGameModeHotkeyId);
        gameMode_.hotkeyModifiers = settings.hotkeyModifiers;
        gameMode_.hotkeyVirtualKey = settings.hotkeyVirtualKey;
        gameMode_.hotkeyRegistered = settings.hotkeyVirtualKey &&
            RegisterHotKey(controlHwnd_, kGameModeHotkeyId,
                settings.hotkeyModifiers | MOD_NOREPEAT, settings.hotkeyVirtualKey);
        if (!gameMode_.hotkeyRegistered) gameMode_.manual = false;
    }
    if (!settings.automatic) gameMode_.suppressedProcess = 0;
    RefreshGameMode();
}

bool DesktopApp::GameModeAutoMatches(HWND foreground)
{
    const auto& settings = generalSettings_.gameMode;
    if (!settings.automatic || !foreground) return false;
    if (!IsWindowVisible(foreground) || IsIconic(foreground) ||
        snowdesktop::fullscreen::IsShellWindow(foreground)) return false;

    DWORD process = 0;
    GetWindowThreadProcessId(foreground, &process);
    if (!process || process == GetCurrentProcessId()) return false;
    const auto matches = [&](const std::vector<std::wstring>& paths, const std::wstring& path) {
        return !path.empty() && std::any_of(paths.begin(), paths.end(), [&](const auto& entry) {
            return snowdesktop::dock_fullscreen::SameExecutable(entry, path);
        });
    };
    if (gameMode_.observedWindow != foreground || gameMode_.observedProcess != process)
    {
        gameMode_.observedWindow = foreground;
        gameMode_.observedProcess = process;
        gameMode_.executable.clear();
    }
    if (gameMode_.executable.empty() && (!settings.games.empty() || !settings.fullscreenExclusions.empty()))
        gameMode_.executable = snowdesktop::dock_fullscreen::NormalizeExecutable(QueryDockProcessExecutablePath(process));
    const auto& path = gameMode_.executable;
    if (matches(settings.games, path)) return true;
    return settings.anyFullscreen && !matches(settings.fullscreenExclusions, path) &&
        snowdesktop::fullscreen::ObserveWindow(foreground).has_value();
}

void DesktopApp::RefreshGameMode()
{
    if (exitRequested_) return;
    const HWND foreground = GetForegroundWindow();
    DWORD process = 0;
    if (foreground) GetWindowThreadProcessId(foreground, &process);
    if (process && process != gameMode_.suppressedProcess) gameMode_.suppressedProcess = 0;
    const bool automatic = process && process != gameMode_.suppressedProcess &&
        GameModeAutoMatches(foreground);
    ApplyGameModePresentation(gameMode_.manual || automatic);
}

void DesktopApp::QueueGameModeFullscreenRefresh(HWND window)
{
    if (gameMode_.refreshQueued || exitRequested_ || !generalSettings_.gameMode.automatic ||
        !generalSettings_.gameMode.anyFullscreen || !window || window != GetForegroundWindow()) return;
    gameMode_.refreshQueued = true;
    uiAnimationScheduler_.ScheduleOnce(0, [this](auto) {
        gameMode_.refreshQueued = false;
        RefreshGameMode();
    });
}

void DesktopApp::ToggleGameModeHotkey(UINT modifiers, UINT virtualKey)
{
    if (!gameMode_.hotkeyRegistered || (modifiers & ~MOD_NOREPEAT) != gameMode_.hotkeyModifiers ||
        virtualKey != gameMode_.hotkeyVirtualKey) return;
    const HWND foreground = GetForegroundWindow();
    const bool automatic = GameModeAutoMatches(foreground);
    if (gameMode_.active)
    {
        gameMode_.manual = false;
        if (automatic) GetWindowThreadProcessId(foreground, &gameMode_.suppressedProcess);
    }
    else
    {
        gameMode_.suppressedProcess = 0;
        gameMode_.manual = !automatic;
    }
    RefreshGameMode();
}

void DesktopApp::ApplyGameModePresentation(bool active)
{
    const bool dockMasked = active && generalSettings_.gameMode.maskDockWidgets;
    const bool informationMasked = active && generalSettings_.gameMode.maskStatusInformation;
    const bool desktopChanged = gameMode_.active != active;
    const bool dockChanged = gameMode_.dockMasked != dockMasked;
    const bool informationChanged = gameMode_.informationMasked != informationMasked;
    if (!desktopChanged && !dockChanged && !informationChanged) return;
    gameMode_.active = active;
    gameMode_.dockMasked = dockMasked;
    gameMode_.informationMasked = informationMasked;
    SyncBarWidgetRuntime();
    if (desktopChanged)
    {
        if (active)
        {
            if (widgetEngine_)
            {
                widgetEngine_->ClearHostViewKeyState();
                widgetEngine_->CancelInteractionPointerPress();
            }
            if (!luaWidgetPanelRequest_.widgetId.empty())
                CloseLuaWidgetPanel({}, "dismissed");
            if (popupWidgetIndex_ < widgets_.size() && !dockFolderPopupOpen_)
                CloseCollectionPopup();
        }
        if (hwnd_)
            for (const auto& widget : widgets_)
            {
                if (IsGroupedWidget(widget) || IsRectEmpty(&widget.bounds)) continue;
                auto bounds = GetStandaloneWidgetFrameRect(widget);
                if (const auto old = desktopWidgetCompositionItems_.find(widget.id);
                    old != desktopWidgetCompositionItems_.end())
                    UnionRect(&bounds, &bounds, &old->second.bounds);
                InflateRect(&bounds, 2, 2);
                InvalidateRect(hwnd_, &bounds, FALSE);
            }
    }
    if (dockChanged)
    {
        InvalidateDockRects(FALSE, false, true);
    }
    if ((dockChanged || informationChanged) && statusBar_)
        statusBar_->SetGameModeMasks(dockMasked, informationMasked);
}

void DesktopApp::DrawGameModeMask(ID2D1DeviceContext* context, RECT bounds, UINT dpi,
    int contentTheme, bool label)
{
    const float scale = static_cast<float>(dpi ? dpi : USER_DEFAULT_SCREEN_DPI) / USER_DEFAULT_SCREEN_DPI;
    const bool light = contentTheme == 1;
    const bool hc = snowdesktop::NativeTooltipHighContrast();
    const auto fill = hc ? snowdesktop::NativeTooltipSystemColor(COLOR_WINDOW)
        : D2D1::ColorF(light ? 0xf2f2f2 : 0x252525, label ? .94f : .75f);
    const auto ink = hc ? snowdesktop::NativeTooltipSystemColor(COLOR_WINDOWTEXT)
        : D2D1::ColorF(light ? 0x333333 : 0xe8e8e8);
    if (!label) InflateRect(&bounds, -2, -3);
    if (IsRectEmpty(&bounds)) return;
    DrawWidgetPanelBackground(context, bounds, (label ? 8.f : 4.f) * scale,
        fill, ink, false, hc ? 1.f : 0.f, nullptr, false);
    if (label)
        DrawD2DTextEllipsis(context, _LW("settings.gameMode.paused"), bounds,
            GetCollectionPopupTextFormat(scale, false), ink, DWRITE_TEXT_ALIGNMENT_CENTER,
            DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
}
