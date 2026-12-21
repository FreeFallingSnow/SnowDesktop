#include "app/app.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "app/dock/dock_platform_helpers.h"
#include "app/widgets/lua_floating_windows.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/performance_trace.h"
#include "dock/dock_fullscreen_policy.h"
#include "navigation/navigation_settings.h"
#include "platform/foreground_fullscreen.h"
#include "platform/game_mode_guard.h"
#include "platform/operation_feedback.h"
#include "settings/settings_window.h"
#include "system/status_bar/status_bar.h"
#include "ui/render/game_mode_mask.h"
#include "ui/render/native_tooltip.h"
#include "widget/runtime/widget_engine.h"

#include <algorithm>
#include <dxgi1_3.h>

void DesktopApp::ApplyGameModeSettings()
{
    const auto& settings = generalSettings_.gameMode;
    const bool shortcutChanged = gameMode_.hotkeyModifiers != settings.hotkeyModifiers ||
        gameMode_.hotkeyVirtualKey != settings.hotkeyVirtualKey;
    if (controlHwnd_ && (!gameMode_.hotkeyRegistered || shortcutChanged))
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
    if (shortcutChanged && gameMode_.active && hwnd_)
        InvalidateRect(hwnd_, nullptr, FALSE);
}

DesktopApp::GameModeTrigger DesktopApp::GetAutomaticGameModeTrigger(HWND foreground)
{
    const auto& settings = generalSettings_.gameMode;
    if (!settings.automatic || !foreground) return GameModeTrigger::None;
    if (!IsWindowVisible(foreground) || IsIconic(foreground) ||
        snowdesktop::fullscreen::IsShellWindow(foreground)) return GameModeTrigger::None;

    DWORD process = 0;
    GetWindowThreadProcessId(foreground, &process);
    if (!process || process == GetCurrentProcessId()) return GameModeTrigger::None;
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
    if (matches(settings.games, path)) return GameModeTrigger::ListedGame;
    if (settings.anyFullscreen && !matches(settings.fullscreenExclusions, path) &&
        snowdesktop::fullscreen::ObserveWindow(foreground).has_value()) return GameModeTrigger::Fullscreen;
    return GameModeTrigger::None;
}

void DesktopApp::RefreshGameMode()
{
    if (exitRequested_) return;
    const HWND foreground = GetForegroundWindow();
    DWORD process = 0;
    if (foreground) GetWindowThreadProcessId(foreground, &process);
    if (process && process != gameMode_.suppressedProcess) gameMode_.suppressedProcess = 0;
    const auto automatic = process && process != gameMode_.suppressedProcess
        ? GetAutomaticGameModeTrigger(foreground) : GameModeTrigger::None;
    ApplyGameModePresentation(gameMode_.manual ? GameModeTrigger::Shortcut : automatic);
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
    if (gameMode_.active)
    {
        ExitGameMode();
        return;
    }
    gameMode_.suppressedProcess = 0;
    gameMode_.manual = GetAutomaticGameModeTrigger(GetForegroundWindow()) == GameModeTrigger::None;
    RefreshGameMode();
}

void DesktopApp::ExitGameMode()
{
    if (!gameMode_.active) return;
    gameMode_.manual = false;
    const HWND foreground = GetForegroundWindow();
    if (GetAutomaticGameModeTrigger(foreground) != GameModeTrigger::None)
        GetWindowThreadProcessId(foreground, &gameMode_.suppressedProcess);
    RefreshGameMode();
}

RECT DesktopApp::GameModePauseButtonAt(POINT point) const
{
    if (!gameMode_.active || handlingFloatingPopupInput_ || handlingFloatingDockInput_)
        return {};
    for (const auto& page : gridPages_)
    {
        if (!PtInRect(&page.bounds, point)) continue;
        const auto button = snowdesktop::GetGameModeMaskLayout(page.bounds, page.dpiX).pauseButton;
        if (PtInRect(&button, point) && !IsPointOccludedByOpenPopup(point) &&
            !IsPointOccludedByLuaWidgetPanel(point))
            return button;
        break;
    }
    return {};
}

void DesktopApp::UpdateGameModePauseHover(std::optional<POINT> point)
{
    const RECT next = point ? GameModePauseButtonAt(*point) : RECT{};
    auto& previous = gameMode_.hoveredPauseButton;
    if (EqualRect(&previous, &next))
        return;
    if (hwnd_ && !IsRectEmpty(&previous)) InvalidateRect(hwnd_, &previous, FALSE);
    previous = next;
    if (hwnd_ && !IsRectEmpty(&next)) InvalidateRect(hwnd_, &next, FALSE);
}

void DesktopApp::HandleDesktopGameModeMaskClick(POINT point)
{
    if (const auto button = GameModePauseButtonAt(point); !IsRectEmpty(&button))
        EnterExtremeGameMode();
    else
        ExitGameMode();
}

void DesktopApp::EnterExtremeGameMode()
{
    if (!gameMode_.active || exitRequested_ || preparedRestart_ || layoutExitSaveInProgress_ || !controlHwnd_)
        return;
    if (settingsWindow_ && settingsWindow_->IsVisible() && !settingsWindow_->FlushPendingChanges())
        return;
    if (!gameMode_.active || exitRequested_ || preparedRestart_)
        return;
    if (!ConfirmLayoutSaveForExit() || !gameMode_.active || !controlHwnd_)
        return;

    const bool wasRegistered = gameMode_.hotkeyRegistered;
    NavigationSettings shortcut{};
    shortcut.modifiers = wasRegistered ? gameMode_.hotkeyModifiers : MOD_CONTROL | MOD_ALT;
    shortcut.virtualKey = wasRegistered ? gameMode_.hotkeyVirtualKey : 'G';
    const snowdesktop::game_mode_guard::Presentation presentation{
        shortcut.modifiers, shortcut.virtualKey, CurrentPersonalization().contentTheme == 1,
        _LW("settings.gameMode.overlay.extreme.title"),
        _LW("settings.gameMode.overlay.extreme.reason"),
        std::wstring(_LW("app.settings.hotkey")) + L" · " + FormatNavigationHotkey(shortcut),
        _LW("settings.gameMode.overlay.extreme.restore"),
        _LW("settings.gameMode.overlay.extreme.launchHint"),
        _LW("settings.gameMode.overlay.extreme.restoreError")
    };

    const bool released = !wasRegistered || UnregisterHotKey(controlHwnd_, kGameModeHotkeyId);
    const DWORD error = released ? snowdesktop::game_mode_guard::Start(presentation)
        : ERROR_HOTKEY_NOT_REGISTERED;
    if (error == ERROR_SUCCESS)
    {
        CompleteExitRequest();
        return;
    }
    if (released && wasRegistered)
        gameMode_.hotkeyRegistered = RegisterHotKey(controlHwnd_, kGameModeHotkeyId,
            shortcut.modifiers | MOD_NOREPEAT, shortcut.virtualKey) != FALSE;
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, (L"Desktop suspension handoff failed, error=" +
        std::to_wstring(error)).c_str(), DiagnosticLogLevel::Warning);
    ExitGameMode();
    if (hwnd_) UpdateWindow(hwnd_);
    snowdesktop::operation_feedback::ShowMessageBox(controlHwnd_, _LW("settings.gameMode.overlay.extreme.error"),
        presentation.title.c_str(), MB_OK | MB_ICONERROR);
}

void DesktopApp::ApplyGameModePresentation(GameModeTrigger trigger)
{
    const bool active = trigger != GameModeTrigger::None;
    const bool dockMasked = active && generalSettings_.gameMode.maskDockWidgets;
    const bool informationMasked = active && generalSettings_.gameMode.maskStatusInformation;
    const bool reclaimResources = active && generalSettings_.gameMode.reclaimResources;
    const bool desktopChanged = gameMode_.active != active;
    const bool dockChanged = gameMode_.dockMasked != dockMasked;
    const bool informationChanged = gameMode_.informationMasked != informationMasked;
    const bool triggerChanged = gameMode_.trigger != trigger;
    const bool reclaimChanged = gameMode_.reclaimResources != reclaimResources;
    if (reclaimChanged || dockChanged || informationChanged)
    {
        constexpr ULONGLONG reclaimDelayMs = 3000;
        gameMode_.reclaimResources = reclaimResources;
        gameMode_.reclaimAt = reclaimResources ? GetTickCount64() + reclaimDelayMs : 0;
    }
    if (!desktopChanged && !dockChanged && !informationChanged && !triggerChanged) return;
    gameMode_.trigger = trigger;
    gameMode_.active = active;
    if (!active) gameMode_.hoveredPauseButton = {};
    gameMode_.dockMasked = dockMasked;
    gameMode_.informationMasked = informationMasked;
    if (desktopChanged || dockChanged || informationChanged) SyncBarWidgetRuntime();
    if (triggerChanged && hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    if (desktopChanged)
    {
        if (luaFloatingWindows_) luaFloatingWindows_->Refresh();
        RefreshNativeWidgets();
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
    }
    if (dockChanged)
    {
        InvalidateDockRects(FALSE, false, true);
    }
    if ((dockChanged || informationChanged) && statusBar_)
        statusBar_->SetGameModeMasks(dockMasked, informationMasked);
}

void DesktopApp::ReclaimGameModeResourcesIfDue()
{
    if (!gameMode_.reclaimAt || GetTickCount64() < gameMode_.reclaimAt ||
        compositionPaintInProgress_ || IsAnyPersistentDockHostPainting() ||
        floatingPopupCompositionPaintInProgress_)
        return;

    gameMode_.reclaimAt = 0;
    snowdesktop::performance::Scope trace("shared.maintenance", "game_mode.reclaim_resources");
    if (widgetEngine_) widgetEngine_->TrimHiddenRenderCaches();
    if (d2dDevice_) d2dDevice_->ClearResources();
    if (gameMode_.dockMasked && gameMode_.informationMasked && d3dDevice_)
    {
        // The Dock and status bar still draw live controls on this device.
        // Leave their bindings intact and let DXGI evict its unused buffers.
        ComPtr<IDXGIDevice3> dxgiDevice;
        if (SUCCEEDED(d3dDevice_.As(&dxgiDevice)))
            dxgiDevice->Trim();
    }
}

void DesktopApp::DrawGameModeMask(ID2D1DeviceContext* context, RECT bounds, UINT dpi,
    int contentTheme, bool label)
{
    const float scale = static_cast<float>(dpi ? dpi : USER_DEFAULT_SCREEN_DPI) / USER_DEFAULT_SCREEN_DPI;
    const bool light = contentTheme == 1;
    const bool hc = snowdesktop::NativeTooltipHighContrast();
    const auto fill = hc ? snowdesktop::NativeTooltipSystemColor(COLOR_WINDOW)
        : D2D1::ColorF(light ? 0xf2f2f2 : 0x252525, .24f);
    const auto ink = hc ? snowdesktop::NativeTooltipSystemColor(COLOR_WINDOWTEXT)
        : D2D1::ColorF(light ? 0x333333 : 0xe8e8e8);
    DrawD2DFilledRectangle(context, bounds, fill, D2D1::ColorF(0, 0.0f));
    if (!label) return;
    const auto layout = snowdesktop::GetGameModeMaskLayout(bounds, dpi);
    const auto titleHeight = layout.titleHeight;
    const auto lineHeight = layout.lineHeight;
    RECT line{bounds.left, layout.titleTop, bounds.right, 0};
    const LONG iconBottom = line.top - static_cast<LONG>(4.f * scale);
    const LONG iconTop = iconBottom - static_cast<LONG>(40.f * scale);
    snowdesktop::DrawGameModeIcon(context, dwriteFactory_.Get(),
        { bounds.left, iconTop, bounds.right, iconBottom }, 38.f * scale, ink);
    const auto drawLine = [&](const std::wstring& text, LONG height, float fontScale, bool bold) {
        line.bottom = line.top + height;
        DrawD2DTextEllipsis(context, text, line, GetCollectionPopupTextFormat(scale * fontScale, bold),
            ink, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        line.top = line.bottom;
    };
    drawLine(_LW("settings.gameMode.page"), titleHeight, 1.5f, true);
    switch (gameMode_.trigger)
    {
    case GameModeTrigger::Shortcut:
        drawLine(_LW("settings.gameMode.overlay.shortcut"), lineHeight, 1.f, false);
        break;
    case GameModeTrigger::ListedGame:
        drawLine(_LW("settings.gameMode.overlay.listedGame"), lineHeight, 1.f, false);
        break;
    case GameModeTrigger::Fullscreen:
        drawLine(_LW("settings.gameMode.overlay.fullscreen"), lineHeight, 1.f, false);
        break;
    case GameModeTrigger::None:
        break;
    }
    NavigationSettings shortcut{};
    shortcut.modifiers = generalSettings_.gameMode.hotkeyModifiers;
    shortcut.virtualKey = generalSettings_.gameMode.hotkeyVirtualKey;
    const auto chord = shortcut.virtualKey
        ? FormatNavigationHotkey(shortcut) : _LW("app.settings.hotkey_not_set");
    drawLine(std::wstring(_LW("app.settings.hotkey")) + L" · " + chord, lineHeight, 1.f, false);
    drawLine(_LW("settings.gameMode.overlay.dismiss"), lineHeight, 1.f, false);
    const bool hovered = EqualRect(&layout.pauseButton, &gameMode_.hoveredPauseButton);
    const auto buttonFill = hc
        ? snowdesktop::NativeTooltipSystemColor(hovered ? COLOR_HIGHLIGHT : COLOR_WINDOW)
        : D2D1::ColorF(light ? 0xffffff : 0x161616, hovered ? .86f : .46f);
    const auto buttonInk = hc && hovered ? snowdesktop::NativeTooltipSystemColor(COLOR_HIGHLIGHTTEXT) : ink;
    const auto border = hc ? buttonInk : D2D1::ColorF(0, 0.0f);
    DrawD2DRoundedRectangle(context, layout.pauseButton, 7.f * scale, buttonFill, border, scale);
    DrawD2DTextEllipsis(context, _LW("settings.gameMode.overlay.extreme.enter"), layout.pauseButton,
        GetCollectionPopupTextFormat(scale, true), buttonInk,
        DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
}
