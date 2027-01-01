#pragma once

#include "menu_quick_icon.h"
#include "menu_builtin_icon.h"
#include "settings/animation_preferences.h"

#include <windows.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace snowdesktop { class UiAnimationScheduler; }

namespace snowdesktop::modern_menu
{

// Shared by real submenus and companion previews so their dwell, grace
// period and edge overlap feel identical.
inline constexpr UINT kSubmenuOpenDelayMs = 480;
inline constexpr UINT kSubmenuCloseDelayMs = 420;
inline constexpr int kSubmenuOverlapDip = 3;
inline constexpr int kSubmenuPanelPaddingDip = 5;

enum class RootPlacement
{
    Default,
    AboveAnchorRect,
    BelowAnchorRect,
    LeftOfAnchorRect,
    RightOfAnchorRect,
    AboveCenteredAnchorRect,
};

/** 右键菜单的独立外观，不跟随组件主题。 */
enum class Appearance
{
    /** 旧版兼容跟随值，迁移为 Win11 不透明并跟随系统深浅。 */
    OpaqueFollowSystem = 0,
    SystemLightBlur = 1,
    SystemDarkBlur = 2,
    OpaqueLight = 3,
    OpaqueDark = 4,
    Win10Light = 5,
    Win10Dark = 6,
    FollowSystem = 7,
    Win10FollowSystem = 8,
};

inline constexpr int kMaximumAppearance = static_cast<int>(Appearance::Win10FollowSystem);

enum class IconFont
{
    FluentRegular,
    FontAwesomeSolid,
};

enum class InlineContent
{
    Default,
    Heading,  // Read-only label in the regular menu style.
    IconOnly, // Keep the label for hover text and the control snapshot.
    Spacer,   // Reserve an icon slot without drawing or exposing a control.
};

struct Item
{
    UINT command = 0;
    std::wstring label;
    std::wstring glyph;
    bool enabled = true;
    bool checked = false;
    bool separator = false;
    std::vector<Item> children;
    IconFont iconFont = IconFont::FluentRegular;
    /** 根菜单中以 Windows 11 风格的顶部快捷按钮显示。 */
    bool quickAction = false;
    MenuQuickIcon quickIcon = MenuQuickIcon::FontGlyph;
    /** 与相邻的同类菜单项共用一行，用于分页等紧凑操作组。 */
    bool inlineAction = false;
    /** 非零值将连续的行内操作拆分为独立行组。 */
    UINT inlineGroup = 0;
    /** 行内操作使用适合短文本的固定宽度，其余空间留给主操作。 */
    bool compactInlineAction = false;
    /** 行内操作按内容宽度排列，并在固定宽度标签栏内横向滚动。 */
    bool horizontalScrollAction = false;
    /** 将该行绘制为菜单内搜索框；label 用作空值提示。 */
    bool textInput = false;
    /** 搜索框当前文本。 */
    std::wstring inputText;
    /** Non-owning image kept alive by the caller for the synchronous menu. */
    HBITMAP image = nullptr;
    /** Native menu access key, separate from literal display text. */
    wchar_t accessKey = 0;
    /** 为行内按钮组按文字和图标预留宽度，避免短操作的翻译被截断。 */
    bool measureInlineAction = false;
    menu_icon::BuiltinIcon builtinIcon = menu_icon::BuiltinIcon::None;
    /** 紧凑行内按钮按内容与绘制留白收窄，其余空间留给主操作。 */
    bool fitInlineActionToContent = false;
    // Internal transient loading subtree, replaced only by prefetched results.
    bool childrenPending = false;
    /** The main command in an inline row keeps the regular label and checkmark layout. */
    bool inlinePrimary = false;
    InlineContent inlineContent = InlineContent::Default;
    // Navigation inside this popup, even if the command rebuilds its rows.
    bool keepOpenOnActivate = false;
    friend bool operator==(const Item&, const Item&) = default;
};

struct HoverInfo
{
    UINT command = 0;
    RECT itemScreenRect{};
    RECT popupScreenRect{};
    HWND popupWindow = nullptr;
    int depth = 0;
    bool keyboard = false;
    std::wstring clippedTitle;
    /// Screen-space distance to the settled menu position during a slide.
    LONG remainingSlideY = 0;
};

/**
 * Allows the synchronous menu loop to keep the application's animation
 * scheduler and presentation queue moving while the menu owns the UI thread.
 */
struct EventPump
{
    HANDLE scheduledWorkHandle = nullptr;
    UiAnimationScheduler* animationScheduler = nullptr;
    std::function<void()> dispatchScheduledWork;
    std::function<void()> flushPresentation;
    /** Receives sparse Z-order diagnostics when the observed state changes. */
    std::function<void(const std::wstring&)> traceDiagnostic;
};

// Update values without replacing child vectors referenced by open popup windows.
template<class Visitor> void VisitItems(std::vector<Item>& items, const Visitor& visit)
{
    for (auto& item : items)
    {
        visit(item);
        VisitItems(item.children, visit);
    }
}

inline void UpdateItemStates(std::vector<Item>& items, const std::vector<Item>& values)
{
    if (items.size() != values.size()) return;
    for (size_t i = 0; i < items.size(); ++i)
    {
        items[i].label = values[i].label;
        items[i].enabled = values[i].enabled;
        items[i].checked = values[i].checked;
        items[i].accessKey = values[i].accessKey;
        UpdateItemStates(items[i].children, values[i].children);
    }
}

struct Options
{
    struct WrappedLabels
    {
        int maximumWidthDip = 360;
        int maximumLines = 3;
    };

    /** 激活和菜单关闭后恢复焦点的窗口。 */
    HWND owner = nullptr;
    /**
     * 根菜单用于维持 Z 序的 owner；为空时回退到 owner。
     * 该字段允许菜单归还焦点给输入宿主，同时作为浮动窗口的 owned
     * popup 稳定保持在其上方。
     */
    HWND zOrderOwner = nullptr;
    /** Host-internal ordering floor, sampled throughout the menu session.
     * Keeps menus above independent surfaces without giving them ownership. */
    std::function<HWND()> zOrderFloor;
    /** Host-internal companion (for example a component preview), kept above
     * every visible cascade without changing focus or native ownership. */
    std::function<HWND()> zOrderCompanion;
    /** Host-internal companion dismissal. Return true to consume Escape. */
    std::function<bool()> dismissCompanionOnEscape;
    POINT anchor{};
    UINT dpi = USER_DEFAULT_SCREEN_DPI;
    bool lightTheme = true;
    /** 托盘菜单使用；确保根菜单和子菜单位于任务栏之上。 */
    bool topmost = false;
    bool compactTextRoot = false;
    Appearance appearance = Appearance::FollowSystem;
    RootPlacement rootPlacement = RootPlacement::Default;
    RECT anchorRect{};
    bool centerOnAnchorRect = false;
    bool requirePrimaryPress = false;
    int submenuEntranceEffect = animation::submenu_effect::Off;
    double submenuEntranceDurationScale = 1.0;
    /** Optional width and line limits for ordinary rows of the root menu. */
    std::optional<WrappedLabels> wrappedRootLabels;
    /** 返回 true 时应用命令并保持根菜单打开。 */
    std::function<bool(UINT, std::vector<Item>&)> onCommand;
    // A draggable row resolves to an application command after the menu closes.
    // A zero target means the pointer crossed the popup boundary while held.
    std::function<bool(UINT)> canDragRow;
    std::function<UINT(UINT, UINT)> rowDropCommand;
    /** Maps an optional right-click or context-key action to a command. */
    std::function<UINT(UINT, RECT)> secondaryCommand;
    /** 菜单内文本变化；回调可重建 rootItems 中受筛选的条目。 */
    std::function<void(UINT, const std::wstring&, std::vector<Item>&)>
        onTextChanged;
    /** 鼠标或键盘高亮项变化；command=0 表示当前没有可预览项。 */
    std::function<void(const HoverInfo&)> onHover;
    /** Poll deadlines even during cascades; return additions only when canApply is true. */
    std::function<std::optional<std::vector<Item>>(const std::vector<Item>&, bool canApply)> pollItems;
    /** Internal multi-stream publication; absent preserves one-shot polling. */
    std::function<bool()> pollItemsFinished;
    /** Allow appended rows while hovering an unchanged, stationary prefix.
     * The controller validates layout and protects presses; open cascades retain
     * their windows and backing subtrees while root additions are published. */
    bool pollItemsStablePrefix = false;
    // Permit completed background subtrees to replace loading placeholders
    // while a cascade is open. Root layout/press protection still applies.
    bool pollPrefetchedSubmenus = false;
    /** Optional application event pump used by the nested modal loop. */
    EventPump eventPump;
    /** Applies only to the popup containing this command: Enter submits,
     * Escape cancels the editor and returns to its parent menu. */
    UINT textInputSubmitCommand = 0;
    UINT textInputCancelCommand = 0;
    /** Host-internal lazy submenu preparation. Runs after the root is visible,
     * before the child popup retains its vector. May replace only children. */
    std::function<void(UINT, std::vector<Item>&)> onPrepareSubmenu;
};

enum class ExitReason
{
    None,
    Command,
    Cancelled,
    Escape,
    ExternalActivation,
    Replaced,
};

struct Result
{
    UINT command = 0;
    RECT itemScreenRect{};
    // Internal host signal: a containing popup must not restore itself after
    // the user has activated a different window while its menu was open.
    ExitReason reason = ExitReason::None;
};

/**
 * @brief 使用完全自绘的分层弹窗显示现代菜单。
 *
 * 不创建或显示 HMENU 窗口；定位、绘制、命中测试、滚动、键盘导航和
 * 级联子菜单均由该组件管理。调用会像 TrackPopupMenuEx 一样同步返回。
 */
Result Show(const std::vector<Item>& items, const Options& options);

/** Whether a modern popup menu is currently running in this process. */
bool IsActive();

/** Whether this middle press dismissed the menu before dispatch reached its host. */
bool ConsumeOutsideMiddlePress(DWORD messageTime, POINT screenPoint);

/** Active root menu HWND for internal diagnostics; null outside Show(). */
HWND ActiveRootWindow();

/** Whether a queued touch press belongs to the menu or a touch it already handled. */
bool RetainsObservedTouchPress(POINT screenPoint, DWORD pressTime, bool directPress);

/** Host pointer-observer entry point, including presses queued before menu activation. */
bool ActiveMenuOpenedAfterObservedPress(DWORD pressTime);

/** Whether a native compatibility mouse message mirrors a completed menu touch. */
bool IsMouseReplayFromMenuTouch(HWND window, POINT clientPoint);
void ResetMenuTouchTap();

/** Close the currently active menu without activating a command. */
void DismissActive();

} // namespace snowdesktop::modern_menu
