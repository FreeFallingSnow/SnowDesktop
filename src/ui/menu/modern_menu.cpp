#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"
#include "ui/render/app_font.h"
#include "ui/render/ui_animation_scheduler.h"
#include "app/render/desktop_backdrop_compositor.h"
#include "modern_menu.h"
#include "submenu_entrance.h"
#include "modern_menu_input.h"
#include "menu_control_snapshot.h"
#include "ui/input/text_input_state.h"
#include "platform/foreground_fullscreen.h"
#include "platform/window_support/window_support_pointer_metadata.h"
#include "platform/window_support/window_support_runtime.h"
#include "ui/render/smooth_corner_geometry.h"

#include "menu_icon_render.h"
#include "diagnostics/performance_trace.h"
#include "diagnostics/window_order_log.h"
#include "modern_menu_appearance_rules.h"
#include "modern_menu_access_keys.h"
#include "keyboard_context_menu.h"
#include "modern_menu_key_tip_overlay.h"
#include "modern_menu_scroll_hint.h"
#include "modern_menu_dynamic_items_rules.h"
#include "modern_menu_root_placement.h"
#include "modern_menu_dismissal_rules.h"

#include <dwmapi.h>
#include <imm.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <memory>
#include <optional>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace snowdesktop::modern_menu
{
namespace
{

constexpr wchar_t kMenuWindowClass[] =
    L"SnowDesktop.ModernMenuPopup";
constexpr UINT_PTR kSubmenuHoverTimer = 1;
constexpr int kHoverResumeDistanceDip = 4;
constexpr UINT_PTR kTextCaretTimer = 3;
constexpr UINT_PTR kSubmenuEntranceTimer = 4;
constexpr UINT kTextCaretBlinkMs = 530;
constexpr UINT kCancelMessage = WM_APP + 0x311;
constexpr UINT kCheckForegroundMessage = WM_APP + 0x312;
std::atomic<HWND> gActiveRootMenu{ nullptr };
std::atomic<std::uint64_t> gControlSession{0};

struct OutsideMiddlePress
{
    DWORD time;
    POINT point;
};
thread_local std::optional<OutsideMiddlePress> gOutsideMiddlePress;

struct MenuTouchTap
{
    POINT start;
    POINT end;
    DWORD downTime;
    DWORD upTime;
    int slop;
};
thread_local std::optional<MenuTouchTap> gMenuTouchTap;
thread_local UINT gCompletedTouchCommand = 0;

bool MatchesMenuTouchTap(POINT point, DWORD time, bool directPress)
{
    if (!gMenuTouchTap) return false;
    const auto& tap = *gMenuTouchTap;
    // Raw touch observations can lead the corresponding pointer message.
    // Compatibility mouse messages can also be queued after the release.
    const LONG sinceDown = static_cast<LONG>(time - tap.downTime);
    const LONG sinceUp = static_cast<LONG>(time - tap.upTime);
    if (sinceDown < -40 || sinceUp > (directPress ? 0 : 100)) return false;
    const int tolerance = directPress ? (std::max)(tap.slop, 12) : tap.slop;
    const auto isNearContact = [point, tolerance](POINT contact) {
        return std::abs(point.x - contact.x) <= tolerance &&
            std::abs(point.y - contact.y) <= tolerance;
    };
    return isNearContact(tap.start) || isNearContact(tap.end);
}

bool IsWindowAbove(HWND upper, HWND lower)
{
    if (!upper || !lower) return false;
    HWND current = upper;
    for (unsigned visited = 0; current && visited < 4096;
         ++visited, current = GetWindow(current, GW_HWNDNEXT))
        if (current == lower) return true;
    return false;
}

int Scale(int value, UINT dpi)
{
    return std::max(1, MulDiv(value, static_cast<int>(dpi),
        USER_DEFAULT_SCREEN_DPI));
}

bool IsSelectable(const Item& item)
{
    return !item.separator && !item.textInput && item.enabled;
}

bool IsInlineIconSlot(const Item& item)
{
    return item.inlineContent == InlineContent::IconOnly ||
        item.inlineContent == InlineContent::Spacer;
}

Appearance ResolveEffectiveAppearance(const Options& options)
{
    return appearance_rules::ResolveForCurrentWindows(
        options.appearance, options.lightTheme);
}

// SetWindowCompositionAttribute is intentionally resolved dynamically: it is
// available on supported Windows versions but is not part of the public SDK
// import library. The documented DWM transient backdrop and acrylic accent
// supply the Windows 11 layered menu material.
enum class WindowCompositionAttribute
{
    AccentPolicy = 19,
};

enum class AccentState
{
    Disabled = 0,
    BlurBehind = 3,
    AcrylicBlurBehind = 4,
};

struct AccentPolicy
{
    AccentState state = AccentState::Disabled;
    DWORD flags = 0;
    DWORD gradientColor = 0;
    DWORD animationId = 0;
};

struct WindowCompositionAttributeData
{
    WindowCompositionAttribute attribute =
        WindowCompositionAttribute::AccentPolicy;
    void* data = nullptr;
    size_t size = 0;
};

using SetWindowCompositionAttributeFn = BOOL(WINAPI*)(
    HWND, WindowCompositionAttributeData*);
using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(
    HWND, DWORD, const void*, DWORD);
using DwmExtendFrameIntoClientAreaFn = HRESULT(WINAPI*)(
    HWND, const MARGINS*);

class MenuController;
thread_local MenuController* gControlController = nullptr;

enum class SubmenuHover { None, Open, Close };

struct Popup
{
    DesktopBackdropCompositor content;
    MenuKeyTipOverlay keyTipOverlay;
    MenuController* controller = nullptr;
    std::vector<Item>* items = nullptr;
    HWND hwnd = nullptr;
    int depth = 0;
    int parentItem = -1;
    int hoveredItem = -1;
    int keyboardItem = -1;
    bool hoverNeedsReport = false;
    SubmenuHover submenuHover = SubmenuHover::None;
    ULONGLONG submenuHoverDue = 0;
    int scrollOffset = 0;
    snowdesktop::touch_input::Contact touchContact;
    DWORD touchDownTime = 0;
    int touchStartScroll = 0;
    int touchStartHorizontalScroll = 0;
    snowdesktop::touch_input::GestureAction touchAction = snowdesktop::touch_input::GestureAction::Pending;
    bool touchInHorizontalLane = false;
    int scrollBand = 0;
    int scrollTopBand = 0, scrollBottomBand = 0;
    int scrollHover = 0;
    int horizontalScrollOffset = 0;
    int horizontalScrollContentWidth = 0;
    RECT horizontalScrollRect{};
    int contentHeight = 0;
    int viewportHeight = 0;
    int panelWidth = 0;
    int panelHeight = 0;
    int windowWidth = 0;
    int windowHeight = 0;
    POINT panelScreenOrigin{};
    SIZE presentedSize{};
    LONG viewportSourceTop = 0;
    std::optional<SubmenuEntrance> entrance;
    UiScheduleToken entranceFrame = 0;
    BYTE entranceAlpha = 1;
    RECT workArea{};
    menu_icon::Metrics rowMetrics;
    std::vector<RECT> itemRects;
    std::vector<int> navigationOrder;
    RECT quickSeparatorRect{};
    int quickActionRight = 0;
    std::wstring initialInputText;

    POINT ScenePoint(POINT point) const noexcept
    {
        point.y += viewportSourceTop;
        return point;
    }
};

class MenuController
{
public:
    MenuController(const std::vector<Item>& rootItems,
        const Options& options)
        : rootItems_(rootItems), options_(options),
          effectiveAppearance_(ResolveEffectiveAppearance(options)),
          lightTheme_(appearance_rules::IsLightTheme(
              effectiveAppearance_, options.lightTheme)),
          blurEnabled_(appearance_rules::UsesSystemBlur(
              effectiveAppearance_)),
          palette_(menu_icon::ResolvePalette(lightTheme_)),
          metrics_(menu_icon::ResolveMetrics(options.dpi,
              appearance_rules::IsWin10Style(effectiveAppearance_))),
          // Acrylic is composed for the complete HWND and does not respect an
          // inset alpha-only shadow margin.  Its window must therefore match
          // the panel bounds exactly; DWM supplies the material shadow.
          shadowSize_(blurEnabled_ ? 0 : Scale(
              appearance_rules::IsWin10Style(effectiveAppearance_) ? 6 : 12,
              options.dpi)),
          panelPadding_(Scale(appearance_rules::PanelPaddingDip(
              effectiveAppearance_), options.dpi)),
          panelRadius_(Scale(appearance_rules::PanelRadiusDip(
              effectiveAppearance_), options.dpi))
    {
        const int textHeight = -metrics_.textFontHeight;
        const int iconHeight = -metrics_.iconFontHeight;
        const int submenuArrowHeight = -metrics_.submenuArrowFontHeight;
        const int quickTextHeight = -metrics_.quickActionTextFontHeight;
        const int quickIconHeight = -metrics_.quickActionFontHeight;
        const bool win10Style = appearance_rules::IsWin10Style(effectiveAppearance_);
        if (win10Style)
        {
            // Match native menu typography, including the user's text size,
            // at the popup DPI. Explicit application font choices still win.
            NONCLIENTMETRICSW systemMetrics{};
            systemMetrics.cbSize = sizeof(systemMetrics);
            if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS,
                    sizeof(systemMetrics), &systemMetrics, 0, metrics_.dpi))
            {
                LOGFONTW font = systemMetrics.lfMenuFont;
                const auto family = snowdesktop::app_fonts::GdiFamily(font.lfFaceName);
                wcsncpy_s(font.lfFaceName, family.c_str(), _TRUNCATE);
                textFont_ = CreateFontIndirectW(&font);
            }
        }
        if (!textFont_)
            textFont_ = CreateFontW(textHeight, 0, 0, 0, FW_NORMAL,
                FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_DONTCARE, snowdesktop::app_fonts::GdiFamily().c_str());
        if (win10Style && textFont_)
        {
            if (HDC dc = GetDC(nullptr))
            {
                HGDIOBJ previousFont = SelectObject(dc, textFont_);
                TEXTMETRICW textMetrics{};
                if (GetTextMetricsW(dc, &textMetrics))
                    metrics_.rowHeight = std::max(metrics_.rowHeight,
                        static_cast<int>(textMetrics.tmHeight) + Scale(6, metrics_.dpi));
                if (previousFont) SelectObject(dc, previousFont);
                ReleaseDC(nullptr, dc);
            }
        }
        // Only the official Regular face is embedded.  Requesting Semibold
        // makes GDI synthesize thicker outlines, which distorts the 20px
        // Fluent masters most visibly on 96-DPI / low-resolution screens.
        fluentIconFont_ = CreateFontW(iconHeight, 0, 0, 0, FW_NORMAL,
            FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS,
            CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"FluentSystemIcons-Regular");
        submenuArrowFont_ = CreateFontW(submenuArrowHeight, 0, 0, 0,
            FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
            L"FluentSystemIcons-Regular");
        fontAwesomeIconFont_ = CreateFontW(iconHeight, 0, 0, 0, FW_NORMAL,
            FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE,
            L"Font Awesome 6 Free Solid");
        quickTextFont_ = CreateFontW(quickTextHeight, 0, 0, 0, FW_NORMAL,
            FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, snowdesktop::app_fonts::GdiFamily().c_str());
        quickFluentIconFont_ = CreateFontW(quickIconHeight, 0, 0, 0,
            FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
            L"FluentSystemIcons-Regular");
        quickFontAwesomeIconFont_ = CreateFontW(quickIconHeight, 0, 0, 0,
            FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
            L"Font Awesome 6 Free Solid");
    }

    ~MenuController()
    {
        StopOutsideClickObserver();
        CloseFromDepth(0);
        if (fontAwesomeIconFont_)
            DeleteObject(fontAwesomeIconFont_);
        if (submenuArrowFont_)
            DeleteObject(submenuArrowFont_);
        if (fluentIconFont_)
            DeleteObject(fluentIconFont_);
        if (quickFontAwesomeIconFont_)
            DeleteObject(quickFontAwesomeIconFont_);
        if (quickFluentIconFont_)
            DeleteObject(quickFluentIconFont_);
        if (quickTextFont_)
            DeleteObject(quickTextFont_);
        if (textFont_)
            DeleteObject(textFont_);
    }

    Result Run()
    {
        if (rootItems_.empty() || !RegisterWindowClass())
            return {};

        // A desktop Dock may temporarily be topmost during Show Desktop,
        // despite not being summoned. Do not make it the menu's native owner:
        // activation would then also reorder that independent desktop surface.
        if (ResolveZOrderFloor())
            options_.topmost = true;
        if (!OpenPopup(rootItems_, 0, -1, options_.anchor, nullptr))
            return {};

        openedAt_ = GetTickCount();
        HWND rootWindow = nullptr;
        if (!popups_.empty() && popups_.front()->hwnd)
        {
            rootWindow = popups_.front()->hwnd;
            const HWND previous = gActiveRootMenu.exchange(rootWindow);
            if (previous && previous != rootWindow && IsWindow(previous))
            {
                // A new context-menu request replaces the existing session.
                // Hide synchronously so nested modal loops never leave two
                // Dock menus visible while the old loop processes dismissal.
                ShowWindow(previous, SW_HIDE);
                PostMessageW(previous, kCancelMessage, TRUE, 0);
            }
            snowdesktop::private_pointer::SetInputForeground(rootWindow);
            snowdesktop::private_pointer::SetInputFocus(rootWindow);
            StartOutsideClickObserver();
            RestoreOwnedPopupZOrder();
            if (KeyboardContextMenu::Consume())
            {
                SetKeyTipScope(popups_.front().get());
                if (FindFocusedTextInput(*popups_.front())) Render(*popups_.front());
            }
            TraceOwnedPopupZOrder(
                L"session-start", nullptr, true);
        }

        MSG message{};
        bool quitReceived = false;
        std::optional<std::vector<Item>> pendingItems;
        while (!done_ && !quitReceived)
        {
            if (outsideClickHook_)
            {
                RECT companionBounds{};
                const HWND companion = options_.zOrderCompanion ? options_.zOrderCompanion() : nullptr;
                if (companion && IsWindowVisible(companion)) GetWindowRect(companion,&companionBounds);
                outsideClickCompanionBounds_ = companionBounds;
            }
            if (options_.pollItems)
            {
                const bool touchPressed = std::ranges::any_of(popups_, [](const auto& popup) {
                    return popup->touchContact.Active();
                });
                const bool pointerSafe = !touchPressed && !pointerPressed_ && !HIWORD(GetQueueStatus(QS_MOUSEBUTTON)) &&
                                      !(snowdesktop::private_pointer::AsyncKeyState(VK_LBUTTON) & 0x8000) &&
                                      !(snowdesktop::private_pointer::AsyncKeyState(VK_RBUTTON) & 0x8000);
                POINT pointer{};
                const bool hoveringRoot = !snowdesktop::private_pointer::CursorPosition(&pointer) ||
                    snowdesktop::private_pointer::WindowAtPoint(pointer) == popups_.front()->hwnd;
                const bool canApply = (!hoveringRoot || popups_.front()->hoveredItem < 0 ||
                                       (options_.pollItemsStablePrefix && popups_.front()->scrollOffset == 0)) &&
                                      pointerSafe;
                if (!pendingItems)
                    pendingItems = options_.pollItems(rootItems_, canApply || (options_.pollPrefetchedSubmenus && pointerSafe));
                else if (options_.pollPrefetchedSubmenus && pointerSafe)
                {
                    // Merge independent replies into the pending layout while
                    // the pointer holds it in place. Stable rows below can
                    // still resolve through ApplyPrefetchedChildren.
                    if (auto next = options_.pollItems(*pendingItems, true)) pendingItems = std::move(next);
                }
                else
                    options_.pollItems(rootItems_, false);
                if (pendingItems && options_.pollPrefetchedSubmenus && pointerSafe)
                {
                    int parentDepth = -1, parentItem = -1; bool keyboard = false;
                    const bool prefetched = ApplyPrefetchedChildren(rootItems_, *pendingItems, true,
                        [&](auto &children) {
                            parentDepth = parentItem = -1;
                            for (const auto &popup : popups_) if (popup->items == &children)
                            {
                                parentDepth = popup->depth - 1; parentItem = popup->parentItem;
                                keyboard = activeDepth_ == popup->depth;
                                break;
                            }
                            // Destroy the loading popup before changing its backing
                            // items. Root items and their hit geometry stay intact.
                            if (parentDepth >= 0) CloseFromDepth(parentDepth + 1);
                        },
                        [&](auto &) {
                            if (parentDepth >= 0 && static_cast<size_t>(parentDepth) < popups_.size())
                                OpenSubmenu(*popups_[parentDepth], parentItem, keyboard, false);
                        });
                    if (prefetched)
                        for (const auto &popup : popups_) Render(*popup);
                }
                bool stable = true;
                const int hovered = popups_.empty() ? -1 : popups_.front()->hoveredItem;
                if (pendingItems && hoveringRoot && hovered >= 0)
                {
                    stable = options_.pollItemsStablePrefix &&
                        PreservesHoveredRow(rootItems_, *pendingItems, hovered);
                }
                if (pendingItems && canApply && stable)
                {
                    const int selected = popups_.front()->keyboardItem;
                    const UINT selectedCommand = selected >= 0 && static_cast<size_t>(selected) < rootItems_.size()
                        ? rootItems_[selected].command : 0;
                    const UINT hoveredCommand = hovered >= 0 && static_cast<size_t>(hovered) < rootItems_.size()
                        ? rootItems_[hovered].command : 0;
                    ApplyPolledItems(std::move(*pendingItems));
                    pendingItems.reset();
                    const int activeDepth = activeDepth_;
                    const bool canReflow = options_.wrappedRootLabels && !hoveringRoot;
                    RefreshPopup(*popups_.front(), !canReflow, true);
                    if (hoveredCommand)
                        for (size_t i = 0; i < rootItems_.size(); ++i)
                            if (rootItems_[i].command == hoveredCommand)
                            {
                                SetHoveredItem(*popups_.front(), static_cast<int>(i), false, false);
                                break;
                            }
                    if (selectedCommand)
                        for (size_t i = 0; i < rootItems_.size(); ++i)
                            if (rootItems_[i].command == selectedCommand)
                            {
                                // Restoring a highlight must not reopen a cascade
                                // the user just dismissed while the query ran.
                                EnsureVisible(*popups_.front(), static_cast<int>(i));
                                SetHoveredItem(*popups_.front(), static_cast<int>(i), true, false);
                                break;
                            }
                    activeDepth_ = activeDepth;
                    if (!options_.pollItemsFinished || options_.pollItemsFinished())
                        options_.pollItems = {};
                }
            }
            const HANDLE scheduledWork =
                options_.eventPump.scheduledWorkHandle;
            const DWORD handleCount = scheduledWork ? 1U : 0U;
            const DWORD waitResult = MsgWaitForMultipleObjectsEx(
                handleCount,
                scheduledWork ? &scheduledWork : nullptr,
                options_.pollItems ? 50 : INFINITE,
                QS_ALLINPUT,
                MWMO_INPUTAVAILABLE);
            if (waitResult == WAIT_FAILED)
                break;
            const bool scheduledWorkWasReady =
                handleCount == 1 &&
                waitResult == WAIT_OBJECT_0;

            unsigned processedMessages = 0;
            while (!done_ && processedMessages < 64 &&
                PeekMessageW(
                    &message, nullptr, 0, 0, PM_REMOVE))
            {
                // Private events are sent to the real popup procedure from
                // their own queue. Messages dequeued here are physical input;
                // they must not dismiss or operate a private menu session.
                if (!snowdesktop::private_pointer::MessageAllowed(message.hwnd, message.message, message.wParam, message.lParam))
                { ++processedMessages; continue; }
                if (message.message == WM_QUIT)
                {
                    PostQuitMessage(
                        static_cast<int>(message.wParam));
                    quitReceived = true;
                    break;
                }
                if ((message.message == WM_LBUTTONDOWN || message.message == WM_LBUTTONUP ||
                     message.message == WM_LBUTTONDBLCLK) &&
                    IsMouseReplayFromMenuTouch(message.hwnd,
                        {GET_X_LPARAM(message.lParam), GET_Y_LPARAM(message.lParam)}))
                {
                    ++processedMessages;
                    continue;
                }
                const bool pointerPress =
                    (message.message == WM_POINTERDOWN &&
                        IS_POINTER_PRIMARY_WPARAM(message.wParam) &&
                        snowdesktop::touch_input::IsTouchPointer(message.wParam)) ||
                    message.message == WM_LBUTTONDOWN ||
                    message.message == WM_RBUTTONDOWN ||
                    message.message == WM_MBUTTONDOWN ||
                    message.message == WM_XBUTTONDOWN ||
                    message.message == WM_NCLBUTTONDOWN ||
                    message.message == WM_NCRBUTTONDOWN ||
                    message.message == WM_NCMBUTTONDOWN ||
                    message.message == WM_NCXBUTTONDOWN;
                if (pointerPress && !IsSessionWindow(message.hwnd))
                {
                    // Desktop, Dock and popup hosts can use MA_NOACTIVATE,
                    // so an outside press need not generate WM_ACTIVATE.
                    // Close through the shared menu loop before the host
                    // handles the click, retaining ordinary click routing.
                    TraceInput(L"outside-queued-press", message.hwnd, message.message);
                    Cancel();
                }
                if (pointerPress && keyTipDepth_ >= 0)
                    SetKeyTipScope(nullptr);
                if (!HandleAccessKeyMessage(message))
                {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                TraceOwnedPopupZOrder(
                    L"after-dispatch", &message, false);
                RestoreOwnedPopupZOrder();
                if (options_.eventPump.flushPresentation)
                    options_.eventPump.flushPresentation();
                TraceOwnedPopupZOrder(
                    L"after-presentation", &message, false);
                RestoreOwnedPopupZOrder();
                ++processedMessages;
            }

            // Pointer and window messages stay ahead of animation ticks. A
            // nested menu loop must preserve the same ordering as the main
            // application loop; otherwise a continuously-signalled animation
            // can repeatedly jump ahead of hover and drag feedback.
            if (scheduledWork &&
                options_.eventPump.dispatchScheduledWork &&
                (scheduledWorkWasReady ||
                    WaitForSingleObject(scheduledWork, 0) ==
                        WAIT_OBJECT_0))
            {
                options_.eventPump.dispatchScheduledWork();
                TraceOwnedPopupZOrder(
                    L"after-scheduled-work", nullptr, false);
                RestoreOwnedPopupZOrder();
                if (options_.eventPump.flushPresentation)
                    options_.eventPump.flushPresentation();
                TraceOwnedPopupZOrder(
                    L"after-scheduled-presentation", nullptr,
                    false);
                RestoreOwnedPopupZOrder();
            }
        }

        TraceOwnedPopupZOrder(L"session-end", nullptr, true);
        // Activation can change before its posted cancellation is dispatched.
        // Sample while our popup HWNDs still exist so their normal destruction
        // cannot be mistaken for the user switching to an unrelated window.
        const HWND foreground = snowdesktop::private_pointer::ForegroundWindow();
        if (foreground && !IsSessionWindow(foreground) &&
            !IsOwnerWindow(foreground))
            externalActivation_ = true;
        result_.reason = superseded_ ? ExitReason::Replaced :
            externalActivation_ ? ExitReason::ExternalActivation :
            result_.command ? ExitReason::Command :
            cancelledByEscape_ ? ExitReason::Escape : ExitReason::Cancelled;
        TraceInput(L"result", rootWindow, result_.command, static_cast<LPARAM>(result_.reason));
        if (superseded_ || externalActivation_)
        {
            // Existing hosts only consume command. They must also see a
            // cancelled operation when focus moved after an item was chosen.
            result_.command = 0;
            result_.itemScreenRect = {};
        }
        HWND expectedRoot = rootWindow;
        gActiveRootMenu.compare_exchange_strong(expectedRoot, nullptr);
        CloseFromDepth(0);
        TraceOwnedPopupZOrder(L"after-popup-destroy", nullptr, true);
        if (!superseded_ && !externalActivation_ && options_.owner &&
            IsWindow(options_.owner) && IsWindowVisible(options_.owner))
        {
            snowdesktop::fullscreen::GuardFocusRequest(false,
                snowdesktop::fullscreen::ObserveForeground, [this]() {
                    snowdesktop::private_pointer::SetInputForeground(options_.owner);
                    snowdesktop::private_pointer::SetInputFocus(options_.owner);
                });
        }
        TraceOwnedPopupZOrder(L"after-focus-restore", nullptr, true);
        // Destroying the popup and restoring focus can synchronously repaint
        // a hover-only widget exposed beneath the pointer. Submit that content
        // before the caller starts a Shell extension, whose initialization can
        // otherwise leave only the independently committed glass visible.
        if (options_.eventPump.flushPresentation)
            options_.eventPump.flushPresentation();
        return result_;
    }

    bool RetainsObservedTouchPress(POINT point, DWORD pressTime) const
    {
        if (done_ || popups_.empty() || popups_.front()->hwnd != gActiveRootMenu.load())
            return false;
        if (static_cast<LONG>(pressTime - openedAt_) <= 0)
            return true;
        // While the menu owns foreground, Windows delivers presses on its
        // windows or our other surfaces to the menu loop. An external
        // activation is handled separately. The global observation may run
        // before that delivery and hit-test a different window.
        const HWND foreground = snowdesktop::private_pointer::ForegroundWindow();
        if (IsSessionWindow(foreground) || IsOwnerWindow(foreground))
        {
            TraceInput(L"defer-observed-touch", foreground, pressTime, MAKELPARAM(point.x, point.y));
            return true;
        }
        // A menu can also be shown without taking foreground. Retain touches
        // over its visible panes until Windows dispatches their messages.
        return std::ranges::any_of(popups_, [point](const auto& popup) {
            const LONG visibleTop = popup->entrance
                ? popup->entrance->Top(0.0) : popup->panelScreenOrigin.y;
            const RECT panel{popup->panelScreenOrigin.x, visibleTop,
                popup->panelScreenOrigin.x + popup->panelWidth,
                popup->panelScreenOrigin.y + popup->panelHeight};
            return IsWindowVisible(popup->hwnd) && PtInRect(&panel, point);
        });
    }

    bool CompletedCommandUsedTouch() const noexcept { return completedCommandUsedTouch_; }

    LRESULT HandleMessage(Popup& popup, HWND hwnd,
        UINT message, WPARAM wParam, LPARAM lParam)
    {
        if (!snowdesktop::private_pointer::MessageAllowed(hwnd, message, wParam, lParam)) return 0;
        namespace touch = snowdesktop::touch_input;
        using TouchAction = touch::GestureAction;
        const bool touched = touch::Observe(message, wParam);
        if (touch::IsPointerMessage(message))
        {
            const POINT screen = touch::ScreenPoint(lParam);
            POINT point = screen;
            ScreenToClient(hwnd, &point);
            point = popup.ScenePoint(point);
            auto& contact = popup.touchContact;
            if (message == WM_POINTERDOWN && touched && IS_POINTER_PRIMARY_WPARAM(wParam))
            {
                TraceInput(L"touch-down", hwnd, wParam, lParam);
                ResetMenuTouchTap();
                contact.Begin(wParam, screen);
                popup.touchDownTime = static_cast<DWORD>(GetMessageTime());
                popup.touchStartScroll = popup.scrollOffset;
                popup.touchStartHorizontalScroll = popup.horizontalScrollOffset;
                popup.touchAction = TouchAction::Pending;
                popup.touchInHorizontalLane = MaxHorizontalScroll(popup) > 0 &&
                    PtInRect(&popup.horizontalScrollRect, point);
                popup.scrollHover = 0;
                SetHoveredItem(popup, -1, false, false);
                CancelSubmenuHover(popup);
                return 0;
            }
            if (contact.Owns(wParam))
            {
                if (message == WM_POINTERCAPTURECHANGED || touch::IsCanceled(wParam))
                {
                    TraceInput(L"touch-cancelled", hwnd, wParam, message);
                    contact.Reset();
                    return 0;
                }
                if (message == WM_POINTERUPDATE || message == WM_POINTERUP)
                {
                    const int slop = touch::Dips(8, options_.dpi);
                    const int dx = screen.x - contact.start.x;
                    const int dy = screen.y - contact.start.y;
                    if (popup.touchAction == TouchAction::Pending && contact.Moved(screen, slop))
                    {
                        if (std::abs(dy) >= std::abs(dx)) popup.touchAction = TouchAction::Pan;
                        else if (popup.touchInHorizontalLane) popup.touchAction = TouchAction::Swipe;
                        else popup.touchAction = TouchAction::Consumed;
                    }
                    if (popup.touchAction == TouchAction::Pan)
                        ScrollTo(popup, popup.touchStartScroll - dy, false);
                    else if (popup.touchAction == TouchAction::Swipe)
                        ScrollHorizontalTo(popup, popup.touchStartHorizontalScroll - dx, false);
                    if (message == WM_POINTERUP)
                    {
                        TraceInput(L"touch-up", hwnd, wParam, lParam);
                        const bool tap = popup.touchAction == TouchAction::Pending;
                        const POINT contactStart = contact.start;
                        POINT start = contactStart;
                        contact.Reset();
                        if (tap && ScreenToClient(hwnd, &start))
                        {
                            start = popup.ScenePoint(start);
                            gMenuTouchTap = MenuTouchTap{contactStart, screen,
                                popup.touchDownTime, static_cast<DWORD>(GetMessageTime()), slop};
                            if (const int direction = ScrollHintDirection(popup, point))
                            {
                                if (direction == ScrollHintDirection(popup, start)) Scroll(popup, direction);
                            }
                            else if (const int index = HitTest(popup, point);
                                index >= 0 && index == HitTest(popup, start))
                            {
                                if ((*popup.items)[index].textInput)
                                    FocusTextInputFromPoint(popup, index, point);
                                else
                                    ActivateItem(popup, index, false, true);
                            }
                        }
                    }
                }
                return 0;
            }
            if (touched)
            {
                if (message == WM_POINTERUP)
                    TraceInput(L"touch-up-without-contact", hwnd, wParam, lParam);
                return 0;
            }
        }
        switch (message)
        {
        case WM_MOUSEMOVE:
        {
            if (touched || (!touch::CanHover() && !snowdesktop::private_pointer::Active())) return 0;
            const POINT clientPoint{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            if (rowDragSource_ && rowDragWindow_ == hwnd)
            {
                if (!(wParam & MK_LBUTTON)) { EndRowPress(); return 0; }
                if (std::abs(clientPoint.x - rowPressPoint_.x) >= GetSystemMetrics(SM_CXDRAG) ||
                    std::abs(clientPoint.y - rowPressPoint_.y) >= GetSystemMetrics(SM_CYDRAG))
                    rowDragMoved_ = true;
                RECT bounds{};
                GetClientRect(hwnd, &bounds);
                if (rowDragMoved_ && !PtInRect(&bounds, clientPoint))
                {
                    CompleteRowDrag(0);
                    return 0;
                }
            }
            const bool resumingHover = hoverWaitingForMotion_;
            POINT hoverPoint = clientPoint;
            if (resumingHover && !ResumePointerHover(hwnd, hoverPoint)) return 0;
            TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE, hwnd, 0 };
            snowdesktop::private_pointer::TrackLeave(&tracking);
            const POINT point = popup.ScenePoint(hoverPoint);
            const int hover = ScrollHintDirection(popup, point);
            const bool changed = popup.scrollHover != hover;
            popup.scrollHover = hover;
            SetHoveredItem(popup, HitTest(popup, point), false, true, resumingHover);
            if (changed) Render(popup);
            return 0;
        }
        case WM_CAPTURECHANGED:
            if (rowDragWindow_ == hwnd)
            {
                EndRowPress();
                pointerPressed_ = false;
                Cancel();
            }
            break;
        case WM_CANCELMODE:
            TraceInput(L"cancel-mode", hwnd);
            Cancel();
            return 0;
        case WM_MOUSELEAVE:
            if (hoverWaitingForMotion_ || (!touch::CanHover() && !snowdesktop::private_pointer::Active())) return 0;
            if (popup.scrollHover) { popup.scrollHover = 0; Render(popup); }
            if (popup.depth == ActiveDepth() && popup.hoveredItem >= 0)
            {
                if (HasOpenChild(popup))
                {
                    ReportHoveredItem(popup, -1, false);
                    popup.hoverNeedsReport = true;
                }
                else SetHoveredItem(popup, -1, false);
            }
            return 0;

        case WM_LBUTTONDOWN:
        {
            RECT client{}; GetClientRect(hwnd, &client);
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (IsMouseReplayFromMenuTouch(hwnd, point)) return 0;
            if (snowdesktop::private_pointer::Active() && !PtInRect(&client, point))
            { Cancel(); return 0; }
            pointerPressed_ = true;
            const int index = HitTest(popup, popup.ScenePoint(point));
            if (options_.canDragRow && options_.rowDropCommand && index >= 0)
            {
                const UINT command = (*popup.items)[index].command;
                if (options_.canDragRow(command))
                {
                    rowDragSource_ = command;
                    rowPressPoint_ = point;
                    rowDragWindow_ = hwnd;
                    rowDragMoved_ = false;
                    snowdesktop::private_pointer::SetPointerCapture(hwnd);
                }
            }
            return 0;
        }
        case WM_LBUTTONUP:
        {
            const POINT clientPoint{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            if (IsMouseReplayFromMenuTouch(hwnd, clientPoint)) return 0;
            const POINT point = popup.ScenePoint(clientPoint);
            if (!std::exchange(pointerPressed_, false) &&
                (options_.requirePrimaryPress || touch::IsPromotedTouch())) return 0;
            if (rowDragSource_)
            {
                const int over = HitTest(popup, point);
                if (rowDragMoved_)
                {
                    if (over >= 0 && options_.canDragRow((*popup.items)[over].command))
                        CompleteRowDrag((*popup.items)[over].command);
                    else EndRowPress();
                    return 0;
                }
                EndRowPress();
            }
            const int direction = ScrollHintDirection(popup, point);
            if (direction) { Scroll(popup, direction); return 0; }
            const int index = HitTest(popup, point);
            if (index >= 0 &&
                (*popup.items)[index].textInput)
                FocusTextInputFromPoint(popup, index, point);
            else
                ActivateItem(popup, index, false);
            return 0;
        }
        case WM_RBUTTONDOWN:
            if (!options_.secondaryCommand) break;
            secondaryPressedItem_ = HitTest(popup,
                popup.ScenePoint({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}));
            return 0;
        case WM_RBUTTONUP:
        {
            if (!options_.secondaryCommand) break;
            const int index = HitTest(popup, popup.ScenePoint({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}));
            if (index == std::exchange(secondaryPressedItem_, -1))
                ActivateSecondaryItem(popup, index);
            return 0;
        }
        case WM_MOUSEWHEEL:
        {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ScreenToClient(hwnd, &point);
            point = popup.ScenePoint(point);
            RECT horizontalTrack = popup.horizontalScrollRect;
            OffsetRect(&horizontalTrack, 0, -popup.scrollOffset);
            if (PtInRect(&horizontalTrack, point) &&
                MaxHorizontalScroll(popup) > 0)
                ScrollHorizontal(popup, delta > 0 ? -1 : 1);
            else
                Scroll(popup, delta > 0 ? -1 : 1);
            return 0;
        }
        case WM_MOUSEHWHEEL:
        {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            ScrollHorizontal(popup, delta > 0 ? 1 : -1);
            return 0;
        }
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE && HandleMenuEscape(hwnd, lParam)) return 0;
            if (keyTipDepth_ >= 0) return 0;
            textDuplicateImeResult_.clear();
            if(textInputComposing_)return DefWindowProcW(hwnd,message,wParam,lParam);
            if (!HandleTextInputKey(wParam))
                HandleKey(wParam);
            return 0;
        case WM_CHAR:
            if (keyTipDepth_ >= 0) return 0;
            if (!HandleTextInputCharacter(static_cast<wchar_t>(wParam)) &&
                !SelectByAccessKey(static_cast<wchar_t>(wParam)))
                SelectByCharacter(static_cast<wchar_t>(wParam));
            return 0;
        case WM_SYSCHAR:
            if (keyTipDepth_ >= 0) return 0;
            SelectByAccessKey(static_cast<wchar_t>(wParam));
            return 0;
        case WM_TIMER:
            if (wParam == kSubmenuEntranceTimer)
            {
                if (!popup.entranceFrame) AdvanceSubmenuEntrance(popup);
            }
            else if (wParam == kTextCaretTimer)
            {
                textCaretVisible_ = !textCaretVisible_;
                if (Popup* active = ActivePopup())
                    Render(*active);
            }
            else if (wParam == kSubmenuHoverTimer)
            {
                const auto action = popup.submenuHover;
                // KillTimer leaves previously queued messages in the queue.
                if (action == SubmenuHover::None) return 0;
                const ULONGLONG now = GetTickCount64();
                if (now < popup.submenuHoverDue)
                {
                    SetTimer(hwnd, kSubmenuHoverTimer, static_cast<UINT>(popup.submenuHoverDue - now), nullptr);
                    return 0;
                }
                CancelSubmenuHover(popup);
                if (hoverWaitingForMotion_ || (!touch::CanHover() && !snowdesktop::private_pointer::Active())) return 0;
                if (action == SubmenuHover::Open)
                {
                    if (popup.hoveredItem >= 0) OpenSubmenu(popup, popup.hoveredItem, false);
                }
                else
                {
                    CloseFromDepth(popup.depth + 1);
                    if (popup.hwnd && IsWindow(popup.hwnd)) Render(popup);
                }
            }
            return 0;
        case WM_IME_STARTCOMPOSITION:
            if (keyTipDepth_ >= 0) return 0;
            textInputComposing_=true;
            textDuplicateImeResult_.clear();
            textInputComposition_.clear();
            textInputCompositionCursor_ = 0;
            ResetTextCaret(popup);
            UpdateTextInputImePosition(hwnd);
            return 0;
        case WM_IME_COMPOSITION:
            if (keyTipDepth_ >= 0) return 0;
            HandleTextInputImeComposition(hwnd, lParam);
            return 0;
        case WM_IME_CHAR:
            if (keyTipDepth_ >= 0) return 0;
            break;
        case WM_IME_ENDCOMPOSITION:
            textInputComposing_=false;
            textInputComposition_.clear();
            textInputCompositionCursor_ = 0;
            ResetTextCaret(popup);
            return 0;
        case WM_ACTIVATE:
            if (snowdesktop::private_pointer::Active()) return 0;
            if (popup.depth == 0 && LOWORD(wParam) == WA_INACTIVE && !closing_)
            {
                TraceInput(L"deactivate", hwnd, wParam, lParam);
                // During presentation or cascade creation, focus can return
                // to an owner before the contact finishes. Actual outside
                // presses are handled by the menu loop and click observer.
                PostMessageW(hwnd, kCheckForegroundMessage, 0, 0);
            }
            return 0;
        case kCheckForegroundMessage:
        {
            const HWND foreground = snowdesktop::private_pointer::ForegroundWindow();
            if (foreground && !IsSessionWindow(foreground) && !IsOwnerWindow(foreground))
            {
                TraceInput(L"outside-foreground", hwnd, 0, reinterpret_cast<LPARAM>(foreground));
                externalActivation_ = true;
                Cancel();
            }
            return 0;
        }
        case WM_MOUSEACTIVATE:
            // Cascaded popup windows deliberately do not take activation away
            // from the root menu.  Without this explicit result Windows can
            // deactivate the root before the child receives WM_LBUTTONUP,
            // which drops every command selected from a submenu.
            return popup.depth > 0 ? MA_NOACTIVATE : MA_ACTIVATE;
        case WM_POINTERACTIVATE:
            return popup.depth > 0 ? PA_NOACTIVATE : PA_ACTIVATE;
        case kCancelMessage:
            TraceInput(L"cancel-message", hwnd, wParam, lParam);
            if (lParam)
            {
                const HWND foreground = reinterpret_cast<HWND>(lParam);
                if (!IsSessionWindow(foreground) && !IsOwnerWindow(foreground)) externalActivation_ = true;
            }
            if (wParam != 0)
                superseded_ = true;
            Cancel();
            if (wParam != 0)
                CloseFromDepth(0);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_SETCURSOR:
        {
            POINT point{};
            snowdesktop::private_pointer::CursorPosition(&point);
            ScreenToClient(hwnd, &point);
            const int index = HitTest(popup, popup.ScenePoint(point));
            const bool overTextInput = index >= 0 &&
                static_cast<size_t>(index) < popup.items->size() &&
                (*popup.items)[index].textInput;
            snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr,
                overTextInput ? IDC_IBEAM : options_.pollItems ? IDC_APPSTARTING : IDC_ARROW));
            return TRUE;
        }
        case WM_NCHITTEST:
            return HTCLIENT;
        default:
            break;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    bool Render(Popup& popup)
    {
        if (!popup.hwnd || popup.windowWidth <= 0 || popup.windowHeight <= 0)
            return false;
        performance::Scope trace("menu.render", popup.depth ? "submenu" : "root");
        performance::Value("menu.render", "painted_pixels", {},
            static_cast<double>(popup.windowWidth) * popup.windowHeight);

        BITMAPINFO bitmapInfo{};
        bitmapInfo.bmiHeader.biSize = sizeof(bitmapInfo.bmiHeader);
        bitmapInfo.bmiHeader.biWidth = popup.windowWidth;
        bitmapInfo.bmiHeader.biHeight = -popup.windowHeight;
        bitmapInfo.bmiHeader.biPlanes = 1;
        bitmapInfo.bmiHeader.biBitCount = 32;
        bitmapInfo.bmiHeader.biCompression = BI_RGB;

        void* rawPixels = nullptr;
        HBITMAP bitmap = CreateDIBSection(nullptr, &bitmapInfo,
            DIB_RGB_COLORS, &rawPixels, nullptr, 0);
        HDC memoryDc = CreateCompatibleDC(nullptr);
        if (!bitmap || !memoryDc || !rawPixels)
        {
            if (memoryDc) DeleteDC(memoryDc);
            if (bitmap) DeleteObject(bitmap);
            return false;
        }
        HGDIOBJ oldBitmap = SelectObject(memoryDc, bitmap);
        auto* pixels = static_cast<std::uint32_t*>(rawPixels);
        std::fill_n(pixels,
            static_cast<size_t>(popup.windowWidth) * popup.windowHeight, 0u);

        const RECT panel{
            shadowSize_, shadowSize_,
            shadowSize_ + popup.panelWidth,
            shadowSize_ + popup.panelHeight,
        };
        HBRUSH background = CreateSolidBrush(palette_.background);
        FillRect(memoryDc, &panel, background);
        DeleteObject(background);

        const RECT viewport{
            panel.left,
            panel.top + panelPadding_ + popup.scrollTopBand,
            panel.right,
            panel.bottom - panelPadding_ - popup.scrollBottomBand,
        };
        const int savedDc = SaveDC(memoryDc);
        IntersectClipRect(memoryDc, viewport.left, viewport.top,
            viewport.right, viewport.bottom);
        for (size_t i = 0; i < popup.items->size(); ++i)
        {
            RECT row = popup.itemRects[i];
            if (row.right <= row.left || row.bottom <= row.top)
                continue;
            OffsetRect(&row, 0, -popup.scrollOffset);
            if ((*popup.items)[i].horizontalScrollAction)
                OffsetRect(&row, -popup.horizontalScrollOffset, 0);
            RECT clipped{};
            if (!IntersectRect(&clipped, &row, &viewport))
                continue;
            if ((*popup.items)[i].horizontalScrollAction)
            {
                RECT horizontalClip = popup.horizontalScrollRect;
                OffsetRect(&horizontalClip, 0, -popup.scrollOffset);
                if (!IntersectRect(&clipped, &clipped, &horizontalClip))
                    continue;
            }

            const Item& item = (*popup.items)[i];
            if (item.inlineContent == InlineContent::Spacer)
                continue;
            const int savedRowDc = SaveDC(memoryDc);
            IntersectClipRect(memoryDc, clipped.left, clipped.top,
                clipped.right, clipped.bottom);
            std::wstring visibleLabel;
            const menu_icon::ItemView view{
                item.inlineContent == InlineContent::IconOnly ? L"" : DisplayLabel(item, visibleLabel),
                item.glyph.c_str(),
                item.separator, !item.children.empty(), item.checked,
                item.quickIcon, item.image, item.builtinIcon,
            };
            UINT state = 0;
            if (item.inlineContent != InlineContent::Heading)
            {
                if (!item.enabled)
                    state |= ODS_DISABLED | ODS_GRAYED;
                if (static_cast<int>(i) == popup.hoveredItem ||
                    static_cast<int>(i) == popup.keyboardItem)
                    state |= ODS_SELECTED;
            }
            HFONT iconFont = item.iconFont == IconFont::FontAwesomeSolid
                ? fontAwesomeIconFont_ : fluentIconFont_;
            if (item.textInput)
            {
                const bool focused = IsTextInputFocused(popup, item);
                const bool acceptingText = focused && keyTipDepth_ < 0;
                const menu_icon::TextInputView inputView{
                    item.inputText.c_str(),
                    focused ? textInputCursor_ : item.inputText.size(),
                    focused ? textInputSelectionAnchor_ :
                        item.inputText.size(),
                    acceptingText ? textInputComposition_.c_str() : L"",
                    acceptingText ? textInputCompositionCursor_ : 0,
                    focused,
                    acceptingText && textCaretVisible_,
                };
                menu_icon::DrawTextInput(memoryDc, textFont_, iconFont,
                    view, inputView, row, palette_, metrics_);
            }
            else if (UsesQuickActionStrip(popup, item))
            {
                HFONT quickIconFont =
                    item.iconFont == IconFont::FontAwesomeSolid
                    ? quickFontAwesomeIconFont_
                    : quickFluentIconFont_;
                menu_icon::DrawQuickAction(memoryDc, quickTextFont_,
                    quickIconFont, item.quickIcon, view, row, state,
                    palette_, metrics_);
                if (row.right < popup.quickActionRight)
                {
                    RECT verticalSeparator{
                        row.right - 1,
                        row.top + metrics_.outerInset * 2,
                        row.right,
                        row.bottom - metrics_.outerInset * 2,
                    };
                    HBRUSH separatorBrush = CreateSolidBrush(
                        palette_.separator);
                    if (separatorBrush)
                    {
                        FillRect(memoryDc, &verticalSeparator,
                            separatorBrush);
                        DeleteObject(separatorBrush);
                    }
                }
            }
            else if (item.inlineAction && !item.inlinePrimary)
            {
                using menu_icon::InlineActionStyle;
                auto style = InlineActionStyle::Plain;
                if (IsTextInputEditor(popup))
                    style = item.command == options_.textInputSubmitCommand
                        ? InlineActionStyle::Primary : InlineActionStyle::Secondary;
                else if (item.inlineContent == InlineContent::IconOnly)
                {
                    style = InlineActionStyle::IconOnly;
                    if (submenuArrowFont_)
                        iconFont = submenuArrowFont_;
                }
                menu_icon::DrawInlineAction(memoryDc, textFont_, iconFont,
                    view, row, state, palette_, metrics_, style);
            }
            else
            {
                menu_icon::DrawItem(memoryDc, textFont_, iconFont, view,
                    row, state, palette_, popup.rowMetrics, submenuArrowFont_);
            }
            RestoreDC(memoryDc, savedRowDc);
        }
        if (popup.quickSeparatorRect.right >
            popup.quickSeparatorRect.left)
        {
            RECT separator = popup.quickSeparatorRect;
            OffsetRect(&separator, 0, -popup.scrollOffset);
            RECT clipped{};
            if (IntersectRect(&clipped, &separator, &viewport))
            {
                const menu_icon::ItemView separatorView{
                    L"", L"", true, false, false,
                };
                menu_icon::DrawItem(memoryDc, textFont_,
                    fluentIconFont_, separatorView, separator, 0,
                    palette_, metrics_, submenuArrowFont_);
            }
        }
        RestoreDC(memoryDc, savedDc);

        if (popup.scrollBand)
        {
            DrawScrollIndicator(memoryDc, popup, true);
            DrawScrollIndicator(memoryDc, popup, false);
        }

        // Finish queued GDI writes before setting per-pixel alpha in the DIB.
        GdiFlush();
        ApplyAlphaMask(popup, pixels, panel);

        SIZE size{ popup.windowWidth, popup.windowHeight };
        const bool wasVisible = IsWindowVisible(popup.hwnd) != FALSE;
        const bool placed = PositionPopupViewport(popup, popup.panelScreenOrigin.y);
        const float initialOpacity = !wasVisible && SubmenuIsFading(popup) && !blurEnabled_ ? 0.f : -1.f;
        const bool presented = placed && popup.content.PresentPremultipliedPixels(
            popup.hwnd, size, pixels, initialOpacity) && AlignPopupScene(popup);
        if (presented && !wasVisible)
            ShowWindow(popup.hwnd, SW_SHOWNOACTIVATE);

        SelectObject(memoryDc, oldBitmap);
        DeleteDC(memoryDc);
        DeleteObject(bitmap);
        if (popup.depth == keyTipDepth_)
        {
            if (presented) RefreshKeyTipOverlay(popup);
            else popup.keyTipOverlay.Hide();
        }
        return presented;
    }

    HWND CompanionWindow() const
    {
        if (done_ || closing_ || !options_.zOrderCompanion) return nullptr;
        const HWND window = options_.zOrderCompanion();
        return window && IsWindow(window) && IsWindowVisible(window) ? window : nullptr;
    }

    std::vector<ControlSnapshot> Controls() const
    {
        std::vector<ControlSnapshot> result;
        if (done_ || closing_) return result;
        std::vector<std::vector<std::string>> itemIds;
        std::vector<std::vector<std::string>> itemKeys;
        for (const auto& holder : popups_)
        {
            const auto& popup = *holder;
            if (!popup.items || !IsWindowVisible(popup.hwnd)) break;
            const auto depth = static_cast<std::size_t>(popup.depth);
            if (depth != itemIds.size()) break;
            std::string parent;
            if (depth && popup.parentItem >= 0 && static_cast<std::size_t>(popup.parentItem) < itemIds[depth - 1].size())
                parent = itemIds[depth - 1][static_cast<std::size_t>(popup.parentItem)];
            if (depth && parent.empty()) break;
            const auto paneId = depth ? parent + "/submenu" : "menu/" + std::to_string(controlSession_) + "/root";
            const auto paneKey = depth ? itemKeys[depth - 1][static_cast<std::size_t>(popup.parentItem)] + "/submenu" : "root";
            ControlSnapshot pane;
            pane.id = paneId; pane.parent = parent; pane.window = popup.hwnd; pane.pane = true; pane.depth = popup.depth;
            pane.nativeControlKey = paneKey;
            pane.name = L"Menu"; pane.bounds = {popup.panelScreenOrigin.x, popup.panelScreenOrigin.y,
                popup.panelScreenOrigin.x + popup.panelWidth, popup.panelScreenOrigin.y + popup.panelHeight};
            RECT windowBounds{};
            GetWindowRect(popup.hwnd, &windowBounds);
            RECT visiblePanel{};
            IntersectRect(&visiblePanel, &pane.bounds, &windowBounds);
            pane.clip = visiblePanel;
            result.push_back(std::move(pane));
            const LONG originX = popup.panelScreenOrigin.x - shadowSize_;
            const LONG originY = popup.panelScreenOrigin.y - shadowSize_ - popup.scrollOffset;
            RECT viewport{popup.panelScreenOrigin.x, popup.panelScreenOrigin.y + panelPadding_ + popup.scrollTopBand,
                popup.panelScreenOrigin.x + popup.panelWidth,
                popup.panelScreenOrigin.y + popup.panelHeight - panelPadding_ - popup.scrollBottomBand};
            IntersectRect(&viewport, &viewport, &visiblePanel);
            std::vector<std::string> ids(popup.items->size());
            std::vector<std::string> keys(popup.items->size());
            std::unordered_map<std::string, unsigned> occurrences;
            for (std::size_t index = 0; index < popup.items->size() && index < popup.itemRects.size(); ++index)
            {
                const auto& item = (*popup.items)[index];
                if (item.separator || item.inlineContent == InlineContent::Spacer) continue;
                const auto separator = item.label.find(L'\t');
                const auto label = item.label.substr(0, separator);
                std::uint64_t labelHash = 14695981039346656037ULL;
                for (const auto character : label) { labelHash ^= static_cast<std::uint16_t>(character); labelHash *= 1099511628211ULL; }
                const auto key = item.command ? "command/" + std::to_string(item.command) : "label/" + std::to_string(labelHash);
                ControlSnapshot control;
                const auto ordinal = std::to_string(occurrences[key]++);
                control.id = paneId + "/" + key + "/" + ordinal; ids[index] = control.id;
                control.nativeControlKey = paneKey + "/" + key + "/" + ordinal; keys[index] = control.nativeControlKey;
                control.parent = paneId; control.window = popup.hwnd; control.bounds = popup.itemRects[index];
                OffsetRect(&control.bounds, originX - (item.horizontalScrollAction ? popup.horizontalScrollOffset : 0), originY);
                control.clip = viewport;
                if (item.horizontalScrollAction)
                {
                    auto horizontal = popup.horizontalScrollRect; OffsetRect(&horizontal, originX, originY);
                    IntersectRect(&control.clip, &control.clip, &horizontal);
                }
                // Keep identity based on the original label, independent of appearance.
                std::wstring visibleLabel;
                const std::wstring_view caption = DisplayLabel(item, visibleLabel);
                control.name = caption.substr(0, caption.find(L'\t'));
                control.value = item.textInput ? item.inputText : separator == std::wstring::npos ? L"" : item.label.substr(separator + 1);
                control.textInput = item.textInput; control.enabled = item.enabled; control.checked = item.checked;
                control.hasChildren = !item.children.empty(); control.depth = popup.depth; control.index = index;
                control.expanded = depth + 1 < popups_.size() && popups_[depth + 1]->parentItem == static_cast<int>(index);
                control.focused = item.textInput ? IsTextInputFocused(popup, item)
                    : (popup.depth == activeDepth_ && popup.keyboardItem == static_cast<int>(index));
                control.selected = popup.hoveredItem == static_cast<int>(index) ||
                    (popup.depth == activeDepth_ && popup.keyboardItem == static_cast<int>(index));
                result.push_back(std::move(control));
            }
            itemIds.push_back(std::move(ids));
            itemKeys.push_back(std::move(keys));
        }
        return result;
    }

    bool SetControlValue(std::string_view id, std::wstring_view value)
    {
        if (value.size() > 96) return false; // Same UTF-16 limit as normal menu editing.
        for (const auto& control : Controls())
        {
            if (control.id != id || !control.textInput || !control.enabled || control.depth < 0 ||
                static_cast<std::size_t>(control.depth) >= popups_.size()) continue;
            auto& popup = *popups_[static_cast<std::size_t>(control.depth)];
            if (!popup.items || control.index >= popup.items->size()) return false;
            auto& item = (*popup.items)[control.index];
            FocusTextInput(popup, static_cast<int>(control.index), item.inputText.size(), false);
            textInputSelectionAnchor_ = 0;
            if (ReplaceTextSelection(item, std::wstring(value))) NotifyTextInputChanged(popup, item);
            else Render(popup);
            return true;
        }
        return false;
    }

private:
    static LRESULT CALLBACK OutsideMouseProc(int code, WPARAM message, LPARAM data)
    {
        // The simulator consumes the original mouse press at the stationary
        // system cursor. Only observe a press the hook chain allows through.
        const LRESULT next = CallNextHookEx(nullptr, code, message, data);
        if (next) return next;
        try
        {
            ObserveOutsideMousePress(code, message, data);
        }
        catch (...) {}
        return next;
    }

    static void ObserveOutsideMousePress(int code, WPARAM message, LPARAM data)
    {
        auto* self = outsideClickController_;
        if (code == HC_ACTION && data && self && self->outsideClickHook_ &&
            !snowdesktop::private_pointer::Active() && !self->done_ && !self->closing_ && !self->popups_.empty() &&
            gActiveRootMenu.load() == self->popups_.front()->hwnd)
        {
            const auto& press = *reinterpret_cast<const MSLLHOOKSTRUCT*>(data);
            const POINT point = press.pt;
            if (snowdesktop::touch_input::IsPromotedTouch(press.dwExtraInfo) &&
                MatchesMenuTouchTap(point, press.time, false)) return;
            const RECT companion = self->outsideClickCompanionBounds_;
            const bool overCompanion = point.x >= companion.left && point.x < companion.right &&
                point.y >= companion.top && point.y < companion.bottom;
            if (!overCompanion && dismissal_rules::OutsidePress(static_cast<UINT>(message),point,self->popups_,
                [](const auto& popup) {
                    return RECT{popup->panelScreenOrigin.x,popup->panelScreenOrigin.y,
                        popup->panelScreenOrigin.x+popup->panelWidth,
                        popup->panelScreenOrigin.y+popup->panelHeight};
                }))
            {
                // The foreground may still belong to the same external app:
                // a keyboard-opened menu need not receive WM_ACTIVATE then.
                // Only post cancellation; keep the original click untouched.
                if (PostMessageW(self->popups_.front()->hwnd, kCancelMessage, 0,
                        reinterpret_cast<LPARAM>(snowdesktop::private_pointer::ForegroundWindow())) &&
                    message == WM_MBUTTONDOWN)
                    gOutsideMiddlePress = OutsideMiddlePress{press.time, point};
            }
        }
    }

    void StartOutsideClickObserver()
    {
        if (snowdesktop::private_pointer::Active() || outsideClickHook_ || popups_.empty()) return;
        previousOutsideClickController_ = outsideClickController_;
        outsideClickController_ = this;
        outsideClickHook_ = SetWindowsHookExW(WH_MOUSE_LL,OutsideMouseProc,GetModuleHandleW(nullptr),0);
        if (!outsideClickHook_)
        {
            outsideClickController_ = previousOutsideClickController_;
            previousOutsideClickController_ = nullptr;
            if (options_.eventPump.traceDiagnostic)
                options_.eventPump.traceDiagnostic(L"Outside-click observer unavailable: "+std::to_wstring(GetLastError()));
        }
    }

    void StopOutsideClickObserver() noexcept
    {
        if (!outsideClickHook_) return;
        UnhookWindowsHookEx(outsideClickHook_);
        outsideClickHook_ = nullptr;
        if (outsideClickController_ == this) outsideClickController_ = previousOutsideClickController_;
        previousOutsideClickController_ = nullptr;
    }

    bool RegisterWindowClass()
    {
        static const bool registered = [] {
            WNDCLASSEXW windowClass{ sizeof(windowClass) };
            windowClass.lpfnWndProc = WindowProc;
            windowClass.hInstance = GetModuleHandleW(nullptr);
            windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            windowClass.lpszClassName = kMenuWindowClass;
            return RegisterClassExW(&windowClass) != 0 ||
                GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
        }();
        return registered;
    }

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message,
        WPARAM wParam, LPARAM lParam)
    {
        Popup* popup = reinterpret_cast<Popup*>(
            GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE)
        {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            popup = static_cast<Popup*>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                reinterpret_cast<LONG_PTR>(popup));
            if (popup)
                popup->hwnd = hwnd;
        }
        if (popup && popup->controller)
            return popup->controller->HandleMessage(
                *popup, hwnd, message, wParam, lParam);
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    bool OpenPopup(std::vector<Item>& items, int depth,
        int parentItem, POINT anchor, const Popup* parent, bool animate = false)
    {
        CloseFromDepth(depth);

        auto popup = std::make_unique<Popup>();
        popup->controller = this;
        popup->items = &items;
        popup->depth = depth;
        popup->parentItem = parentItem;
        // A submenu anchor is the parent's exclusive right edge. At a monitor
        // seam that point belongs to the neighbouring display, not the menu.
        // Keep layout, placement and subsequent refreshes on the same work area.
        popup->workArea = parent ? parent->workArea : ResolveRootWorkArea();
        CalculateLayout(*popup);
        PlacePopup(*popup, anchor, parent, animate);

        // The composed opaque menu supplies its own transparent shadow margin.
        // A redirected HWND bitmap can show through there as a black frame.
        const DWORD extendedStyle = WS_EX_TOOLWINDOW |
            (blurEnabled_ ? WS_EX_LAYERED : WS_EX_NOREDIRECTIONBITMAP) |
            (options_.topmost ? WS_EX_TOPMOST : 0) |
            (depth > 0 ? WS_EX_NOACTIVATE : 0);
        HWND owner = depth > 0 && !popups_.empty()
            ? popups_.front()->hwnd
            : (options_.zOrderOwner &&
                    IsWindow(options_.zOrderOwner)
                ? options_.zOrderOwner
                : options_.owner);
        const auto viewport = PopupViewport(*popup, popup->panelScreenOrigin.y);
        popup->hwnd = CreateWindowExW(extendedStyle,
            kMenuWindowClass, L"", WS_POPUP,
            viewport.position.x, viewport.position.y, viewport.size.cx, viewport.size.cy,
            owner, nullptr, GetModuleHandleW(nullptr), popup.get());
        if (!popup->hwnd)
            return false;

        if (blurEnabled_)
        {
            // DWM's acrylic belongs to the layered HWND. Fade that window
            // as a whole so the glass and the scene appear together.
            // Alpha zero also makes a layered HWND transparent to hit testing.
            const BYTE opacity = SubmenuIsFading(*popup) ? BYTE{1} : BYTE{255};
            if (!SetLayeredWindowAttributes(popup->hwnd, 0, opacity, LWA_ALPHA))
            {
                if (opacity == 255 ||
                    !SetLayeredWindowAttributes(popup->hwnd, 0, 255, LWA_ALPHA))
                {
                    DestroyWindow(popup->hwnd);
                    return false;
                }
                popup->entrance.reset();
            }
        }
        ApplyWindowAppearance(popup->hwnd);

        Popup* rawPopup = popup.get();
        popups_.push_back(std::move(popup));
        for (size_t i = 0; i < items.size(); ++i)
        {
            if (items[i].textInput && items[i].enabled)
            {
                rawPopup->initialInputText = items[i].inputText;
                FocusTextInput(*rawPopup, static_cast<int>(i),
                    items[i].inputText.size(), false);
                break;
            }
        }
        RequirePointerMovementForHover();
        if (Render(*rawPopup))
        {
            if (rawPopup->entrance)
                StartSubmenuEntrance(*rawPopup);
            return true;
        }
        CloseFromDepth(depth);
        return false;
    }

    bool SubmenuIsFading(const Popup& popup) const
    {
        return popup.entrance && popup.entrance->Fades();
    }

    SubmenuViewport PopupViewport(const Popup& popup, LONG top) const noexcept
    {
        const LONG offset = popup.entrance && !popup.entrance->Fades()
            ? popup.entrance->Top(0.0) - top : 0;
        const LONG inset = offset > 0 ? offset + shadowSize_ : 0;
        return ResolveSubmenuViewport({popup.panelScreenOrigin.x - shadowSize_, top - shadowSize_},
            {popup.windowWidth, popup.windowHeight}, inset);
    }

    bool PositionPopupViewport(Popup& popup, LONG top)
    {
        const auto viewport = PopupViewport(popup, top);
        if (!SetWindowPos(popup.hwnd, nullptr, viewport.position.x, viewport.position.y,
                viewport.size.cx, viewport.size.cy,
                SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER))
            return false;
        const bool changed = popup.viewportSourceTop != viewport.sourceTop ||
            popup.presentedSize.cx != viewport.size.cx || popup.presentedSize.cy != viewport.size.cy;
        popup.panelScreenOrigin.y = top;
        popup.viewportSourceTop = viewport.sourceTop;
        popup.presentedSize = viewport.size;
        if (changed) ApplyPopupMaterialRegion(popup);
        return true;
    }

    bool AlignPopupScene(Popup& popup)
    {
        popup.content.SetSrgbRootPose(1.0f, 0.0f, -static_cast<float>(popup.viewportSourceTop));
        return popup.content.CommitSrgbContent();
    }

    void StartSubmenuEntrance(Popup& popup)
    {
        popup.entrance->Start();
        if (auto* scheduler = options_.eventPump.animationScheduler;
            scheduler && options_.eventPump.scheduledWorkHandle)
        {
            popup.entranceFrame = scheduler->StartAnimation(UiAnimationSurface::Popup,
                [this, &popup](double) { return AdvanceSubmenuEntrance(popup); });
        }
        if (!popup.entranceFrame && !SetTimer(popup.hwnd, kSubmenuEntranceTimer,
                USER_TIMER_MINIMUM, nullptr))
            FinishSubmenuEntrance(popup);
    }

    void StopSubmenuEntranceFrames(Popup& popup)
    {
        if (popup.entranceFrame)
            options_.eventPump.animationScheduler->Cancel(std::exchange(popup.entranceFrame, 0));
        else if (popup.entrance)
            KillTimer(popup.hwnd, kSubmenuEntranceTimer);
    }

    bool ApplySubmenuEntrance(Popup& popup, double remaining)
    {
        if (SubmenuIsFading(popup))
        {
            const BYTE alpha = SubmenuEntrance::LayeredAlpha(remaining);
            if (blurEnabled_ && alpha == popup.entranceAlpha)
                return true;
            performance::Scope trace("menu.entrance.present", "fade");
            if (blurEnabled_)
            {
                if (!SetLayeredWindowAttributes(popup.hwnd, 0, alpha, LWA_ALPHA))
                    return false;
                popup.entranceAlpha = alpha;
                return true;
            }
            popup.content.SetSrgbContentOpacity(reinterpret_cast<std::uintptr_t>(popup.hwnd),
                static_cast<float>(1.0 - remaining));
            return popup.content.CommitSrgbContent();
        }
        const LONG top = popup.entrance->Top(remaining);
        if (popup.panelScreenOrigin.y == top)
            return true;
        performance::Scope trace("menu.entrance.present", "slide");
        if (!PositionPopupViewport(popup, top))
            return false;
        performance::Value("menu.entrance.present", "viewport_pixels", {},
            static_cast<double>(popup.presentedSize.cx) * popup.presentedSize.cy);
        return AlignPopupScene(popup);
    }

    void FinishSubmenuEntrance(Popup& popup)
    {
        if (!popup.entrance)
            return;
        StopSubmenuEntranceFrames(popup);
        ApplySubmenuEntrance(popup, 0.0);
        popup.entrance.reset();
        if (popup.depth == keyTipDepth_) RefreshKeyTipOverlay(popup);
    }

    bool AdvanceSubmenuEntrance(Popup& popup)
    {
        if (!popup.entrance)
            return false;
        const double remaining = popup.entrance->Remaining();
        if (remaining > 0.0 && ApplySubmenuEntrance(popup, remaining))
            return true;
        popup.entranceFrame = 0; // Returning false retires the scheduler callback.
        FinishSubmenuEntrance(popup);
        return false;
    }

    bool UsesQuickActionStrip(const Popup& popup, const Item& item) const
    {
        return !appearance_rules::IsWin10Style(effectiveAppearance_) &&
            popup.depth == 0 && item.quickAction && !item.separator &&
            !item.inlineAction;
    }

    bool IsTextInputEditor(const Popup& popup) const
    {
        return options_.textInputSubmitCommand != 0 &&
            std::ranges::any_of(*popup.items, [&](const Item& item) {
                return item.command == options_.textInputSubmitCommand;
            }) && std::ranges::any_of(*popup.items, [](const Item& item) {
                return item.textInput;
            });
    }

    void CalculateLayout(Popup &popup, bool preserveWidth = false)
    {
        const int editorInset = IsTextInputEditor(popup) ? panelPadding_ : 0;
        popup.rowMetrics = metrics_;
        const auto* wrappedLabels = popup.depth == 0 && options_.wrappedRootLabels
            ? &*options_.wrappedRootLabels : nullptr;
        if (wrappedLabels) popup.rowMetrics.maximumLabelLines = wrappedLabels->maximumLines;
        // Each cascade owns its gutter; icons in descendants or separators
        // do not reserve space here. Search and inline controls keep their metrics.
        const bool compactTextRoot = popup.depth == 0 && options_.compactTextRoot;
        if ((popup.depth > 0 || compactTextRoot) && std::ranges::none_of(*popup.items,
                [](const Item& item) {
                    return !item.separator && !item.textInput && (item.inlinePrimary ||
                        (!item.inlineAction && (item.checked || item.image || !item.glyph.empty())));
                }))
            popup.rowMetrics.iconColumnWidth = 0;
        HDC screenDc = GetDC(nullptr);
        if (compactTextRoot) popup.rowMetrics.minimumWidth = Scale(120, options_.dpi);
        int width = popup.rowMetrics.minimumWidth;
        std::vector<int> quickIndices;
        std::vector<int> regularIndices;
        std::vector<int> inlineWidths(popup.items->size(), 0);
        int pendingSeparator = -1;
        for (size_t i = 0; i < popup.items->size(); ++i)
        {
            const Item& item = (*popup.items)[i];
            if (UsesQuickActionStrip(popup, item))
            {
                quickIndices.push_back(static_cast<int>(i));
                continue;
            }
            if (item.separator)
            {
                if (!regularIndices.empty())
                    pendingSeparator = static_cast<int>(i);
                continue;
            }
            if (pendingSeparator >= 0)
            {
                regularIndices.push_back(pendingSeparator);
                pendingSeparator = -1;
            }
            regularIndices.push_back(static_cast<int>(i));
            if (item.textInput)
            {
                const int minimumInputWidth = Scale(280, options_.dpi);
                width = std::max(width, minimumInputWidth);
                if (screenDc && !item.label.empty())
                {
                    const HGDIOBJ oldFont = SelectObject(screenDc, textFont_);
                    SIZE label{};
                    GetTextExtentPoint32W(screenDc, item.label.c_str(), static_cast<int>(item.label.size()), &label);
                    if (oldFont) SelectObject(screenDc, oldFont);
                    const RECT box{0, 0, minimumInputWidth, metrics_.rowHeight};
                    const bool hasIcon = item.image || !item.glyph.empty() || item.builtinIcon != menu_icon::BuiltinIcon::None;
                    const RECT text = menu_icon::TextInputTextBounds(box, metrics_, hasIcon);
                    const int padding = minimumInputWidth - (text.right - text.left) + 2 * panelPadding_;
                    const int workWidth = popup.workArea.right - popup.workArea.left;
                    width = std::max(width, std::min(static_cast<int>(label.cx) + padding, workWidth));
                }
                continue;
            }
            if (item.inlineAction)
            {
                width = std::max(width,
                    metrics_.minimumWidth + metrics_.rowHeight);
                if (item.inlineContent == InlineContent::IconOnly)
                    inlineWidths[i] = std::min(metrics_.rowHeight, Scale(26, options_.dpi));
                else if (IsInlineIconSlot(item))
                    inlineWidths[i] = metrics_.rowHeight;
                else if (item.horizontalScrollAction && screenDc)
                {
                    HGDIOBJ oldFont = SelectObject(screenDc, textFont_);
                    SIZE labelSize{};
                    GetTextExtentPoint32W(screenDc, item.label.c_str(),
                        static_cast<int>(item.label.size()), &labelSize);
                    if (oldFont) SelectObject(screenDc, oldFont);
                    inlineWidths[i] = std::max(
                        metrics_.rowHeight,
                        static_cast<int>(labelSize.cx) +
                            metrics_.outerInset * 4);
                }
                else if (item.inlinePrimary)
                {
                    auto metrics = popup.rowMetrics;
                    metrics.minimumWidth = metrics.rowHeight;
                    const menu_icon::ItemView view{item.label.c_str(), item.glyph.c_str(),
                        false, !item.children.empty(), item.checked, item.quickIcon,
                        item.image, item.builtinIcon};
                    inlineWidths[i] = std::min(static_cast<int>(
                        menu_icon::MeasureItem(screenDc, textFont_, view, metrics).cx),
                        Scale(280, options_.dpi));
                }
                else if (item.measureInlineAction && screenDc)
                {
                    HGDIOBJ oldFont = SelectObject(screenDc, textFont_);
                    SIZE labelSize{};
                    GetTextExtentPoint32W(screenDc, item.label.c_str(), static_cast<int>(item.label.size()),
                                          &labelSize);
                    if (oldFont)
                        SelectObject(screenDc, oldFont);
                    const int leading =
                        !item.glyph.empty() || item.image
                            ? metrics_.leftPadding + metrics_.iconColumnWidth + metrics_.textGap
                            : metrics_.outerInset * 2;
                    inlineWidths[i] =
                        std::max(metrics_.rowHeight *
                                     (item.compactInlineAction && !item.fitInlineActionToContent ? 2 : 1),
                                 static_cast<int>(labelSize.cx) + leading + metrics_.outerInset * 2);
                }
                continue;
            }
            std::wstring visibleLabel;
            const menu_icon::ItemView view{
                DisplayLabel(item, visibleLabel), item.glyph.c_str(),
                item.separator, !item.children.empty(), item.checked,
                MenuQuickIcon::FontGlyph, item.image, item.builtinIcon,
            };
            const SIZE measured = menu_icon::MeasureItem(
                screenDc, textFont_, view, popup.rowMetrics);
            width = std::max(width, static_cast<int>(measured.cx));
        }
        for (size_t position = 0; position < regularIndices.size(); ++position)
        {
            const int index = regularIndices[position];
            const auto& item = (*popup.items)[index];
            if (!item.inlineAction ||
                (!item.measureInlineAction && !item.inlinePrimary && !IsInlineIconSlot(item)))
                continue;
            int groupWidth = inlineWidths[index];
            while (position + 1 < regularIndices.size())
            {
                const int nextIndex = regularIndices[position + 1];
                const auto& next = (*popup.items)[nextIndex];
                if (!next.inlineAction ||
                    (!next.measureInlineAction && !next.inlinePrimary && !IsInlineIconSlot(next)) ||
                    next.inlineGroup != item.inlineGroup)
                    break;
                groupWidth += inlineWidths[nextIndex];
                ++position;
            }
            width = std::max(width, groupWidth);
        }
        std::vector<int> quickWidths(quickIndices.size(), metrics_.quickActionMinimumWidth);
        if (!quickIndices.empty())
        {
            int uniformWidth = metrics_.quickActionMinimumWidth;
            if (screenDc)
            {
                HGDIOBJ oldFont = SelectObject(screenDc, quickTextFont_);
                for (size_t column = 0; column < quickIndices.size(); ++column)
                {
                    std::wstring visibleLabel;
                    std::wstring_view label = DisplayLabel((*popup.items)[quickIndices[column]], visibleLabel);
                    const size_t tab = label.find(L'\t');
                    label = label.substr(0, tab);
                    SIZE labelSize{};
                    GetTextExtentPoint32W(screenDc, label.data(),
                        static_cast<int>(label.size()), &labelSize);
                    quickWidths[column] = static_cast<int>(labelSize.cx) +
                        metrics_.outerInset * 4;
                    uniformWidth = std::max(uniformWidth, quickWidths[column]);
                }
                if (oldFont)
                    SelectObject(screenDc, oldFont);
            }
            // Keep ordinary buttons uniform and let long labels widen their own cells.
            uniformWidth = std::min(uniformWidth, metrics_.quickActionUniformWidthLimit);
            int actionWidth = 0;
            for (int& cellWidth : quickWidths)
            {
                cellWidth = std::max(cellWidth, uniformWidth);
                actionWidth += cellWidth;
            }
            width = std::max(width, actionWidth + metrics_.outerInset * 2);
        }
        if (preserveWidth)
            width = popup.panelWidth;
        else if (wrappedLabels)
            width = std::min({width, Scale(wrappedLabels->maximumWidthDip, options_.dpi),
                std::max(1, static_cast<int>(popup.workArea.right - popup.workArea.left))});
        popup.itemRects.assign(popup.items->size(), RECT{});
        popup.navigationOrder.clear();
        popup.quickSeparatorRect = {};
        popup.horizontalScrollRect = {};
        popup.horizontalScrollContentWidth = 0;
        popup.quickActionRight = 0;
        popup.scrollBand = 0;
        popup.scrollTopBand = popup.scrollBottomBand = 0;
        int contentTop = shadowSize_ + panelPadding_;
        if (!quickIndices.empty())
        {
            int left = shadowSize_ + metrics_.outerInset;
            for (size_t column = 0; column < quickIndices.size(); ++column)
            {
                const int right = left + quickWidths[column];
                popup.itemRects[quickIndices[column]] = {
                    left, contentTop, right,
                    contentTop + metrics_.quickActionHeight,
                };
                popup.navigationOrder.push_back(quickIndices[column]);
                left = right;
            }
            popup.quickActionRight = left;
            contentTop += metrics_.quickActionHeight;
            if (!regularIndices.empty())
            {
                popup.quickSeparatorRect = {
                    shadowSize_, contentTop,
                    shadowSize_ + width,
                    contentTop + metrics_.separatorHeight,
                };
                contentTop += metrics_.separatorHeight;
            }
        }
        for (size_t position = 0; position < regularIndices.size(); ++position)
        {
            const int index = regularIndices[position];
            const Item& item = (*popup.items)[index];
            if (item.inlineAction)
            {
                size_t runEnd = position;
                while (runEnd + 1 < regularIndices.size() &&
                    (*popup.items)[regularIndices[runEnd + 1]].inlineAction &&
                    (item.inlineGroup == 0 ||
                        (*popup.items)[regularIndices[runEnd + 1]].inlineGroup ==
                            item.inlineGroup))
                    ++runEnd;
                const int count = static_cast<int>(runEnd - position + 1);
                if (item.horizontalScrollAction)
                {
                    const int trackLeft = shadowSize_ + panelPadding_;
                    const int trackRight = shadowSize_ + width -
                        panelPadding_;
                    int left = trackLeft;
                    for (size_t i = position; i <= runEnd; ++i)
                    {
                        const int actionIndex = regularIndices[i];
                        const int actionWidth = std::max(
                            metrics_.rowHeight,
                            inlineWidths[actionIndex]);
                        popup.itemRects[actionIndex] = {
                            left, contentTop, left + actionWidth,
                            contentTop + metrics_.rowHeight,
                        };
                        left += actionWidth;
                        popup.navigationOrder.push_back(actionIndex);
                    }
                    popup.horizontalScrollRect = {
                        trackLeft, contentTop,
                        trackRight,
                        contentTop + metrics_.rowHeight,
                    };
                    popup.horizontalScrollContentWidth =
                        left - trackLeft;
                    contentTop += metrics_.rowHeight;
                    position = runEnd;
                    continue;
                }
                const int narrowWidth = metrics_.rowHeight;
                const int compactWidth = metrics_.rowHeight * 2;
                const auto fixedActionWidth = [&](int actionIndex) {
                    const auto& action = (*popup.items)[actionIndex];
                    if (IsInlineIconSlot(action))
                        return inlineWidths[actionIndex];
                    if (action.label.empty())
                        return narrowWidth;
                    if (!action.compactInlineAction)
                        return 0;
                    return action.measureInlineAction && inlineWidths[actionIndex] > 0
                        ? inlineWidths[actionIndex] : compactWidth;
                };
                int flexibleCount = 0;
                int fixedWidth = 0;
                for (size_t i = position; i <= runEnd; ++i)
                {
                    const int actionWidth = fixedActionWidth(regularIndices[i]);
                    if (actionWidth > 0)
                        fixedWidth += actionWidth;
                    else
                        ++flexibleCount;
                }
                const int flexibleWidth = flexibleCount > 0
                    ? std::max(narrowWidth,
                        (width - fixedWidth - editorInset * 2) / flexibleCount)
                    : std::max(1, width / count);
                int left = shadowSize_ + editorInset;
                for (size_t i = position; i <= runEnd; ++i)
                {
                    const int actionIndex = regularIndices[i];
                    const int fixedAction = fixedActionWidth(actionIndex);
                    const int requestedWidth = fixedAction > 0 ? fixedAction : flexibleWidth;
                    const int actionWidth = i == runEnd
                        ? shadowSize_ + width - editorInset - left
                        : requestedWidth;
                    popup.itemRects[actionIndex] = {
                        left, contentTop, left + actionWidth,
                        contentTop + metrics_.rowHeight,
                    };
                    left += actionWidth;
                    popup.navigationOrder.push_back(actionIndex);
                }
                contentTop += metrics_.rowHeight;
                position = runEnd;
                continue;
            }
            const int horizontalPadding = item.textInput || editorInset > 0
                ? panelPadding_ : 0;
            std::wstring visibleLabel;
            const menu_icon::ItemView view{
                DisplayLabel(item, visibleLabel), item.glyph.c_str(),
                item.separator, !item.children.empty(), item.checked,
                MenuQuickIcon::FontGlyph, item.image, item.builtinIcon,
            };
            const int height = item.textInput ? metrics_.rowHeight :
                menu_icon::MeasureItemHeight(screenDc, textFont_, view,
                    popup.rowMetrics, width - horizontalPadding * 2);
            popup.itemRects[index] = {
                shadowSize_ + horizontalPadding, contentTop,
                shadowSize_ + width - horizontalPadding,
                contentTop + height,
            };
            contentTop += height;
            if (!item.separator && !item.textInput)
                popup.navigationOrder.push_back(index);
        }
        if (screenDc) ReleaseDC(nullptr, screenDc);
        popup.panelWidth = width;
        popup.horizontalScrollOffset = std::clamp(
            popup.horizontalScrollOffset, 0,
            MaxHorizontalScroll(popup));
        popup.contentHeight = contentTop - shadowSize_ - panelPadding_;

        const int workHeight = static_cast<int>(
            popup.workArea.bottom - popup.workArea.top);
        int availablePanelHeight = workHeight - Scale(16, options_.dpi);
        if (popup.depth == 0)
        {
            if (options_.rootPlacement ==
                RootPlacement::AboveAnchorRect)
            {
                availablePanelHeight = std::min(availablePanelHeight,
                    static_cast<int>(options_.anchorRect.top -
                        popup.workArea.top));
            }
            else if (options_.rootPlacement == RootPlacement::AboveCenteredAnchorRect)
            {
                const int above = static_cast<int>(options_.anchorRect.top - popup.workArea.top);
                if (above >= metrics_.rowHeight + panelPadding_ * 2)
                    availablePanelHeight = std::min(availablePanelHeight, above);
            }
            else if (options_.rootPlacement ==
                RootPlacement::BelowAnchorRect)
            {
                availablePanelHeight = std::min(availablePanelHeight,
                    static_cast<int>(popup.workArea.bottom -
                        options_.anchorRect.bottom));
            }
        }
        const int maxPanelHeight = std::max(
            metrics_.rowHeight + panelPadding_ * 2,
            availablePanelHeight);
        popup.panelHeight = std::min(
            popup.contentHeight + panelPadding_ * 2,
            maxPanelHeight);
        SetScrollViewport(popup);
        popup.windowWidth = popup.panelWidth + shadowSize_ * 2;
        popup.windowHeight = popup.panelHeight + shadowSize_ * 2;
    }

    RECT ResolveRootWorkArea() const
    {
        POINT monitorPoint = options_.anchor;
        if (options_.rootPlacement != RootPlacement::Default)
        {
            monitorPoint = {
                (options_.anchorRect.left + options_.anchorRect.right) / 2,
                (options_.anchorRect.top + options_.anchorRect.bottom) / 2,
            };
        }
        HMONITOR monitor = MonitorFromPoint(monitorPoint,
            MONITOR_DEFAULTTONEAREST);
        MONITORINFO monitorInfo{ sizeof(monitorInfo) };
        if (!GetMonitorInfoW(monitor, &monitorInfo))
        {
            monitorInfo.rcWork = {
                0, 0, GetSystemMetrics(SM_CXSCREEN),
                GetSystemMetrics(SM_CYSCREEN),
            };
        }
        return monitorInfo.rcWork;
    }

    void PlacePopup(Popup& popup, POINT anchor, const Popup* parent, bool animate = false)
    {
        int left = anchor.x;
        int top = anchor.y;
        if (parent)
        {
            left = parent->panelScreenOrigin.x + parent->panelWidth -
                Scale(kSubmenuOverlapDip, options_.dpi);
            if (left + popup.panelWidth > popup.workArea.right)
            {
                left = parent->panelScreenOrigin.x - popup.panelWidth +
                    Scale(kSubmenuOverlapDip, options_.dpi);
            }
        }
        else
        {
            if (options_.centerOnAnchorRect)
            {
                left = options_.anchorRect.left +
                    (options_.anchorRect.right - options_.anchorRect.left - popup.panelWidth) / 2;
                top = options_.anchorRect.top +
                    (options_.anchorRect.bottom - options_.anchorRect.top - popup.panelHeight) / 2;
            }
            switch (options_.rootPlacement)
            {
            case RootPlacement::AboveCenteredAnchorRect:
            {
                const POINT origin = root_placement::CenteredAbove(options_.anchorRect,
                    {popup.panelWidth, popup.panelHeight}, popup.workArea);
                left = origin.x; top = origin.y;
                break;
            }
            case RootPlacement::AboveAnchorRect:
                top = options_.anchorRect.top - popup.panelHeight;
                break;
            case RootPlacement::BelowAnchorRect:
                top = options_.anchorRect.bottom;
                break;
            case RootPlacement::LeftOfAnchorRect:
                left = options_.anchorRect.left - popup.panelWidth;
                break;
            case RootPlacement::RightOfAnchorRect:
                left = options_.anchorRect.right;
                break;
            case RootPlacement::Default:
            default:
                if (left + popup.panelWidth > popup.workArea.right)
                    left -= popup.panelWidth;
                break;
            }
        }

        const int minLeft = popup.workArea.left;
        const int maxLeft = std::max(minLeft,
            static_cast<int>(popup.workArea.right) - popup.panelWidth);
        left = std::clamp(left, minLeft, maxLeft);
        top = std::clamp(top,
            static_cast<int>(popup.workArea.top),
            std::max(static_cast<int>(popup.workArea.top),
                static_cast<int>(popup.workArea.bottom) -
                    popup.panelHeight));
        popup.panelScreenOrigin = { left, top };
        if (!parent || !animate || options_.submenuEntranceEffect == animation::submenu_effect::Off)
            return;
        SubmenuEntrance entrance(
            {options_.submenuEntranceEffect, options_.submenuEntranceDurationScale}, options_.dpi);
        entrance.SetTop(top, popup.panelHeight);
        if (entrance.Enabled())
        {
            popup.panelScreenOrigin.y = entrance.Top(1.0);
            popup.entrance = entrance;
        }
    }

    // Only actionable directions occupy space. The terminal offset uses one
    // band so the final row reaches the panel padding when the bottom collapses.
    void SetScrollViewport(Popup &popup)
    {
        const int available = std::max(1, popup.panelHeight - panelPadding_ * 2);
        const int band = popup.contentHeight > available
            ? std::max(1, std::min(Scale(18, options_.dpi), (available - Scale(12, options_.dpi)) / 2)) : 0;
        const int maximum = std::max(0, popup.contentHeight - available + band);
        popup.scrollOffset = std::clamp(popup.scrollOffset, 0, maximum);
        const int top = popup.scrollOffset > 0 ? band : 0;
        const int bottom = popup.scrollOffset < maximum ? band : 0;
        const int shift = top - popup.scrollTopBand;
        if (shift)
        {
            for (auto &rect : popup.itemRects) OffsetRect(&rect, 0, shift);
            OffsetRect(&popup.quickSeparatorRect, 0, shift);
            OffsetRect(&popup.horizontalScrollRect, 0, shift);
        }
        popup.scrollBand = band;
        popup.scrollTopBand = top; popup.scrollBottomBand = bottom;
        popup.viewportHeight = std::max(1, available - top - bottom);
    }
    RECT ScrollHintRect(const Popup &popup, bool top) const
    {
        const int height = top ? popup.scrollTopBand : popup.scrollBottomBand;
        const int y = top ? shadowSize_ + panelPadding_ : shadowSize_ + popup.panelHeight - panelPadding_ - height;
        return {shadowSize_ + Scale(2, options_.dpi), y,
                shadowSize_ + popup.panelWidth - Scale(2, options_.dpi), y + height};
    }
    int ScrollHintDirection(const Popup &popup, POINT point) const
    {
        if (!popup.scrollBand || point.y < popup.viewportSourceTop) return 0;
        const auto top = ScrollHintRect(popup, true), bottom = ScrollHintRect(popup, false);
        if (popup.scrollOffset > 0 && PtInRect(&top, point)) return -1;
        if (popup.scrollOffset < MaxScroll(popup) && PtInRect(&bottom, point)) return 1;
        return 0;
    }

    int HitTest(const Popup& popup, POINT point) const
    {
        const RECT viewport{
            shadowSize_,
            std::max(popup.viewportSourceTop, static_cast<LONG>(
                shadowSize_ + panelPadding_ + popup.scrollTopBand)),
            shadowSize_ + popup.panelWidth,
            shadowSize_ + popup.panelHeight - panelPadding_ - popup.scrollBottomBand,
        };
        if (!PtInRect(&viewport, point))
            return -1;
        POINT contentPoint = point;
        contentPoint.y += popup.scrollOffset;
        for (size_t i = 0; i < popup.itemRects.size(); ++i)
        {
            const Item& item = (*popup.items)[i];
            if (item.inlineContent == InlineContent::Spacer)
                continue;
            POINT itemPoint = contentPoint;
            if (item.horizontalScrollAction)
            {
                if (!PtInRect(&popup.horizontalScrollRect, contentPoint))
                    continue;
                itemPoint.x += popup.horizontalScrollOffset;
            }
            if (!PtInRect(&popup.itemRects[i], itemPoint))
                continue;
            if (item.inlineContent != InlineContent::Heading)
                return static_cast<int>(i);

            // The caption and trailing arrow open the same submenu.
            for (size_t j = i + 1; j < popup.items->size(); ++j)
            {
                const Item& action = (*popup.items)[j];
                if (!action.inlineAction || action.inlineGroup != item.inlineGroup)
                    break;
                if (IsSelectable(action) && !action.children.empty())
                    return static_cast<int>(j);
            }
            return -1;
        }
        return -1;
    }

    void CancelSubmenuHover(Popup& popup)
    {
        if (std::exchange(popup.submenuHover, SubmenuHover::None) != SubmenuHover::None)
            KillTimer(popup.hwnd, kSubmenuHoverTimer);
    }

    void ScheduleSubmenuHover(Popup& popup, SubmenuHover action)
    {
        if (hoverWaitingForMotion_) return;
        const UINT delay = action == SubmenuHover::Open ? kSubmenuOpenDelayMs : kSubmenuCloseDelayMs;
        const ULONGLONG due = GetTickCount64() + delay;
        if (SetTimer(popup.hwnd, kSubmenuHoverTimer, delay, nullptr))
        {
            popup.submenuHover = action;
            popup.submenuHoverDue = due;
        }
    }

    void RequirePointerMovementForHover()
    {
        hoverWaitingForMotion_ = true;
        hoverOrigin_.reset();
        POINT pointer{};
        if (snowdesktop::private_pointer::CursorPosition(&pointer)) hoverOrigin_ = pointer;
        for (const auto& popup : popups_) CancelSubmenuHover(*popup);
    }

    bool ResumePointerHover(HWND hwnd, POINT& point)
    {
        POINT pointer{};
        if (!snowdesktop::private_pointer::CursorPosition(&pointer)) return false;
        if (!hoverOrigin_)
        {
            hoverOrigin_ = pointer;
            return false;
        }
        const int distance = Scale(kHoverResumeDistanceDip, options_.dpi);
        if (std::abs(pointer.x - hoverOrigin_->x) < distance &&
            std::abs(pointer.y - hoverOrigin_->y) < distance) return false;
        if (snowdesktop::private_pointer::WindowAtPoint(pointer) != hwnd || !ScreenToClient(hwnd, &pointer))
            return false;
        point = pointer;
        hoverWaitingForMotion_ = false;
        return true;
    }

    void SetHoveredItem(Popup& popup, int index, bool keyboard, bool updateChildren = true, bool refresh = false)
    {
        if (!keyboard && index >= 0 && hoverWaitingForMotion_) return;
        if (index >= 0 &&
            static_cast<size_t>(index) < popup.items->size() &&
            (*popup.items)[index].separator)
            index = -1;
        activeDepth_ = popup.depth;
        if (popup.depth > 0 &&
            popup.depth - 1 < static_cast<int>(popups_.size()))
        {
            CancelSubmenuHover(*popups_[popup.depth - 1]);
        }
        if (popup.hoveredItem == index && !keyboard && !refresh)
        {
            if (std::exchange(popup.hoverNeedsReport, false))
                ReportHoveredItem(popup, index, false);
            return;
        }

        CancelSubmenuHover(popup);
        popup.hoveredItem = keyboard ? -1 : index;
        popup.keyboardItem = keyboard ? index : -1;
        popup.hoverNeedsReport = false;
        ReportHoveredItem(popup, index, keyboard);
        if (updateChildren && index >= 0 &&
            static_cast<size_t>(index) < popup.items->size() &&
            !(*popup.items)[index].children.empty() &&
            (*popup.items)[index].enabled)
        {
            if (keyboard)
                OpenSubmenu(popup, index, true);
            else
                ScheduleSubmenuHover(popup, SubmenuHover::Open);
        }
        else if (updateChildren && HasOpenChild(popup))
        {
            if (keyboard)
                ReturnFromSubmenu(popup.depth + 1);
            else
                ScheduleSubmenuHover(popup, SubmenuHover::Close);
        }
        Render(popup);
    }

    RECT ItemScreenRect(const Popup& popup, int index) const
    {
        RECT rect = popup.itemRects[index];
        if ((*popup.items)[index].horizontalScrollAction)
            OffsetRect(&rect, -popup.horizontalScrollOffset, 0);
        OffsetRect(&rect,
            popup.panelScreenOrigin.x - shadowSize_,
            popup.panelScreenOrigin.y - shadowSize_ - popup.scrollOffset);
        return rect;
    }

    void ReportHoveredItem(const Popup& popup, int index, bool keyboard) const
    {
        if (!options_.onHover) return;
        HoverInfo info;
        info.depth = popup.depth;
        info.keyboard = keyboard;
        info.popupWindow = popup.hwnd;
        if (popup.entrance && !popup.entrance->Fades())
            info.remainingSlideY = popup.entrance->Top(0.0) - popup.panelScreenOrigin.y;
        info.popupScreenRect = {
            popup.panelScreenOrigin.x,
            popup.panelScreenOrigin.y,
            popup.panelScreenOrigin.x + popup.panelWidth,
            popup.panelScreenOrigin.y + popup.panelHeight,
        };
        if (index >= 0 && static_cast<size_t>(index) < popup.items->size())
        {
            const Item& hovered = (*popup.items)[index];
            if (hovered.enabled && !hovered.separator &&
                hovered.children.empty())
            {
                info.command = hovered.command;
                info.itemScreenRect = ItemScreenRect(popup, index);
            }
            if (!keyboard && hovered.inlineContent == InlineContent::IconOnly)
            {
                if (hovered.children.empty())
                {
                    info.clippedTitle = hovered.label;
                    info.itemScreenRect = ItemScreenRect(popup, index);
                }
            }
            else if (!keyboard && !hovered.separator && !hovered.textInput && !hovered.label.empty())
            {
                const bool quick = UsesQuickActionStrip(popup, hovered);
                const auto tab = hovered.label.find(L'\t');
                const bool inlineStatus = hovered.inlineAction && !IsTextInputEditor(popup) &&
                    tab != std::wstring::npos;
                const bool inlineButton = hovered.inlineAction && !hovered.inlinePrimary;
                const auto layout = quick ? menu_icon::LabelLayout::QuickAction
                    : inlineButton && !inlineStatus ? menu_icon::LabelLayout::InlineAction
                    : menu_icon::LabelLayout::Row;
                const menu_icon::ItemView view{hovered.label.c_str(), hovered.glyph.c_str(),
                    false, !hovered.inlineAction && !hovered.children.empty(), hovered.checked,
                    hovered.quickIcon, hovered.image, hovered.builtinIcon};
                const RECT bounds = ItemScreenRect(popup, index);
                if (const HDC dc = GetDC(popup.hwnd))
                {
                    const bool overflow = menu_icon::LabelOverflows(dc, quick ? quickTextFont_ : textFont_,
                        view, bounds, palette_, quick || inlineButton ? metrics_ : popup.rowMetrics, layout);
                    ReleaseDC(popup.hwnd, dc);
                    if (overflow)
                    {
                        info.clippedTitle = hovered.label.substr(0, tab);
                        info.itemScreenRect = bounds;
                    }
                }
            }
        }
        options_.onHover(info);
    }

    void ActivateItem(Popup& popup, int index, bool keyboard, bool touch = false)
    {
        if (index < 0 || static_cast<size_t>(index) >= popup.items->size())
            return;
        const Item& item = (*popup.items)[index];
        if (!IsSelectable(item))
            return;
        TraceInput(L"activate-item", popup.hwnd, item.command, popup.depth);
        if (!item.children.empty())
        {
            OpenSubmenu(popup, index, keyboard);
            return;
        }

        const UINT command = item.command;
        if (IsTextInputEditor(popup) && command == options_.textInputCancelCommand)
        {
            CancelTextInputEditor(popup);
            return;
        }
        const RECT rect = ItemScreenRect(popup, index);
        // A paging callback can replace the vector containing item. Treat the
        // release as internal navigation before touching the menu tree. A
        // shorter page can generate leave/move messages at the same pointer
        // position. Resume cascade hover only on actual movement, without
        // intercepting a subsequent outside press or changing popup geometry.
        const bool keepOpen = item.keepOpenOnActivate;
        if (keepOpen)
        {
            RequirePointerMovementForHover();
            if (!keyboard) popup.hoveredItem = -1;
            activeDepth_ = popup.depth;
        }
        // Release and access-key activation can select a row before the
        // pointer's next move. Companion commands need this row's geometry.
        if (options_.onCommand)
            ReportHoveredItem(popup, index, keyboard);
        const bool handled = options_.onCommand && options_.onCommand(command, rootItems_);
        if (handled || keepOpen)
        {
            if (!done_) RefreshAfterCommand(popup, command, keyboard);
            return;
        }

        result_.command = command;
        result_.itemScreenRect = rect;
        completedCommandUsedTouch_ = touch;
        done_ = true;
    }

    void ActivateSecondaryItem(Popup& popup, int index)
    {
        if (!options_.secondaryCommand || index < 0 || static_cast<size_t>(index) >= popup.items->size())
            return;
        const Item& item = (*popup.items)[index];
        if (!IsSelectable(item) || !item.children.empty()) return;
        const RECT rect = ItemScreenRect(popup, index);
        const UINT command = options_.secondaryCommand(item.command, rect);
        if (!command) return;
        result_.command = command;
        result_.itemScreenRect = rect;
        done_ = true;
    }

    void OpenSubmenu(Popup& popup, int index, bool keyboard, bool animate = true)
    {
        CancelSubmenuHover(popup);
        if (index < 0 || static_cast<size_t>(index) >= popup.items->size())
            return;
        Item& item = (*popup.items)[index];
        if (!item.enabled || item.children.empty())
            return;
        if (popup.depth + 1 < static_cast<int>(popups_.size()) &&
            popups_[popup.depth + 1]->parentItem == index)
        {
            if (keyboard)
            {
                RequirePointerMovementForHover();
                activeDepth_ = popup.depth + 1;
                if (keyTipDepth_ == popup.depth)
                    SetKeyTipScope(popups_[activeDepth_].get());
            }
            return;
        }

        if (options_.onPrepareSubmenu)
        {
            // Tear down any child before its backing vector can be replaced.
            CloseFromDepth(popup.depth + 1);
            options_.onPrepareSubmenu(item.command, item.children);
            if (done_ || item.children.empty())
                return;
        }

        FinishSubmenuEntrance(popup);
        RECT row = popup.itemRects[index];
        if (item.horizontalScrollAction)
            OffsetRect(&row, -popup.horizontalScrollOffset, 0);
        OffsetRect(&row,
            popup.panelScreenOrigin.x - shadowSize_,
            popup.panelScreenOrigin.y - shadowSize_ - popup.scrollOffset);
        POINT anchor{ row.right, row.top - panelPadding_ };
        if (!OpenPopup(item.children, popup.depth + 1, index, anchor, &popup, animate))
            return;
        if (keyboard)
        {
            activeDepth_ = popup.depth + 1;
            // Focus the first row without opening another level.
            SelectNext(*popups_.back(), 1, true);
        }
        if (keyTipDepth_ == popup.depth + 1 || keyTipDepth_ == popup.depth)
            SetKeyTipScope(popups_[popup.depth + 1].get());
    }

    bool HasOpenChild(const Popup& popup) const
    {
        return popup.depth + 1 < static_cast<int>(popups_.size());
    }

    bool IsPopupWindow(HWND hwnd) const
    {
        if (!hwnd)
            return false;
        return std::ranges::any_of(popups_, [hwnd](const auto& popup) {
            return popup && popup->hwnd == hwnd;
        });
    }

    bool IsSessionWindow(HWND hwnd) const
    {
        if (IsPopupWindow(hwnd)) return true;
        const HWND companion = options_.zOrderCompanion ? options_.zOrderCompanion() : nullptr;
        return hwnd && companion && IsWindow(companion) && IsWindowVisible(companion) &&
            (hwnd == companion || IsChild(companion, hwnd));
    }

    bool IsOwnerWindow(HWND hwnd) const
    {
        if (!hwnd)
            return false;
        const HWND root = GetAncestor(hwnd, GA_ROOT);
        const auto belongsTo = [hwnd, root](HWND owner) {
            return owner && (hwnd == owner || (root && root == GetAncestor(owner, GA_ROOT)));
        };
        return belongsTo(options_.owner) || belongsTo(options_.zOrderOwner);
    }

    bool HandleMenuEscape(HWND inputWindow, LPARAM keyFlags)
    {
        // One physical press should never dismiss more than one level.
        if (keyFlags & (1LL << 30)) return true;
        if (options_.dismissCompanionOnEscape && options_.dismissCompanionOnEscape())
            return true;
        if (popups_.size() > 1)
        {
            // A mouse-opened child can be visible without owning keyboard focus.
            Popup& child = *popups_.back();
            if (child.depth == ActiveDepth()) CancelTextInputComposition(inputWindow);
            if (IsTextInputEditor(child))
                CancelTextInputEditor(child);
            else
            {
                ReturnFromSubmenu(child.depth);
                if (Popup* parent = ActivePopup()) Render(*parent);
            }
            return true;
        }
        if (keyTipDepth_ < 0) return false;
        SetKeyTipScope(nullptr);
        if (Popup* popup = ActivePopup(); popup && FindFocusedTextInput(*popup)) Render(*popup);
        return true;
    }

    void HandleKey(WPARAM key)
    {
        Popup* popup = ActivePopup();
        if (!popup)
            return;
        switch (key)
        {
        case VK_DOWN: SelectNext(*popup, 1, false); break;
        case VK_UP: SelectNext(*popup, -1, false); break;
        case VK_HOME: SelectBoundary(*popup, false); break;
        case VK_END: SelectBoundary(*popup, true); break;
        case VK_RIGHT:
        {
            const int index = CurrentItem(*popup);
            if (index >= 0)
                OpenSubmenu(*popup, index, true);
            break;
        }
        case VK_LEFT:
            if (popup->depth > 0)
            {
                ReturnFromSubmenu(popup->depth);
                if (Popup* parent = ActivePopup())
                    Render(*parent);
            }
            break;
        case VK_RETURN:
            ActivateItem(*popup, CurrentItem(*popup), true);
            break;
        case VK_APPS:
        case VK_F10:
            if (key == VK_APPS || (snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000))
                ActivateSecondaryItem(*popup, CurrentItem(*popup));
            break;
        case VK_SPACE:
            if (std::ranges::none_of(*popup->items,
                    [](const Item& item) {
                        return item.textInput && item.enabled;
                    }))
            {
                ActivateItem(*popup, CurrentItem(*popup), true);
            }
            break;
        case VK_ESCAPE:
            if (IsTextInputEditor(*popup))
            {
                CancelTextInputEditor(*popup);
            }
            else
            {
                cancelledByEscape_ = true;
                Cancel();
            }
            break;
        default:
            break;
        }
    }

    int CurrentItem(const Popup& popup) const
    {
        return popup.keyboardItem >= 0
            ? popup.keyboardItem : popup.hoveredItem;
    }

    const wchar_t* DisplayLabel(const Item& item, std::wstring& storage) const
    {
        if (!appearance_rules::IsWin10Style(effectiveAppearance_))
        {
            if (const auto suffix = InlineAccessKeySuffix(item.label, item.accessKey))
            {
                storage = item.label;
                storage.erase(suffix->first, suffix->second);
                return storage.c_str();
            }
        }
        return item.label.c_str();
    }

    Popup* AccessKeyPopup()
    {
        auto* popup = ActivePopup();
        // Mouse hover can open the child without moving the keyboard focus.
        while (popup && HasOpenChild(*popup))
        {
            auto* child = popups_[popup->depth + 1].get();
            if (child->parentItem != CurrentItem(*popup)) break;
            popup = child;
        }
        return popup;
    }

    void SetKeyTipScope(Popup* popup)
    {
        const int oldDepth = keyTipDepth_;
        keyTipDepth_ = popup ? popup->depth : -1;
        keyTipPrefix_.clear();
        keyTips_.clear();
        submenuKeyTips_.clear();
        if (oldDepth >= 0 && oldDepth != keyTipDepth_ && static_cast<size_t>(oldDepth) < popups_.size())
            popups_[oldDepth]->keyTipOverlay.Hide();
        if (popup) RefreshKeyTipOverlay(*popup);
    }

    void AddKeyTips(const Popup& popup)
    {
        std::vector<KeyTipCandidate> candidates;
        for (const int index : popup.navigationOrder)
        {
            const auto& item = (*popup.items)[index];
            if ((HasKeyTipCommand(item) || !item.children.empty()) && (IsSelectable(item) || item.childrenPending) &&
                item.inlineContent != InlineContent::Spacer && item.inlineContent != InlineContent::Heading &&
                !FindKeyTip(item))
                candidates.push_back({static_cast<size_t>(index), item.label, item.accessKey});
        }
        if (candidates.empty()) return;
        // A late provider may add rows. Keep visible sequences fixed until
        // the scope changes so an already typed prefix keeps its meaning.
        std::wstring reserved;
        for (const auto& pair : keyTips_) reserved += pair.second.front();
        for (const auto& pair : submenuKeyTips_) reserved += pair.second.front();
        for (auto& tip : BuildKeyTips(candidates, reserved))
        {
            const auto& item = (*popup.items)[tip.rowIndex];
            if (HasKeyTipCommand(item))
                keyTips_.try_emplace(item.command, std::move(tip.keys));
            else
                submenuKeyTips_.try_emplace(item.label, std::move(tip.keys));
        }
    }

    static bool HasKeyTipCommand(const Item& item)
    {
        return item.command && item.command != static_cast<UINT>(-1);
    }

    const std::wstring* FindKeyTip(const Item& item) const
    {
        if (HasKeyTipCommand(item))
        {
            const auto tip = keyTips_.find(item.command);
            return tip == keyTips_.end() ? nullptr : &tip->second;
        }
        const auto tip = submenuKeyTips_.find(item.label);
        return tip == submenuKeyTips_.end() ? nullptr : &tip->second;
    }

    const std::wstring* VisibleKeyTip(const Popup& popup, const Item& item) const
    {
        if (popup.depth != keyTipDepth_ || !IsSelectable(item)) return nullptr;
        const auto* tip = FindKeyTip(item);
        return tip && tip->starts_with(keyTipPrefix_) ? tip : nullptr;
    }

    void RefreshKeyTipOverlay(Popup& popup)
    {
        if (popup.depth != keyTipDepth_ || popup.entrance || !IsWindowVisible(popup.hwnd))
        {
            popup.keyTipOverlay.Hide();
            return;
        }

        AddKeyTips(popup);
        const auto menuBounds = [](const Popup& source) -> RECT {
            return {source.panelScreenOrigin.x, source.panelScreenOrigin.y,
                source.panelScreenOrigin.x + source.panelWidth, source.panelScreenOrigin.y + source.panelHeight};
        };
        const auto panel = menuBounds(popup);
        const RECT viewport{panel.left, panel.top + panelPadding_ + popup.scrollTopBand,
            panel.right, panel.bottom - panelPadding_ - popup.scrollBottomBand};
        auto horizontalViewport = popup.horizontalScrollRect;
        OffsetRect(&horizontalViewport, panel.left - shadowSize_, panel.top - shadowSize_ - popup.scrollOffset);
        std::vector<KeyTipAnchor> anchors;
        for (const int index : popup.navigationOrder)
        {
            const auto& item = (*popup.items)[index];
            const auto* keys = FindKeyTip(item);
            if (!keys || !IsSelectable(item)) continue;
            const RECT row = ItemScreenRect(popup, index);
            const POINT center{row.left + (row.right - row.left) / 2, row.top + (row.bottom - row.top) / 2};
            if (!PtInRect(&viewport, center) || (item.horizontalScrollAction && !PtInRect(&horizontalViewport, center)))
                continue;
            anchors.push_back({row, *keys, UsesQuickActionStrip(popup, item)});
        }

        std::vector<RECT> otherPanels;
        for (const auto& other : popups_)
            if (other.get() != &popup && IsWindowVisible(other->hwnd))
                otherPanels.push_back(menuBounds(*other));
        auto badges = PlaceKeyTipBadges(anchors, panel, popup.workArea, otherPanels, options_.dpi);
        // Reserve every badge's position before narrowing a multi-key prefix.
        std::erase_if(badges, [&](const KeyTipBadge& badge) { return !badge.keys.starts_with(keyTipPrefix_); });
        popup.keyTipOverlay.Show(popup.hwnd, std::move(badges), quickTextFont_ ? quickTextFont_ : textFont_,
            options_.dpi, lightTheme_);
    }

    void SelectKeyTip(wchar_t character)
    {
        if (keyTipDepth_ >= static_cast<int>(popups_.size()))
            SetKeyTipScope(AccessKeyPopup());
        if (keyTipDepth_ < 0) return;
        Popup& popup = *popups_[keyTipDepth_];
        keyTipPrefix_ += character;
        bool hasPrefix = false;
        for (const int index : popup.navigationOrder)
        {
            const auto& item = (*popup.items)[index];
            const auto* keys = VisibleKeyTip(popup, item);
            if (!keys) continue;
            hasPrefix = true;
            if (*keys != keyTipPrefix_) continue;
            const bool submenu = !item.children.empty();
            if (submenu)
                keyTipPrefix_.clear();
            else
                SetKeyTipScope(nullptr);
            EnsureVisible(popup, index);
            SetHoveredItem(popup, index, true, false);
            ActivateItem(popup, index, true);
            return;
        }
        if (!hasPrefix) keyTipPrefix_.clear();
        RefreshKeyTipOverlay(popup);
    }

    void SelectNext(Popup& popup, int direction, bool initialSelection)
    {
        const int count = static_cast<int>(popup.navigationOrder.size());
        if (count == 0)
            return;
        const int current = CurrentItem(popup);
        const auto found = std::find(
            popup.navigationOrder.begin(),
            popup.navigationOrder.end(), current);
        int position = initialSelection || found == popup.navigationOrder.end()
            ? (direction > 0 ? -1 : count)
            : static_cast<int>(std::distance(
                popup.navigationOrder.begin(), found));
        for (int attempt = 0; attempt < count; ++attempt)
        {
            position = (position + direction + count) % count;
            const int index = popup.navigationOrder[position];
            if (IsSelectable((*popup.items)[index]))
            {
                EnsureVisible(popup, index);
                SetHoveredItem(popup, index, true, !initialSelection);
                return;
            }
        }
    }

    void SelectBoundary(Popup& popup, bool end)
    {
        const int count = static_cast<int>(popup.navigationOrder.size());
        for (int step = 0; step < count; ++step)
        {
            const int position = end ? count - 1 - step : step;
            const int index = popup.navigationOrder[position];
            if (IsSelectable((*popup.items)[index]))
            {
                EnsureVisible(popup, index);
                SetHoveredItem(popup, index, true);
                return;
            }
        }
    }

    bool HandleAccessKeyMessage(const MSG& message)
    {
        if (!IsPopupWindow(message.hwnd)) return false;
        const bool pressed = message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN;
        const bool released = message.message == WM_KEYUP || message.message == WM_SYSKEYUP;
        if (!pressed && !released) return false;
        const bool control = (snowdesktop::private_pointer::KeyState(VK_CONTROL) & 0x8000) != 0;
        Popup* popup = ActivePopup();
        if (!popup) return false;
        const bool textInput = FindFocusedTextInput(*popup) != nullptr;
        // An active IME replaces the original key with VK_PROCESSKEY. Windows
        // only exposes that original key before TranslateMessage is called.
        const auto key = message.wParam == VK_PROCESSKEY
            ? ImmGetVirtualKey(message.hwnd) : static_cast<UINT>(message.wParam);
        if (key == VK_ESCAPE && pressed && !(message.lParam & (1LL << 29)) &&
            HandleMenuEscape(message.hwnd, message.lParam))
            return true;
        if (key == VK_MENU || key == VK_LMENU || key == VK_RMENU)
        {
            if (control) return keyTipDepth_ >= 0;
            if (pressed && !(message.lParam & (1LL << 30)))
            {
                const bool visible = keyTipDepth_ >= 0 && keyTipDepth_ < static_cast<int>(popups_.size());
                SetKeyTipScope(visible ? nullptr : AccessKeyPopup());
                if (keyTipDepth_ >= 0) CancelTextInputComposition(message.hwnd);
                if (textInput) Render(*popup);
            }
            return true;
        }
        if (!pressed) return false;
        const bool letter = key >= 'A' && key <= 'Z';
        const bool digit = key >= '0' && key <= '9' &&
            !(snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000);
        if (keyTipDepth_ >= 0)
        {
            if (key == VK_F4 && message.message == WM_SYSKEYDOWN) return false;
            if (!textInput && !control &&
                (key == VK_RETURN || key == VK_TAB || (key >= VK_LEFT && key <= VK_DOWN)))
            {
                SetKeyTipScope(nullptr);
                return false;
            }
            if (!control && !(message.lParam & (1LL << 30)))
            {
                if (letter || digit) SelectKeyTip(static_cast<wchar_t>(key));
                else if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9)
                    SelectKeyTip(static_cast<wchar_t>(L'0' + (key - VK_NUMPAD0)));
            }
            return true;
        }
        if (control || (textInput && message.message != WM_SYSKEYDOWN)) return false;
        return (letter || digit) && SelectByAccessKey(static_cast<wchar_t>(key));
    }

    bool SelectByAccessKey(wchar_t character)
    {
        // A hover-opened child owns letters even while its parent has focus.
        // Never dispatch an unmatched letter to a command on another level.
        Popup* popup = AccessKeyPopup();
        if (!popup || character < L' ')
            return false;
        const auto target = std::towlower(character);
        std::vector<int> matches;
        for (const int index : popup->navigationOrder)
        {
            const auto& item = (*popup->items)[index];
            if (IsSelectable(item) && item.accessKey && std::towlower(item.accessKey) == target)
                matches.push_back(index);
        }
        if (matches.empty())
            return false;
        const auto current = std::find(matches.begin(), matches.end(), CurrentItem(*popup));
        const int index = current == matches.end() || std::next(current) == matches.end()
            ? matches.front() : *std::next(current);
        EnsureVisible(*popup, index);
        // Duplicate access keys only cycle selection. Do not open a submenu or
        // execute a command until the user presses Enter to resolve ambiguity.
        SetHoveredItem(*popup, index, true, false);
        if (matches.size() == 1)
            ActivateItem(*popup, index, true);
        return true;
    }

    void SelectByCharacter(wchar_t character)
    {
        Popup* popup = AccessKeyPopup();
        if (!popup || !std::iswalnum(character))
            return;
        const wchar_t target = static_cast<wchar_t>(std::towlower(character));
        const int count = static_cast<int>(popup->navigationOrder.size());
        if (count == 0)
            return;
        const auto found = std::find(
            popup->navigationOrder.begin(),
            popup->navigationOrder.end(), CurrentItem(*popup));
        const int start = found == popup->navigationOrder.end()
            ? 0
            : (static_cast<int>(std::distance(
                popup->navigationOrder.begin(), found)) + 1) % count;
        for (int step = 0; step < count; ++step)
        {
            const int index = popup->navigationOrder[(start + step) % count];
            const Item& item = (*popup->items)[index];
            std::wstring_view label = item.label;
            while (!label.empty() && (label.front() == L'&' ||
                std::iswspace(label.front())))
                label.remove_prefix(1);
            if (IsSelectable(item) && !label.empty() &&
                std::towlower(label.front()) == target)
            {
                EnsureVisible(*popup, index);
                SetHoveredItem(*popup, index, true);
                return;
            }
        }
    }

    bool IsTextInputFocused(const Popup& popup, const Item& item) const
    {
        return item.textInput && item.enabled &&
            item.command == textInputCommand_ &&
            popup.depth == ActiveDepth();
    }

    Item* FindFocusedTextInput(Popup& popup, int* index = nullptr)
    {
        if (!popup.items || textInputCommand_ == 0)
            return nullptr;
        for (size_t i = 0; i < popup.items->size(); ++i)
        {
            Item& item = (*popup.items)[i];
            if (item.textInput && item.enabled &&
                item.command == textInputCommand_)
            {
                if (index) *index = static_cast<int>(i);
                return &item;
            }
        }
        return nullptr;
    }

    void FocusTextInput(Popup& popup, int index, size_t cursor,
        bool render)
    {
        if (index < 0 || static_cast<size_t>(index) >= popup.items->size())
            return;
        Item& item = (*popup.items)[index];
        if (!item.textInput || !item.enabled)
            return;
        activeDepth_ = popup.depth;
        if (textInputCommand_ != item.command) textInputHistory_.Clear();
        textInputComposing_=false;textDuplicateImeResult_.clear();textHighSurrogate_=0;
        textInputCommand_ = item.command;
        textInputCursor_ = text_input::SnapBoundary(item.inputText,cursor);
        textInputSelectionAnchor_ = textInputCursor_;
        textInputComposition_.clear();
        textInputCompositionCursor_ = 0;
        ResetTextCaret(popup);
        if (render)
            Render(popup);
        if (!popups_.empty())
            UpdateTextInputImePosition(popups_.front()->hwnd);
    }

    int TextInputHorizontalOffset(
        HDC dc, const std::wstring& text, size_t cursor,
        int availableWidth) const
    {
        SIZE prefix{};
        const size_t safeCursor = std::min(cursor, text.size());
        if (safeCursor > 0)
        {
            GetTextExtentPoint32W(dc, text.data(),
                static_cast<int>(safeCursor), &prefix);
        }
        return std::max(0, static_cast<int>(prefix.cx) -
            availableWidth + metrics_.outerInset * 2);
    }

    void FocusTextInputFromPoint(
        Popup& popup, int index, POINT point)
    {
        Item& item = (*popup.items)[index];
        RECT row = popup.itemRects[index];
        OffsetRect(&row, 0, -popup.scrollOffset);
        const RECT textBounds = menu_icon::TextInputTextBounds(row, metrics_,
            !item.glyph.empty() || item.image || item.builtinIcon != menu_icon::BuiltinIcon::None);
        const int textLeft = textBounds.left;
        const int textRight = textBounds.right;

        HDC dc = GetDC(nullptr);
        size_t position = item.inputText.size();
        if (dc)
        {
            HGDIOBJ oldFont = SelectObject(dc, textFont_);
            const int offset = TextInputHorizontalOffset(dc,
                item.inputText, textInputCursor_,
                std::max(1, textRight - textLeft));
            const int target = std::max(0,
                static_cast<int>(point.x) - textLeft + offset);
            for (size_t i = 0; i <= item.inputText.size(); ++i)
            {
                SIZE prefix{};
                if (i > 0)
                {
                    GetTextExtentPoint32W(dc, item.inputText.data(),
                        static_cast<int>(i), &prefix);
                }
                if (static_cast<int>(prefix.cx) >= target)
                {
                    position = i;
                    break;
                }
            }
            if (oldFont) SelectObject(dc, oldFont);
            ReleaseDC(nullptr, dc);
        }
        FocusTextInput(popup, index, position, true);
    }

    void ResetTextCaret(Popup& popup)
    {
        textCaretVisible_ = true;
        if (popup.hwnd && IsWindow(popup.hwnd))
        {
            KillTimer(popup.hwnd, kTextCaretTimer);
            SetTimer(popup.hwnd, kTextCaretTimer,
                kTextCaretBlinkMs, nullptr);
        }
    }

    size_t TextSelectionStart(const Item& item) const
    {
        return std::min(
            std::min(textInputCursor_, item.inputText.size()),
            std::min(textInputSelectionAnchor_, item.inputText.size()));
    }

    size_t TextSelectionEnd(const Item& item) const
    {
        return std::max(
            std::min(textInputCursor_, item.inputText.size()),
            std::min(textInputSelectionAnchor_, item.inputText.size()));
    }

    bool ReplaceTextSelection(Item& item, std::wstring text, const text_input::Snapshot* original = nullptr)
    {
        constexpr size_t kMaximumInputLength = 96;
        const size_t start = TextSelectionStart(item);
        const size_t end = TextSelectionEnd(item);
        const size_t retainedLength =
            item.inputText.size() - (end - start);
        const size_t available = retainedLength < kMaximumInputLength
            ? kMaximumInputLength - retainedLength : 0;
        if (text.size() > available)
            text.resize(text_input::SnapBoundary(text,available));
        if (start == end && text.empty())
            return false;
        const text_input::Snapshot before=original?*original:text_input::Snapshot{item.inputText,textInputCursor_,textInputSelectionAnchor_};
        item.inputText.replace(start, end - start, text);
        textInputCursor_ = start + text.size();
        textInputSelectionAnchor_ = textInputCursor_;
        textInputComposition_.clear();
        textInputCompositionCursor_ = 0;
        textInputHistory_.Record(before, {item.inputText, textInputCursor_, textInputSelectionAnchor_});
        return true;
    }

    void NotifyTextInputChanged(Popup& popup, Item& item)
    {
        const UINT command = item.command;
        const std::wstring text = item.inputText;
        if (options_.onTextChanged)
            options_.onTextChanged(command, text, rootItems_);
        RefreshPopup(popup);
        ResetTextCaret(popup);
        if (!popups_.empty())
            UpdateTextInputImePosition(popups_.front()->hwnd);
    }

    bool HandleTextInputCharacter(wchar_t character)
    {
        Popup* popup = ActivePopup();
        if (!popup || !popup->items)
            return false;
        Item* input = FindFocusedTextInput(*popup);
        if (!input)
            return false;
        if(!textDuplicateImeResult_.empty()&&textDuplicateImeResult_.front()==character)
        {textDuplicateImeResult_.erase(0,1);return true;}
        textDuplicateImeResult_.clear();
        if(textInputComposing_)return true;
        if (character == L'\b' || character < L' ' || character == 0x7F ||
            (snowdesktop::private_pointer::KeyState(VK_CONTROL) & 0x8000) != 0)
            return true;
        if (character >= 0xd800 && character <= 0xdbff) { textHighSurrogate_ = character; return true; }
        std::wstring replacement;
        if (textHighSurrogate_ && character >= 0xdc00 && character <= 0xdfff)
            replacement.push_back(textHighSurrogate_);
        textHighSurrogate_ = 0;
        if (replacement.empty() && character >= 0xdc00 && character <= 0xdfff) return true;
        replacement.push_back(character);
        if (ReplaceTextSelection(*input, replacement))
            NotifyTextInputChanged(*popup, *input);
        return true;
    }

    bool CopyTextSelection(const Item& item, bool cut, Popup& popup)
    {
        const size_t start = TextSelectionStart(item);
        const size_t end = TextSelectionEnd(item);
        if (start == end || !OpenClipboard(popup.hwnd))
            return false;
        EmptyClipboard();
        const std::wstring selected = item.inputText.substr(start, end - start);
        const SIZE_T bytes = (selected.size() + 1) * sizeof(wchar_t);
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
        bool copied = false;
        if (memory)
        {
            if (void* destination = GlobalLock(memory))
            {
                memcpy(destination, selected.c_str(), bytes);
                GlobalUnlock(memory);
                if (SetClipboardData(CF_UNICODETEXT, memory))
                    copied = true;
                else
                    GlobalFree(memory);
            }
            else
                GlobalFree(memory);
        }
        CloseClipboard();
        return copied && cut;
    }

    std::wstring ReadClipboardText(HWND owner) const
    {
        std::wstring result;
        if (!OpenClipboard(owner))
            return result;
        HANDLE data = GetClipboardData(CF_UNICODETEXT);
        if (data)
        {
            if (const auto* text = static_cast<const wchar_t*>(
                    GlobalLock(data)))
            {
                result = text;
                GlobalUnlock(data);
            }
        }
        CloseClipboard();
        return result;
    }

    void CancelTextInputComposition(HWND inputWindow)
    {
        if (!textInputComposing_) return;
        if (const auto context = ImmGetContext(inputWindow))
        {
            ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            ImmReleaseContext(inputWindow, context);
        }
        textInputComposing_ = false;
        textInputComposition_.clear();
        textInputCompositionCursor_ = 0;
        textHighSurrogate_ = 0;
    }

    void CancelTextInputEditor(Popup& popup)
    {
        // Discard this editor session's draft before returning to its parent.
        for (auto& item : *popup.items)
        {
            if (!item.textInput) continue;
            item.inputText = popup.initialInputText;
            if (options_.onTextChanged)
                options_.onTextChanged(item.command, item.inputText, rootItems_);
            break;
        }
        if (popup.depth == 0)
        {
            Cancel();
            return;
        }
        ReturnFromSubmenu(popup.depth);
        if (Popup* parent = ActivePopup()) Render(*parent);
    }

    bool HandleTextInputKey(WPARAM key)
    {
        Popup* popup = ActivePopup();
        if (!popup)
            return false;
        Item* input = FindFocusedTextInput(*popup);
        if (!input)
            return false;
        if (textInputComposing_)
            return true;

        if (IsTextInputEditor(*popup))
        {
            if (key == VK_ESCAPE) { CancelTextInputEditor(*popup); return true; }
            if (key == VK_RETURN)
            {
                const int selected = CurrentItem(*popup);
                if (selected >= 0 && (*popup->items)[selected].inlineAction)
                {
                    ActivateItem(*popup, selected, true);
                    return true;
                }
                for (std::size_t i = 0; i < popup->items->size(); ++i)
                    if ((*popup->items)[i].command == options_.textInputSubmitCommand)
                    {
                        ActivateItem(*popup, static_cast<int>(i), true);
                        break;
                    }
                return true;
            }
        }

        const bool control = (snowdesktop::private_pointer::KeyState(VK_CONTROL) & 0x8000) != 0;
        const bool shift = (snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000) != 0;
        textInputCursor_ = std::min(textInputCursor_, input->inputText.size());
        textInputSelectionAnchor_ = std::min(
            textInputSelectionAnchor_, input->inputText.size());
        bool changed = false;

        textHighSurrogate_ = 0;
        const text_input::Snapshot beforeKey{input->inputText,textInputCursor_,textInputSelectionAnchor_};
        if (control && (key == 'Z' || key == 'Y'))
        {
            changed = key == 'Y' || shift
                ? textInputHistory_.Redo(input->inputText, textInputCursor_, textInputSelectionAnchor_)
                : textInputHistory_.Undo(input->inputText, textInputCursor_, textInputSelectionAnchor_);
        }
        else if (control && key == 'A')
        {
            textInputSelectionAnchor_ = 0;
            textInputCursor_ = input->inputText.size();
        }
        else if (control && (key == 'C' || key == 'X'))
        {
            if (CopyTextSelection(*input, key == 'X', *popup))
                changed = ReplaceTextSelection(*input, L"");
        }
        else if (control && key == 'V')
        {
            changed = ReplaceTextSelection(
                *input, ReadClipboardText(popup->hwnd));
        }
        else if (key == VK_BACK)
        {
            if (TextSelectionStart(*input) != TextSelectionEnd(*input))
                changed = ReplaceTextSelection(*input, L"");
            else if (textInputCursor_ > 0)
            {
                textInputSelectionAnchor_ = control ? text_input::WordBoundary(input->inputText, textInputCursor_, false)
                    : text_input::PreviousBoundary(input->inputText, textInputCursor_);
                changed = ReplaceTextSelection(*input, L"", &beforeKey);
            }
        }
        else if (key == VK_DELETE)
        {
            if (TextSelectionStart(*input) != TextSelectionEnd(*input))
                changed = ReplaceTextSelection(*input, L"");
            else if (textInputCursor_ < input->inputText.size())
            {
                textInputSelectionAnchor_ = control ? text_input::WordBoundary(input->inputText, textInputCursor_, true)
                    : text_input::NextBoundary(input->inputText, textInputCursor_);
                changed = ReplaceTextSelection(*input, L"", &beforeKey);
            }
        }
        else if (key == VK_LEFT || key == VK_RIGHT ||
            key == VK_HOME || key == VK_END)
        {
            if (key == VK_HOME)
                textInputCursor_ = 0;
            else if (key == VK_END)
                textInputCursor_ = input->inputText.size();
            else if (!shift &&
                TextSelectionStart(*input) != TextSelectionEnd(*input))
            {
                textInputCursor_ = key == VK_LEFT
                    ? TextSelectionStart(*input)
                    : TextSelectionEnd(*input);
            }
            else if (key == VK_LEFT && textInputCursor_ > 0)
                textInputCursor_ = control ? text_input::WordBoundary(input->inputText, textInputCursor_, false)
                    : text_input::PreviousBoundary(input->inputText, textInputCursor_);
            else if (key == VK_RIGHT &&
                textInputCursor_ < input->inputText.size())
                textInputCursor_ = control ? text_input::WordBoundary(input->inputText, textInputCursor_, true)
                    : text_input::NextBoundary(input->inputText, textInputCursor_);
            if (!shift)
                textInputSelectionAnchor_ = textInputCursor_;
        }
        else if (key == VK_ESCAPE && !input->inputText.empty())
        {
            textInputCursor_ = input->inputText.size();
            textInputSelectionAnchor_ = 0;
            changed = ReplaceTextSelection(*input, L"");
        }
        else if (key == VK_SPACE)
        {
            return false;
        }
        else
        {
            return false;
        }

        if (changed)
            NotifyTextInputChanged(*popup, *input);
        else
        {
            ResetTextCaret(*popup);
            Render(*popup);
            if (!popups_.empty())
                UpdateTextInputImePosition(popups_.front()->hwnd);
        }
        return true;
    }

    std::wstring ReadImeString(HIMC context, DWORD index) const
    {
        std::wstring result;
        const LONG bytes = ImmGetCompositionStringW(
            context, index, nullptr, 0);
        if (bytes <= 0)
            return result;
        result.resize(static_cast<size_t>(bytes) / sizeof(wchar_t));
        const LONG copied = ImmGetCompositionStringW(
            context, index, result.data(), static_cast<DWORD>(bytes));
        if (copied < 0)
            result.clear();
        else
            result.resize(static_cast<size_t>(copied) / sizeof(wchar_t));
        return result;
    }

    void HandleTextInputImeComposition(HWND hwnd, LPARAM flags)
    {
        Popup* popup = ActivePopup();
        if (!popup)
            return;
        Item* input = FindFocusedTextInput(*popup);
        if (!input)
            return;
        HIMC context = ImmGetContext(hwnd);
        if (!context)
            return;
        bool changed = false;
        if ((flags & GCS_RESULTSTR) != 0)
        {
            textDuplicateImeResult_=ReadImeString(context,GCS_RESULTSTR);
            changed = ReplaceTextSelection(*input,textDuplicateImeResult_);
        }
        if ((flags & (GCS_COMPSTR | GCS_CURSORPOS)) != 0)
        {
            textInputComposition_ = ReadImeString(context, GCS_COMPSTR);
            const LONG cursor = ImmGetCompositionStringW(
                context, GCS_CURSORPOS, nullptr, 0);
            textInputCompositionCursor_ = cursor >= 0
                ? std::min(static_cast<size_t>(cursor),
                    textInputComposition_.size())
                : textInputComposition_.size();
        }
        else if (flags == 0)
        {
            textInputComposition_.clear();
            textInputCompositionCursor_ = 0;
        }
        ImmReleaseContext(hwnd, context);
        if (changed)
            NotifyTextInputChanged(*popup, *input);
        else
        {
            ResetTextCaret(*popup);
            Render(*popup);
        }
        UpdateTextInputImePosition(hwnd);
    }

    void UpdateTextInputImePosition(HWND focusWindow)
    {
        Popup* popup = ActivePopup();
        if (!popup || !popup->hwnd || !focusWindow || !IsWindow(focusWindow))
            return;
        int index = -1;
        Item* input = FindFocusedTextInput(*popup, &index);
        if (!input || index < 0)
            return;

        const size_t cursor = std::min(
            textInputCursor_, input->inputText.size());
        const size_t anchor = std::min(
            textInputSelectionAnchor_, input->inputText.size());
        const size_t start = std::min(cursor, anchor);
        const size_t end = std::max(cursor, anchor);
        std::wstring display = input->inputText;
        size_t displayCursor = cursor;
        if (!textInputComposition_.empty())
        {
            display = input->inputText.substr(0, start);
            display += textInputComposition_;
            display += input->inputText.substr(end);
            displayCursor = start + std::min(
                textInputCompositionCursor_, textInputComposition_.size());
        }

        RECT row = popup->itemRects[index];
        OffsetRect(&row, 0, -popup->scrollOffset);
        const RECT textBounds = menu_icon::TextInputTextBounds(row, metrics_,
            !input->glyph.empty() || input->image || input->builtinIcon != menu_icon::BuiltinIcon::None);
        const int textLeft = textBounds.left;
        const int textRight = textBounds.right;
        HDC dc = GetDC(nullptr);
        int advance = 0;
        int horizontalOffset = 0;
        if (dc)
        {
            HGDIOBJ oldFont = SelectObject(dc, textFont_);
            SIZE prefix{};
            if (displayCursor > 0)
            {
                GetTextExtentPoint32W(dc, display.data(),
                    static_cast<int>(displayCursor), &prefix);
            }
            advance = static_cast<int>(prefix.cx);
            horizontalOffset = TextInputHorizontalOffset(dc,
                display, displayCursor,
                std::max(1, textRight - textLeft));
            if (oldFont) SelectObject(dc, oldFont);
            ReleaseDC(nullptr, dc);
        }
        POINT caret{
            std::clamp(textLeft + advance - horizontalOffset,
                textLeft, std::max(textLeft, textRight - 1)),
            textBounds.top,
        };
        // A submenu draws the search field, but the root owns keyboard focus.
        MapWindowPoints(popup->hwnd, focusWindow, &caret, 1);
        HIMC context = ImmGetContext(focusWindow);
        if (!context)
            return;
        COMPOSITIONFORM composition{};
        composition.dwStyle = CFS_POINT;
        composition.ptCurrentPos = caret;
        ImmSetCompositionWindow(context, &composition);
        CANDIDATEFORM candidate{};
        candidate.dwIndex = 0;
        candidate.dwStyle = CFS_EXCLUDE;
        candidate.ptCurrentPos = caret;
        // Give the IME the input line's vertical extent so it can place
        // candidates next to the line, including near a screen edge.
        candidate.rcArea = {caret.x, caret.y, caret.x + 1,
            caret.y + textBounds.bottom - textBounds.top};
        ImmSetCandidateWindow(context, &candidate);
        ImmReleaseContext(focusWindow, context);
    }

    void ApplyPolledItems(std::vector<Item> items)
    {
        if (popups_.size() > 1)
        {
            Popup& child = *popups_[1];
            Item& previous = rootItems_[child.parentItem];
            const auto next = std::ranges::find_if(items, [&](const Item& item) {
                return item.command == previous.command && item.label == previous.label &&
                    item.enabled && !item.children.empty();
            });
            if (next == items.end())
                CloseFromDepth(1);
            else
            {
                // Keep the visible subtree's storage, selections and lazy
                // preparation. Only its root vector object changes address;
                // deeper popup vectors remain in the same retained storage.
                next->children = std::move(previous.children);
                child.parentItem = static_cast<int>(std::distance(items.begin(), next));
                child.items = &next->children;
            }
        }
        rootItems_ = std::move(items);
    }

    void RefreshPopup(Popup &popup, bool preservePosition = false,
        bool preserveChildren = false)
    {
        if (!preserveChildren)
            CloseFromDepth(popup.depth + 1);
        popup.hoveredItem = -1;
        popup.keyboardItem = -1;
        const int previousOffset = popup.scrollOffset;
        popup.scrollOffset = 0;
        CalculateLayout(popup, preservePosition);
        if (preservePosition)
        {
            // Async additions must not move existing actions under the cursor.
            // Grow downward from the visible origin; use the existing scrolling
            // viewport when the remaining work area cannot fit the new rows.
            const bool above = options_.rootPlacement == RootPlacement::AboveAnchorRect ||
                (options_.rootPlacement == RootPlacement::AboveCenteredAnchorRect &&
                    options_.anchorRect.top > popup.panelScreenOrigin.y);
            const auto bottom = above
                                    ? std::min(popup.workArea.bottom, options_.anchorRect.top)
                                    : popup.workArea.bottom;
            popup.panelHeight =
                std::min(popup.panelHeight, static_cast<int>(bottom - popup.panelScreenOrigin.y));
            SetScrollViewport(popup);
            popup.windowHeight = popup.panelHeight + shadowSize_ * 2;
            popup.scrollOffset =
                std::clamp(previousOffset, 0, MaxScroll(popup));
            SetScrollViewport(popup);
        }
        else if (popup.depth == 0 && options_.wrappedRootLabels)
        {
            PlacePopup(popup, options_.anchor, nullptr);
            popup.scrollOffset = std::clamp(previousOffset, 0, MaxScroll(popup));
            SetScrollViewport(popup);
        }
        if (popup.hwnd && IsWindow(popup.hwnd))
            Render(popup);
    }

    int FirstDetachedPopupDepth() const
    {
        if (popups_.empty() || !popups_.front() ||
            popups_.front()->items != &rootItems_)
            return 0;

        for (size_t i = 1; i < popups_.size(); ++i)
        {
            const Popup& parent = *popups_[i - 1];
            const Popup& child = *popups_[i];
            if (!parent.items || child.parentItem < 0 ||
                static_cast<size_t>(child.parentItem) >=
                    parent.items->size())
                return static_cast<int>(i);

            const Item& parentItem = (*parent.items)[child.parentItem];
            if (&parentItem.children != child.items)
                return static_cast<int>(i);
        }
        return -1;
    }

    void RefreshAfterCommand(Popup& commandPopup, UINT command, bool keyboard)
    {
        const int detachedDepth = FirstDetachedPopupDepth();
        if (detachedDepth > 0)
        {
            // A callback may rebuild rootItems_.  Any cascaded popup then
            // points into the destroyed old tree and must not be rendered.
            // Keep the root menu open, but rebuild it and discard all stale
            // child popups.
            CloseFromDepth(1);
            if (!popups_.empty())
                RefreshPopup(*popups_.front());
            return;
        }

        const auto& commandItems = *commandPopup.items;
        const auto action = std::ranges::find(commandItems, command, &Item::command);
        if (action == commandItems.end())
        {
            RefreshPopup(commandPopup);
            return;
        }
        int movedKeyboardItem = -1;
        if (keyboard && static_cast<int>(action - commandItems.begin()) != commandPopup.keyboardItem)
        {
            auto focus = action;
            if (!IsSelectable(*focus) && action->inlineAction && action->inlineGroup)
            {
                focus = std::ranges::find_if(commandItems, [&](const Item& item) {
                    return item.inlinePrimary && item.inlineGroup == action->inlineGroup;
                });
            }
            if (focus != commandItems.end() && IsSelectable(*focus))
                movedKeyboardItem = static_cast<int>(focus - commandItems.begin());
        }
        // Value changes retain every popup HWND, pointer/keyboard selection and
        // scroll position. Parent captions may contain the updated value too.
        for (auto& current : popups_)
        {
            auto& popup = *current;
            CalculateLayout(popup);
            popup.scrollOffset = std::clamp(popup.scrollOffset, 0, MaxScroll(popup));
            SetScrollViewport(popup);
            const auto validSelection = [&](int index) {
                return index >= 0 && static_cast<size_t>(index) < popup.items->size() && IsSelectable((*popup.items)[index]);
            };
            if (!validSelection(popup.hoveredItem)) popup.hoveredItem = -1;
            if (!validSelection(popup.keyboardItem)) popup.keyboardItem = -1;
            if (&popup == &commandPopup && movedKeyboardItem >= 0)
            {
                popup.keyboardItem = movedKeyboardItem;
                EnsureVisible(popup, movedKeyboardItem);
            }
            Render(popup);
        }
    }

    void EnsureVisible(Popup& popup, int index)
    {
        const RECT row = popup.itemRects[index];
        const int viewportTop = shadowSize_ + panelPadding_ + popup.scrollTopBand;
        const int viewportBottom = viewportTop + popup.viewportHeight;
        if (row.top - popup.scrollOffset < viewportTop)
            popup.scrollOffset = row.top - viewportTop;
        else if (row.bottom - popup.scrollOffset > viewportBottom)
            popup.scrollOffset = row.bottom - viewportBottom;
        popup.scrollOffset = std::clamp(
            popup.scrollOffset, 0, MaxScroll(popup));
        SetScrollViewport(popup);
        if ((*popup.items)[index].horizontalScrollAction)
        {
            const int viewportLeft = popup.horizontalScrollRect.left;
            const int viewportRight = popup.horizontalScrollRect.right;
            if (row.left - popup.horizontalScrollOffset < viewportLeft)
                popup.horizontalScrollOffset = row.left - viewportLeft;
            else if (row.right - popup.horizontalScrollOffset > viewportRight)
                popup.horizontalScrollOffset = row.right - viewportRight;
            popup.horizontalScrollOffset = std::clamp(
                popup.horizontalScrollOffset, 0,
                MaxHorizontalScroll(popup));
        }
    }

    void Scroll(Popup& popup, int direction)
    {
        ScrollTo(popup, popup.scrollOffset + direction * metrics_.rowHeight * 2,
            snowdesktop::touch_input::CanHover());
    }

    void ScrollTo(Popup& popup, int offset, bool restoreHover)
    {
        const int oldOffset = popup.scrollOffset;
        popup.scrollOffset = std::clamp(offset, 0, MaxScroll(popup));
        if (popup.scrollOffset != oldOffset)
        {
            SetScrollViewport(popup);
            CloseFromDepth(popup.depth + 1);
            popup.hoveredItem = popup.keyboardItem = -1;
            if (restoreHover) ReportHoverAfterScroll(popup);
            else ReportHoveredItem(popup, -1, false);
            Render(popup);
        }
    }

    int MaxScroll(const Popup& popup) const
    {
        return std::max(0, popup.contentHeight - std::max(1, popup.panelHeight - 2 * panelPadding_) + popup.scrollBand);
    }

    void ScrollHorizontal(Popup& popup, int direction)
    {
        ScrollHorizontalTo(popup, popup.horizontalScrollOffset + direction * metrics_.rowHeight * 2,
            snowdesktop::touch_input::CanHover());
    }

    void ScrollHorizontalTo(Popup& popup, int offset, bool restoreHover)
    {
        const int oldOffset = popup.horizontalScrollOffset;
        popup.horizontalScrollOffset = std::clamp(offset, 0, MaxHorizontalScroll(popup));
        if (popup.horizontalScrollOffset != oldOffset)
        {
            CloseFromDepth(popup.depth + 1);
            popup.hoveredItem = -1;
            popup.keyboardItem = -1;
            if (restoreHover) ReportHoverAfterScroll(popup);
            else ReportHoveredItem(popup, -1, false);
            Render(popup);
        }
    }

    void ReportHoverAfterScroll(Popup& popup)
    {
        if (!options_.onHover) return;
        if (hoverWaitingForMotion_)
        {
            ReportHoveredItem(popup, -1, false);
            return;
        }
        POINT point{};
        const bool overPopup =
            snowdesktop::private_pointer::CursorPosition(&point) &&
            snowdesktop::private_pointer::WindowAtPoint(point) == popup.hwnd;
        if (overPopup) ScreenToClient(popup.hwnd, &point);
        const int index = overPopup ? HitTest(popup, popup.ScenePoint(point)) : -1;
        if (index >= 0 && !(*popup.items)[index].separator)
            SetHoveredItem(popup, index, false);
        else
            ReportHoveredItem(popup, -1, false);
    }

    int MaxHorizontalScroll(const Popup& popup) const
    {
        const int viewportWidth = popup.horizontalScrollRect.right -
            popup.horizontalScrollRect.left;
        return std::max(0,
            popup.horizontalScrollContentWidth - viewportWidth);
    }

    int ActiveDepth() const
    {
        return std::clamp(activeDepth_, 0,
            std::max(0, static_cast<int>(popups_.size()) - 1));
    }

    struct OwnedPopupZOrderSnapshot
    {
        HWND root = nullptr;
        HWND zOrderOwner = nullptr;
        HWND rootOwner = nullptr;
        HWND foreground = nullptr;
        HWND rootPrevious = nullptr;
        HWND rootNext = nullptr;
        HWND ownerPrevious = nullptr;
        HWND ownerNext = nullptr;
        LONG_PTR rootExStyle = 0;
        LONG_PTR ownerExStyle = 0;
        bool rootAboveOwner = false;
        HWND floor = nullptr;
        bool floorTopmost = false;
        bool rootAboveFloor = false;

        bool operator==(const OwnedPopupZOrderSnapshot& other) const
        {
            return root == other.root &&
                zOrderOwner == other.zOrderOwner &&
                rootOwner == other.rootOwner &&
                foreground == other.foreground &&
                rootPrevious == other.rootPrevious &&
                rootNext == other.rootNext &&
                ownerPrevious == other.ownerPrevious &&
                ownerNext == other.ownerNext &&
                rootExStyle == other.rootExStyle &&
                ownerExStyle == other.ownerExStyle &&
                rootAboveOwner == other.rootAboveOwner &&
                floor == other.floor &&
                floorTopmost == other.floorTopmost &&
                rootAboveFloor == other.rootAboveFloor;
        }
    };

    HWND ResolveZOrderFloor() const
    {
        const HWND floor = options_.zOrderFloor ? options_.zOrderFloor() : nullptr;
        return floor && IsWindow(floor) && IsWindowVisible(floor) ? floor : nullptr;
    }

    OwnedPopupZOrderSnapshot CaptureOwnedPopupZOrder() const
    {
        OwnedPopupZOrderSnapshot snapshot;
        snapshot.foreground = snowdesktop::private_pointer::ForegroundWindow();
        if (popups_.empty() || !popups_.front() ||
            !popups_.front()->hwnd ||
            !IsWindow(popups_.front()->hwnd))
        {
            return snapshot;
        }

        snapshot.root = popups_.front()->hwnd;
        snapshot.zOrderOwner = options_.zOrderOwner;
        snapshot.rootOwner = GetWindow(snapshot.root, GW_OWNER);
        snapshot.rootPrevious =
            GetWindow(snapshot.root, GW_HWNDPREV);
        snapshot.rootNext = GetWindow(snapshot.root, GW_HWNDNEXT);
        snapshot.rootExStyle =
            GetWindowLongPtrW(snapshot.root, GWL_EXSTYLE);
        snapshot.floor = ResolveZOrderFloor();
        snapshot.floorTopmost = snapshot.floor &&
            (GetWindowLongPtrW(snapshot.floor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        snapshot.rootAboveFloor = IsWindowAbove(snapshot.root, snapshot.floor);
        if (snapshot.zOrderOwner &&
            IsWindow(snapshot.zOrderOwner))
        {
            snapshot.ownerPrevious = GetWindow(
                snapshot.zOrderOwner, GW_HWNDPREV);
            snapshot.ownerNext = GetWindow(
                snapshot.zOrderOwner, GW_HWNDNEXT);
            snapshot.ownerExStyle = GetWindowLongPtrW(
                snapshot.zOrderOwner, GWL_EXSTYLE);
            for (HWND current = snapshot.root; current;
                 current = GetWindow(current, GW_HWNDNEXT))
            {
                if (current == snapshot.zOrderOwner)
                {
                    snapshot.rootAboveOwner = true;
                    break;
                }
            }
        }
        return snapshot;
    }

    void TraceInput(const wchar_t* stage, HWND window, WPARAM detail = 0, LPARAM data = 0) const
    {
        if (!options_.eventPump.traceDiagnostic)
            return;
        std::wostringstream line;
        line << L"ModernMenuInput stage=" << stage
             << L" window=" << window << L" time=" << static_cast<DWORD>(GetMessageTime())
             << L" detail=0x" << std::hex << detail << L" data=0x" << static_cast<ULONG_PTR>(data);
        options_.eventPump.traceDiagnostic(line.str());
    }

    void TraceOwnedPopupZOrder(
        const wchar_t* stage, const MSG* message, bool force)
    {
        if (!options_.eventPump.traceDiagnostic)
            return;

        const OwnedPopupZOrderSnapshot snapshot =
            CaptureOwnedPopupZOrder();
        if (!force && hasTracedZOrderSnapshot_ &&
            snapshot == tracedZOrderSnapshot_)
        {
            return;
        }

        tracedZOrderSnapshot_ = snapshot;
        hasTracedZOrderSnapshot_ = true;
        std::wostringstream line;
        line << L"ModernMenuZOrder stage=" << stage;
        if (message)
        {
            line << L" message=0x" << std::hex
                 << message->message << std::dec
                 << L" messageHwnd=" << message->hwnd;
        }
        line << L" root=" << snapshot.root
             << L" focusOwner=" << options_.owner
             << L" focusOwnerRoot=" << (options_.owner ? GetAncestor(options_.owner, GA_ROOT) : nullptr)
             << L" active=" << GetActiveWindow() << L" focus=" << snowdesktop::private_pointer::FocusWindow()
             << L" zOrderOwner=" << snapshot.zOrderOwner
             << L" rootOwner=" << snapshot.rootOwner
             << L" foreground=" << snapshot.foreground
             << L" rootAboveOwner="
             << (snapshot.rootAboveOwner ? 1 : 0)
             << L" rootTopmost="
             << ((snapshot.rootExStyle & WS_EX_TOPMOST) ? 1 : 0)
             << L" ownerTopmost="
             << ((snapshot.ownerExStyle & WS_EX_TOPMOST) ? 1 : 0)
             << L" rootPrev=" << snapshot.rootPrevious
             << L" rootNext=" << snapshot.rootNext
             << L" ownerPrev=" << snapshot.ownerPrevious
             << L" ownerNext=" << snapshot.ownerNext;
        line << L" floor=" << snapshot.floor
             << L" floorTopmost=" << snapshot.floorTopmost
             << L" rootAboveFloor=" << snapshot.rootAboveFloor;
        options_.eventPump.traceDiagnostic(line.str());
    }

    void RestoreOwnedPopupZOrder()
    {
        if (done_ ||
            popups_.empty() ||
            !popups_.front()->hwnd ||
            !IsWindow(popups_.front()->hwnd) ||
            !IsWindowVisible(popups_.front()->hwnd) ||
            gActiveRootMenu.load() != popups_.front()->hwnd)
        {
            return;
        }

        const HWND floor = ResolveZOrderFloor();
        const HWND candidate = options_.zOrderCompanion
            ? options_.zOrderCompanion() : nullptr;
        const HWND companion = candidate && IsWindow(candidate) &&
                IsWindowVisible(candidate) ? candidate : nullptr;
        const bool keepTopmost = options_.topmost || floor;
        if (!keepTopmost && !companion)
            return;
        const HWND root = popups_.front()->hwnd;
        const bool belowFloor = floor && !IsWindowAbove(root, floor);
        if (!belowFloor) failedFloor_ = nullptr;
        // A refused restack can generate further positioning messages.
        // Throttle just that floor, leaving owner/submenu repairs independent.
        bool needsRestore = belowFloor && (failedFloor_ != floor || GetTickCount64() >= retryFloorAfter_);
        HWND precedingWindow = IsWindow(options_.zOrderOwner)
            ? options_.zOrderOwner : nullptr;
        for (const auto& popup : popups_)
        {
            if (!popup || !popup->hwnd || !IsWindowVisible(popup->hwnd))
                continue;
            needsRestore = needsRestore ||
                (precedingWindow && !IsWindowAbove(popup->hwnd, precedingWindow)) ||
                (keepTopmost &&
                    (GetWindowLongPtrW(popup->hwnd, GWL_EXSTYLE) &
                        WS_EX_TOPMOST) == 0);
            precedingWindow = popup->hwnd;
        }
        needsRestore = needsRestore || (companion &&
            (!IsWindowAbove(companion, precedingWindow) ||
                (keepTopmost &&
                    (GetWindowLongPtrW(companion, GWL_EXSTYLE) &
                        WS_EX_TOPMOST) == 0)));
        if (!needsRestore)
            return;

        TraceOwnedPopupZOrder(L"restore-needed", nullptr, true);
        const diagnostics::window_order::LayerChange layerTrace(L"menu-raise", root, floor);

        // Host paints, input, presentation and animations can all change
        // HWND order. Reconcile before presentation and the next queued
        // input, independently of whether animation work is scheduled.
        // Include cascades and never revive a superseded nested session.
        constexpr UINT flags =
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE |
            SWP_NOOWNERZORDER;
        bool allRepositionsSucceeded = true;
        for (const auto& popup : popups_)
        {
            if (popup && popup->hwnd && IsWindow(popup->hwnd) &&
                IsWindowVisible(popup->hwnd))
            {
                // A root already marked TOPMOST can still be below the
                // panel. Move it to the front of its existing band.
                const bool alreadyTopmost = belowFloor &&
                    (GetWindowLongPtrW(popup->hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
                if (!SetWindowPos(
                    popup->hwnd, keepTopmost && !alreadyTopmost ? HWND_TOPMOST : HWND_TOP,
                    0, 0, 0, 0, flags))
                {
                    allRepositionsSucceeded = false;
                }
            }
        }
        // Menu restacks must end with the preview; a one-time raise when it
        // opens is lost on the next host paint or submenu creation.
        if (companion && !SetWindowPos(companion,
                keepTopmost ? HWND_TOPMOST : HWND_TOP,
                0, 0, 0, 0, flags))
            allRepositionsSucceeded = false;
        if (floor && IsWindowVisible(floor) && gActiveRootMenu.load() == root && !IsWindowAbove(root, floor))
        {
            failedFloor_ = floor;
            retryFloorAfter_ = GetTickCount64() + 250;
            allRepositionsSucceeded = false;
        }
        TraceOwnedPopupZOrder(
            allRepositionsSucceeded
                ? L"restore-result" : L"restore-failed",
            nullptr, true);
    }

    Popup* ActivePopup()
    {
        if (popups_.empty())
            return nullptr;
        return popups_[ActiveDepth()].get();
    }

    void ReturnFromSubmenu(int depth)
    {
        RequirePointerMovementForHover();
        activeDepth_ = depth - 1;
        CloseFromDepth(depth);
    }

    void CloseFromDepth(int depth)
    {
        const bool removedPopup = static_cast<int>(popups_.size()) > depth;
        closing_ = true;
        while (static_cast<int>(popups_.size()) > depth)
        {
            Popup* popup = popups_.back().get();
            StopSubmenuEntranceFrames(*popup);
            popup->keyTipOverlay.Close();
            if (popup->hwnd && IsWindow(popup->hwnd))
                DestroyWindow(popup->hwnd);
            popups_.pop_back();
        }
        activeDepth_ = std::min(activeDepth_,
            std::max(0, static_cast<int>(popups_.size()) - 1));
        Popup* active = ActivePopup();
        if (!active || !FindFocusedTextInput(*active))
        {
            textInputCommand_ = 0;
            textInputCursor_ = 0;
            textInputSelectionAnchor_ = 0;
            textInputComposition_.clear();
            textInputCompositionCursor_ = 0;
        }
        closing_ = false;
        if (removedPopup && keyTipDepth_ >= depth)
            SetKeyTipScope(done_ ? nullptr : active);
        if (removedPopup && options_.onHover)
            options_.onHover({});
    }

    void EndRowPress()
    {
        const HWND captured = std::exchange(rowDragWindow_, nullptr);
        rowDragSource_ = 0;
        rowDragMoved_ = false;
        if (captured && snowdesktop::private_pointer::Capture() == captured)
            snowdesktop::private_pointer::ReleasePointerCapture();
    }

    void CompleteRowDrag(UINT target)
    {
        const UINT source = rowDragSource_;
        EndRowPress();
        pointerPressed_ = false;
        result_.command = options_.rowDropCommand(source, target);
        done_ = true;
    }

    void Cancel()
    {
        EndRowPress();
        done_ = true;
        result_ = {};
    }

    void DrawScrollIndicator(HDC dc, const Popup& popup, bool top)
    {
        scroll_hint::Draw(dc, ScrollHintRect(popup, top), top,
            popup.scrollOffset, MaxScroll(popup), popup.scrollHover == (top ? -1 : 1),
            options_.dpi, palette_.background, palette_.hoverBackground,
            palette_.separator, lightTheme_ ? RGB(38, 38, 38) : RGB(238, 238, 238));
    }

    void ApplyAlphaMask(Popup& popup, std::uint32_t* pixels,
        const RECT& panel)
    {
        const float radius = static_cast<float>(panelRadius_);
        const smooth_corners::Distance contour(static_cast<float>(panel.right-panel.left),
            static_cast<float>(panel.bottom-panel.top), radius);
        const float shadow = static_cast<float>(shadowSize_);
        constexpr float opaquePanelAlpha = 255.0f;
        // The acrylic backdrop already supplies its own tint.  Keeping the
        // custom surface comparatively translucent lets the blurred desktop
        // remain visible instead of stacking two nearly opaque colour layers.
        const float blurPanelAlpha = static_cast<float>(appearance_rules::BlurPanelAlpha(lightTheme_));
        constexpr float blurHoverAlpha = 124.0f;
        constexpr float blurContentAlpha = 246.0f;
        const float shadowAlpha =
            appearance_rules::IsWin10Style(effectiveAppearance_) ? 14.0f : 34.0f;
        const COLORREF borderColor = lightTheme_
            ? RGB(215, 215, 215) : RGB(73, 73, 73);
        const unsigned borderBlue = GetBValue(borderColor);
        const unsigned borderGreen = GetGValue(borderColor);
        const unsigned borderRed = GetRValue(borderColor);

        RECT horizontalTrack = popup.horizontalScrollRect;
        OffsetRect(&horizontalTrack, 0, -popup.scrollOffset);
        horizontalTrack.top = std::max(horizontalTrack.top,
            panel.top + panelPadding_ + popup.scrollTopBand);
        horizontalTrack.bottom = std::min(horizontalTrack.bottom,
            panel.bottom - panelPadding_ - popup.scrollBottomBand);
        const int maximumHorizontalScroll = MaxHorizontalScroll(popup);
        const bool fadeLeft = popup.horizontalScrollOffset > 0;
        const bool fadeRight = popup.horizontalScrollOffset < maximumHorizontalScroll;
        const float fadeWidth = static_cast<float>(std::max(1, std::min(
            Scale(24, metrics_.dpi),
            static_cast<int>(horizontalTrack.right - horizontalTrack.left) / 2)));

        for (int y = 0; y < popup.windowHeight; ++y)
        {
            for (int x = 0; x < popup.windowWidth; ++x)
            {
                const float distance = contour.At(x + .5f - static_cast<float>(panel.left),
                    y + .5f - static_cast<float>(panel.top));
                std::uint32_t& pixel = pixels[
                    static_cast<size_t>(y) * popup.windowWidth + x];
                const std::uint32_t rgb = pixel & 0x00FFFFFFu;
                const auto dibColor = [](COLORREF color) {
                    return static_cast<std::uint32_t>(GetBValue(color)) |
                        (static_cast<std::uint32_t>(GetGValue(color)) << 8) |
                        (static_cast<std::uint32_t>(GetRValue(color)) << 16);
                };
                float surfaceAlpha = opaquePanelAlpha;
                if (blurEnabled_)
                {
                    if (rgb == dibColor(palette_.background))
                        surfaceAlpha = blurPanelAlpha;
                    else if (rgb == dibColor(palette_.hoverBackground))
                        surfaceAlpha = blurHoverAlpha;
                    else
                        surfaceAlpha = blurContentAlpha;
                }

                // Analytic one-pixel coverage replaces the hard binary mask.
                // It keeps the layered window's rounded edge smooth at 100%
                // DPI while preserving a crisp, anti-aliased one-pixel border.
                const float panelCoverage = std::clamp(
                    0.5f - distance, 0.0f, 1.0f);
                const float borderCoverage = panelCoverage * std::clamp(
                    distance + 1.5f, 0.0f, 1.0f);
                const float outsideDistance = std::max(distance, 0.0f);
                float localShadowAlpha = 0.0f;
                if (outsideDistance < shadow)
                {
                    const float strength =
                        1.0f - outsideDistance / shadow;
                    localShadowAlpha = shadowAlpha * strength * strength *
                        (1.0f - panelCoverage);
                }

                float blue = static_cast<float>(pixel & 0xFFu);
                float green = static_cast<float>((pixel >> 8) & 0xFFu);
                float red = static_cast<float>((pixel >> 16) & 0xFFu);
                if (maximumHorizontalScroll > 0 &&
                    y >= horizontalTrack.top && y < horizontalTrack.bottom &&
                    x >= horizontalTrack.left && x < horizontalTrack.right)
                {
                    float opacity = 1.0f;
                    if (fadeLeft)
                        opacity = std::min(opacity,
                            (static_cast<float>(x - horizontalTrack.left) + 0.5f) / fadeWidth);
                    if (fadeRight)
                        opacity = std::min(opacity,
                            (static_cast<float>(horizontalTrack.right - x) - 0.5f) / fadeWidth);
                    opacity = std::clamp(opacity, 0.0f, 1.0f);
                    const float contentAlpha = surfaceAlpha * opacity;
                    const float backgroundAlpha = (blurEnabled_ ? blurPanelAlpha : opaquePanelAlpha) * (1.0f - opacity);
                    surfaceAlpha = contentAlpha + backgroundAlpha;
                    // Fade the row content into the same material as the rest
                    // of the panel; acrylic must not gain an opaque edge strip.
                    blue = (blue * contentAlpha + GetBValue(palette_.background) * backgroundAlpha) / surfaceAlpha;
                    green = (green * contentAlpha + GetGValue(palette_.background) * backgroundAlpha) / surfaceAlpha;
                    red = (red * contentAlpha + GetRValue(palette_.background) * backgroundAlpha) / surfaceAlpha;
                }
                blue += (static_cast<float>(borderBlue) - blue) *
                    borderCoverage;
                green += (static_cast<float>(borderGreen) - green) *
                    borderCoverage;
                red += (static_cast<float>(borderRed) - red) *
                    borderCoverage;

                const float localPanelAlpha =
                    surfaceAlpha * panelCoverage;
                const unsigned alpha = static_cast<unsigned>(std::clamp(
                    localPanelAlpha + localShadowAlpha *
                        (1.0f - localPanelAlpha / 255.0f),
                    0.0f, 255.0f));
                const unsigned premultipliedBlue = static_cast<unsigned>(
                    blue * localPanelAlpha / 255.0f);
                const unsigned premultipliedGreen = static_cast<unsigned>(
                    green * localPanelAlpha / 255.0f);
                const unsigned premultipliedRed = static_cast<unsigned>(
                    red * localPanelAlpha / 255.0f);
                pixel = premultipliedBlue |
                    (premultipliedGreen << 8) |
                    (premultipliedRed << 16) |
                    (alpha << 24);
            }
        }
    }

    void ApplyPopupMaterialRegion(const Popup& popup)
    {
        if (!blurEnabled_) return;
        // Keep the rounded material outline in the full scene's coordinates.
        const int diameter = panelRadius_ * 2;
        const LONG panelTop = shadowSize_ - popup.viewportSourceTop;
        const HRGN panelRegion = CreateRoundRectRgn(shadowSize_, panelTop,
            shadowSize_ + popup.panelWidth + 1, panelTop + popup.panelHeight + 1, diameter, diameter);
        if (!panelRegion) return;
        if (popup.viewportSourceTop > 0)
        {
            const HRGN bounds = CreateRectRgn(0, 0, popup.presentedSize.cx, popup.presentedSize.cy);
            if (bounds)
            {
                CombineRgn(panelRegion, panelRegion, bounds, RGN_AND);
                DeleteObject(bounds);
            }
        }
        if (!SetWindowRgn(popup.hwnd, panelRegion, IsWindowVisible(popup.hwnd)))
            DeleteObject(panelRegion);
    }

    void ApplyWindowAppearance(HWND window)
    {
        if (!window)
            return;

        static const HMODULE dwmModule = LoadLibraryW(L"dwmapi.dll");
        static const auto setDwmWindowAttribute =
            dwmModule
            ? reinterpret_cast<DwmSetWindowAttributeFn>(
                GetProcAddress(dwmModule, "DwmSetWindowAttribute"))
            : nullptr;
        static const auto extendDwmFrame =
            dwmModule
            ? reinterpret_cast<DwmExtendFrameIntoClientAreaFn>(
                GetProcAddress(dwmModule,
                    "DwmExtendFrameIntoClientArea"))
            : nullptr;
        const BOOL darkMode = lightTheme_ ? FALSE : TRUE;
        if (setDwmWindowAttribute)
            setDwmWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE,
                &darkMode, sizeof(darkMode));
        // Opaque menus already draw their rounded panel and shadow into the
        // composition surface. Letting DWM decorate the complete HWND would add
        // a second outline around the transparent shadow margin.
        const DWM_WINDOW_CORNER_PREFERENCE corner = blurEnabled_
            ? DWMWCP_ROUND : DWMWCP_DONOTROUND;
        if (setDwmWindowAttribute)
            setDwmWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE,
                &corner, sizeof(corner));
        if (!blurEnabled_)
        {
            if (setDwmWindowAttribute)
            {
                const DWMNCRENDERINGPOLICY ncRendering =
                    DWMNCRP_DISABLED;
                setDwmWindowAttribute(window, DWMWA_NCRENDERING_POLICY,
                    &ncRendering, sizeof(ncRendering));
                const COLORREF borderColor = DWMWA_COLOR_NONE;
                setDwmWindowAttribute(window, DWMWA_BORDER_COLOR,
                    &borderColor, sizeof(borderColor));
            }
            return;
        }

        const DWM_SYSTEMBACKDROP_TYPE backdrop = DWMSBT_TRANSIENTWINDOW;
        if (setDwmWindowAttribute)
            setDwmWindowAttribute(window, DWMWA_SYSTEMBACKDROP_TYPE,
                &backdrop, sizeof(backdrop));
        const MARGINS glassMargins{ -1, -1, -1, -1 };
        if (extendDwmFrame)
            extendDwmFrame(window, &glassMargins);

        static const auto setWindowCompositionAttribute =
            reinterpret_cast<SetWindowCompositionAttributeFn>(
                GetProcAddress(GetModuleHandleW(L"user32.dll"),
                    "SetWindowCompositionAttribute"));
        if (!setWindowCompositionAttribute)
            return;

        const COLORREF tint = palette_.background;
        const DWORD tintAlpha = appearance_rules::BlurTintAlpha(lightTheme_);
        AccentPolicy accent;
        accent.state = AccentState::AcrylicBlurBehind;
        accent.flags = 2;
        accent.gradientColor = (tintAlpha << 24) |
            (static_cast<DWORD>(GetBValue(tint)) << 16) |
            (static_cast<DWORD>(GetGValue(tint)) << 8) |
            static_cast<DWORD>(GetRValue(tint));
        WindowCompositionAttributeData data;
        data.data = &accent;
        data.size = sizeof(accent);
        if (!setWindowCompositionAttribute(window, &data))
        {
            accent.state = AccentState::BlurBehind;
            accent.gradientColor = 0;
            setWindowCompositionAttribute(window, &data);
        }
    }

    std::vector<Item> rootItems_;
    const std::uint64_t controlSession_ = ++gControlSession;
    Options options_;
    Appearance effectiveAppearance_ = Appearance::FollowSystem;
    bool lightTheme_ = true;
    bool blurEnabled_ = false;
    menu_icon::Palette palette_;
    menu_icon::Metrics metrics_;
    int shadowSize_ = 0;
    int panelPadding_ = 0;
    int panelRadius_ = 0;
    HFONT textFont_ = nullptr;
    HFONT fluentIconFont_ = nullptr;
    HFONT submenuArrowFont_ = nullptr;
    HFONT fontAwesomeIconFont_ = nullptr;
    HFONT quickTextFont_ = nullptr;
    HFONT quickFluentIconFont_ = nullptr;
    HFONT quickFontAwesomeIconFont_ = nullptr;
    std::vector<std::unique_ptr<Popup>> popups_;
    std::optional<POINT> hoverOrigin_;
    bool hoverWaitingForMotion_ = false;
    DWORD openedAt_ = 0;
    HWND failedFloor_ = nullptr;
    ULONGLONG retryFloorAfter_ = 0;
    int activeDepth_ = 0;
    int keyTipDepth_ = -1;
    std::unordered_map<UINT, std::wstring> keyTips_;
    std::unordered_map<std::wstring, std::wstring> submenuKeyTips_;
    std::wstring keyTipPrefix_;
    UINT textInputCommand_ = 0;
    size_t textInputCursor_ = 0;
    text_input::History textInputHistory_;
    wchar_t textHighSurrogate_ = 0;
    size_t textInputSelectionAnchor_ = 0;
    std::wstring textInputComposition_;
    std::wstring textDuplicateImeResult_;
    bool textInputComposing_=false;
    size_t textInputCompositionCursor_ = 0;
    bool textCaretVisible_ = true;
    bool done_ = false;
    HHOOK outsideClickHook_ = nullptr;
    RECT outsideClickCompanionBounds_{};
    MenuController* previousOutsideClickController_ = nullptr;
    inline static thread_local MenuController* outsideClickController_ = nullptr;
    HWND rowDragWindow_ = nullptr;
    POINT rowPressPoint_{};
    UINT rowDragSource_ = 0;
    bool rowDragMoved_ = false;
    bool pointerPressed_ = false;
    int secondaryPressedItem_ = -1;
    bool closing_ = false;
    bool superseded_ = false;
    bool externalActivation_ = false;
    bool cancelledByEscape_ = false;
    bool completedCommandUsedTouch_ = false;
    bool hasTracedZOrderSnapshot_ = false;
    OwnedPopupZOrderSnapshot tracedZOrderSnapshot_{};
    Result result_{};
};

} // namespace

Result Show(const std::vector<Item>& items, const Options& options)
{
    MenuController controller(items, options);
    struct ControlScope
    {
        MenuController* previous;
        ~ControlScope() { gControlController = previous; }
    } scope{std::exchange(gControlController, &controller)};
    auto result = controller.Run();
    gCompletedTouchCommand = controller.CompletedCommandUsedTouch() ? result.command : 0;
    return result;
}

bool ConsumeTouchCommand(unsigned command) noexcept
{
    const UINT selected = std::exchange(gCompletedTouchCommand, 0);
    return selected != 0 && selected == command;
}

bool IsNativeMenuInputWindow(HWND window) noexcept
{
    if (!window || !gActiveRootMenu.load() || !IsWindowVisible(window))
        return false;
    DWORD process = 0;
    if (!GetWindowThreadProcessId(window, &process) || process != GetCurrentProcessId())
        return false;
    wchar_t name[std::size(kMenuWindowClass)]{};
    return GetClassNameW(window, name, static_cast<int>(std::size(name))) &&
        std::wcscmp(name, kMenuWindowClass) == 0;
}
std::vector<ControlSnapshot> ActiveControls()
{
    return gControlController ? gControlController->Controls() : std::vector<ControlSnapshot>{};
}
HWND ActiveCompanionWindow()
{
    return gControlController ? gControlController->CompanionWindow() : nullptr;
}
bool SetControlText(std::string_view id, std::wstring_view value)
{
    return gControlController && gControlController->SetControlValue(id, value);
}

bool IsActive()
{
    const HWND root = gActiveRootMenu.load();
    return root && IsWindow(root);
}

bool RetainsObservedTouchPress(POINT point, DWORD pressTime, bool directPress)
{
    return (gControlController && gControlController->RetainsObservedTouchPress(point, pressTime)) ||
        MatchesMenuTouchTap(point, pressTime, directPress);
}

bool ActiveMenuOpenedAfterObservedPress(DWORD pressTime)
{
    // The host calls this from the pointer observer. The runtime exposes the
    // sampled position for that event instead of the live mouse cursor.
    namespace support = snowdesktop::window_support;
    auto& observer = support::WindowSupport();
    const auto presses = observer.PointerPresses();
    if (!(presses & support::PointerTouchPress)) return false;
    POINT point{};
    const bool direct = (presses &
        (support::PointerSimulatedTouchPress | support::PointerHardwareTouchPress)) != 0;
    return observer.PointerPosition(point) && RetainsObservedTouchPress(point, pressTime, direct);
}

bool IsMouseReplayFromMenuTouch(HWND window, POINT clientPoint)
{
    return gMenuTouchTap && !snowdesktop::private_pointer::Active() &&
        snowdesktop::touch_input::IsPromotedTouch() && ClientToScreen(window, &clientPoint) &&
        MatchesMenuTouchTap(clientPoint, static_cast<DWORD>(GetMessageTime()), false);
}

void ResetMenuTouchTap()
{
    gMenuTouchTap.reset();
}

bool ConsumeOutsideMiddlePress(DWORD messageTime, POINT screenPoint)
{
    const auto press = std::exchange(gOutsideMiddlePress, std::nullopt);
    return press && press->time == messageTime &&
        press->point.x == screenPoint.x && press->point.y == screenPoint.y;
}

HWND ActiveRootWindow()
{
    const HWND root = gActiveRootMenu.load();
    return root && IsWindow(root) ? root : nullptr;
}

void DismissActive()
{
    const HWND root = gActiveRootMenu.load();
    if (root && IsWindow(root))
    {
        // Popup transitions can begin reentrantly from the Dock's control
        // timer while this menu owns a nested message loop. Hide immediately
        // so the replacement popup never appears underneath a stale menu;
        // the posted cancellation then unwinds Show() safely.
        ShowWindow(root, SW_HIDE);
        PostMessageW(root, kCancelMessage, 0, 0);
    }
}

} // namespace snowdesktop::modern_menu
