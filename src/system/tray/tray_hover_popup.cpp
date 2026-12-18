#include "tray_hover_popup.h"
#include "taskbar_hook/tray_hover_placement.h"
#include "taskbar_hook/tray_menu_first_show.h"
#include <algorithm>
#include <dwmapi.h>
#include <iterator>
#include <string_view>
#include <unordered_map>

namespace snowdesktop::tray
{
namespace
{
thread_local std::unordered_map<HWINEVENTHOOK, HoverPopup*> observers;

void StopObserving(HWINEVENTHOOK hook)
{
    if (!hook) return;
    observers.erase(hook);
    UnhookWinEvent(hook);
}

bool IsQqCard(HWND window, HWND target)
{
    return (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_LAYERED) && !GetWindow(window, GW_OWNER) &&
        GetWindowThreadProcessId(window, nullptr) == GetWindowThreadProcessId(target, nullptr) &&
        first_show::HasClass(window, L"Chrome_WidgetWin_1");
}
}

UINT HoverPopupChangedMessage()
{
    static const UINT message = RegisterWindowMessageW(L"SnowDesktop.Tray.HoverPopupChanged");
    return message;
}

HoverPopup::~HoverPopup()
{
    Reset();
}

void HoverPopup::Watch(HWND receiver, HWND target, DWORD process, RECT iconBounds, RECT row,
    bool preferAbove, Placement placement, bool wpsHover)
{
    StopWatching();
    DWORD actualProcess = 0;
    if (!receiver || !process || !GetWindowThreadProcessId(target, &actualProcess) ||
        actualProcess != process || process == GetCurrentProcessId()) return;

    receiver_ = receiver;
    target_ = target;
    process_ = process;
    started_ = GetTickCount();
    const int dpi = static_cast<int>(GetDpiForWindow(receiver));
    const LONG distance = MulDiv(96, dpi, USER_DEFAULT_SCREEN_DPI);
    icon_ = vicinity_ = iconBounds;
    InflateRect(&vicinity_, distance, distance);
    row_ = row;
    preferAbove_ = preferAbove;
    placement_ = placement;
    wpsHover_ = wpsHover;
    gap_ = MulDiv(6, dpi, USER_DEFAULT_SCREEN_DPI);
    MONITORINFO monitor{sizeof(monitor)};
    workArea_ = GetMonitorInfoW(MonitorFromRect(&iconBounds, MONITOR_DEFAULTTONEAREST), &monitor)
        ? monitor.rcWork : RECT{};
    hook_ = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_LOCATIONCHANGE, nullptr, OnEvent,
        process, 0, WINEVENT_OUTOFCONTEXT);
    if (hook_) observers.emplace(hook_, this);
}

void HoverPopup::EndHover()
{
    if (hook_)
    {
        RetainedObservation ended;
        for (std::size_t index = 0; index < shown_.size(); ++index)
        {
            const auto& popup = shown_[index];
            if (!IsObservedPreview(popup)) continue;
            DWORD pid = 0;
            const DWORD thread = GetWindowThreadProcessId(popup.window, &pid);
            if (thread && pid == process_)
            {
                ended.previews[index] = {popup.window, thread};
                ended.hook = hook_;
            }
        }
        if (ended.hook)
        {
            // The pointer can cross the tray row before reaching a live preview.
            // Keep watching the windows seen during that hover until they hide.
            ClearRetainedPreviews();
            ended.process = process_;
            retained_ = ended;
            hook_ = nullptr;
        }
    }
    StopWatching();
}

void HoverPopup::Reset()
{
    StopWatching();
    ClearRetainedPreviews();
}

void HoverPopup::StopWatching()
{
    StopObserving(hook_);
    hook_ = nullptr;
    shown_ = {};
}

void HoverPopup::ClearRetainedPreviews()
{
    StopObserving(retained_.hook);
    retained_ = {};
}

bool HoverPopup::IsCandidate(HWND window) const
{
    return IsRepositionablePopup(window) || IsActivatingPreviewWindow(window);
}

bool HoverPopup::IsRepositionablePopup(HWND window) const
{
    DWORD process = 0;
    if (!window || window == target_ || !IsWindowVisible(window) ||
        !GetWindowThreadProcessId(window, &process) || process != process_) return false;
    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    const auto extended = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if ((style & (WS_CHILD | WS_SYSMENU | WS_THICKFRAME)) ||
        (extended & (WS_EX_APPWINDOW | WS_EX_TRANSPARENT)))
        return false;
    // QQ's card uses a frameless Chromium widget with caption style bits.
    const auto overlay = WS_EX_TOPMOST | WS_EX_LAYERED;
    return ((style & WS_POPUP) && (style & WS_CAPTION) != WS_CAPTION) ||
        (extended & overlay) == overlay ||
        (placement_ == Placement::AnchorQq && IsQqCard(window, target_));
}

bool HoverPopup::IntersectsAnchor(HWND window) const
{
    RECT bounds{}, intersection{};
    if (!GetWindowRect(window, &bounds)) return false;
    return IntersectRect(&intersection, &bounds, &vicinity_) ||
        (placement_ == Placement::AnchorQq && hover_placement::NearQqIcon(bounds, icon_, workArea_) &&
            IsQqCard(window, target_));
}

bool HoverPopup::IsNearAnchor(HWND window) const
{
    return IsCandidate(window) && IntersectsAnchor(window);
}

bool HoverPopup::IsObservedPreview(const Popup& popup) const
{
    return IsCandidate(popup.window) && (popup.positionedHeight || IntersectsAnchor(popup.window));
}

bool HoverPopup::Visible() const
{
    return std::any_of(shown_.begin(), shown_.end(), [this](const Popup& popup) {
        return IsObservedPreview(popup);
    });
}

bool HoverPopup::Covers(HWND window) const
{
    // A mouse-leave message can arrive before the out-of-context show event.
    if (!window) return false;
    const HWND root = GetAncestor(window, GA_ROOT);
    if (!root) return false;
    if (retained_.hook)
    {
        const auto preview = std::find_if(retained_.previews.begin(), retained_.previews.end(),
            [root](const PreviewIdentity& entry) { return root == entry.window; });
        if (preview != retained_.previews.end() && IsWindowVisible(root))
        {
            DWORD pid = 0;
            if (GetWindowThreadProcessId(root, &pid) == preview->thread &&
                pid == retained_.process) return true;
        }
    }
    if (!hook_) return false;
    if (IsNearAnchor(root)) return true;
    return std::any_of(shown_.begin(), shown_.end(), [&](const Popup& popup) {
        return popup.window == root && popup.positionedHeight && IsCandidate(root);
    });
}

bool HoverPopup::IsActivatingPreviewWindow(HWND window) const
{
    if (!hook_ || !window || window == target_ || !IsWindowVisible(window) || IsIconic(window)) return false;
    DWORD process = 0, targetProcess = 0;
    const auto thread = GetWindowThreadProcessId(window, &process);
    if (!thread || process != process_ || GetWindowThreadProcessId(target_, &targetProcess) != thread ||
        targetProcess != process_) return false;

    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    const auto extended = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if ((style & (WS_CHILD | WS_THICKFRAME)) || (style & WS_CAPTION) == WS_CAPTION ||
        !(extended & WS_EX_TOOLWINDOW) || (extended & (WS_EX_APPWINDOW | WS_EX_TRANSPARENT))) return false;

    wchar_t previewClass[96]{};
    GetClassNameW(window, previewClass, static_cast<int>(std::size(previewClass)));
    const std::wstring_view preview(previewClass);
    // The WPS card can use an overlapped window style. Match the same
    // ownerless Qt tool window as first-show placement on its tray thread.
    if (wpsHover_)
        return preview == L"Qt5QWindowToolSaveBits" &&
            !(style & WS_SYSMENU) && !GetWindow(window, GW_OWNER);

    // The Weixin tray receiver and its activating preview use the same
    // versioned Qt class prefix. The right-click menu uses PopupSaveBits.
    wchar_t receiverClass[96]{};
    GetClassNameW(target_, receiverClass, static_cast<int>(std::size(receiverClass)));
    constexpr std::wstring_view traySuffix = L"WxTrayIconMessageWindowClass";
    std::wstring_view prefix(receiverClass);
    if (!prefix.starts_with(L"Qt5") || !prefix.ends_with(traySuffix)) return false;
    prefix.remove_suffix(traySuffix.size());
    return preview.starts_with(prefix) && preview.substr(prefix.size()) == L"QWindowToolSaveBits";
}

void HoverPopup::AvoidRow(Popup& popup, const RECT& bounds) const
{
    if (placement_ == Placement::ObserveOnly) return;
    const LONG height = bounds.bottom - bounds.top;
    if (placement_ == Placement::AnchorQq)
    {
        if (!hover_placement::NearQqIcon(bounds, icon_, workArea_) || !IsQqCard(popup.window, target_)) return;
        // A taller list can already be aligned before shrinking back to a
        // previously corrected height. Allow one request per size transition.
        if (popup.positionedHeight == height) return;
        popup.positionedHeight = 0;
    }
    else
    {
        RECT overlap{};
        if (!popup.observedShow || popup.positionedHeight || !IntersectRect(&overlap, &bounds, &row_)) return;
    }
    const auto offset = hover_placement::RowOffset(bounds, row_, workArea_, gap_, preferAbove_);
    if ((!offset.x && !offset.y) || !IsRepositionablePopup(popup.window)) return;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(popup.window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return;
    popup.positionedHeight = height;
    SetWindowPos(popup.window, nullptr, bounds.left + offset.x, bounds.top + offset.y, 0, 0,
        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS);
}

void CALLBACK HoverPopup::OnEvent(HWINEVENTHOOK hook, DWORD event, HWND window,
    LONG object, LONG child, DWORD, DWORD time)
{
    if (!window || object != OBJID_WINDOW || child != CHILDID_SELF) return;
    const bool removed = event == EVENT_OBJECT_HIDE || event == EVENT_OBJECT_DESTROY;
    if (event != EVENT_OBJECT_SHOW && !removed && event != EVENT_OBJECT_LOCATIONCHANGE) return;
    const auto observer = observers.find(hook);
    if (observer == observers.end()) return;
    auto& self = *observer->second;
    if (hook == self.retained_.hook)
    {
        if (!removed) return;
        auto& previews = self.retained_.previews;
        const auto preview = std::find_if(previews.begin(), previews.end(),
            [window](const PreviewIdentity& entry) { return window == entry.window; });
        if (preview != previews.end())
        {
            *preview = {};
            if (std::none_of(previews.begin(), previews.end(),
                [](const PreviewIdentity& entry) { return entry.window != nullptr; }))
                self.ClearRetainedPreviews();
            if (const UINT changed = HoverPopupChangedMessage())
                PostMessageW(self.receiver_, changed, 0, 0);
        }
        return;
    }
    if (window == self.target_ || static_cast<LONG>(time - self.started_) < 0) return;

    auto slot = std::find_if(self.shown_.begin(), self.shown_.end(),
        [window](const Popup& popup) { return popup.window == window; });
    if (removed)
    {
        if (slot == self.shown_.end()) return;
        *slot = {};
    }
    else
    {
        if (event == EVENT_OBJECT_SHOW && !self.IsCandidate(window)) return;
        if (slot == self.shown_.end())
        {
            // Some visible staging windows move onto the screen without a new
            // show. Accept a move only on the notifying icon's thread and nearby.
            if (event == EVENT_OBJECT_LOCATIONCHANGE &&
                (GetWindowThreadProcessId(window, nullptr) != GetWindowThreadProcessId(self.target_, nullptr) ||
                    !self.IsNearAnchor(window))) return;
            slot = std::find_if(self.shown_.begin(), self.shown_.end(),
                [&](const Popup& popup) { return !self.IsCandidate(popup.window); });
            if (slot == self.shown_.end()) return;
            *slot = {window};
        }
        if (event == EVENT_OBJECT_SHOW) slot->observedShow = true;
    }

    const UINT changed = HoverPopupChangedMessage();
    if (changed) PostMessageW(self.receiver_, changed, 0, 0);
    RECT bounds{};
    if (!removed && (slot->observedShow || self.placement_ == Placement::AnchorQq) &&
        GetWindowRect(window, &bounds)) self.AvoidRow(*slot, bounds);
}
}
