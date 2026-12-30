#pragma once
#include "system/status_bar/status_bar.h"
#include "ui/render/ui_animation_scheduler.h"
#include <dcomp.h>
#include <optional>
#include <string>
#include <vector>

namespace snowdesktop
{
struct SystemCalendarActions;
struct SystemPanelInputMethodActions;
enum class SystemPanelShortcut;
enum class CalendarMenuKind { Local, Series, Subscription, ManagedSubscription, Convertible, ConvertibleSeries, BindableCloud };
class SystemPanel
{
public:
    using SettingsChanged=std::function<void(const StatusBarSettings&)>;
    using Background=std::function<void(ID2D1DeviceContext*,RECT,const PersonalizationSettings&,float)>;
    SystemPanel(SettingsChanged,SystemCalendarActions,std::function<bool(std::string_view,POINT)>,
        UiAnimationScheduler*,IDCompositionDesktopDevice*,IDWriteFactory*,Background);
    ~SystemPanel();
    void Show(StatusBarAction,HWND,RECT,const PersonalizationSettings&,const StatusBarSettings&,StatusBarMonitorLayout,
        std::shared_ptr<tray::Service>,std::shared_ptr<widget_runtime::WidgetSystemDataProvider>, bool clockAtRight=false,
        std::function<void()> keyboardFocusReturn = {}, HWND trayDragCapture = nullptr);
    void ShowInputMethod(SystemPanelInputMethodActions,HWND,RECT,const PersonalizationSettings&,
        const StatusBarSettings&,StatusBarMonitorLayout,std::shared_ptr<widget_runtime::WidgetSystemDataProvider>,
        std::function<void()> keyboardFocusReturn = {});
    // Standalone system-menu confirmation: cancel/success dismisses this panel.
    void ShowPowerConfirmation(std::string task,HWND,RECT,const PersonalizationSettings&,const StatusBarSettings&,StatusBarMonitorLayout,
        std::shared_ptr<widget_runtime::WidgetSystemDataProvider>);
    void Hide();
    void HideTray();
    void HideForDrag(bool keepTray);
    void HideForMonitor(HMONITOR, bool animate = false);
    void CloseThen(std::function<void()>, HWND destinationOwner = nullptr);
    bool IsOpen() const;
    bool IsInputMethodOpen() const;
    struct InputMethodRow
    {
        std::string key;
        std::wstring name, language;
        RECT screen;
        bool selected, enabled;
    };
    HWND InputMethodWindow() const;
    HWND TrayWindow() const;
    HWND TrayIconAt(POINT screen) const;
    std::vector<RECT> TrayIconBounds() const;
    HWND InputMethodRowAt(POINT screen) const;
    std::vector<InputMethodRow> InputMethodRows() const;
    struct CalendarRow
    {
        std::string key;
        std::wstring name;
        RECT screen;
        bool selected, enabled, clickable, context;
    };
    HWND CalendarWindow() const;
    HWND CalendarRowAt(POINT screen) const;
    std::vector<CalendarRow> CalendarRows() const;
    bool CanDismissCalendar() const;
    struct InputMethodPresentation
    {
        std::string firstKey, selectedKey, hoveredKey;
        std::wstring firstName, selectedName;
        unsigned selectionChanges = 0;
        bool opening = false;
    };
    std::optional<InputMethodPresentation> InputMethodScene() const;
    bool IsOpenForMonitor(HMONITOR monitor) const;
    // Includes visible cards and the active prompt/retained tray menu.
    bool ContainsPoint(POINT screen) const;
    struct TrayMenuAnchor { HWND panel; RECT row; };
    std::optional<TrayMenuAnchor> TrayRowAtPoint(POINT screen) const;
    bool RetainsExternalTouch(HWND target, POINT screen) const;
    void UpdateSettings(const StatusBarSettings&);
    void RequestCalendarRefresh();
    void SetAppearance(const PersonalizationSettings&);
    bool PreTranslateMessage(MSG*);
    bool DropTrayIcon(std::string_view,POINT);
    bool PreviewTrayDrop(std::string_view,POINT);
    void SetTrayDragFeedback(TrayDragFeedback);
    void SetTrayPanelMenuHandler(std::function<UINT(POINT, HWND, bool, bool)>);
    void SetTrayStateChanged(std::function<void(HMONITOR,bool)>);
    void SetGpuSelectionChanged(std::function<void(std::string)>);
    void SetNativeControlsHandler(std::function<void(HWND,RECT)>);
    void SetShortcutHandler(std::function<void(SystemPanelShortcut,HWND)>);
    void SetCalendarMenuHandler(std::function<UINT(POINT,HWND,CalendarMenuKind)>);
    void SetCalendarChoiceMenuHandler(std::function<UINT(POINT,HWND,const std::vector<std::wstring>&,std::size_t)>);
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
}
