/**
 * @file app.h
 * @brief SnowDesktop 主应用程序类的声明头文件。
 *
 * 本文件保留 DesktopApp 的组合根和应用协调接口。快捷导航运行态、
 * 导航模型、渲染缓存及模块值类型由对应功能头声明和持有。
 *
 * Windows OLE 拖放协议由 OleDragDropAdapter 适配，DesktopApp 只处理
 * 应用级拖放事件，不再承担 COM 身份与引用计数。
 *
 * @note 本文件只声明组合根与应用级协调接口。实现按页面网格、拖放、
 *       Dock、快捷导航、渲染和平台生命周期拆分到对应 .cpp 文件。
 */
#pragma once
#include "system/screen_time/screen_time_tracker.h"
#include "ui/render/d2d_drawing.h"
#include "ui/render/font_weight_rules.h"
#include "app/render/composition_state_types.h"
#include "app/render/system_icon_placeholder_demand.h"
#include "app/popup/collection_popup_icon_materials.h"
#include "icons/icon_shadow.h"
#include "icons/icon_shadow_settings.h"
#include "app/render/demo_icon_load_types.h"
#include "app/dock/dock_runtime_types.h"
#include "dock/dock_window_thumbnail.h"
#include "app/lifecycle/auto_start_result.h"
#include "app/render/drag_render_cache.h"
#include "app/navigation/quick_navigation_models.h"
#include "ui/render/native_tooltip.h"
#include "ui/render/inline_tooltip_backdrop.h"
#include "ui/render/native_tooltip_content.h"
#include "ui/input/text_input_state.h"
#include "navigation/type_to_select.h"
#include "layout/layout_scroll_save.h"
#include "data/layout_save_queue.h"
#include "ui/render/scroll_content_clip.h"
#include "app/render/widget_icon_backdrops.h"
#include "app/render/item_title_renderer.h"
#include "app/popup/floating_popup_composition.h"
#include "platform/operation_feedback.h"
#include "ui/render/graphics_device_recovery.h"
#include "common/background_work.h"
#include "data/data_cleanup.h"
#include "platform/single_instance.h"
#include "platform/control/control_server.h"
#include "app/shell/shell_icon_work.h"
#include "icons/icon_styled_pixels.h"
#include "dock/dock_refresh_cache.h"
#include "dock/dock_window_attention.h"
#include "common/bounded_lru_cache.h"
#include "app/dock/dock_icon_work.h"
#include "desktop/desktop_namespace_registry.h"
#include "desktop/desktop_idle_hide.h"
#include "core/item.h"
#include "core/slot.h"
#include "core/container.h"
#include "core/desktop.h"
#include "core/dock.h"
#include "system/status_bar/status_bar_widgets.h"
#include "core/widget.h"
#include "widgets/widget_pair_drop.h"
#include "widgets/lua_stack.h"
#include "app/widgets/widget_pair_drag_source.h"
#include "app/widgets/widget_group_transition.h"
#include "core/drop_model.h"
#include "drag_drop/file_drop_presentation.h"
#include "core/drag_session.h"
#include "core/owned_transient_drag_target.h"
#include "settings/settings_window_open_rules.h"
#include "settings/settings_route.h"
#include "settings/settings_host_actions.h"
#include "settings/settings_action_result.h"
#include "settings/home_about_status.h"
#include "platform/usage_guide_panel.h"
#include "icons/large_icon_settings.h"
#include "icons/website_icon.h"
#include "icons/large_icon_motion.h"
class SettingsWindow;
class WidgetEngine;
class LuaFloatingWindows;
class NativeWidgetLayer;
namespace snowdesktop::right_drag_actions { struct Choice; }
namespace snowdesktop::widget_runtime { struct WidgetSurfacePaint; }
struct LuaCollectionSource;
struct LuaWidgetMenuItem;
struct LuaApplicationCatalogSnapshot;
class DockExternalMinimize;
class DockWindowTransition;
class DockWindowPreview;
enum class DockWindowRestoreTransitionPhase;
class SearchVisibilityDetector;
namespace snowdesktop
{
class SettingsController;
struct SettingsSearchIndexInput;
class SystemPanel;
class NativeStartMenu;
class DockAppBars;
class WidgetAccessibilityProviderHost;
class LargeIconAssets;
struct LargeIconAsset;
class WidgetPreviewScene;
namespace steam_entitlement { class Service; }
namespace steam_presence { class Service; }
namespace winui { struct LayoutRestorePayload; }
}
namespace snowdesktop::quick_navigation { struct State; }
namespace snowdesktop::dock_process_discovery { struct Snapshot; }
namespace snowdesktop::dock_window_rules { class ActivationIntent; }
namespace snowdesktop::usage_guide { enum class Topic; }
namespace snowdesktop { struct QuickNavigationEverythingSearchResult; }
namespace snowdesktop { class ExplorerRecoveryOverlay; }
namespace snowdesktop::page_management { struct RemovalPlan; }
namespace snowdesktop::page_mapping { struct State; struct Services; }
namespace snowdesktop::app_control { struct Runtime; }
namespace snowdesktop::control { struct ElementSnapshot; }
namespace snowdesktop::component_preview { struct Model; struct ApplySettings; struct Bitmap; struct StagePlacement; }
namespace snowdesktop::native_component_preview { struct Request; struct Result; }
namespace snowdesktop::control_settings { struct NativeWidgetSettingsState; struct NativeWidgetSettingsPatch; }
namespace snowdesktop::dock_drop_model { struct Services; }
namespace snowdesktop::external_drop_content { struct ApplicationSource; struct ClipboardContentFormats; }
namespace snowdesktop::clipboard_text_file { enum class Format; }
namespace snowdesktop::clipboard_menu_actions { struct Action; }
namespace winrt { struct fire_and_forget; }
namespace snowdesktop::dock_desktop_return { struct Services; struct Landing; }
namespace snowdesktop::large_icon_renderer { struct CardResources; }
namespace snowdesktop::widget_runtime { struct PackageImageSource; class WidgetSystemDataProvider; }
namespace snowdesktop::tray { enum class ActivationDelivery; struct Icon; class Service; }
#include "navigation/navigation_settings_types.h"
#include "settings/general_settings_types.h"
#include "theme/personalization_types.h"
#include "system/status_bar/status_bar.h"
#include "system/status_bar/status_bar_shell_shortcut.h"
#include "app/input/desktop_passthrough_indicator.h"
#include "app/input/desktop_modifier_passthrough.h"
#include "shell/shell_extension_menu.h"
#include "desktop/display_topology_refresh.h"
#include "desktop/explorer_icon_visibility.h"
#include "desktop/windows_desktop_layout.h"
#include "dock/dock_settings_types.h"
#include "dock/dock_fullscreen_types.h"
#include "platform/window_observation.h"
#include "dock/dock_drop_rules.h"
#include "layout/collection_popup_types.h"
#include "app/popup/folder_preview_session.h"
#include "data/folder_preview_sort.h"
#include "layout/popup_animation_rules.h"
#include "icons/icon_beautify.h"
#include "icons/icon_appearance.h"
#include "icons/icon_appearance_rules.h"
#include "icons/icon_customization_lifecycle.h"
#include <tuple>
#include <map>
#include <set>
#include "icons/icon_image_codec.h"
#include "platform/demo_mode_rules.h"
namespace snowdesktop::demo_collection_rules { struct Category; }
#include "dock/dock_window_types.h"
#include "dock/dock_window_preview_types.h"
#include "dock/floating_dock_rules.h"
#include "widget/view/widget_composition_layer_rules.h"
#include "desktop/desktop_hover_types.h"
#include "desktop/desktop_drop_cache.h"
#include "shell/shell_launch_worker.h"
#include "shell/file_preview.h"
#include "drag_drop/url_drop_download_worker.h"
#include "drag_drop/drop_text_rules.h"
#include "drag_drop/virtual_file_drop.h"
#include "settings/category_settings.h"
#include "ui/menu/menu_quick_icon.h"
#include "ui/menu/menu_builtin_icon.h"
#include "ui/menu/modern_menu.h"
#include "shell/shell_file_operation_worker.h"
#include "shell/shell_file_operation_completion.h"
#include "ui/input/low_level_mouse_hook.h"
#include "widget/runtime/widget_host_requests.h"
#include "widget/runtime/widget_logical_slot_values.h"
#include "widget/view/widget_native_marquee.h"
#include "widget/packages/widget_package_source_types.h"
#include "layout/item_location.h"
#include "layout/list_detail_types.h"
#include "common/types.h"
#include "common/constants.h"
#include "app/render/desktop_backdrop_compositor.h"
#include "app/drag_drop/drag_drop_controller.h"
#include "app/layout/grid_geometry.h"
#include "layout/layout_spacing_rules.h"
#include "layout/item_visual_metrics.h"
#include "app/drag_drop/ole_drag_drop_adapter.h"
#include "app/popup/popup_dwell_controller.h"
#include "app/input/rename_controller.h"
#include "app/input/rename_click_controller.h"
#include "ui/input/rename_edit_layout.h"
#include "app/input/rename_notification_tracker.h"
#include "app/shell/shell_refresh_snapshot.h"
#include "app/layout/layout_reload.h"
#include "app/shell/folder_read_retries.h"
#include "app/shell/folder_read_delivery.h"
#include "app/lifecycle/startup_shell_read.h"
#include "app/input/selection_controller.h"
#include "app/tray/tray_icon_controller.h"
#include "app/widgets/widget_notification_presenter.h"
#include "ui/render/ui_animation_scheduler.h"

namespace snowdesktop { class WindowEdgeReveal; }
#include "platform/auto_start_rules.h"
#include "layout/page_layout_settings.h"

#include <windowsx.h>
#include <dbt.h>
#include <shellapi.h>
#include <appmodel.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellscalingapi.h>
#include <propkey.h>
#include <propsys.h>
#include <d2d1_1.h>
#include <d2d1effects.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <dwrite_3.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <functional>
#include <deque>
#include <fstream>
#include <filesystem>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace snowdesktop::widget_runtime
{
class IWidgetSettingsBackend;
class WidgetSettingsService;
class WidgetSurfaceRenderer;
}

namespace snowdesktop
{
struct IconLibraryRequest;
struct IconLibrarySnapshot;
class ShellContextMenuSite;
class ShellNewMenu;
class ShellNewItemCapture;

} // namespace snowdesktop

std::wstring DockItemWindowKey(const DesktopItem& item);

struct IconLoadTask;
struct RecycleBinPollState;
struct SteamWorkshopSubscriptionPollState;

/**
 * @brief SnowDesktop 主应用程序类。
 *
 * 桌面应用的核心类，负责以下功能：
 * - 创建和管理桌面覆盖窗口，与 Explorer 桌面宿主交互
 * - 基于 Direct2D / Direct3D / DirectComposition 的图形渲染管线
 * - 桌面图标（DesktopItem）和网格页面（GridPage）的数据管理
 * - 部件系统（Widget）：集合、文件分类、文件夹映射、Lua 脚本等
 * - 通过 OleDragDropAdapter 协调内部与外部 OLE 拖放
 * - 托盘图标与系统托盘菜单
 * - 上下文菜单（外壳扩展、新建菜单等）
 * - 快速导航面板，用于快速定位桌面项和部件条目
 * - 布局持久化：网格尺寸、页面状态保存与恢复
 *
 * DesktopApp 是应用组合根；槽位规则、拖放目标解析、选择、重命名、
 * 弹窗驻留和托盘生命周期由独立核心/控制器对象承接。
 */
struct IconLibraryHostState;

class DesktopApp : private OleDragDropHandler
{
public:
    /** @brief 默认构造函数。 */
    DesktopApp();

    /** @brief 析构函数，释放所有 COM 资源、GPU 资源和窗口资源。 */
    ~DesktopApp();

    /**
     * @brief 启动应用程序的主消息循环。
     * @param instance    应用程序实例句柄
     * @param showCommand 窗口显示命令（来自 WinMain）
     * @return 退出码
     */
    int Run(HINSTANCE instance, int showCommand, bool restoringExtremeGameMode = false);

    // Transfer the prepared child before destruction; main resumes it only
    // after every DesktopApp member has finished shutting down.
    std::unique_ptr<snowdesktop::single_instance::PreparedRestart> TakeRestart()
    { return std::move(preparedRestart_); }

    /** Render deterministic native component presets without starting desktop UI. */
    snowdesktop::native_component_preview::Result
        ExportNativeComponentPreviews(
            const snowdesktop::native_component_preview::Request& request);

    // ── Friends（面向对象渲染分发）──────────────────────────
    friend class DesktopIcon;
    friend class FolderEntryIcon;
    friend class DesktopGrid;
    friend class DockContainer;
    friend class DockEntryItem;
    friend class DockFrequentItem;
    friend class DockRunningItem;
    friend class Widget;
    friend class WidgetContainer;
    friend class Collection;
    friend class CollectionGroup;
    friend class CollectionGroupEntryItem;
    friend class FileGroup;
    friend class FileGroupEntryItem;
    friend class FileCategories;
    friend class FolderMapping;
    friend class ScrollingItemWidget;
    friend class LuaScript;
    friend class GuideWidget;
    friend struct NativeDragIntegrationAccess;
    friend struct NativeAnimationTest;
    friend struct DockFolderIconCompletionTestAccess;

        using QuickNavigationEntry = snowdesktop::quick_navigation::Entry;

    using QuickNavigationSection = snowdesktop::quick_navigation::Section;

    using QuickNavigationContentModel = snowdesktop::quick_navigation::ContentModel;

    using QuickNavigationEverythingEntry = snowdesktop::quick_navigation::EverythingEntry;

    using QuickNavigationAppEntry = snowdesktop::quick_navigation::AppEntry;

    using QuickNavigationAppIndexResult = snowdesktop::quick_navigation::AppIndexResult;

    using QuickNavigationKeyboardTargetKind = snowdesktop::quick_navigation::KeyboardTargetKind;

    using QuickNavigationKeyboardTarget = snowdesktop::quick_navigation::KeyboardTarget;

    using QuickNavigationPointerTargetKind = snowdesktop::quick_navigation::PointerTargetKind;

    using QuickNavigationPointerTarget = snowdesktop::quick_navigation::PointerTarget;

    using QuickNavigationHoverRegion = snowdesktop::quick_navigation::HoverRegion;

    // ── OO 系统访问器（Object-Oriented System Accessors）────
    /** @brief 获取所有容器的引用（网格、部件等）。 @return 容器指针的 vector 引用 */
    std::vector<std::unique_ptr<Container>>& GetContainers() { return containers_; }
    /** @brief 失效所有槽位缓存，下次GetSlots触发重建（底栏高度变化等场景） */
    void InvalidateAllWidgetSlots();
    /** @brief 获取所有面向对象项的常量引用。 @return Item 唯一指针 vector 的 const 引用 */
    const std::vector<std::unique_ptr<Item>>& GetItemsOO() const { return items_oo_; }
    /** @brief 获取所有面向对象项的可变引用。 @return Item 唯一指针 vector 的引用 */
    std::vector<std::unique_ptr<Item>>& GetItemsOO() { return items_oo_; }
    /** @brief 获取桌面项的常量引用（旧式结构体数组）。 @return DesktopItem vector 的 const 引用 */
    const std::vector<DesktopItem>& GetDesktopItems() const { return items_; }
    /** @brief 获取桌面项的可变引用。 @return DesktopItem vector 的引用 */
    std::vector<DesktopItem>& GetDesktopItems() { return items_; }
    /** @brief 获取桌面网格容器指针。 @return DesktopGrid 指针，尚未初始化时返回 nullptr */
    DesktopGrid* GetDesktopGrid() { return static_cast<DesktopGrid*>(containers_.empty() ? nullptr : containers_[0].get()); }
    /** @brief 获取所有部件的可变引用。 @return DesktopWidget vector 的引用 */
    std::vector<DesktopWidget>& GetWidgets() { return widgets_; }
    /** @brief 获取所有部件的常量引用。 @return DesktopWidget vector 的 const 引用 */
    const std::vector<DesktopWidget>& GetWidgets() const { return widgets_; }
    /** @brief 判断集合是否应在演示模式中使用虚拟身份。 */
    bool ShouldUseDemoCollectionIdentity(
        const DesktopWidget* collection) const;
    /** @brief 获取演示集合的本地化分类显示名。 */
    std::wstring GetDemoCollectionCategoryTitle(
        const DesktopWidget& collection) const;
    /** @brief 使整个桌面窗口失效并触发重绘。 */
    void InvalidateDesktop() { ::InvalidateRect(hwnd_, nullptr, TRUE); }

private:
    // ── Window ──────────────────────────────────────────────
    struct PersistentDockHost;
    /**
     * @brief 主窗口过程。
     * @param hwnd 窗口句柄
     * @param msg  消息 ID
     * @param wp   消息的 WPARAM
     * @param lp   消息的 LPARAM
     * @return 消息处理结果
     */
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    /**
     * @brief 快速导航窗口的窗口过程。
     * @param hwnd 窗口句柄
     * @param msg  消息 ID
     * @param wp   消息的 WPARAM
     * @param lp   消息的 LPARAM
     * @return 消息处理结果
     */
    static LRESULT CALLBACK QuickNavigationWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK FloatingDockWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK FloatingPopupWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK DragPreviewWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    /**
     * @brief 主窗口消息分发处理。
     * @param hwnd 窗口句柄
     * @param msg  消息 ID
     * @param wp   消息的 WPARAM
     * @param lp   消息的 LPARAM
     * @return 消息处理结果
     */
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    /**
     * @brief 快速导航窗口消息分发处理。
     * @param hwnd 窗口句柄
     * @param msg  消息 ID
     * @param wp   消息的 WPARAM
     * @param lp   消息的 LPARAM
     * @return 消息处理结果
     */
    LRESULT HandleQuickNavigationMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void ObserveDesktopTouch(HWND window, UINT message, WPARAM pointer, LPARAM position);
    bool HandleDockTouch(HWND window, UINT message, WPARAM pointer, LPARAM position);
    bool HandleTouchScroll(HWND window, UINT message, WPARAM pointer, LPARAM position);
    bool TryDropTouchFileOutside(POINT screen);
    bool HandleDesktopTouchEdge(HWND window, UINT message, WPARAM pointer, LPARAM position);
    bool TryRevealTouchEdge(POINT start, std::optional<POINT> end = std::nullopt);
    bool HandleSimulatedTouchEdge(POINT start, POINT end);
    bool CanRevealDockFromTouch(HMONITOR monitor) const;
    static LRESULT CALLBACK TouchEdgeWndProc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    void SyncTouchEdgeWindows();
    void DestroyTouchEdgeWindows();
    void DismissTouchPopupsOnExternalActivation(HWND foreground, DWORD tick);
    std::vector<HWND> touchEdgeWindows_;
    POINT touchEdgeReplayOrigin_{};
    ULONGLONG touchEdgeReplayUntil_ = 0;
    LRESULT HandleFloatingDockMessage(
        PersistentDockHost& host,
        HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleFloatingPopupMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleDragPreviewMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    /** @brief 创建桌面覆盖窗口，挂载到 Explorer 桌面上层。 @return 成功返回 true */
    bool CreateDesktopOverlayWindow();
    /** @brief 重置桌面窗口相关的 D2D/DComp 资源（窗口尺寸变化或设备丢失时调用）。 */
    void ResetDesktopWindowResources();
    /** @brief 将覆盖窗口附加到指定的桌面宿主窗口。 @param host 桌面宿主窗口句柄 */
    bool AttachWindowToDesktopHost(HWND host);
    bool ShowAttachedDesktop(int showCommand);
    /** @brief 创建独立键盘输入窗口。 @param host 桌面宿主窗口句柄 @return 成功返回 true */
    bool CreateDesktopInputWindow(HWND host);
    /** @brief 将键盘输入窗口附加到桌面宿主并放置到不可见区域。 @param host 桌面宿主窗口句柄 */
    void AttachInputWindowToDesktopHost(HWND host);
    /** @brief 将键盘焦点交给独立输入窗口。 */
    void FocusDesktopInputWindow();
    void BeginDesktopInteractionTrace(const wchar_t* reason);
    void TraceDesktopInteraction(const wchar_t* event, HWND subject = nullptr,
        UINT message = 0, WPARAM wp = 0, LPARAM lp = 0, bool force = false);
    void TraceDesktopWindowMessage(HWND subject, UINT message, WPARAM wp, LPARAM lp,
        bool afterDispatch);
    void TraceDesktopPresentation(const wchar_t* event, HRESULT result,
        const RECT* dirty = nullptr);
    /** @brief 请求键盘焦点；前台未转移时保留线程焦点，不附加外部输入队列。 */
    bool FocusKeyboardWindow(
        HWND target, bool requestForeground,
        const wchar_t* diagnosticLabel, bool deliberateFullscreenExit = false);
    /** @brief 请求 Explorer 桌面显示 Windows 关闭对话框。 @return 请求成功入队返回 true */
    bool RequestWindowsShutdownDialog();
    /** @brief 将输入法组合文本和候选窗口定位到自绘输入框光标。 */
    void UpdateHostInputImePosition();
    /** @brief 获取 Shell 弹窗/命令使用的顶层 owner，避免使用挂在 Explorer 下的子窗口。 */
    HWND ShellDialogOwnerHwnd() const;
    HWND ShellLaunchOwnerHwnd(HWND requested = nullptr) const;
    /** @brief 请求退出应用程序，在下次消息循环中执行清理。 */
    void RequestExit();
    void CompleteExitRequest();
    /** Start one Steam ownership registration attempt when it is needed. */
    void StartSteamEntitlementRegistration(
        bool revalidateRegistered = false);
    /** @brief 准备暂停的新实例，清理旧应用后由入口点放行。 */
    [[nodiscard]] bool RequestRestart();
    /** @brief 确保各个独立 UI 动画轨道均已启动。 */
    void EnsureUiAnimationFrame();
    std::optional<float> ResolveListTitleHover(const std::wstring& owner,
        const std::wstring& key, RECT viewport, bool popup, float textWidth, float width, float scale);
    void UpdateListTitleHover();
    void ClearListTitleHover();
    void RequestDockAnimationPresentation(DockContainer& dock);
    void RequestDesktopDockAnimationPresentation(const RECT& dirty);
    /** @brief 取消所有应用内 UI 动画轨道。 */
    void CancelUiAnimationFrame();
    /** @brief 在 OLE 嵌套拖拽循环中同步呈现本次命中反馈。 */
    void PresentOleDragInteractionFrame();
    /** @brief 隐藏 Explorer 原生桌面图标。 */
    void HideExplorerIcons();
    /** @brief 恢复 Explorer 原生桌面图标。 */
    void RestoreExplorerIcons(bool force = false);
    void RestoreExplorerIconsOnExit();
    /** @brief 向 OLE 注册窗口为拖放目标。 */
    void RegisterOleDropTarget();
    /**
     * @brief 在 Explorer 重启后恢复桌面宿主连接。
     *
     * Explorer 崩溃或重启时会创建新的桌面宿主窗口，
     * 此方法重新查找并附加到新的宿主窗口。
     */
    void RecoverDesktopHostAfterExplorerRestart(const DesktopWindows* confirmedDesktop = nullptr);
    /** @brief 监听桌面宿主窗口状态，检测 Explorer 重启事件。 */
    void WatchDesktopHost(HWND settledHost = nullptr);
    bool RestartExplorerWithRecovery(bool clearDesktopLayout = false);
    bool BeginExplorerRecovery(DWORD restartProcessId, bool clearDesktopLayout = false);
    void ObserveExplorerRecovery();
    void TryFinishExplorerRecovery();
    bool ExplorerRecoveryActive() const noexcept;
    void SyncStatusBarWhenDesktopReady();
    /** @brief 捕获当前活动显示器拓扑的稳定签名。 */
    std::wstring CaptureDisplayTopologySignature(std::wstring* monitorLayout = nullptr) const;
    /** @brief 防抖调度一次显示器拓扑复查。 */
    void ScheduleDisplayTopologyRefresh();
    /** @brief 轮询显示拓扑及桌面窗口覆盖范围，必要时调度刷新。 */
    void PollDisplayTopology();
    /** @brief 判断桌面窗口是否未覆盖当前虚拟屏幕。 */
    bool DesktopWindowNeedsDisplaySynchronization() const;
    /** @brief 在显示拓扑变化时重建布局，并完成延迟的窗口同步。 */
    void RefreshDisplayTopologyIfChanged();

    // ── Graphics ────────────────────────────────────────────
    /** @brief 初始化 Direct2D、Direct3D 和 DirectComposition 图形管线。 @return 成功返回 true */
    bool InitGraphics();
    HRESULT InitGraphicsDevices();
    void InitializeDockWindowTransition();
    void ApplyWindowEdgeRevealSettings();
    void ResetWindowEdgeReveal();
    void ToggleWindowEdgeReveal();
    bool BeginWindowEdgeRevealPress(POINT point, WPARAM buttons);
    bool FinishWindowEdgeRevealPress(POINT point, WPARAM buttons);
    void CancelWindowEdgeRevealClick();
    bool MatchesWindowEdgeRevealHotkey(UINT modifiers, UINT virtualKey) const;
    bool IsDesktopWallpaperPoint(POINT point, WPARAM buttons, bool allowAlt = false) const;
    void ObserveDesktopModifierPassthrough();
    void ObserveWindowEdgeRevealEvent(HWND window, DWORD event);
    bool OwnsWindowEdgeMinimize(HWND window) const;
    bool RequestGraphicsDeviceRecovery(const wchar_t* stage, HRESULT hr);
    void ProcessGraphicsDeviceRecovery();
    void ReleaseGraphicsDeviceResources();
    /** @brief 重建图标标题文本格式（字号变更时调用）。 */
    void RecreateItemTextFormat();
    /** @brief 重建组件列表文本格式。 */
    void RecreateComponentListTextFormat();
    void RecreateFanTitleTextFormat();
    /** @brief 同步物理输出范围和桌面合成层。S_FALSE 表示重建成功。 */
    HRESULT EnsureDesktopOutputComposition();
    HRESULT RenderDesktopOutputScene(bool foreground, const RECT* updateRect,
        const std::function<void(ID2D1DeviceContext*)>& draw);
    /** @brief 按固定的由后向前顺序重新挂接桌面根视觉子层。 */
    HRESULT SyncDesktopCompositionRootZOrder();
    /** @brief 将 Dock、弹窗和交互提示绘制到桌面前景表面。 */
    bool RenderDesktopForegroundComposition(
        const RECT* updateRect,
        bool hiddenMode);
    /** @brief 立即局部更新 Dock、弹窗和交互提示所在的前景 DComp 表面。 */
    bool PresentDesktopForegroundComposition(
        const RECT& updateRect);
    void ResetDesktopOutputComposition();
    /** @brief 清理绑定到当前 D2D/DComp 目标的缓存资源。 */
    void ResetCompositionRenderCaches();
    enum class CompositionRecoveryScope { All, DesktopOutputs };
    /** @brief 在 DComp 渲染失败后重置 surface 并安排一次恢复重绘。 */
    void RecoverCompositionRenderFailure(const wchar_t* stage, HRESULT hr,
        CompositionRecoveryScope scope = CompositionRecoveryScope::All);
    /** @brief WM_PAINT 响应，触发完整帧渲染。 */
    bool OnPaint(const RECT* updateRect = nullptr);
    /** @brief 渲染一帧画面到指定的 D2D 上下文。 @param ctx D2D 设备上下文 */
    void RenderFrame(
        ID2D1DeviceContext* ctx,
        const RECT* updateRect = nullptr,
        bool hiddenMode = false);
    /** @brief 绘制静态背景（桌面项图标、文本、网格等）。 @param ctx D2D 设备上下文 */
    void DrawStaticBackground(
        ID2D1DeviceContext* ctx,
        const RECT* updateRect = nullptr,
        bool hiddenMode = false);
    /** @brief 绘制动态叠加层（拖拽图标、放置预览、选择框等）。 @param ctx D2D 设备上下文 */
    void DrawDynamicOverlays(
        ID2D1DeviceContext* ctx,
        bool hiddenMode = false,
        const RECT* updateRect = nullptr,
        snowdesktop::CollectionPopupIconMaterials::PaintResult* popupIcons = nullptr);
    /** @brief 绘制位于所有组件之上的桌面前景内容。 */
    void DrawDesktopForeground(
        ID2D1DeviceContext* ctx,
        bool hiddenMode = false,
        const RECT* updateRect = nullptr);
    /** @brief 绘制全高翻页热边的悬停提示。 */
    void DrawPageNavHotEdgeHint(ID2D1DeviceContext* ctx, const RECT* updateRect = nullptr);
    void SyncPageNavHotEdgeTooltip();
    void SyncDockTitleTooltip();
    void ConfigureFixedTooltip(snowdesktop::NativeTooltip& tooltip, HWND owner);
    void SyncLuaWidgetTooltip();
    class LuaTooltipPressScope
    {
    public:
        explicit LuaTooltipPressScope(DesktopApp& app);
        ~LuaTooltipPressScope();
        LuaTooltipPressScope(const LuaTooltipPressScope&) = delete;
        LuaTooltipPressScope& operator=(const LuaTooltipPressScope&) = delete;

    private:
        DesktopApp& app_;
    };
    void ResetPageNotify();
    std::wstring GetPageNavHotEdgeHintText(int side) const;
    bool DrawInlineTooltip(ID2D1DeviceContext* ctx, RECT bounds,
        const snowdesktop::NativeTooltipTextLayout& measured, float scale,
        snowdesktop::InlineTooltipBackdrop& backdrop, const RECT* updateRect = nullptr);
    void ClearInlineTooltipBackdrop(std::uintptr_t ownerKey);
    enum class OperationHint { None, DesktopHidden, WidgetAdded, QuickNavigationDrag, ActionResult };
    void ShowOperationHint(OperationHint kind, const wchar_t* message, POINT screenPoint);
    void ClearOperationHint(OperationHint kind);
    /** @brief 绘制组件面板背景（玻璃填充、色调与描边）。 */
    void DrawWidgetPanelBackground(ID2D1DeviceContext* ctx, RECT frame, float radius,
        D2D1_COLOR_F fill, D2D1_COLOR_F border, bool selected, float strokeWidth,
        const PersonalizationSettings* effectSettings = nullptr,
        bool registerBackdrop = true,
        std::uintptr_t backdropOwnerKey = 0,
        float effectScale = 1.0f);
    /** @brief 在内容与渐变之后绘制普通或选中边框。 */
    void DrawWidgetPanelBorder(ID2D1DeviceContext* ctx, RECT frame,
        float radius, D2D1_COLOR_F border, bool selected, float strokeWidth);
    /** @brief 将独立边缘高光叠加到组件内容之上。 @return 成功绘制返回 true */
    bool DrawWidgetPanelEdgeHighlight(ID2D1DeviceContext* ctx, RECT frame,
        float radius, D2D1_COLOR_F fill,
        const PersonalizationSettings* effectSettings = nullptr,
        float effectScale = 1.0f);
    /** @brief 在圆角区域内绘制稳定平铺的低透明亚克力颗粒。 */
    void DrawAcrylicNoise(ID2D1DeviceContext* ctx, RECT frame, float radius,
        bool lightTheme, POINT screenOrigin);
    /** @brief 依据材质直通 RGB/透明度绘制独立边缘高光（左上主反射与右下弱透射）。 @return 成功绘制返回 true */
    bool DrawEdgeHighlight(ID2D1DeviceContext* ctx, RECT frame,
        float radius, D2D1_COLOR_F color, float strokeWidth,
        float effectStrength, const snowdesktop::EdgeLightSettings& edgeLight = {});
    /** @brief 获取原生毛玻璃后端状态文本。 */
    std::wstring GetGlassBackendStatusText() const;
    /** @brief 触发换页通知（记录文本与时间戳，安排淡出截止时间）。 @param text 通知文本 */
    void ShowPageNotify(const std::wstring& text);
    /** @brief 获取末屏完整高度的左右翻页热边。 */
    void GetNavHotEdgeRects(RECT& outPrev, RECT& outNext) const;
    /** @brief 获取末屏用于翻页导航的显示器页面。 */
    const GridPage* GetPageNavigationGridPage() const;
    /** @brief 获取指定热边提示的重绘范围。 */
    RECT GetPageNavHotEdgeHintBounds(int side, POINT point,
        snowdesktop::NativeTooltipTextLayout* layout = nullptr) const;
    /** @brief 更新翻页热边悬停方向并管理延迟文字提示。 */
    void SetPageNavHotEdgeHover(int side);
    bool IsPageNavDragActive() const;
    bool CanMoveBarWidgetToDesktopPage() const;
    bool CanAppendPageDuringDrag() const;
    bool UpdateDragPageCreationHover(POINT point);
    void HandleDragPageDwell();
    /** @brief 按当前指针位置和翻页边界重新计算热边悬停。 */
    void RefreshPageNavHotEdgeHoverAt(POINT point);
    /** @brief 使拖拽静态场景缓存失效，下次拖拽时重建缓存。 */
    void InvalidateDragStaticScene(bool collectAllDesktopBackdrops = true);
    /** @brief 停止 Dock 驻留计时并清空当前驻留目标。 */
    void ResetDockHandoffDwell();
    /** @brief 停止无字紧凑集合的图标移交驻留计时。 */
    void ResetCompactCollectionHandoffDwell();
    /** @brief 驻留结束后按当前拖拽传输路径刷新目标。 */
    void RefreshDwellDragTarget(POINT clientPoint);
    void BeginDragSession(Container* source, std::vector<Item*> items, DragSourceList sourceList,
        POINT mouseDown, POINT current);
    /** @brief 结束当前拖拽会话，清理拖拽状态。 */
    void EndDragSession(bool publishDragResult = true);
    /** @brief 解除弹窗拖拽目标引用，再释放其有界成员缓存。 */
    void ClearPopupDragTarget();
    /** @brief 清除 Dock 按下态，避免拖拽越界后退化为点击。 */
    void ClearDockPressedState();
    /** @brief 当前是否仍有需要在异常捕获丢失时撤销的按压状态。 */
    [[nodiscard]] bool HasCancelablePointerPressState() const;
    /** @brief 捕获目标是否仍属于桌面、浮动 Dock 或共享弹窗宿主。 */
    [[nodiscard]] bool IsOwnedPointerCaptureWindow(HWND window) const;
    /** @brief 捕获丢失是否可由本地输入层收尾，而非 OLE/放置事务所有。 */
    [[nodiscard]] bool CanCancelPointerPressAfterCaptureLoss() const;
    /** @brief 清理按压/拖拽状态，但不再次调用 ReleaseCapture。 */
    void CancelPointerPressWithoutCaptureRelease();
    /** @brief 主动释放捕获，同时抑制同步 WM_CAPTURECHANGED 的取消分支。 */
    void ReleaseCapturePreservingPointerState();
    /** @brief 取消当前原生项目拖拽，并清理输入捕获与驻留状态。 */
    void CancelActiveItemDrag();
    /** @brief 在同步 Shell 放置前提交拖拽结束帧并移除已隐藏组件的毛玻璃。 */
    void CommitDragVisualEndBeforeShellOperation();
    RECT GetDesktopHoverDamage(POINT point, const DockContainer* dock) const;
    /** @brief 同步呈现指针交接前后受影响区域的悬停状态。 */
    void PresentPassiveHoverVisualChange(POINT previousHover);
    bool PresentCollectionPopupHoverChange(POINT previousHover, bool allowResize = true);
    enum class ShellHoverTraceEvent : std::uint8_t
    {
        MenuBegin,
        MouseMoveBegin,
        MouseMoveEnd,
        MouseLeaveBegin,
        MouseLeaveEnd,
        ReconcileBegin,
        ReconcileSuspended,
        ReconcileActivate,
        ReconcileRefresh,
        ReconcileClear,
        ReconcileNoChange,
        PaintBegin,
        PaintEnd,
        PassivePresent,
        CommitQueued,
        CommitFlushed,
        MenuEnd,
    };
    struct ShellHoverTraceEntry
    {
        ULONGLONG tick = 0;
        ShellHoverTraceEvent event =
            ShellHoverTraceEvent::MenuBegin;
        POINT eventPoint{ LONG_MIN, LONG_MIN };
        POINT lastMousePoint{ LONG_MIN, LONG_MIN };
        POINT cursorScreen{};
        std::uint64_t hoverOnlyVisibleMask = 0;
        HWND foregroundWindow = nullptr;
        HWND captureWindow = nullptr;
        int popupDepth = 0;
        std::uint16_t flags = 0;
    };
    void BeginShellHoverTrace();
    void RecordShellHoverTrace(
        ShellHoverTraceEvent event,
        POINT eventPoint = { LONG_MIN, LONG_MIN });
    void FlushShellHoverTrace();
    std::uint64_t HoverOnlyVisibleMask() const;
    /** @brief 在控件重建后重新绑定拖拽源。 */
    void RebindDragSourceAfterRebuild();
    /**
     * @brief 更新拖拽期间的翻页按钮悬停状态，并在停留超时后翻页。
     * @param clientPoint 当前鼠标客户端坐标
     * @return 拖拽会话仍可继续时返回 true
     */
    bool UpdateDragPageNavigation(POINT clientPoint, bool dwell = false);
    /** @brief 更新组件拖拽期间的热边反馈和延迟翻页。 */
    void UpdateWidgetDragPageNavigation(POINT clientPoint, bool dwell = false);

    // ── Data ────────────────────────────────────────────────
    /** @brief 从 Explorer 加载桌面项数据（IShellFolder 枚举）。 */
    // Returns true when the existing item objects kept their addresses.
    bool LoadDesktopItems(snowdesktop::shell_refresh::Snapshot* snapshot,
        bool reloadLayoutFromDisk, bool tryRetainItems);
    /** @brief 重新加载所有项目并可选从磁盘恢复布局。 @param reloadLayoutFromDisk 是否重新从磁盘加载布局 */
    void ReloadItems(bool reloadLayoutFromDisk = true,
        snowdesktop::shell_refresh::Snapshot* snapshot = nullptr);
    void RequestShellRefresh();
    void RequestFolderRefresh(const std::vector<std::wstring>& paths);
    void RequestMappedFolderRead(const std::wstring& path);
    void SyncFolderChangeNotifications();
    bool BindLibraryContentFolder(DesktopWidget& widget, const std::wstring& path, bool remember,
        bool inactivePreview = false);
    void CacheLibraryFolderListings(const snowdesktop::shell_refresh::Snapshot& snapshot);
    void QueueUnreadLibraryFolders(const DesktopWidget& widget);
    bool DockPopupSharesFolderState(const DesktopWidget& widget) const;
    void InitializeLibraryFolderContent(const DesktopWidget& widget, const std::wstring& path,
        LibraryFolderContent& content, bool inlinePreview);
    void QueueFolderEntryIcons(DesktopWidget& widget, const snowdesktop::shell_refresh::FolderSnapshot* snapshot,
        const snowdesktop::folder_preview::Session* inlinePreview);
    bool SaveLibraryFolderOrder(const DesktopWidget& widget);
    void InvalidateLibraryTabViews(const std::wstring& address);
    void SetLibraryTabName(const std::wstring& address, const std::wstring& path, std::wstring name);
    void BeginLibraryTabRename(const std::wstring& address, const std::wstring& path, const std::wstring& label,
        RECT anchor, const std::wstring& ownerId);
    void ShowLibraryTabContextMenu(POINT screenPoint, RECT anchor, std::wstring address, std::wstring path,
        std::wstring label, std::wstring ownerId);
    std::wstring LibraryFolderOrderKey(const DesktopWidget& widget, const std::wstring& directory = {}) const;
    const std::wstring& LibrarySelectionOwner(const DesktopWidget& widget) const;
    std::wstring SavedLibraryLocation(const DesktopWidget& widget);
    void ApplyFolderRefresh(snowdesktop::shell_refresh::Snapshot& snapshot);
    void RefreshShellItemsAsync();
    snowdesktop::shell_refresh::Request BuildShellRefreshRequest() const;
    void StartInitialShellRead();
    void PollInitialShellRead(std::chrono::milliseconds budget = {});
    /** @brief 根据可用显示器信息更新布局工作区域。 */
    bool UpdateLayoutWorkArea(bool preserveActiveDimensions = true);
    /** @brief 用当前设置（行列数）配置指定网格页面。 @param page 网格页面引用 */
    GridSpan ReadNewPageGridDimensions(const GridPage& target) const;
    /** @brief Seed a fresh layout from Explorer's spacing and icon positions. */
    void InitializeGridFromWindows();
    /** @brief 将用户保存的网格尺寸应用到各页面上。 */
    void ApplySavedGridDimensions();
    /** @brief 根据图标间距比例重新计算页面单元格与间距。 @param page 网格页面引用 */
    void ApplyIconSpacingToPage(GridPage& page) const;
    /** @brief 执行网格布局，为每个桌面项计算槽位位置。 */
    void LayoutItems();
    /** @brief 重建容器（网格、部件）和面向对象项列表。 */
    void RebuildContainersAndItems();
    /** @brief 为目标显示器上的 Dock 预留工作区并计算各自绘制区域。 */
    void ApplyDockWorkAreaReservation();
    void SyncStatusBar();
    void HandleStatusBarPointerPressed(bool widgetHit);
    void ActivateStatusBar(snowdesktop::StatusBarAction action, HWND owner, RECT anchor);
    struct StatusBarActivationHold;
    void ContinueStatusBarActivation(snowdesktop::StatusBarAction action, HWND owner, RECT anchor,
        std::uint64_t generation, std::shared_ptr<StatusBarActivationHold> hold);
    bool IsStatusBarAppNameCentered(HMONITOR, const snowdesktop::StatusBarSettings&) const;
    using StatusBarMenuCommandHandler = std::function<bool(UINT, std::vector<snowdesktop::modern_menu::Item>&)>;
    using StatusBarMenuTracker = std::function<UINT(HMENU, const StatusBarMenuCommandHandler&)>;
    void ShowStatusBarContextMenu(snowdesktop::StatusBarAction, HWND, RECT, HMONITOR,
        const std::function<bool()>& current, const std::function<void()>& keyboardFocusReturn,
        const StatusBarMenuTracker& track = {}, std::function<void()>* deferredCommand = nullptr);
    void CancelPendingStatusBarActivation();
    void CancelStatusBarActivation(HMONITOR monitor = nullptr, bool immediate = true);
    snowdesktop::TrayDragFeedback MakeStatusBarTrayDragFeedback();
    /** @brief 将已重算的预留区域应用到现有 Dock 容器。 */
    bool SynchronizeDockContainerAreas();
    DockContainer* GetDockContainer() const;
    void RefreshBarMonitorRoles();
    BarMonitorRole BarRoleForMonitor(HMONITOR monitor) const;
    DockMonitorLayout DockLayoutForMonitor(HMONITOR monitor) const;
    int DockWindowEffectForMonitor(HMONITOR monitor) const;
    bool HasDockWindowAnimation() const;
    bool HasDockLaunchAnimation() const;
    DockContainer* GetDockContainerAtPoint(POINT point) const;
    void InvalidateDockContainers();
    bool IsBarWidgetPlacementDrag(bool& dockEligibilityConfirmed) const;
    bool CanDockLuaWidget(const DesktopWidget& widget) const;
    bool CanCombineDockWidgets(const std::wstring& sourceId, const std::wstring& targetId,
        const snowdesktop::lua_stack::MemberDrag* memberDrag) const;
    bool CommitDockWidgetStack(const std::wstring& sourceId, const std::wstring& targetId,
        const snowdesktop::lua_stack::MemberDrag* memberDrag, std::optional<bool> shortcutChoice);
    bool SplitDockWidgetStack(const std::wstring& stackId, const std::wstring& memberId);
    void SyncBarWidgetRuntime();
    void CollectStatusOrderEntries(const DesktopWidget& widget, std::vector<std::wstring>& entries) const;
    void TrackBarWidgetReveal();
    bool UpdateBarWidgetReveal();
    bool StopBarWidgetRevealTracking();
    void UpdateBarWidgetPointerDrop();
    void PreviewDockStackMemberRemoval(const snowdesktop::lua_stack::MemberDrag* removal);
    void RestoreDesktopAfterBarWidgetDrag();
    void ShowBarWidgetDropHint(POINT point);
    std::vector<HMONITOR> BarWidgetMonitors(bool dock) const;
    int BarWidgetAvailableRoles(const std::vector<HMONITOR>& monitors) const;
    std::vector<const DesktopWidget*> GetBarWidgets(HMONITOR monitor, bool dock) const;
    const DesktopWidget* ResolveDockWidgetContent(const DesktopWidget& widget) const;
    int MeasureDockWidgetLength(const DesktopWidget& widget, HMONITOR monitor,
        int thickness, unsigned dpi, bool vertical) const;
    std::vector<snowdesktop::DockWidgetItem> GetDockWidgetItems(
        HMONITOR monitor, int thickness, unsigned dpi, bool vertical) const;
    void DrawDockWidgetItem(ID2D1DeviceContext* context, const snowdesktop::DockWidgetItem& item,
        RECT bounds, HMONITOR monitor, unsigned dpi, bool vertical);
    std::vector<snowdesktop::StatusBarWidgetItem> GetStatusBarWidgetItems(
        HMONITOR monitor, bool merged, UINT dpi, int height);
    std::optional<std::string> AvailableBarChoice(const DesktopWidget& widget, bool dock,
        int visibility, std::string_view requested = {}) const;
    void MigrateStatusReadouts();
    void QueueStatusReadoutChanges(const snowdesktop::StatusBarSettings& previous,
        const snowdesktop::StatusBarSettings& requested);
    void ApplyStatusReadoutChanges(unsigned toggles, unsigned scopes, bool upgrading);
    bool applyingReadoutChanges_ = false;
    unsigned readoutLayoutGeneration_ = 0;
    bool readoutLayoutOwned_ = false;
    void RefreshBarWidgetPresentation();
    void QueueBarWidgetRefresh(const std::wstring& id, bool dock);
    void RefreshDockWidgetContent(const std::unordered_set<std::wstring>& changed);
    std::optional<snowdesktop::BarWidgetDropTarget> FindBarWidgetDropTarget(
        const std::wstring& id, POINT desktopPoint,
        const snowdesktop::lua_stack::MemberDrag* memberDrag = nullptr,
        snowdesktop::BarWidgetDropCapabilities* guides = nullptr, bool occluded = false,
        bool dockEligibilityConfirmed = false) const;
    bool PreviewDesktopBarWidgetDrop(std::wstring id, POINT point,
        const snowdesktop::lua_stack::MemberDrag* memberDrag = nullptr,
        bool dockEligibilityConfirmed = false);
    bool DropDesktopWidgetOnBar(const snowdesktop::BarWidgetDropTarget& target, POINT screen,
        const snowdesktop::lua_stack::MemberDrag* memberDrag, bool fromBar = false);
    bool CommitBarWidgetDrop(const std::wstring& id, const snowdesktop::BarWidgetDropTarget& target,
        const snowdesktop::lua_stack::MemberDrag* memberDrag = nullptr, std::optional<bool> shortcutChoice = {}, bool fromBar = false);
    void CompleteStatusBarLeadingWidgetOrder(std::vector<std::string>& order,
        std::wstring_view except = {}) const;
    void UpdateBarWidgetStatusOrder(std::wstring_view id, const snowdesktop::BarWidgetDropTarget* target,
        std::span<const std::wstring> removedEntries = {});
    std::optional<GridCell> FindBarWidgetDesktopDropCell(const std::wstring& id, POINT desktopPoint,
        bool detaching = false) const;
    std::optional<GridCell> FindBarWidgetReturnCell(const DesktopWidget& widget,
        std::optional<POINT> desktopPoint, std::optional<GridSpan> span = {});
    std::wstring FindBarWidgetDesktopStackTarget(const std::wstring& id, POINT point,
        const snowdesktop::lua_stack::MemberDrag* memberDrag = nullptr) const;
    void SetBarWidgetDesktopDropPreview(std::optional<GridCell> cell, std::wstring stackTarget = {},
        bool presentImmediately = false);
    bool RemoveBarWidgetPlacement(const std::wstring& id, std::optional<GridCell> desktopCell,
        std::optional<POINT> desktopPoint = {}, bool fromDockMember = false);
    void SetBarWidgetDropTarget(std::optional<snowdesktop::BarWidgetDropTarget> target,
        snowdesktop::BarWidgetDropCapabilities guides = {});
    void ShowBarWidgetMenu(const std::wstring& id, HWND owner, POINT screen, RECT bounds);
    LuaWidgetBarPopupAnchor GetBarWidgetPopupAnchor(HWND source, HMONITOR monitor, POINT screen, RECT bounds) const;
    bool RouteBarWidgetPointer(HWND source, UINT message, WPARAM keys, POINT screen,
        std::wstring_view hit, RECT bounds, RECT visibleBounds = {});
    bool RouteDockBarWidgetPointer(HWND source, UINT message, WPARAM keys, POINT desktop);
    std::optional<snowdesktop::DockWidgetInsertionPreview> GetDockWidgetInsertionPreview(HMONITOR monitor) const;
    RECT BarWidgetDropMarker() const;
    void InvalidateDockRects(BOOL erase = FALSE, bool immediate = true, bool widgetAxis = false);
    /** @brief 在当前输入消息内同步呈现已失效的桌面指针反馈。 */
    void PresentDesktopPointerUpdate();
    /** @brief 同步呈现桌面拖动及浮动 Dock 指针反馈。 */
    void PresentPointerInteractionFrame(
        bool dragPreviewAlreadySynced = false);
    bool IsDraggingOnGridOutsideSettledPopup() const;
    void ResetPointerInteractionDamage();
    bool CollectPointerInteractionBounds(RECT& bounds);
    void PresentFloatingDockPointerHosts(
        const void* previousHoverOwner, bool presentAll);
    bool CreateDragPreviewWindow();
    void DestroyDragPreviewWindow();
    void HideDragPreviewWindow();
    void ResetDragPreviewCompositionResources();
    HRESULT CreateOrResizeDragPreviewCompositionSurface(
        UINT width, UINT height);
    bool RenderDragPreviewCompositionFrame(
        const RECT& desktopBounds, bool pendingFile);
    void PresentDragPreviewWindow(RECT contentBounds, bool pendingFile);
    void SyncDragPreviewWindow();
    void SetNativeWidgetDropPreview(RECT screen = {}, bool stack = false);
    // Tray pointer capture reuses the desktop/Dock presentation window without
    // manufacturing an Item or starting a desktop/OLE drag session.
    bool BeginTrayDragPreview(HWND captureOwner, const snowdesktop::tray::Icon& icon,
        POINT screen, UINT iconSizePx);
    void UpdateTrayDragPreview(POINT screen, bool accepted);
    void EndTrayDragPreview();
    void SyncTrayDragPreviewWindow();
    bool RenderTrayDragPreviewFrame();
    void ApplyDragPreviewLayerPolicy();
    bool NativeLandingPreviewActive() const;
    HWND LowestDesktopBandApplicationWindow() const;
    bool IsOtherApplicationAtPoint(POINT screenPoint) const;
    bool IsDragPresentationOnlyWindow(HWND window) const;
    HWND ResolveWindowBelowDragPreviewAt(
        POINT screenPoint, HWND draggedInput = nullptr) const;
    void PrepareDockBackdropForDragTransition();
    bool CreateFloatingDockWindow(PersistentDockHost& host);
    void DestroyFloatingDockWindow();
    void DestroyPersistentDockHost(PersistentDockHost& host);
    PersistentDockHost* FindPersistentDockHost(HWND hwnd);
    const PersistentDockHost* FindPersistentDockHost(HWND hwnd) const;
    PersistentDockHost* FindPersistentDockHost(
        DockContainer* container);
    const PersistentDockHost* FindPersistentDockHost(
        const DockContainer* container) const;
    bool IsPersistentDockHostWindow(HWND hwnd) const;
    bool IsPersistentDockBackdropWindow(HWND hwnd) const;
    bool IsDockHostedByPersistentHost(
        const DockContainer* container) const;
    bool IsPersistentDockHostPromoted(
        const PersistentDockHost& host) const;
    bool IsPersistentDockHostEffectivelyFloating(
        const PersistentDockHost& host) const;
    bool ShouldShowPersistentDockHost(
        const PersistentDockHost& host) const;
    /** @brief 判断该屏桌面带 Dock 当前是否被全屏源或覆盖式最大化应用完全遮挡。 */
    bool IsPersistentDockDesktopBandOccluded(
        const PersistentDockHost& host) const;
    /**
     * @brief 在识别到唤起或取消唤起的时刻按当时的遮挡状态决定动画会话。
     *
     * Reveal：被遮挡时先隐藏被遮挡的桌面带窗口对，再走边缘唤出动画；
     * Dismissal：仍被遮挡时保持会话走收起动画，遮挡已消失则立即退出会话，
     * 按普通方式回落，不回放唤起时的决定。
     */
    bool EnterOccludedFloatingPresentation(
        PersistentDockHost& host,
        snowdesktop::floating_dock_rules::OccludedFloatingTransition transition);
    bool IsDockContainerInteractionVisible(
        const DockContainer* container) const;
    bool IsDockContainerPromoted(
        const DockContainer* container) const;
    bool IsDockContainerEffectivelyFloating(
        const DockContainer* container) const;
    bool IsSelectedPersistentDockHostPromoted() const;
    bool HasPromotedDockHosts() const;
    bool IsPointOnPromotedDock(POINT point) const;
    bool IsPointInPromotedDockLayer(POINT point) const;
    void RefreshFloatingDockVisibilityState();
    void SelectPersistentDockHost(PersistentDockHost* host);
    /** @brief 为每个启用 Dock 的显示器同步一个常驻顶层 Host。 */
    bool SyncPersistentDockHosts();
    /** @brief 选择指定显示器的常驻 DockHost，不迁移其窗口或合成资源。 */
    bool SyncPersistentDockHost(
        HMONITOR preferredMonitor = nullptr);
    /** @brief 根据桌面隐藏与悬浮状态显示或缓存所有常驻 DockHost。 */
    void UpdatePersistentDockHostVisibility();
    void UpdatePersistentDockHostVisibility(
        PersistentDockHost& host);
    void ApplyMergedDockPresentationFrame(PersistentDockHost& host);
    void ResetMergedDockPresentation(PersistentDockHost& host);
    void ShowFloatingDock(
        HMONITOR preferredMonitor = nullptr,
        DockRevealSource source = DockRevealSource::AssociatedSurface,
        bool finishPopupRelease = false);
    bool FullscreenBlocksDockReveal(DockRevealSource source, HMONITOR monitor) const;
    bool EnsureFloatingDockVisibleForAssociatedSurface(
        POINT anchorScreen, HMONITOR* deferredPopupPromotion = nullptr);
    void PresentDockForCollectionPopup();
    HWND KeepDockTopmostForAction(const RECT& anchorScreen, bool retainPromotion = true);
    void ReleaseTemporaryDockActionPromotion();
    void RefreshFloatingDockPromotionInput(PersistentDockHost& host, bool requestFocus = false,
        bool nativePointerInput = false);
    void RefreshFloatingDockPromotionInputs(bool requestFocus = false);
    bool ObserveDockPromotionActivation(HWND foreground);
    void CloseFloatingDock(
        FloatingDockCloseFocusPolicy focusPolicy =
            FloatingDockCloseFocusPolicy::RestorePrevious);
    void CloseFloatingDock(
        PersistentDockHost& host,
        FloatingDockCloseFocusPolicy focusPolicy =
            FloatingDockCloseFocusPolicy::RestorePrevious);
    void CloseAllFloatingDocks(
        FloatingDockCloseFocusPolicy focusPolicy =
            FloatingDockCloseFocusPolicy::RestorePrevious);
    /** @brief 将常驻 DockHost 降回桌面层后执行动作。 */
    void CloseFloatingDockThen(
        std::function<void()> action,
        FloatingDockCloseFocusPolicy focusPolicy =
            FloatingDockCloseFocusPolicy::RestorePrevious);
    void CloseAllFloatingDocksThen(
        std::function<void()> action,
        FloatingDockCloseFocusPolicy focusPolicy =
            FloatingDockCloseFocusPolicy::RestorePrevious);
    bool EnsureFloatingDockInputWindow();
    void BeginFloatingDockKeyboardSession(bool deliberateFullscreenExit = false);
    void RefocusFloatingDockKeyboardSession(bool deliberateFullscreenExit = false);
    void EndFloatingDockKeyboardSession(
        FloatingDockCloseFocusPolicy focusPolicy);
    void RestoreInteractionInputFocus(bool pointerPress = false);
    HWND ResolveDockSemanticForegroundWindow();
    void ToggleFloatingDock();
    void ApplyFloatingDockHotkey();
    void SetNativeExternalDragReveal(bool active);
    void UnregisterFloatingDockHotkey();
    bool StartFloatingDockEdgeSwipeMouseMonitor();
    void StopFloatingDockEdgeSwipeMouseMonitor();
    static LRESULT CALLBACK FloatingDockEdgeSwipeMouseHookProc(
        int code, WPARAM message, LPARAM data);
    bool UpdatePassiveDragRevealHosts(
        POINT cursorScreen);
    void UpdateFloatingDockEdgeSwipe();
    bool DismissMergedDockBackground(PersistentDockHost& host, POINT desktopPoint, POINT screenPoint);
    DockContainer* SelectFloatingDockContainerAtCursor() const;
    DockContainer* SelectFloatingDockContainerForMonitor(
        HMONITOR monitor) const;
    RECT CalculateFloatingDockStableSourceRect(
        const PersistentDockHost& host) const;
    void UpdateFloatingDockWindowBounds(
        bool immediatePresent = true);
    void UpdateFloatingDockWindowBounds(
        PersistentDockHost& host,
        bool immediatePresent = true,
        bool forceRegionRefresh = false,
        bool refreshUnchangedContent = true);
    void InvalidateFloatingDockWindow(bool immediate = false);
    void InvalidateFloatingDockWindow(
        PersistentDockHost& host,
        bool immediate = false);
    bool ApplyFloatingDockWindowRegion(PersistentDockHost& host,
        const DockContainer::VisualFootprint& footprint);
    void InvalidatePersistentDockHosts(bool immediate = false);
    HRESULT CreateOrResizeFloatingDockCompositionSurface(
        PersistentDockHost& host,
        ComPtr<IDCompositionSurface>& frameSurface);
    void ResetFloatingDockCompositionResources(
        PersistentDockHost& host);
    void RecoverFloatingDockCompositionFailure(
        PersistentDockHost& host,
        const wchar_t* stage, HRESULT hr,
        bool preserveExistingFrame = false);
    bool RenderFloatingDockCompositionFrame(
        PersistentDockHost& host);
    void PaintFloatingDockWindow(
        PersistentDockHost& host, HWND hwnd);
    POINT FloatingDockClientToDesktop(
        const PersistentDockHost& host,
        POINT point) const;
    bool IsAnyPersistentDockHostPainting() const;
    bool IsCollectionPopupHostedByFloatingWindow() const;
    bool IsLuaPanelHostedByFloatingWindow() const;
    bool ShouldShowFloatingPopupWindow() const;
    RECT CalculateFloatingPopupWindowBounds(RECT& reservedCollection) const;
    RECT GetFloatingCollectionPopupRegion() const;
    bool IsOutsideCapturedPopupPanel(POINT screenPoint) const;
    bool StartFloatingPopupOutsideClickMonitor();
    void StopFloatingPopupOutsideClickMonitor();
    void AdvanceFloatingPopupContentGeneration();
    void HandleFloatingPopupExternalPointerDown(
        std::uint32_t generation,
        std::uint64_t screenPointPayload);
    static LRESULT CALLBACK FloatingPopupMouseHookProc(
        int code, WPARAM message, LPARAM data);
    bool CreateFloatingPopupWindow();
    bool WarmFloatingPopupResources();
    void DestroyFloatingPopupWindow();
    HRESULT SyncFloatingPopupCompositionRootZOrder();
    void ResetFloatingPopupCompositionResources();
    void RecoverFloatingPopupCompositionFailure(
        const wchar_t* stage, HRESULT hr);
    void UpdateFloatingPopupWindowBounds(
        bool immediatePresent = true,
        bool refreshStableContent = true);
    void PresentFloatingPopupPointerFrame(
        bool dragPreviewAlreadySynced);
    void ApplyFloatingPopupLayerPolicy();
    /** @brief 创建、同步或移除集合弹窗窗口下方的原生毛玻璃层。 */
    void UpdateCollectionPopupBackdrop(bool submit = true);
    /** @brief 将集合弹窗当前开关动画变换同步到原生毛玻璃层。 */
    void ApplyCollectionPopupBackdropAnimationFrame(bool submit = true);
    void InvalidateFloatingPopupWindow(
        bool immediatePresent = false);
    void RequestCollectionPopupResizePresentation(bool animating);
    HRESULT EnsureFloatingPopupCompositionRoot();
    HRESULT PrepareFloatingStackIndicatorComposition(SIZE size);
    bool RenderFloatingPopupCompositionFrame();
    bool PresentFloatingPopupComposition();
    void SuspendFloatingPopupPresentation();
    void PreserveFloatingPopupDragCapture();
    void PaintFloatingPopupWindow(HWND hwnd);
    POINT FloatingPopupClientToDesktop(POINT point) const;
    int GetGridPageItemIconSize(const GridPage& page) const;
    GridPage ResolveDockSizingPage(const GridPage& page) const;
    int GetDockPageItemIconSize(const GridPage& page) const;
    int GetDockPageEdgeMargin(const GridPage& page, bool vertical) const;
    snowdesktop::dock_drop_model::Services DockDropServices();
    DropReceipt CommitDockDrop(const std::vector<Item*>& sourceItems, Container* origin,
        DockContainer* targetDock, size_t insertIndex, int mods,
        DWORD allowed = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK,
        std::optional<DockEntrySection> section = {}, std::optional<std::uint64_t> selectionRevision = {});
    snowdesktop::dock_desktop_return::Services DockDesktopReturnServices() const;
    std::vector<snowdesktop::dock_desktop_return::Landing> PlanDockDesktopReturn(
        const std::vector<Item*>& sourceItems, GridCell target) const;
    bool MoveDockItemsToDesktop(const std::vector<Item*>& sourceItems, GridCell targetCell,
        std::optional<std::uint64_t> selectionRevision = {}, const DesktopInsertionTarget* insertion = nullptr);
    void RestoreDockEntriesToDesktop();
    void ShowDockActionResult(HMONITOR monitor, const wchar_t* text);
    bool AddMaterializedItemsToDock(
        const std::vector<std::wstring>& createdPaths,
        size_t insertIndex, bool keepOnDesktop = false, std::optional<DockEntrySection> section = {},
        std::optional<std::uint64_t> selectionRevision = {}, HMONITOR duplicateHintMonitor = nullptr);
    void SelectDockDropResults(const std::vector<DockEntry>& destinations,
        std::optional<std::uint64_t> selectionRevision);
    bool CanPinExistingDesktopPaths(const std::vector<std::wstring>& paths) const;
    bool AreDesktopContentPaths(const std::vector<std::wstring>& paths) const;
    DragSourceList DesktopFileSources(const std::vector<std::wstring>& paths) const;
    bool PinDockEntries(const std::vector<DockEntry>& additions, size_t insertIndex,
        const snowdesktop::dock_drop_model::Services& services,
        std::optional<std::uint64_t> selectionRevision, HMONITOR monitor);
    bool PinMovedDesktopFiles(const std::vector<std::wstring>& paths, size_t insertIndex,
        std::optional<DockEntrySection> section, std::optional<std::uint64_t> selectionRevision,
        HMONITOR monitor = nullptr);
    bool IsDockContentWidget(const DesktopWidget& widget) const;
    bool UsesWidgetContentStorage(const DesktopWidget& widget) const;
    std::unordered_set<std::wstring> StoredDesktopIconKeys() const;
    bool NativeStorageActive() const noexcept
    {
        return generalSettings_.nativeStorageWidgetsEnabled && !customDesktopVisible_ &&
            !generalSettings_.softwareDesktopEnabled;
    }
    bool IsStoredDragSource(const DragSourceList& sources) const;
    bool IsDockFileDrag(const DragSourceList& sources) const;
    bool CanReturnDesktopIcons(const DragSourceList& sources) const;
    bool ReturnDesktopIcons(const DragSourceList& sources, POINT screenPoint);
    bool IsNativeDockDropAt(POINT point, const DragSourceList& sources) const;
    std::wstring NativeDockDropHint(POINT point, DWORD modifiers) const;
    void PlaceNativeDropIcons(std::vector<std::wstring> paths, POINT screenPoint);
    bool CommitNativeDockFileDrop(const DragSourceList& sources, DropAction action, POINT screenPoint);
    void CompleteDockFileMove(const DragSourceList& sources, const std::vector<std::wstring>& paths);
    void ContinueDockContentMigration();
    std::wstring ActiveDesktopContentDirectory() const;
    bool RecoverDesktopContentReferences(bool completeRead);
    bool UpdateDesktopContentAddress(const std::wstring& oldKey, const std::wstring& destination,
        bool& usageChanged);
    void RebindDesktopContentPath(const std::wstring& oldKey, const std::wstring& destination, bool& usageChanged,
        std::optional<std::string> capturedIdentity = std::nullopt);
    void FollowDesktopFileMoves(const snowdesktop::ShellFileOperationResult& result);
    bool IsStoredDesktopContentPath(const std::wstring& path) const;
    using DockMiddleClickEntry = std::pair<DockEntryType, std::wstring>;
    std::optional<DockMiddleClickEntry> DockMiddleClickEntryAtPoint(const DockContainer& dock, POINT point) const;
    void OpenDockMiddleClickEntry(const DockMiddleClickEntry& entry, POINT point);
    void BeginDockMiddleClick(DockContainer& dock, POINT point, WPARAM buttons);
    void FinishDockMiddleClick(POINT point, WPARAM buttons);
    bool LaunchDesktopItem(
        size_t itemIndex, bool animateDockLaunch = false, bool allowDockTray = true);
    std::shared_ptr<snowdesktop::tray::Service> EnsureDockTrayService();
    size_t DockTrayTargetCount(size_t itemIndex);
    bool IsDockCollectionPopup() const;
    bool IsDockCollectionLaunchSource(std::uint32_t generation) const;
    bool TryActivateDockCollectionTray(size_t itemIndex, POINT point, bool closeAfterLaunch,
        std::optional<std::uint32_t> collectionGeneration = {});
    bool TryActivateDockTray(const DockAppIdentity& identity, size_t itemIndex,
        std::optional<RECT> dockAnchor = {}, std::optional<POINT> collectionPoint = {},
        bool closeCollectionAfterLaunch = false, std::optional<std::uint32_t> collectionGeneration = {});
    snowdesktop::tray::ActivationDelivery ActivateDockTrayTarget(const snowdesktop::tray::Icon& target,
        const DockAppIdentity& identity, size_t itemIndex, RECT anchor, bool context,
        bool animateDockLaunch);
    /** @brief Open a path, honoring its shortcut, manifest and compatibility elevation marks. */
    bool LaunchPathWithShortcutPolicy(
        HWND owner, const std::wstring& path);
    bool StartDockLaunchBounce(size_t itemIndex);
    float GetDockLaunchBounceOffset(
        size_t itemIndex, int iconSize, HMONITOR monitor = nullptr) const;
    float GetDockLaunchPulseScale(size_t itemIndex, HMONITOR monitor = nullptr) const;
    void ApplyAnimationPreferences(bool systemChanged = false);
    std::vector<RECT> GetDockWindowTransitionOcclusionRects(const RECT& dockAnchor, bool showDesktop) const;
    void OnDockLaunchBounceTimer();
    void InvalidateDockLaunchBounceRects();
    bool ActivateOrToggleDockItem(size_t itemIndex,
        std::optional<snowdesktop::dock_window_rules::DockClickAction>
            pressedAction = std::nullopt,
        HWND pressedTarget = nullptr,
        std::optional<RECT> pressedAnchorScreen =
            std::nullopt);
    bool ActivateOrToggleDockWindow(HWND window,
        std::optional<snowdesktop::dock_window_rules::DockClickAction>
            pressedAction = std::nullopt,
        HWND pressedTarget = nullptr,
        std::optional<RECT> pressedAnchorScreen = std::nullopt);
    void CancelDockDocumentSelection();
    void QueueDockDocumentSelection(HWND proxy, HWND frame);
    std::optional<RECT> ResolveDockThumbnailTransitionAnchor(HWND window,
        std::optional<RECT> requestedAnchor, bool restoring) const;
    void ActivateDockWindowFromPreview(HWND window);
    void ActivateDockWindowFromPreviewAnimated(HWND window);
    HWND DockPreviewCloakSource(HWND window) const;
    void RecoverDockWindowFromPreview(HWND window);
    void ObserveDockCloakAfterActivation(HWND window);
    void ActivateOrToggleDockTaskWindow(HWND window, RECT anchorScreen);
    struct DockWindowActivationOutcome
    {
        bool restored = false;
        bool foreground = false;
        bool responsive = false;
    };
    DockWindowActivationOutcome RequestDockWindowActivation(
        HWND target, bool wasMinimized, bool continuingRestore = false);
    bool StartDockRestore(HWND target, RECT anchor, HWND keepBelow);
    void ObserveDockActivationSelection(HWND window, DWORD eventTime, bool press);
    DockWindowActivationOutcome ActivateDockWindowAfterShow(
        HWND target, bool wasMinimized);
    void BeginDockWindowActivationObservation(
        HWND target, bool awaitingRestore);
    void UpdateDockWindowActivationObservation(
        HWND target,
        const DockWindowActivationOutcome& outcome);
    void CancelDockWindowActivationObservation(HWND target);
    void CancelAllDockWindowActivationObservations();
    void OnDockWindowActivationObservationTimer(
        snowdesktop::UiScheduleToken token);
    void HandleDockWindowRestoreTransition(
        HWND window,
        DockWindowRestoreTransitionPhase phase);
    void UpdateDockWindowActivationState(
        HWND target, bool restored, bool foreground);
    bool HandleDockClickRelease(POINT point);
    void ToggleWindowsStartMenu(DockContainer* dock);
    void UpdateDockStartMenu();
    bool IsDockStartMenuActive(HMONITOR monitor = nullptr) const;
    DockAppIdentity ResolveDockAppIdentity(size_t itemIndex, bool* pending = nullptr);
    void InvalidateDockShellMetadata();
    void PruneDockShellMetadata();
    static DockAppIdentity ReadDockAppIdentity(const std::wstring& path);
    std::wstring GetDockWindowAppUserModelIdAsync(HWND window, bool* pending = nullptr);
    snowdesktop::dock_refresh_cache::Cache<std::wstring, HWND> dockWindowAppIds_;
    snowdesktop::dock_refresh_cache::Cache<bool, HWND> dockTaskbarMembership_;
    DockWindowVisualState GetDockWindowVisualState(size_t itemIndex) const;
    void RefreshDockForegroundState();
    void HandleDockShellHook(WPARAM event, HWND window);
    void PruneDockWindowAttention(HWND acknowledgedWindow = nullptr);
    void HandleDockWindowListChanged(HWND window, DWORD event);
    bool IsDockTaskWindowForPresentation(HWND window);
    void RetireDockWindowTitle(HWND window);
    void UpdateDockWindowTitleGeometry();
    void RefreshDockRunningWindows(bool invalidateChanged = true,
        HWND preferredWindow = nullptr);
    void RefreshDockTaskThumbnails();
    bool AdvanceDockRunningAnimations(double nowMilliseconds);
    void SendDockWindowCloseRequest(HWND window);
    std::vector<DockWindowPreviewItem> CollectDockWindowPreviewItems(
        const DockAppIdentity& identity,
        bool includeCloaked = false,
        bool preferTaskbarDocumentProxies = true,
        HMONITOR runningAreaMonitor = nullptr);
    HMONITOR DockRunningAreaMonitor(HMONITOR windowMonitor) const;
    void CloseDockWindowFromPreview(HWND window);
    void CloseDockApplicationWindows(
        const DockAppIdentity& identity);
    bool ResolveDockWindowPreviewTarget(
        POINT clientPoint, DockWindowPreviewTarget& target);
    void UpdateDockWindowPreview(POINT clientPoint);
    void OnDockWindowPreviewHoverTimer();
    bool TryOpenDockWindowPicker(POINT clientPoint, bool byTouch = false);
    void ShowDockWindowPreview(DockWindowPreviewTarget target, POINT clientPoint,
        const std::vector<DockWindowPreviewItem>& previewItems, bool byTouch = false);
    void RefreshDockWindowPreviewItems();
    void HideDockWindowPreview();
    void DismissDockWindowPreviewUntilLeave();
    /** @brief 根据当前指针所在窗口清理不应继续显示的桌面悬浮状态。 */
    void ReconcileDesktopHoverState(
        snowdesktop::desktop_hover_rules::ReconcileMode mode =
            snowdesktop::desktop_hover_rules::ReconcileMode::DeactivateOnly);
    void StartDockForegroundMonitor();
    void StopDockForegroundMonitor();
    void UpdateDockExternalMinimizeTargets();
    void ApplyRuntimeModulePolicy();
    bool HandleDockExternalMinimize(HWND window, DWORD deadline);
    void PrepareDockWindowMinimize(HWND window, const wchar_t* origin, DWORD deadline = 0);
    void HandleDockForegroundInteractionChanged(HWND window, DWORD eventTime);
    void UpdateSystemShowDesktopLayerGuard(bool preparingClassicDesktop = false);
    bool IsShellDesktopForegroundWindow(HWND window) const;
    bool IsSystemTaskbarHookRequired(const DockSettings& settings) const;
    PersonalizationSettings ResolveSystemTaskbarDynamicAppearance(
        const SystemTaskbarDynamicRule& rule) const;
    void RefreshWindowObservations();
    static constexpr UINT kDesktopBackdropMovementMessage = WM_APP + 98;
    void QueueDesktopBackdropMovement(HWND window, DWORD eventTime);
    void DispatchDesktopBackdropMovement();
    bool CanRefreshDesktopBackdrop(HWND desktop) const;
    void RefreshExposedDesktopBackdrop(HWND desktop,
        std::unordered_map<HWND, RECT> occluders);
    void PresentDesktopBackdropExposure(HWND desktop,
        std::span<DesktopBackdropCompositor::BackdropExposure> exposure,
        std::optional<DWORD> eventAgeMs = std::nullopt);
    bool RefreshSystemTaskbarShellUiState();
    std::optional<HWND> ObservedFullscreenSource(HMONITOR monitor) const;
    std::optional<snowdesktop::fullscreen::WindowSnapshot> RecheckFullscreenSource(HMONITOR monitor) const;
    bool RefreshSystemTaskbarAppearance(
        bool forceWindowScan = false,
        bool skipUnchangedWindowState = false,
        bool observedThisTick = false);
    void RestartSystemTaskbarShellVisibilityDetectors();
    static void CALLBACK DockForegroundWinEventProc(HWINEVENTHOOK hook, DWORD event,
        HWND window, LONG objectId, LONG childId, DWORD eventThread, DWORD eventTime);
    void LoadDockUsageStats();
    void SaveDockUsageStats() const;
    void RecordDockItemUsage(size_t itemIndex);
    bool IsDockUsageEligibleItem(const DesktopItem& item) const;
    bool RemoveDockDragOutItems(const std::vector<Item*>& sourceItems);
    bool RemoveDockMappingAt(size_t entryIndex);
    std::optional<size_t> FindDesktopItemForDockRunningApp(
        const DockRunningAppInfo& running);
    struct DockRunningPinTarget
    {
        QuickNavigationAppEntry entry;
        DockAppIdentity identity;
        std::wstring folderPath;
    };
    struct DockRunningDragState;
    bool BeginDockRunningDrag(POINT point);
    void UpdateDockRunningDrag(POINT point);
    void CommitDockRunningDrag(POINT point, int mods);
    void ResetDockRunningDrag();
    bool IsDockRunningDragExplorer() const;
    void QueueDockRunningPin(std::shared_ptr<DockRunningDragState> state,
        snowdesktop::dock_running_drag::PinPosition position, int mods, unsigned retry);
    std::wstring GetDockRunningDragHint() const;
    void DrawDockRunningDragPreview(ID2D1DeviceContext* context, DockContainer* dock);
    static std::shared_ptr<DockRunningPinTarget> ReadDockRunningPinTarget(
        const DockRunningAppInfo& running, bool folder, const std::wstring& explorerName);
    bool PinDockRunningTarget(const std::wstring& runningKey,
        const DockRunningPinTarget& target, size_t insertIndex, std::optional<DockEntrySection> section = {},
        bool keepOnDesktop = false);
    void AdoptDockRunningPresentation(const std::wstring& runningKey, size_t itemIndex);
    std::vector<size_t> GetFrequentDockItemIndices();
    std::vector<size_t> GetFrequentDockItemIndices(const DockLayoutSettings& layout, HMONITOR monitor = nullptr);
    bool SuppressDesktopWidgetDragTargets() const;
    std::wstring GetDockDragOutRemovalHint(POINT point) const;
    bool FindDockReturnCell(std::unordered_set<std::wstring>& usedSlots,
        const std::wstring& preferredPageId, int startSlot, GridSpan span,
        GridCell& result);
    DropReceipt DropItemsIntoDockCollection(const ItemDrop& drop, DockEntryItem* targetItem);
    bool IsDockExclusiveItemKey(const std::wstring& key) const;
    bool IsDockExclusiveWidgetId(const std::wstring& id) const;
    snowdesktop::item_location::FolderTarget ResolveDockFolderTarget(
        const DockEntry& entry, bool* targetPending = nullptr, bool resolveNow = false) const;
    bool IsFolderDockEntry(const DockEntry& entry) const;
    size_t DockMainEntryCount() const;
    size_t DockFolderEntryCount() const;
    bool IsGroupedCollection(const DesktopWidget& widget) const;
    bool IsGroupedWidget(const DesktopWidget& widget) const;
    size_t FindCollectionGroupIndexForChild(const std::wstring& childId) const;
    size_t FindFileGroupIndexForChild(const std::wstring& childId) const;
    bool IsRecycleBinDockEntry(const DockEntry& entry) const;
    void NormalizeDockRecycleBinPosition();
    size_t FindWidgetIndexById(const std::wstring& id) const;
    /** @brief 显示设置窗口。 */
    void ShowSettingsWindow(
        snowdesktop::SettingsRoute route =
            snowdesktop::SettingsRoute::ForPage(
                snowdesktop::SettingsPage::General),
        bool activate = true);
    /** Treat the settings host and its owned XAML surfaces as an app window. */
    [[nodiscard]] bool IsSettingsApplicationWindow(
        HWND window) const noexcept;
    /** Initialize the application-lifetime settings state owner. */
    void InitializeSettingsController();
    void InitializeApplicationControl();
    snowdesktop::control::Value ApplicationControlLayout(bool includeDesktopItems = false) const;
    snowdesktop::control::Value HandleControlDesktopEdits(
        std::string_view method, const snowdesktop::control::Value& params);
    snowdesktop::control::ElementSnapshot ApplicationControlElements();
    snowdesktop::control::Value HandlePrivatePointer(std::string_view method, const snowdesktop::control::Value& params);
    snowdesktop::control::Value PrivatePointerState(bool trace) const;
    HWND PrivatePointerWindowAt(POINT point) const;
    bool OwnsPrivatePointerWindow(HWND window) const;
    void PresentPrivatePointer();
    snowdesktop::control::Value HandleApplicationControl(
        std::string_view method, const snowdesktop::control::Value& params);
    snowdesktop::control::Value HandleControlSettings(
        std::string_view method, const snowdesktop::control::Value& params);
    snowdesktop::control_settings::NativeWidgetSettingsState CaptureNativeWidgetSettings(std::wstring_view id);
    bool ApplyNativeWidgetSettings(const snowdesktop::control_settings::NativeWidgetSettingsState& expected,
        const snowdesktop::control_settings::NativeWidgetSettingsPatch& patch);
    bool NativeWidgetSearchAction(std::wstring_view id, const std::wstring& query);
    /** Release settings UI and services while their borrowed owners are alive. */
    void ShutdownSettingsInfrastructure() noexcept;
    /** Commit a validated layout backup on the application STA. */
    snowdesktop::SettingsActionResult CommitLayoutRestore(
        snowdesktop::winui::LayoutRestorePayload payload,
        std::function<void(snowdesktop::SettingsActionResult)> completion);
    snowdesktop::SettingsActionResult ReloadLayoutAndSynchronizeSettings(
        std::function<void(snowdesktop::SettingsActionResult)> completion = {});
    void ReloadLayoutStateFromDisk();
    bool SynchronizeReloadedLayoutSettings();
    void CompleteLayoutRestore(snowdesktop::SettingsActionResult result);
    snowdesktop::SettingsActionResult SetTemporaryGridInitialization(bool enabled);
    snowdesktop::SettingsActionResult ChangeDebugProfile(const snowdesktop::SettingsHostActions::Request& request);
    std::wstring GetActiveWidgetStoragePath() const;
    [[nodiscard]] static snowdesktop::AutoStartQueryResult QueryAutoStartState() noexcept;
    [[nodiscard]] snowdesktop::AutoStartApplyResult ApplyAutoStartEnabled(
        bool enabled);
    snowdesktop::SettingsActionResult OpenStoreUpdates();
    void PublishHomeAboutStatus();
    snowdesktop::settings::HomeAboutStatusPatch BuildHomeAboutStatus(std::uint64_t generation);
    [[nodiscard]] std::wstring BuildAnimationDiagnosticsStatus() const;
    /** @brief 尝试完成一个已经登记的设置窗口打开请求。 */
    void TryShowPendingSettingsWindow();
    void CompleteSettingsWindowOpen(const snowdesktop::SettingsRoute& route,
        std::uint64_t revision, bool shown);
    /** @brief 加载导航设置并应用（注册热键等）。 */
    void LoadNavigationSettingsAndApply();
    /** @brief 加载通用设置。 */
    void LoadGeneralSettingsAndApply();
    void EnsureScreenTimeTracker();
    void ApplyScreenTimeEnabled();
    void ObserveScreenTime();
    void RegisterScreenTimeNotifications(HWND window);
    void UnregisterScreenTimeNotifications();
    void HandleScreenTimePower(WPARAM wp, LPARAM lp);
    void HandleScreenTimeSession(WPARAM wp);
    void FlushScreenTime();
    void ApplyGameModeSettings();
    void ReclaimGameModeResourcesIfDue();
    void RefreshGameMode();
    void QueueGameModeFullscreenRefresh(HWND window);
    enum class GameModeTrigger { None, Shortcut, ListedGame, Fullscreen };
    void ToggleGameModeHotkey(UINT modifiers, UINT virtualKey);
    void ExitGameMode();
    RECT GameModePauseButtonAt(POINT point) const;
    void UpdateGameModePauseHover(std::optional<POINT> point);
    void HandleDesktopGameModeMaskClick(POINT point);
    void EnterExtremeGameMode();
    [[nodiscard]] GameModeTrigger GetAutomaticGameModeTrigger(HWND foreground);
    void ApplyGameModePresentation(GameModeTrigger trigger);
    void DrawGameModeMask(ID2D1DeviceContext* context, RECT bounds, UINT dpi,
        int contentTheme, bool label);
    /** @brief 按通用设置注册“切换桌面穿透”全局快捷键。 */
    void ApplyDesktopPassthroughHotkey();
    /** @brief 注销穿透快捷键并退出穿透状态。 */
    void UnregisterDesktopPassthroughHotkey();
    /** @brief 切换桌面及 Dock 的穿透状态，使输入交给动态壁纸。 */
    void ToggleDesktopPassthrough();
    /**
     * @brief 结束临时隐藏状态。
     * @param restoreDesktop 是否重新显示软件桌面窗口
     */
    void EndDesktopPassthrough(bool restoreDesktop = true);
    /** @brief 判断任一鼠标按钮是否仍按下。 */
    bool IsDesktopPassthroughPointerDown() const;
    /** @brief 应用软件桌面启用状态，并可选择持久化到通用设置。 */
    void SetSoftwareDesktopEnabled(bool enabled, bool persist);
    void SetSoftwareDesktopPresentation(bool enabled);
    void RetireDesktopSurfaceInput(bool includeStorage);
    void RevealSoftwareDesktopForDockDrag(POINT clientPoint);
    void RestoreDesktopAfterDockDrag();
    /** @brief 根据全局继承或快捷搜索覆盖项解析并应用主题。 */
    void ApplyQuickNavigationAppearance();
    /** @brief 根据全局继承或独立覆盖项解析集合组件与 Dock 弹窗主题。 */
    void ApplyCollectionPopupAppearance();
    /** @brief 将最新个性化设置同步到全部常驻 DockHost 并重建圆角区域。 */
    void ApplyPersistentDockHostAppearance();
    /** @brief 加载 Dock 设置。 */
    void LoadDockSettingsAndApply();
    /** @brief 从 Windows 读取任务栏系统设置并同步到软件配置。 */
    void SyncSystemTaskbarSettingsFromWindows();
    PersonalizationSettings ResolveSystemTaskbarAppearance(
        const DockSettings& settings) const;
    /** @brief 当前文字颜色是否为深色(黑字)。contentTheme==1 时为 true。 */
    bool IsLightContentTheme() const
    {
        return CurrentPersonalization().contentTheme == 1;
    }
    /** @brief 加载分类设置并刷新分类组件。 */
    void LoadCategorySettingsAndApply();
    /** @brief 应用语言切换并更新仍使用默认名称的组件。 */
    void ApplyLanguageChange();
    /** @brief 获取当前分类设置。 */
    const CategorySettings& GetCategorySettings() const { return categorySettings_; }
    /** @brief 获取三类滚动分类组件共用的分类标签条高度。 */
    float GetCategorizedWidgetTabHeight() const
    {
        return std::clamp(
            CurrentPersonalization().categorizedTabHeight,
            24.0f, 48.0f);
    }
    /** Application-owned appearance mirror, independent of settings UI. */
    const PersonalizationSettings& CurrentPersonalization() const noexcept
    { return personalizationSettings_; }
    PersonalizationSettings CurrentDockAppearance(HMONITOR monitor = nullptr) const;
    /** @brief 切换桌面图标可见性（双击空白处隐藏/恢复）。 */
    void ToggleDesktopIconsVisibility(bool automatic = false);
    void SetDesktopIconsHidden(bool hidden);
    bool IsDesktopPlacementDragActive() const;
    void RevealDesktopIconsForDrag();
    void RestoreDesktopIconsAfterDrag();
    void ObserveDesktopIdleHideInput(const MSG& message);
    void UpdateDesktopIdleHide();
    /** @brief 判断隐藏桌面时该点是否位于保留元素（组件/Dock）上。 */
    bool IsPointOnRetainedElement(POINT pt) const;
    /** @brief 判断当前打开的集合弹窗是否属于隐藏桌面时保留的元素。 */
    bool IsOpenPopupRetained() const;
    /** @brief 判断容器是否可在隐藏桌面时继续作为交互/拖放目标。 */
    bool IsRetainedContainer(const Container* container) const;
    /** @brief 隐藏桌面时是否存在保留元素（组件/Dock）。 */
    bool HasRetainedElements() const;
    /** @brief 显示隐藏状态提示文字。 */
    void ShowHiddenHint();
    /** @brief 清除隐藏状态提示。 */
    void ClearHiddenHint();
    /** @brief 显示添加组件操作提示。 */
    void ShowWidgetAddedHint();
    /** @brief 清除添加组件操作提示。 */
    void ClearWidgetAddedHint();
    /** @brief 注册快速导航热键。 */
    void ApplyNavigationHotkey();
    /** @brief 注销快速导航热键。 */
    void UnregisterNavigationHotkey();
    /** @brief 切换快速导航面板的打开/关闭状态。 */
    void ToggleQuickNavigation();
    /** @brief 打开快速导航面板。 */
    void OpenQuickNavigation(
        QuickNavigationInvocationSource source =
            QuickNavigationInvocationSource::Pointer,
        std::optional<POINT> invocationScreenPoint = std::nullopt);
    /** @brief 关闭快速导航面板。 */
    void CloseQuickNavigation(bool restoreDesktopFocus = true, bool returnKeyboardFocus = false);
    /** @brief 关闭动画完成后执行动作。 */
    void CloseQuickNavigationThen(
        std::function<void()> action);
    void CloseQuickNavigationThenLaunch(std::function<void()> launch);
    void CloseQuickNavigationThenRunAsAdministrator(const std::wstring& path);
    /** @brief 将快速导航动画的当前视觉状态同步到内容、毛玻璃和搜索框。 */
    void ApplyQuickNavigationAnimationFrame();
    void ConfigureQuickNavigationAnimation();
    void StopQuickNavigationAnimationTimeline();
    bool StartQuickNavigationResizeTimeline(std::uint64_t sampledAt);
    bool PaintQuickNavigationResizeLayer(ID2D1DeviceContext* context, POINT origin, bool chrome);
    void ClearQuickNavigationDeformation();
    bool ApplyQuickNavigationGenieFrame(float collapsed, float opacity);
    bool ApplyQuickNavigationAttractionFrame(float collapsed, float opacity);
    /** @brief 尝试由系统合成器自驱快速导航内容与毛玻璃动画。 */
    bool StartQuickNavigationCompositionAnimation();
    /** @brief 动画结束后释放快速导航窗口和临时数据。 */
    void FinalizeCloseQuickNavigation();
    /** @brief 创建快速导航窗口。 @return 成功返回 true */
    bool CreateQuickNavigationWindow();
    /** @brief 销毁快速导航窗口。 */
    void DestroyQuickNavigationWindow();
    void DestroyQuickNavigationSearchEdit();
    /** @brief 计算并设置快速导航窗口的位置。 */
    void PositionQuickNavigationWindow(bool present = true);
    /** @brief 在动画路径区域与最终面板区域之间切换原生窗口裁剪。 */
    void UpdateQuickNavigationWindowRegion(bool expanded);
    /** @brief 根据当前主题创建、同步或移除快捷导航原生毛玻璃层。 */
    void UpdateQuickNavigationBackdrop();
    /** @brief 同步切换快捷导航窗口族所在的 Z 序带。 */
    void SetQuickNavigationTopmost(bool topmost);
    /** @brief 使快速导航窗口失效并触发重绘。 */
    void InvalidateQuickNavigationWindow(
        bool immediate = false);
    /** @brief 创建或调整快捷导航 DComp 表面大小。 @return S_OK 成功，否则为 HRESULT 错误码 */
    HRESULT CreateOrResizeQuickNavCompositionSurface();
    /** @brief 重置快捷导航 DComp 表面与缓存（设备丢失或尺寸变化时调用）。 */
    void ResetQuickNavCompositionResources();
    /** @brief 快捷导航 DComp 渲染失败后重置表面并安排一次恢复重绘。 */
    void RecoverQuickNavCompositionFailure(const wchar_t* stage, HRESULT hr);
    /** @brief 创建/重建快捷导航 DirectWrite 文本格式（DPI 变化时调用）。 */
    void EnsureQuickNavTextFormats();
    /** @brief 绘制快捷导航窗口内容。 @param hwnd 窗口句柄 */
    void PaintQuickNavigationWindow(HWND hwnd);
    enum class QuickNavigationPaintPart { All, Chrome, Content };
    void DrawQuickNavigationSurface(ID2D1DeviceContext* context,
        QuickNavigationPaintPart part = QuickNavigationPaintPart::All);
    snowdesktop::native_component_preview::Result ExportThemeSurfacePreview(
        const snowdesktop::native_component_preview::Request& request);
    snowdesktop::native_component_preview::Result ExportQuickNavigationPreviews(
        const snowdesktop::native_component_preview::Request& request);
    snowdesktop::SettingsSearchIndexInput BuildSettingsSearchInput();
    bool UseQuickNavigationList() const;
    int QuickNavigationGridCellWidth() const;
    int QuickNavigationGridCellHeight() const;
    RECT GetQuickNavigationInputRect(const RECT& overlay) const;
    RECT GetQuickNavigationToolbarRect(const RECT& overlay, int button) const;
    void ToggleQuickNavigationCollapsed();
    bool HandleQuickNavigationSearchKey(WPARAM key);
    bool HandleQuickNavigationToolbarClick(POINT point);
    void SetQuickNavigationSearchScope(QuickNavigationSearchType type, std::string engine = {});
    std::wstring QuickNavigationTypeLabel() const;
    std::wstring QuickNavigationViewLabel() const;
    QuickNavigationDesktopViewMode GetQuickNavigationViewMode() const;
    std::vector<QuickNavigationDesktopViewMode> GetQuickNavigationViewModeOptions() const;
    void RefreshQuickNavigationTypedResults();
    struct QuickNavigationListRow
    {
        enum class Kind { Header, Item, App, Everything, ExpandApps, LoadMore, Settings, Web, Run, Calculator, Notice, Scope };
        Kind kind = Kind::Notice;
        size_t index = 0;
        std::wstring title, detail, value;
        bool enabled = true;
    };
    std::vector<QuickNavigationListRow> BuildQuickNavigationListRows() const;
    int QuickNavigationListRowHeight(const QuickNavigationListRow& row) const;
    RECT GetQuickNavigationListRowRect(size_t index) const;
    void DrawQuickNavigationList(ID2D1DeviceContext* context);
    void DrawQuickNavigationMenus(ID2D1DeviceContext* context);
    void DrawQuickNavigationActionIcon(ID2D1DeviceContext* context, QuickNavigationSearchType type, RECT bounds, int sizeDip);
    void DrawQuickNavigationCenteredText(ID2D1DeviceContext* context, const std::wstring& text,
        RECT bounds, IDWriteTextFormat* format, const D2D1_COLOR_F& color, float fontSize = 0.f);
    bool DismissQuickNavigationMenuAtPoint(POINT point);
    bool HandleQuickNavigationListClick(POINT point, bool contextMenu = false, POINT screenPoint = {});
    bool ActivateQuickNavigationListRow(size_t index);
    /** @brief 确保快速导航搜索编辑框已创建。 */
    void EnsureQuickNavigationSearchEdit();
    /** @brief 更新快速导航搜索编辑框的位置和大小。 */
    void UpdateQuickNavigationSearchEditRect();
    void SetQuickNavigationSearchEditPose(const RECT& panel);
    /** @brief 刷新快速导航搜索文本内容。 */
    void RefreshQuickNavigationSearchText();
    std::wstring GetQuickNavigationEffectiveSearchText() const;
    void RefreshQuickNavigationSearchCompositionText(HWND editHwnd, LPARAM compositionFlags);
    void ClearQuickNavigationSearchCompositionText();
    void RefreshQuickNavigationEverythingResults();
    void ClearQuickNavigationEverythingResults();
    void StartQueuedQuickNavigationEverythingSearch();
    void OnQuickNavigationEverythingSearchCompleted(
        WPARAM cookie);
    void ApplyQuickNavigationEverythingSearchResult(
        snowdesktop::QuickNavigationEverythingSearchResult result);
    int GetQuickNavigationEverythingIconIndex(const std::wstring& path, bool isDirectory,
        std::wstring* outKey = nullptr);
    const QuickNavigationAppEntry* FindQuickNavigationEverythingAppEntry() const;
    const QuickNavigationAppEntry* FindQuickNavigationAppEntryByParsingName(
        const std::wstring& parsingName) const;
    std::wstring GetQuickNavigationEverythingNoticeText() const;
    bool TryLaunchQuickNavigationEverythingApp();
    void StartQuickNavigationAppIndexing();
    void StopQuickNavigationAppIndexing();
    void OnQuickNavigationAppsIndexed(WPARAM wParam, LPARAM lParam);
    static std::vector<QuickNavigationAppEntry> BuildQuickNavigationAppIndex(
        HWND ownerHwnd, HIMAGELIST& systemImageListSmall,
        int iconSourceSize);
    void RefreshQuickNavigationAppResults();
    size_t GetQuickNavigationVisibleAppResultCount() const;
    bool HasQuickNavigationAppExpandButton() const;
    bool TryExpandQuickNavigationAppsAtPoint(POINT point);
    bool HasQuickNavigationEverythingLoadMoreButton() const;
    bool TryLoadMoreQuickNavigationEverythingResultsAtPoint(POINT point);
    bool TryGetQuickNavigationAppEntryAtPoint(POINT point, const QuickNavigationAppEntry*& outEntry) const;
    size_t FindDockItemIndexForQuickNavigationApp(
        const QuickNavigationAppEntry& entry);
    bool LaunchQuickNavigationAppEntry(
        const QuickNavigationAppEntry& entry);
    bool CloseQuickNavigationThenLaunchApp(
        const QuickNavigationAppEntry& entry);
    std::vector<QuickNavigationKeyboardTarget> GetQuickNavigationKeyboardTargets() const;
    bool HandleQuickNavigationKeyboardInput(WPARAM key);
    bool IsQuickNavigationKeyboardTarget(
        QuickNavigationKeyboardTargetKind kind, size_t index) const;
    void ResetQuickNavigationKeyboardTarget();
    void EnsureQuickNavigationKeyboardTargetVisible(const RECT& targetRect);
    void ShowQuickNavigationAppContextMenu(const QuickNavigationAppEntry& entry, POINT screenPoint);
    bool CreateDesktopShortcutForApp(const QuickNavigationAppEntry& entry);
    bool CreateDesktopShortcutForPath(const std::wstring& path, bool isDirectory, const std::wstring& displayName = L"");
    bool CreateDesktopShortcutForShellLink(const std::wstring& displayName,
        PIDLIST_ABSOLUTE targetPidl, const std::wstring& targetPath, const std::wstring& workingDirectory);
    static std::wstring SanitizeShortcutFileStem(const std::wstring& name);
    static bool IsApplicationsShellLinkTarget(
        IShellLinkW* shellLink,
        const std::wstring& shortcutPath = {});
    QuickNavigationFavorite CreateQuickNavigationFavoriteFromDesktopItem(size_t itemIndex) const;
    QuickNavigationFavorite CreateQuickNavigationFavoriteFromPath(
        const std::wstring& path, const std::wstring& displayName = {}) const;
    QuickNavigationFavorite CreateQuickNavigationFavoriteFromApp(
        const QuickNavigationAppEntry& entry) const;
    size_t ResolveQuickNavigationDesktopFavorite(const QuickNavigationFavorite& favorite,
        const std::vector<std::filesystem::path>& desktopRoots) const;
    std::optional<size_t> FindQuickNavigationFavorite(const QuickNavigationFavorite& favorite) const;
    bool MigrateQuickNavigationDesktopFavorite(const std::wstring& source, const std::wstring& destination);
    void RefreshQuickNavigationDesktopFavoriteAddresses();
    bool AddQuickNavigationFavorite(QuickNavigationFavorite favorite);
    bool ToggleQuickNavigationFavorite(QuickNavigationFavorite favorite);
    bool ReorderQuickNavigationFavorite(size_t from, size_t to);
    void NotifyQuickNavigationFavoritesChanged();
    void RefreshQuickNavigationFavorites();
    void AppendQuickNavigationFavoriteMenuItem(
        HMENU menu, const QuickNavigationFavorite& favorite);
    void ShowQuickNavigationFavoriteAddMenu(POINT screenPoint);
    void ShowQuickNavigationFavoritePicker(bool pickFolders);
    QuickNavigationContentModel BuildQuickNavigationContentModel(const RECT* overlay = nullptr) const;
    RECT GetQuickNavigationSectionHeaderRect(
        const RECT& overlay, size_t sectionIndex,
        const QuickNavigationContentModel& model) const;
    RECT GetQuickNavigationSectionAddRect(
        const RECT& overlay, size_t sectionIndex,
        const QuickNavigationContentModel& model) const;
    RECT GetQuickNavigationViewModeButtonRect(
        const RECT& overlay) const;
    RECT GetQuickNavigationViewModeSlotRect(
        const RECT& overlay) const;
    int GetQuickNavigationTabsStart(
        const RECT& overlay) const;
    std::optional<size_t> GetQuickNavigationTabAtPoint(POINT point) const;
    bool ActivateQuickNavigationTab(size_t tab);
    void CancelQuickNavigationTabHover();
    void UpdateQuickNavigationTabHover(POINT point, bool allowSwitch = false);
    bool TrySetQuickNavigationViewModeAtPoint(
        POINT point);
    void SetQuickNavigationViewMode(
        QuickNavigationDesktopViewMode mode);
    RECT GetQuickNavigationInitialJumpBackRect(
        const RECT& overlay) const;
    RECT GetQuickNavigationInitialJumpCellRect(
        const RECT& overlay, size_t bucketIndex) const;
    bool HandleQuickNavigationInitialJumpClick(
        POINT point);
    bool HandleQuickNavigationInitialJumpKeyboardInput(
        WPARAM key);
    bool ActivateQuickNavigationInitialJumpBucket(
        size_t bucketIndex);
    /** @brief 计算快捷导航标签页的宽度。 */
    int GetQuickNavigationTabWidth() const;
    /** @brief 获取指定标签页的显示名称。 */
    std::wstring GetQuickNavTabLabel(size_t tab, std::span<const size_t> collections) const;
    /** @brief 根据文字测量更新标签宽度缓存。 */
    void UpdateQuickNavTabWidths();
    /** @brief 根据拖拽位移计算目标标签索引（≥2）。 */
    int GetQuickNavTabDragTarget(size_t dragTab, int deltaX) const;
    /** @brief 确保 quickNavigation_->tabOrder 包含所有集合组件 ID。 */
    void EnsureNavTabOrder();

    // ── Layout persistence ──────────────────────────────────
    /** @brief 获取布局文件的完整路径。 @return 布局文件路径（JSON 格式） */
    std::wstring GetLayoutPath() const;
    /** @brief 从磁盘文件加载布局信息（槽位记录、页面配置等）。 */
    void LoadLayoutSlots();
    /** @brief 将当前布局信息保存到磁盘文件。 */
    bool SaveLayoutSlots(bool notifyFailure = true, bool background = false,
        std::wstring* failureDetail = nullptr);
    bool ConfirmLayoutSaveForExit();
    void RequestLayoutSave();
    bool FinishLayoutSave(const snowdesktop::LayoutSaveQueue::Result& result,
        std::uint64_t revision, bool notifyFailure, std::wstring* failureDetail = nullptr);
    void FlushQueuedLayoutSave();
    void DeferScrollLayoutSave();
    void CancelDeferredLayoutSave();
    snowdesktop::LayoutScrollSave layoutScrollSave_;
    bool layoutSavePending_ = false;
    bool layoutExitSaveInProgress_ = false;
    std::optional<std::uint64_t> layoutSaveFailureNoticeRevision_;
    snowdesktop::LayoutSaveQueue layoutSaveQueue_;
    std::uint64_t layoutSaveRevision_ = 0;
    std::uint64_t queuedLayoutSaveRevision_ = 0;
    std::set<std::tuple<std::filesystem::path, std::filesystem::path, int>> largeIconUpgradeBackups_;
    std::uint64_t layoutPassRevision_ = 0;
    bool CanEditLargeIcons() const;
    snowdesktop::LargeIconConfig MakeLargeIconDefaults(size_t itemIndex);
    bool SetLargeIconConfig(size_t itemIndex, std::optional<snowdesktop::LargeIconConfig> config);
    bool SetLargeIconConfigs(const std::vector<std::pair<size_t, std::optional<snowdesktop::LargeIconConfig>>>& configs);
    bool CanApplyLargeIconSettingsTo(const DesktopItem& item) const;
    const DesktopItem* FindLargeIconSettingsDragSource(const DragSourceList& sources, const DesktopItem& target) const;
    bool ApplyLargeIconSettings(const DesktopItem& source, const std::vector<size_t>& targets);
    void OpenLargeIconSettings(size_t itemIndex);
    void OpenLargeIconSettings(std::vector<std::wstring> keys);
    RECT GetLargeIconFrameRect(const DesktopItem& item) const;
    RECT GetLargeIconResizeHandleRect(const DesktopItem& item, POINT* center = nullptr) const;
    bool IsRetainedLargeIcon(const DesktopItem& item) const;
    bool IsLargeIconVisible(const DesktopItem& item, POINT pointer, bool hidden) const;
    void DrawLargeIcon(ID2D1RenderTarget* context, const DesktopItem& item, RECT bounds, int state);
    snowdesktop::LargeIconSettingsSnapshot EditLargeIcon(snowdesktop::LargeIconSettingsRequest request);
    const snowdesktop::LargeIconConfig& EffectiveLargeIconConfig(const DesktopItem& item) const;
    void RequestLargeIconAsset(size_t index, bool refresh = false, std::filesystem::path importPath = {}, int variant = 0,
        std::vector<std::wstring> importKeys = {});
    void ProcessLargeIconAssets();
    void SynchronizeLargeIconAssets();
    void ScheduleDataCleanup();
    bool dataCleanupHasCompleteModel_ = false;
    snowdesktop::data_cleanup::Worker dataCleanupWorker_;
    void UpdateLargeIconHover();
    bool HandleLargeIconPointerDown(POINT point);
    bool HandleLargeIconPointerMove(POINT point);
    bool HandleLargeIconPointerUp(POINT point);
    void BeginLargeIconSettingsPick(std::vector<std::wstring> keys);
    const DesktopItem* HitTestLargeIconSettingsSource(POINT point) const;
    bool HasLargeIconInteraction() const { return largeIconGesture_ || !largeIconSettingsPickKeys_.empty(); }
    void CancelLargeIconGesture();
    void BeginLargeIconPlacement(size_t index, snowdesktop::LargeIconConfig config);
    void DrawLargeIconInteractionOverlay(ID2D1RenderTarget* context, const RECT* updateRect = nullptr);
    /** @brief 记住已保存的页面 ID，用于维护页面顺序。 @param pageId 页面标识 */
    void RememberSavedPageId(const std::wstring& pageId);

    // ── Interaction ─────────────────────────────────────────
    /**
     * @brief 对坐标点进行命中测试，返回桌面项的索引。
     * @param pt 客户端坐标点
     * @return 命中项的索引，未命中返回 -1
     */
    int HitTestItem(POINT pt) const;
    /** @brief 判断组件或其分组子组件中是否包含选中的文件。 */
    bool HasSelectedFilesInWidget(size_t widgetIndex) const;
    bool WidgetPlacementDragActive() const noexcept
    {
        return widgetAction_ == WidgetAction::Move || barWidgetPointer_.dragging ||
            (!customDesktopVisible_ && barWidgetDesktopPreview_) ||
            (NativeStorageActive() && nativeExternalDragReveal_);
    }
    bool ShouldRevealWidgetContents(const DesktopWidget& widget, size_t widgetIndex,
        bool pointerInside, bool additionalRetention = false) const;
    bool IsWidgetPrivacyActive(const DesktopWidget& widget, const RECT& frame, POINT pointer) const;
    /** @brief 判断可滚动组件是否承载当前组件键盘导航表面。 */
    bool OwnsWidgetKeyboardNavigation(
        const ScrollingItemWidget* widget) const;
    /**
     * @brief 对坐标点进行命中测试，返回桌面图标对象指针。
     * @param pt 客户端坐标点
     * @return 命中项的 DesktopIcon 指针，未命中返回 nullptr
     */
    DesktopIcon* HitTestIcon(POINT pt) const;
    /** @brief 处理真实 WM_MOUSEMOVE；返回 false 时调用方应跳过本次指针呈现。 */
    bool OnNativeMouseMoveAt(
        WPARAM wp, POINT point,
        bool* dragPreviewSynced = nullptr);
    enum class WidgetDragSample { Tracking, Release };
    /** @brief 更新指针落点与反馈。组件松键时重算落点和修饰键，跳过移动提示。 */
    void OnMouseMoveAt(
        WPARAM wp, POINT point,
        bool* dragPreviewSynced = nullptr,
        WidgetDragSample widgetSample = WidgetDragSample::Tracking);
    /** @brief 鼠标进入其他窗口时清理所有悬浮状态。 */
    void OnMouseLeave();
    /** @brief 处理鼠标左键按下消息。 @param wp WPARAM @param lp LPARAM */
    void OnLeftButtonDown(WPARAM wp, LPARAM lp, UINT message = WM_LBUTTONDOWN);
    /** @brief 按桌面坐标收起展开选择器，保留该点所属组件的选中目标。 */
    void DismissExpandedSelectsForPointer(POINT pt);
    /** @brief 清理弹窗临时按下项及所有指向它的交互裸指针。 */
    void ClearPopupMouseDownItem();
    /** @brief 处理鼠标左键释放。仅确认同页平移且无栏位反馈时才置位 desktopOnlyMove。 */
    void OnLeftButtonUpAt(WPARAM wp, POINT point,
        bool rightButtonRelease = false, bool* desktopOnlyMove = nullptr);
    /** @brief 处理中键按下，在组件任意位置开始移动。 */
    void OnMiddleButtonDown(WPARAM wp, LPARAM lp);
    /** @brief 处理中键释放，完成组件移动。 */
    void OnMiddleButtonUpAt(WPARAM wp, POINT point);
    /** @brief 记录鼠标右键按下所属的 Dock 输入宿主，并取消边缘手势候选。 */
    void OnRightButtonDown(PersistentDockHost* dockHost,
        POINT point = POINT{LONG_MIN, LONG_MIN});
    /** @brief 处理鼠标右键释放消息（弹出上下文菜单）。 @param lp LPARAM */
    void OnRightButtonUp(LPARAM lp);
    int PointerGestureVirtualKey() const;
    using RightDragMenuPresenter = std::function<UINT(HMENU, POINT, HWND)>;
    UINT ShowRightDragChoices(std::span<const snowdesktop::right_drag_actions::Choice> choices,
        DesktopWidgetType sourceType, POINT screenPoint, bool externalMapping,
        const RightDragMenuPresenter& presentMenu = {});
    bool RouteNativeStorageRightDrop(size_t index, POINT screen);
    bool ChooseRightDragDropAction(POINT point, DWORD& keyState,
        DWORD allowedEffects, bool externalSource,
        const RightDragMenuPresenter& presentMenu = {}, bool externalContent = false);
    /** @brief 处理键盘按键消息。 @return 消息是否由应用消费。 */
    bool OnKeyDown(WPARAM key, bool repeated = false);
    bool TryHandleFilePreviewKey(WPARAM key, bool repeated = false);
    bool TryOpenFilePreview(const std::wstring& path);
    std::wstring GetSelectedFilePreviewPath();
    /** @brief 在当前桌面、容器或弹出窗口中按名称前缀定位文件。 */
    bool TryHandleTypeToSelectChar(wchar_t ch, bool repeated = false);
    /** @brief 在桌面根输入上下文中处理可配置的本地翻页按键。 */
    bool TryHandlePageNavigationKey(WPARAM key, bool repeated = false);
    /** @brief 向当前聚焦的 Lua 声明式元素投递受限按键事件。 */
    void DispatchLuaWidgetViewKeyEvent(
        WPARAM key, bool pressed, bool repeated);
    /** @brief 根据键盘修饰键状态刷新拖拽提示文本。 */
    void RefreshDragHintFromKeyboard();
    /**
     * @brief 对选中项调用指定的外壳扩展谓词（如"删除"、"属性"等）。
     * @param verb 谓词名称字符串
     */
    void InvokeSelectedShellVerb(const char* verb);
    /**
     * @brief 获取所有选中的文件夹条目路径。
     * @param[out] firstWidgetIndex 可选，返回第一个条目所在部件的索引
     * @return 选中的条目路径列表
     */
    std::vector<std::wstring> GetSelectedFolderEntryPaths(size_t* firstWidgetIndex = nullptr) const;
    /** @brief 查找文件夹映射中选中的快捷方式的目标索引。 @return 目标索引 */
    size_t FindFolderMappingShortcutTarget() const;
    size_t FindNewItemShortcutTarget() const;
    /**
     * @brief 复制或剪切选中的文件夹条目。
     * @param cut true 为剪切，false 为复制
     * @param copySource 内置右键复制的诊断来源
     * @return 操作是否成功
     */
    bool CopyCutSelectedFolderEntries(bool cut, const wchar_t* copySource = nullptr);
    void CopyCutSelectedDesktopFiles(bool cut, const wchar_t* copySource = nullptr);
    std::uint64_t PublishFileClipboard(IDataObject* data, bool cut, const wchar_t* copySource);
    std::vector<std::wstring> GetSelectedDesktopFilePaths() const;
    void CopyPathsToClipboard(const std::vector<std::wstring>& paths);
    static bool WriteClipboardText(HWND owner, const std::wstring& text);
    /** @brief 删除选中的文件夹条目。 @param permanentDelete true 时永久删除并显示确认。 @return 操作是否成功 */
    bool DeleteSelectedFolderEntries(bool permanentDelete = false);
    /**
     * @brief 将剪贴板中的内容粘贴到指定的文件夹映射部件中。
     * @param widgetIndex 目标部件索引
     * @return 操作是否成功
     */
    bool PasteClipboardToFolderMapping(size_t widgetIndex);
    bool PasteClipboardToFolderPath(const std::wstring& targetFolderPath,
        bool pasteToDesktop = false, std::wstring keyedWidgetId = {});
    /** @brief 将剪贴板文件粘贴到桌面目录。 */
    bool PasteClipboardToDesktop();
    /** @brief 查询普通文件粘贴，以及可选的内容另存为文件。 */
    bool HasPasteableFileClipboardData(
        snowdesktop::external_drop_content::ClipboardContentFormats* contentFormats = nullptr) const;
    /** @brief 根据方向键在桌面网格上进行 2D 空间导航。 @param arrowKey 方向键的虚拟键码 */
    void NavigateDesktopGrid(WPARAM arrowKey);
    bool ClearDesktopSurfaceKeyboardFocus();
    bool ActivateDesktopSurfaceKeyboardFocus(bool repeated);
    /** @brief 在组件内部导航成员项。 @param arrowKey 方向键的虚拟键码 */
    void NavigateWidgetMembers(WPARAM arrowKey);
    /** @brief 进入当前选中的组件以进行内部导航。 */
    void EnterWidget();
    /** @brief 退出组件内部导航，返回桌面网格。 */
    void ExitWidget();
    /** @brief 打开当前选中的桌面项（模拟双击）。 */
    void OpenSelectedDesktopItem();
    /** @brief 打开组件内指定索引的成员项。 @param widgetIndex 组件索引 @param memberIndex 成员索引 */
    void OpenWidgetMember(size_t widgetIndex, int memberIndex);
    /** @brief 根据当前选中状态同步键盘导航上下文（桌面/组件内模式）。 */
    void SyncKeyboardNavFromSelection();
    /** @brief 滚动组件确保指定成员项在视口内可见。 @param widgetIndex 组件索引 @param memberIndex 成员索引 */
    void ScrollWidgetToMember(size_t widgetIndex, int memberIndex);
    /** @brief 处理定时器事件。 @param timerId 定时器标识 */
    void OnTimer(WPARAM timerId);
    void QueueBarWidgetMenuCatalogueUpdate(bool filesChanged = false, UINT delay = 16);
    void PollSteamWorkshopSubscriptions(bool bypassThrottle = false);
    std::unique_ptr<snowdesktop::steam_presence::Service> steamPresenceService_;
    void UpdateSteamPresence();
    void ConfigureSteamWidgetMultiplayer(const std::filesystem::path& bridge);
    std::uint64_t pendingSteamWidgetLobby_ = 0;
    void StartSteamWorkshopWatcher();
    void StopSteamWorkshopWatcher();
    static DWORD WINAPI SteamWorkshopWatcherThreadProc(LPVOID param);
    /** Open this app's Workshop in Steam, falling back to the web page. */
    [[nodiscard]] bool OpenSteamWorkshop();
    /** @brief 当前拖拽载荷是否能由集合弹窗的放置管线处理。 */
    bool CanCurrentDragUseCollectionPopup() const;
    /** @brief 更新集合弹出面板的悬停停留计时。 @param point 当前鼠标位置 */
    void UpdateCollectionPopupDwell(POINT point);
    /** @brief 记录集合停留链路的低噪声状态切换，供实机拖放排查。 */
    void TraceCollectionPopupDwell(const wchar_t* stage,
        const wchar_t* hit, POINT point,
        size_t candidate = static_cast<size_t>(-1));
    void EnsureCollectionPopupDwellTimerArmed();
    void CancelCollectionPopupDwell();
    /** Passive hover uses live hit testing and never shares drag dwell state. */
    void UpdatePopupHover(POINT point, bool allowOpen = false);
    void CancelPopupHover(bool suppressUntilLeave = false);
    void UpdatePopupCloseOnMouseLeave(POINT point);
    void SyncPopupMouseLeaveTimer();
    /** @brief 拖动条目时更新集合组标签的悬停切换计时。 */
    void UpdateCollectionGroupTabDwell(POINT point);
    void EnsureCollectionGroupTabDwellTimerArmed();
    void CancelCollectionGroupTabDwell();
    /** @brief 尝试切换到当前悬停的集合组标签。 */
    bool TryActivateCollectionGroupTab(DWORD now);
    /**
     * @brief 尝试打开悬停停留后的集合弹出面板。
     * @param now 当前时间（毫秒）
     * @return 是否已打开弹出面板
     */
    // The optional presenter supplies only the final native UI request;
    // tracking, readiness and cancellation remain host decisions.
    using CollectionPopupRequestPresenter = std::function<void(size_t, POINT)>;
    CollectionPopupRequestPresenter collectionPopupRequestPresenter_;
    bool TryOpenDwellCollectionPopup(DWORD now,
        const CollectionPopupRequestPresenter& presenter = {});
    /**
     * @brief 拖拽时优先检查集合弹窗命中（弹窗遮挡的容器不应被穿透命中）。
     * @param client 客户端坐标
     * @param[out] targetContainer 命中的容器
     * @param[out] targetSlot 命中的槽位
     * @param[out] targetRegion 命中的区域
     * @return 命中弹窗返回 true，否则 false
     */
    bool HitTestPopupForDrag(POINT client, Container*& targetContainer, Slot*& targetSlot, HitRegion& targetRegion, bool committing);
    /** @brief 清除所有选中项。 */
    // The return value ignores the local widget's own selection outline.
    bool ClearSelection(const DesktopWidget* localWidget = nullptr);
    void ClearSelectionForExternalWindow(HWND window);
    /**
     * @brief 判断指定的桌面项是否存在于任一部件中。
     * @param item 桌面项
     * @return 存在返回 true
     */
    bool IsItemInAnyWidget(const DesktopItem& item) const;
    /**
     * @brief 判断坐标点是否落在某个部件的标题栏或边框区域上。
     * @param pt 客户端坐标点
     * @return 是则返回 true
     */
    bool IsPointOverWidgetChrome(POINT pt) const;
    /** @brief 清除指定部件外部的选中状态。 @param widgetIndex 部件索引 */
    void ClearSelectionOutsideWidget(size_t widgetIndex);
    /** @brief 清除桌面区域的选择状态（仅保留部件内选择）。 */
    void ClearSelectionOutsideDesktop();
    /** @brief 仅选择指定索引的桌面项。 @param index 桌面项索引 */
    void SelectOnly(int index);
    /** @brief 仅选中指定索引的部件。 @param index 部件索引 */
    bool SelectWidgetOnly(size_t index);
    std::wstring GetContainerWidgetId(const Container* target);
    bool SelectWidgetInteractionOwner(const std::wstring& widgetId, bool hoverOnly = false);
    /** @brief 切换指定桌面项的选择状态。 @param index 桌面项索引 */
    void ToggleSelection(int index);
    std::vector<SelectionController::Target> GetDesktopSelectionTargets(
        const std::wstring& pageId = L"");
    std::vector<SelectionController::Target> GetWidgetSelectionTargets(
        size_t widgetIndex);
    std::vector<SelectionController::Target> GetPopupSelectionTargets();
    std::wstring GetItemSelectionKey(Item* item) const;
    std::wstring GetWidgetSelectionScope(size_t widgetIndex) const;
    std::wstring GetPopupSelectionScope() const;
    size_t GetSelectionWidgetIndex() const;
    bool ExtendPointerSelection(const std::wstring& scope,
        const std::vector<SelectionController::Target>& targets,
        const std::wstring& key, bool additive);
    /** @brief 获取当前框选目标使用的滚动偏移。 */
    int GetMarqueeScrollOffset() const;
    /** @brief 获取当前框选目标的内容视口。 */
    RECT GetMarqueeViewportRect() const;
    /** @brief 判断当前捕获状态是否属于待启动或进行中的框选手势。 */
    bool IsMarqueePointerGesturePendingOrActive() const;
    /** @brief 按当前鼠标位置更新框选矩形及命中状态。 */
    void RememberMarqueeSelection(const std::vector<SelectionController::Target>& targets);
    void UpdateMarqueeSelection(POINT current);
    /**
     * @brief 处理翻页导航按钮的点击事件。
     * @param point 点击坐标
     * @return 是否已处理
     */
    bool HandlePageNavClick(POINT point);
    /** @brief 按名称、类型、修改日期或大小对自由桌面图标排序。 */
    void SortIcons(int mode, bool ascending);
    void ToggleDesktopAutoArrange();
    bool ApplyDesktopAutoArrange();
    bool ArrangeDesktopIcons(int mode, bool ascending, bool keepLargeIcons);
    bool IsAutoArrangeDesktopMove(const DragSourceList& sources, DropAction action) const;
    bool IsDesktopIconInsertionMode() const;
    bool CanAutoArrangeDesktopArrival(const DragSourceList& sources, DropAction action) const;
    void SetDesktopArrivalPreview(const DragSourceList& sources, POINT point, DropPreviewList& preview) const;
    void PlanDesktopIconInsertion(const DragSourceList& sources, POINT point, DropPreviewList& preview,
        bool reorderExisting = true) const;
    bool CommitDesktopIconInsertion(const DesktopIconInsertion& insertion);
    bool ApplyDesktopIconArrival(const DesktopInsertionTarget& target, const std::vector<std::wstring>& keys);
    std::vector<size_t> DesktopIconSortOrder(const GridPage& page, bool horizontal,
        const std::unordered_set<size_t>& moving, std::unordered_set<std::wstring>& used,
        std::vector<DesktopIconInsertion::Placement>& pending) const;
    bool CanArrangeNativeDesktop() const;
    void ArrangeNativeDesktopFromSoftwareLayout(bool keepMenuOpen = false);
    void StartNextNativeDesktopArrangement();
    /**
     * @brief 对指定部件的内容进行排序。
     * @param widgetIndex 部件索引
     * @param mode 排序模式
     * @param ascending 是否升序
     */
    void SortWidgetContents(size_t widgetIndex, int mode, bool ascending = true, bool persist = true);
    /** @brief 更新剪切状态高亮显示。 */
    void UpdateCutState(std::uint64_t clipboardCopyId = 0);
    void ApplyFolderCutState(std::vector<FolderEntry>& entries);

    // ── Tray ────────────────────────────────────────────────
    /** @brief 添加托盘图标。 @param force 是否强制重新添加 */
    void AddTrayIcon(bool force = false);
    /** @brief 移除托盘图标。 */
    void RemoveTrayIcon();
    /** @brief 显示托盘气泡通知。 @param title 标题 @param message 内容 */
    void ShowBalloonNotification(const std::wstring& title, const std::wstring& message);
    /** @brief 在托盘图标上显示上下文菜单。 @param screenPoint 屏幕坐标 */
    void ShowTrayMenu(POINT screenPoint);
    /** @brief 处理托盘图标回调事件。 @param lParam 消息的 LPARAM */
    void OnTrayCallback(LPARAM lParam);

    // ── Context menus ───────────────────────────────────────
    /** @brief 显示桌面背景上下文菜单。 @param screenPoint 屏幕坐标 */
    void ShowBackgroundContextMenu(POINT screenPoint);
    enum class AddWidgetSurface { Dock, StatusBar, MergedBar, NativeDesktop, NativeTray };
    /** @brief 显示精简的“添加组件”菜单。 @param screenPoint 菜单锚点 */
    void ShowAddWidgetMenu(POINT screenPoint);
    void AppendBarAddWidgetMenu(HMENU menu);
    UINT ShowBarWidgetContextMenu(HMENU menu, POINT screenPoint, HWND owner,
        AddWidgetSurface surface, HMONITOR monitor, bool placeOutsideDock,
        std::function<bool(UINT, std::vector<snowdesktop::modern_menu::Item>&)> keepOpen,
        std::function<void()>& applyWidget, snowdesktop::modern_menu::ExitReason* exitReason,
        const std::function<void(snowdesktop::modern_menu::Options&)>& configure,
        const snowdesktop::shell_extensions::Request* shellRequest = nullptr,
        const std::function<void(UINT, std::vector<snowdesktop::modern_menu::Item>&)>& prepareSubmenu = {},
        const RECT* capturedTraySurface = nullptr);
    snowdesktop::component_preview::Model BuildAddWidgetMenuPreview(
        UINT command, const std::wstring& packageId = {},
        std::optional<snowdesktop::WidgetBarPosition> barTarget = std::nullopt, bool native = false);
    std::wstring ApplyWidgetPreviewSettings(POINT screenPoint,
        const snowdesktop::component_preview::ApplySettings& settings);
    bool DeferBarWidgetPreviewApply(POINT screenPoint,
        const snowdesktop::component_preview::ApplySettings& settings);
    snowdesktop::component_preview::Bitmap RenderWidgetMenuPreview(
        const std::shared_ptr<snowdesktop::WidgetPreviewScene>& scene,
        const std::wstring& rootWidgetId,
        const std::unordered_map<std::string, std::string>& previewStorage,
        int width, int height, UINT dpi,
        const snowdesktop::component_preview::StagePlacement& stage,
        bool hovered, std::string_view creationPresetId = {},
        snowdesktop::WidgetBarPosition barPosition = snowdesktop::WidgetBarPosition::Desktop,
        bool dockVertical = false, HMONITOR barMonitor = nullptr, int dockPadding = 0);
    /** @brief 显示 Dock 栏体上下文菜单。 @param screenPoint 屏幕坐标 */
    void ShowDockContextMenu(POINT screenPoint, bool powerUserMenu = false);
    HMENU CreateDockContextMenu(bool includeStatusBar, HMONITOR monitor,
        HMENU* mergedPositionMenu = nullptr, bool mergedItemMenu = false);
    HMENU AppendBarSettingsSubmenu(HMENU parent, HMENU settings, AddWidgetSurface surface);
    UINT ShowDockItemContextMenu(HMENU menu, POINT screenPoint, HWND owner,
        std::function<void()>& applyDockMenu, const StatusBarMenuCommandHandler& keepOpen = {},
        const snowdesktop::shell_extensions::Request* shellRequest = nullptr,
        const std::function<void(UINT, std::vector<snowdesktop::modern_menu::Item>&)>& prepareSubmenu = {},
        const std::function<void(snowdesktop::modern_menu::Options&)>& configure = {});
    bool KeepDockContextMenuCommand(UINT command, std::vector<snowdesktop::modern_menu::Item>& items, HMONITOR monitor);
    bool ApplyDockVisibilityMenuCommand(UINT command, std::vector<snowdesktop::modern_menu::Item>& items,
        HMONITOR monitor);
    void ExecuteDockContextMenuCommand(UINT command, HWND owner, HMONITOR monitor);
    bool BarMonitorOverrideAvailable() const;
    bool CanEditBarMonitorOverrides() const;
    enum class BarMonitorEditTarget { Cancel, Independent, Shared };
    BarMonitorEditTarget ConfirmBarMonitorOverride(HMONITOR monitor, BarMonitorRole role,
        bool inherited, const wchar_t* setting, bool allowShared = true, const wchar_t* sharedLabel = nullptr);
    /** @brief 显示 Dock 运行区应用上下文菜单。 */
    void ShowDockRunningAppContextMenu(
        POINT screenPoint, size_t runningIndex);
    /** @brief 显示可连续调整参数的自绘行列菜单。 */
    bool ApplyGridMenuAdjustment(UINT command);
    std::vector<snowdesktop::modern_menu::Item> BuildGridAdjustmentMenuItems();
    /** @brief 显示指定部件的上下文菜单。 @param screenPoint 屏幕坐标 @param widgetIndex 部件索引 */
    void ShowWidgetContextMenu(POINT screenPoint, size_t widgetIndex,
        std::optional<RECT> dockRenameAnchor = std::nullopt,
        std::optional<POINT> luaLocalPoint = std::nullopt,
        std::string_view luaSurface = "desktop",
        bool forceComponentMenu = false);
    struct StorageRendererMember
    {
        const DesktopWidget* source;
        std::wstring key;
        size_t folderIndex;
    };
    struct RendererRenameAnchor
    {
        RECT bounds;
        std::wstring ownerId;
    };
    std::optional<StorageRendererMember> FindStorageRendererMember(size_t widgetIndex, std::string_view reference) const;
    bool OpenStorageRendererMember(const std::wstring& rendererId, std::string_view reference);
    void ShowStorageMemberContextMenu(POINT screenPoint, size_t widgetIndex,
        const std::string& reference, RECT anchorClient);
    bool ShowHostInputContextMenu(POINT screenPoint,
        const std::wstring& widgetId, POINT localPoint,
        std::string_view surface = "desktop");
    /** @brief 显示集合组标签上下文菜单。 */
    void ShowCollectionGroupTabContextMenu(
        POINT screenPoint, size_t groupIndex,
        const std::wstring& collectionId);
    void ShowFileGroupSourceTabContextMenu(
        POINT screenPoint, size_t groupIndex,
        const std::wstring& childId);
    void ShowLuaLogicalSlotItemContextMenu(POINT screenPoint,
        const std::wstring& widgetId, const std::string& slotId,
        const std::string& itemId, bool collection,
        size_t itemIndex, size_t itemCount, bool canRemove);
    /** @brief 显示文件夹条目上下文菜单。 @param screenPoint 屏幕坐标 @param widgetIndex 部件索引 @param memberIndex 成员索引 */
    void ShowFolderEntryContextMenu(POINT screenPoint, size_t widgetIndex,
        size_t memberIndex, bool keepQuickNavigationOpen = false,
        std::optional<RendererRenameAnchor> rendererAnchor = std::nullopt);
    /** @brief 显示桌面项上下文菜单。 @param screenPoint 屏幕坐标 @param itemIndex 桌面项索引 @param dockFrequentItem 是否来自 Dock 常用区 */
    void ShowItemContextMenu(POINT screenPoint, int itemIndex,
        bool dockFrequentItem = false,
        bool keepQuickNavigationOpen = false,
        std::optional<RECT> dockRenameAnchor = std::nullopt,
        std::optional<size_t> dockMappingEntryIndex =
            std::nullopt,
        bool dockApplicationItem = false,
        std::optional<size_t> dockEntryIndex =
            std::nullopt,
        std::optional<RendererRenameAnchor> rendererAnchor = std::nullopt);
    /** @brief 显示外壳扩展上下文菜单。 @param screenPoint 屏幕坐标 @param itemIndex 桌面项索引（可选，-1 表示背景） */
    void ShowShellContextMenu(POINT screenPoint, int itemIndex = -1,
        bool keepQuickNavigationOpen = false,
        std::optional<RECT> dockRenameAnchor = std::nullopt,
        std::optional<size_t> dockMappingEntryIndex =
            std::nullopt,
        std::optional<RendererRenameAnchor> rendererAnchor = std::nullopt);
    void ShowIsolatedShellMenu(snowdesktop::shell_extensions::Request request, POINT point,
        const std::wstring& renameKey = {}, bool keepQuickNavigationOpen = false,
        std::optional<RECT> renameAnchor = std::nullopt,
        std::optional<size_t> dockMappingEntryIndex = std::nullopt,
        snowdesktop::shell_extensions::NativeMenuSelection selection = {},
        std::optional<RendererRenameAnchor> rendererAnchor = std::nullopt);
    struct NewItemTarget
    {
        enum class Surface { Desktop, FileCategories, FolderMapping, FolderPopup };
        Surface surface;
        GridCell cell;
        std::wstring sourceId;
    };
    struct PendingNewItemCapture
    {
        NewItemTarget target;
        std::shared_ptr<snowdesktop::ShellNewItemCapture> capture;
        size_t insertIndex;
    };
    struct NewItemRename
    {
        NewItemTarget target;
        std::wstring path;
    };

    std::wstring NewDesktopFileDirectory(const DesktopWidget* widget) const;
    /** @brief 显示"新建"菜单并执行选择的命令。 @param screenPoint 屏幕坐标 @param targetDir 目标目录 */
    void ShowNewMenuAndInvoke(POINT screenPoint, const std::wstring& targetDir,
        bool folderOnly = false, const std::optional<NewItemTarget>& target = std::nullopt);
    void AppendShellNewSubmenu(HMENU menu, const std::wstring& targetDir,
        bool enabled = true);
    HRESULT InitializeShellNewMenu(snowdesktop::ShellNewMenu& menu,
        const std::wstring& targetDir, const std::optional<NewItemTarget>& target);
    void PrepareShellNewSubmenu(std::unique_ptr<snowdesktop::ShellNewMenu>& menu,
        const std::wstring& targetDir,
        std::vector<snowdesktop::modern_menu::Item>& children,
        const std::optional<NewItemTarget>& target = std::nullopt);
    std::vector<snowdesktop::modern_menu::Item> BuildShellNewMenuItems(
        HMENU menu, IContextMenu* context);
    void InvokeNewMenuCommand(IContextMenu* context, UINT command,
        const std::wstring& targetDir);
    /** @brief 显示桌面背景的专用上下文菜单（含新建、显示设置等）。 @param screenPoint 屏幕坐标 */
    void ShowDesktopBackgroundContextMenu(POINT screenPoint);
    /** @brief 为指定路径显示外壳扩展上下文菜单。 @param folderPath 文件夹路径 @param screenPoint 屏幕坐标 */
    void ShowShellContextMenuForPath(const std::wstring& folderPath, POINT screenPoint);
    void ShowShellItemContextMenuForPaths(
        const std::vector<std::wstring>& itemPaths,
        POINT screenPoint, std::optional<RendererRenameAnchor> rendererAnchor = std::nullopt);
    UINT TrackShellPopupMenuWithDesktopPump(
        HMENU menu,
        UINT flags,
        POINT screenPoint,
        HWND owner);
    /** @brief 将 Shell 菜单支持的消息转发给当前 IContextMenu2/3。 */
    bool HandleShellContextMenuMessage(
        UINT message, WPARAM wParam, LPARAM lParam,
        LRESULT& result);
    bool IsAdministratorRunnablePath(
        const std::wstring& path) const;
    bool RunPathAsAdministrator(
        const std::wstring& path);
    bool RunPathAsAdministratorAfterMenu(
        const std::wstring& path);
    void ShowPathProperties(
        const std::wstring& path);
    /** @brief 原生 Shell 菜单的模态消息循环中及时提交 DComp 更新。 */
    void FlushNativeMenuPresentation();
    /** @brief 清理旧菜单状态，并记录弹出点所在显示器的主题和 DPI。 */
    void PrepareMenuIconsForPoint(POINT screenPoint);
    enum class MenuIconFont
    {
        /** 兼容现有内置调用：将旧 Font Awesome 语义映射为 Fluent。 */
        BuiltinFluentFromLegacy,
        FluentRegular,
        FontAwesomeSolid,
    };
    /** @brief 为菜单项设置自定义图标。 */
    void SetMenuItemIcon(HMENU menu, UINT_PTR command,
        const wchar_t* text,
        MenuIconFont font = MenuIconFont::BuiltinFluentFromLegacy,
        snowdesktop::menu_icon::BuiltinIcon builtinIcon =
            snowdesktop::menu_icon::BuiltinIcon::None);
    void SetMenuItemImage(HMENU menu, UINT_PTR command,
        const snowdesktop::widget_runtime::PackageImageSource& source);
    void SetLuaWidgetMenuItemIcon(HMENU menu, UINT_PTR command,
        const std::wstring& widgetId, const LuaWidgetMenuItem& item);
    void AppendWidgetContextMenuQuickAction(HMENU menu, UINT command,
        const wchar_t* label, const wchar_t* glyph);
    bool AppendLuaWidgetContextMenuItems(HMENU menu, const std::wstring& widgetId,
        const std::vector<LuaWidgetMenuItem>& items, std::vector<LuaWidgetMenuItem>& actions);
    /** @brief 将根菜单项移到 Windows 11 风格的顶部快捷操作区。 */
    void SetMenuItemQuickAction(HMENU menu, UINT_PTR command);
    void AppendClipboardMenuActions(HMENU menu);
    /** @brief 将连续菜单项标记为同一行的紧凑操作。 */
    void SetMenuItemInlineAction(HMENU menu, UINT_PTR command,
        UINT group = 0, bool compact = false,
        bool horizontalScroll = false, bool measureToContent = false, bool primary = false);
    /** @brief 将菜单项标记为可输入的搜索框。 */
    void SetMenuItemTextInput(HMENU menu, UINT_PTR command,
        const std::wstring& text = {});
    /** @brief 将 HMENU 数据模型显示为完全自绘的现代弹窗，并返回命令 ID。 */
    std::vector<snowdesktop::modern_menu::Item> BuildModernMenuItems(HMENU menu);
    UINT ShowModernMenu(HMENU menu, POINT screenPoint, HWND owner,
        const std::function<void(snowdesktop::modern_menu::Options&)>& configure);
    UINT ShowModernMenu(HMENU menu, POINT screenPoint, HWND owner,
        bool placeOutsideDock = false,
        bool placeAwayFromTaskbar = false,
        const RECT* capturedTraySurface = nullptr,
        std::function<bool(UINT,
            std::vector<snowdesktop::modern_menu::Item>&)> onCommand = {},
        std::function<void(const snowdesktop::modern_menu::HoverInfo&)>
            onHover = {},
        std::function<void(UINT, const std::wstring&,
            std::vector<snowdesktop::modern_menu::Item>&)>
            onTextChanged = {},
        const snowdesktop::shell_extensions::Request* shellRequest = nullptr,
        std::function<HWND()> zOrderCompanion = {},
        bool forceTopmost = false,
        UINT textInputSubmitCommand = 0,
        UINT textInputCancelCommand = 0,
        std::function<void(UINT,
            std::vector<snowdesktop::modern_menu::Item>&)> onPrepareSubmenu = {},
        bool compactTextRoot = false,
        snowdesktop::modern_menu::ExitReason* exitReason = nullptr,
        const std::function<void(snowdesktop::modern_menu::Options&)>& configure = {});
    void ConfigureModernMenuEventPump(
        snowdesktop::modern_menu::Options& options);
    BOOL InvokeShellMenuCommand(IContextMenu* menu,
        CMINVOKECOMMANDINFOEX& invoke,
        snowdesktop::ShellContextMenuSite* site = nullptr);
    void PreserveModernMenuHostZOrder(HWND host, WINDOWPOS& position);
    /** @brief 清除当前菜单使用的图标映射。 */
    void ClearMenuIcons();
    /** @brief 恢复桌面窗口层叠顺序。 */
    void RestoreDesktopWindowLayer();
    /** @brief 按当前可见性和原生菜单会话统一应用悬浮 Dock 层级。 */
    void ApplyFloatingDockLayerPolicy();
    void ScheduleReservedLayerCheck(snowdesktop::UiScheduleToken retryOf = 0);
    void ScheduleReservedLayerSettleCheck(unsigned sample = 0);
    bool RepairReservedLayers(HMONITOR monitor = nullptr,
        snowdesktop::window_observation::ReservedLayerPass pass = {});
    void ApplyFloatingDockLayerPolicy(
        PersistentDockHost& host);
    bool ShouldKeepFloatingPopupTopmostForShellMenu() const;
    void BeginShellPopupMenuLayer();
    void EndShellPopupMenuLayer();
    class ShellPopupMenuLayerGuard
    {
    public:
        explicit ShellPopupMenuLayerGuard(DesktopApp& app);
        ~ShellPopupMenuLayerGuard();
        ShellPopupMenuLayerGuard(
            const ShellPopupMenuLayerGuard&) = delete;
        ShellPopupMenuLayerGuard& operator=(
            const ShellPopupMenuLayerGuard&) = delete;

    private:
        DesktopApp& app_;
        bool active_ = false;
    };
    /**
     * @brief 判断桌面项是否为受保护的系统图标（如回收站）。
     * @param item 桌面项
     * @return 受保护返回 true
     */
    bool IsProtectedDesktopIcon(const DesktopItem& item) const;
    /**
     * @brief 判断上下文菜单中的命令是否为外壳重命名命令。
     * @param contextMenu 上下文菜单接口指针
     * @param commandOffset 命令偏移量
     * @return 是重命名命令返回 true
     */
    bool IsShellRenameCommand(IContextMenu* contextMenu, UINT commandOffset) const;
    bool IsShellDeleteCommand(
        IContextMenu* contextMenu, UINT commandOffset) const;

    // ── Grid helpers ────────────────────────────────────────
    /**
     * @brief 从坐标点查找所在的网格页面。
     * @param point 客户端坐标
     * @return 网格页面指针，未找到返回 nullptr
     */
    const GridPage* GridPageFromPoint(POINT point) const;
    /** @brief 根据屏幕坐标定位网格页面（通过 MonitorFromPoint 匹配）。 */
    const GridPage* GridPageFromScreenPoint(POINT screenPoint) const;
    /** @brief 调整网格行数。 @param delta 行数增量 */
    void AdjustGridRows(int delta);
    /** @brief 调整网格列数。 @param delta 列数增量 */
    void AdjustGridColumns(int delta);
    /** @brief 将右键所在页面设置为指定行列预设。 */
    void SetGridDimensions(int columns, int rows);
    /** @brief 捕获设置页使用的有序页面与网格快照。 */
    snowdesktop::PageLayoutSnapshot CapturePageLayoutSnapshot() const;
    snowdesktop::page_management::RemovalPlan PlanPageRemoval(const std::wstring& pageId) const;
    snowdesktop::PageRemovalImpact AnalyzePageRemoval(const std::wstring& pageId) const;
    snowdesktop::PageLayoutOperationResult RenamePage(std::uint64_t expectedRevision,
        const std::wstring& pageId, const std::wstring& name);
    snowdesktop::PageLayoutOperationResult RemovePage(std::uint64_t expectedRevision,
        const std::wstring& pageId);
    bool CommitPageMutation(const std::function<void()>& change,
        const std::vector<std::size_t>& removedGuideIndices = {});
    void ConfirmPageRemoval(const std::wstring& pageId, POINT point);
    bool PageIsNavigable(const std::wstring& pageId) const;
    /** @brief 分析按页面 ID 调整网格时会被重新安置的内容。 */
    snowdesktop::PageGridChangeImpact AnalyzePageGridChange(
        const std::wstring& pageId, int columns, int rows) const;
    /** @brief 从设置页提交完整页面顺序。 */
    snowdesktop::PageLayoutOperationResult ApplyPageOrderFromSettings(
        std::uint64_t expectedRevision,
        const std::vector<std::wstring>& pageIds);
    /** @brief 从设置页按页面 ID 提交网格行列数。 */
    snowdesktop::PageLayoutOperationResult ApplyPageGridFromSettings(
        std::uint64_t expectedRevision,
        const std::wstring& pageId, int columns, int rows);
    /** @brief 从设置页新增页面。 */
    snowdesktop::PageLayoutOperationResult AddPageFromSettings(
        std::uint64_t expectedRevision);
    /** @brief 根据显示器宽高比和对角线英寸计算舒适的推荐网格。 */
    GridSpan CalculateRecommendedGridDimensions(
        int aspectWidth, int aspectHeight, float diagonalInches) const;
    /** @brief 从坐标点所在显示器切换首屏锁定（持久化、与末屏锁互斥）。 @param screenPoint 屏幕坐标 */
    void ToggleFirstPagePin(POINT screenPoint);
    /** @brief 从坐标点所在显示器切换末屏锁定（持久化、与首屏锁互斥）。 @param screenPoint 屏幕坐标 */
    void ToggleLastPagePin(POINT screenPoint);
    /** @brief 设置图标间距比例。 @param value 间距倍率 */
    void SetIconSpacing(float value);
    /** @brief 轻量预览图标间距，不保存布局或重新求解 Dock。 */
    void PreviewIconSpacing(float value);
    float GetLayoutSpacingScale() const { return iconSpacingScale_; }
    void PreviewContentSpacing(float vertical, float listRows);
    void SetContentSpacing(float vertical, float listRows);
    snowdesktop::layout_spacing_rules::ContentSpacing GetScrollingIconSpacing() const
    { return {1.0f, scrollingIconSpacingYScale_}; }
    snowdesktop::layout_spacing_rules::ContentSpacing GetListSpacing() const
    { return {iconSpacingScale_, listRowSpacingScale_}; }
    /** @brief 设置页面级图标大小倍率。 */
    void SetItemIconSize(float value);
    /** @brief 轻量预览页面级图标大小，不保存布局。 */
    void PreviewItemIconSize(float value);
    float GetItemIconSizeScale() const { return itemIconSizeScale_; }
    /** @brief 调整图标间距比例。 @param delta 间距增量 */
    void AdjustIconSpacing(float delta);
    /** @brief 设置图标标题字号（cu）。 @param valueCu cu 字号 */
    void SetItemFontSize(float valueCu);
    /** @brief 实时预览图标标题字号，不保存布局。 */
    void PreviewItemFontSize(float valueCu);
    /** @brief 设置组件列表字号（cu）。 @param valueCu cu 字号 */
    void SetListItemFontSize(float valueCu);
    /** @brief 实时预览组件列表字号，不保存布局。 */
    void PreviewListItemFontSize(float valueCu);
    float GetListItemFontSize() const { return listItemFontSizeCu_; }
    /** @brief 设置扇形展开标题字号（cu）。 */
    void SetFanTitleFontSize(float valueCu);
    /** @brief 实时预览扇形展开标题字号，不保存布局。 */
    void PreviewFanTitleFontSize(float valueCu);
    /** @brief 设置图标标题字体粗细。 @param weight 未经深色文字补偿的 DWRITE_FONT_WEIGHT */
    void SetItemFontWeight(DWRITE_FONT_WEIGHT weight);
    /** @brief 实时预览标题字体粗细，不保存布局。 */
    void PreviewItemFontWeight(DWRITE_FONT_WEIGHT weight);
    DWRITE_FONT_WEIGHT GetItemFontWeight() const;
    void SetShortcutArrowMode(int mode);
    void SetGroupComponentBadges(bool enabled);
    bool ShouldDrawShortcutArrow(bool isShortcut, bool isApplicationShortcut) const;
    bool ShouldUseDemoIdentity(const DesktopItem& item) const;
    std::wstring GetDemoIdentityTitle(std::wstring_view identity) const;
    std::wstring GetDemoCollectionIdentityTitle(
        const DesktopWidget& collection, std::wstring_view identity) const;
    ID2D1Bitmap1* GetDemoIdentityBitmap(size_t visualIndex);
    bool AreDemoIdentityAssetsAvailable() const;
    const std::filesystem::path& GetDemoIdentityIconDirectory() const;
    const std::filesystem::path& GetDemoIdentityIconPath(
        size_t visualIndex) const;
    void StartDemoIconLoader();
    void StopDemoIconLoader();
    void ResetDemoIconLoader();
    void QueueDemoIdentityBitmap(size_t visualIndex);
    void OnDemoIconDecoded(LPARAM lParam);
    void DrawDemoIdentityIcon(ID2D1RenderTarget* context,
        std::wstring_view identity, RECT iconRect, float opacity = 1.0f);
    void DrawDemoCollectionIdentityIcon(ID2D1RenderTarget* context,
        const DesktopWidget& collection, std::wstring_view identity,
        RECT iconRect, float opacity = 1.0f);
    void DrawDemoIdentityVariantBadge(ID2D1RenderTarget* context,
        size_t variantIndex, RECT iconRect, float opacity);
    /** @brief 设置是否开启全局图标美化。 */
    void SetIconBeautifyEnabled(bool enabled);
    void SetIconShadows(snowdesktop::IconShadowSettings settings);
    void SetIconBeautifySettings(
        const snowdesktop::IconBeautifySettings& settings,
        bool beautifyFileThumbnails,
        snowdesktop::IconBeautifyUpdateKind updateKind =
            snowdesktop::IconBeautifyUpdateKind::Commit);
    /** @brief 应用页面到显示器的映射关系（编排清理/补齐/重排/映射）。 */
    snowdesktop::page_mapping::State PageMappingState();
    snowdesktop::page_mapping::Services PageMappingServices();
    void ApplyPageMapping();
    void PublishDesktopPages();
    bool SwitchDesktopPage(std::size_t index, std::string_view id);
    /** @brief 清理溢出区空页（保留前 N-1 槽位页与末屏当前显示的空页）。 */
    void PruneEmptyOverflowPages();
    /** @brief 删除所在页面已经出现其他可见内容的 Guide 占位组件。 */
    bool RemoveRedundantGuideWidgets();
    /** @brief 按显示器数量补齐前 N-1 个槽位页。 */
    void PadPagesToMonitorCount();
    /** @brief 将页面 ID 重排为连续的 __page:1,2,3...（封装 NormalizePageIds 的有变动才执行）。 */
    void CompactPageIds();
    /** @brief 将 savedPageIds_ 映射到各显示器（末屏翻页 + pageOffset 钳制）。 */
    void MapPagesToMonitors();
    /** @brief 获取最大页面偏移量。 @return 最大偏移页数 */
    int MaxPageOffset() const;
    /**
     * @brief 判断页面是否有内容。
     * @param pageId 页面标识
     * @return 有内容返回 true
     */
    bool PageHasContent(const std::wstring& pageId, bool includeGuide = true) const;
    /**
     * @brief 从起始偏移沿指定方向查找下一个非空页面。
     * @param fromOffset 起始偏移
     * @param direction 方向（1 或 -1）
     * @return 找到的偏移量
     */
    int NextNonEmptyOffset(int fromOffset, int direction) const;
    /** @brief 按 delta 翻页，自动对齐到有内容的页面。 @param delta 方向（1 或 -1） */
    void NavigatePageOffset(int delta);
    /** @brief 跳转到指定的页面偏移量。 @param targetOffset 目标偏移 */
    void JumpToPageOffset(int targetOffset);
    /** @brief 新增空白分页，放置指南组件并自动跳转。 */
    void AddNewPage(bool notifyFailure = true, bool appendDuringDrag = false);
    GridSpan SavedOrDefaultPageGridDimensions(const std::wstring& pageId) const;
    DesktopWidget MakePageGuide(const std::wstring& pageId, GridSpan dimensions);
    void QueueDragPageCleanup(bool pruneEmptyPages = false);
    void ReconcileDragPages();
    /** @brief 生成唯一的 __page:N 格式页面 ID。 */
    std::wstring GeneratePageId() const;
    /** @brief 每次加载布局时将页面 ID 重新规整为 __page:1, __page:2... 顺序。 */
    void NormalizePageIds();
    /** @brief 获取保存页面的显示名称（首屏/分页1/分页2...）。 @param index 在 savedPageIds_ 中的索引 */
    std::wstring GetPageDisplayName(int index) const;
    size_t FirstMonitorOrderIndex() const;
    /** @brief 构建显示器渲染顺序列表。 @return 显示器索引列表 */
    std::vector<size_t> BuildMonitorRenderOrder() const;
    /** @brief 获取当前显示首屏页的网格页面。 */
    const GridPage* GetFirstPageGridPage() const;
    /**
     * @brief 尝试在网格中查找空闲单元格。
     * @param span 网格跨度
     * @param usedSlots 已占用槽位集合
     * @param[out] result 找到的空闲单元格
     * @param preferredPageId 首选页面 ID
     * @param preferredStartSlot 首选起始槽位
     * @return 是否找到空闲单元格
     */
    bool TryFindFreeCell(GridSpan span, std::unordered_set<std::wstring>& usedSlots, GridCell& result,
        const std::wstring& preferredPageId = L"", int preferredStartSlot = 0) const;
    /** @brief 在已占用集合中标记指定网格区域。 @param usedSlots 已占用集合 @param cell 网格单元格 @param span 跨度 */
    static void MarkGridArea(std::unordered_set<std::wstring>& usedSlots, const GridCell& cell, GridSpan span);
    /** @brief 检查指定网格区域是否已被标记。 @param usedSlots 已占用集合 @param cell 网格单元格 @param span 跨度 @return 全部标记返回 true */
    static bool AreGridSlotsMarked(const std::unordered_set<std::wstring>& usedSlots, const GridCell& cell, GridSpan span);
    /** @brief 检查网格区域是否有效（不越界）。 @param cell 网格单元格 @param span 跨度 @return 有效返回 true */
    static bool IsGridAreaValid(const GridCell& cell, GridSpan span);
    /** @brief 重新布局被移位的桌面项。 */
    void RelayoutDisplacedItems();
    /**
     * @brief 把解除收纳的桌面项按新文件规则重新寻找桌面空位。
     * @param keys 解除收纳的布局键（大小写不敏感）
     * @return 至少一项改变了位置时返回 true
     */
    bool PlaceReleasedDesktopItems(const std::vector<std::wstring>& keys);

    // ── Drag helpers ───────────────────────────────────────
    /**
     * @brief 从坐标点计算对应的网格单元格。
     * @param point 客户端坐标
     * @return 网格单元格
     */
    GridCell CellFromPoint(POINT point) const;
    /**
     * @brief 从坐标点计算对应的网格单元格（拖拽放置用，按左上角边界命中而非中心距离）。
     * @param point 客户端坐标
     * @return 网格单元格
     */
    GridCell CellFromPointForDrag(POINT point) const;
    /** @brief 在鼠标所在页，将拖拽原点吸附到最近的网格原点。 */
    GridCell CellFromDragOrigin(POINT origin, POINT pointer) const;
    /**
     * @brief 根据坐标和轴向获取网格轴索引。
     * @param page 网格页面
     * @param coordinate 坐标值
     * @param horizontal true 为水平轴，false 为垂直轴
     * @return 轴索引
     */
    static int GetGridAxisIndexFromPoint(const GridPage& page, int coordinate, bool horizontal);
    /**
     * @brief 根据目标单元格查找最佳的放置位置。
     * @param sourceList 本次拖动的来源（桌面大图标仅接受请求落点）
     * @param targetCell 目标单元格
     * @return 最佳放置单元格
     */
    GridCell FindBestDropCell(const DragSourceList& sourceList, GridCell targetCell) const;
    /** @brief 待处理的网格移动项（索引 + 目标单元格）。 */
    struct PendingGridMove { size_t index; GridCell cell; bool widget = false; };
    /**
     * @brief 构建选中项的移动计划。
     * @param targetCell 目标单元格
     * @return 待处理的移动列表
     */
    std::vector<PendingGridMove> BuildSelectedMove(GridCell targetCell, const DragSourceList* sources = nullptr) const;
    /**
     * @brief 构建桌面区域的放置预览列表。
     * @param sourceList 拖拽源列表
     * @param targetCell 目标单元格
     * @param internalMove 是否为内部移动
     * @return 放置预览列表
     */
    std::vector<DropLanding> BuildDesktopLandings(const DragSourceList& sourceList,
        GridCell targetCell, bool internalMove) const;
    /**
     * @brief 判断网格区域是否被非选中项占用。
     * @param cell 网格单元格
     * @param span 跨度
     * @return 被占用返回 true
     */
    bool IsGridAreaOccupiedByUnselected(const GridCell& cell, GridSpan span) const;
    /** @brief 移动选中项到指定的目标单元格。 @param targetCell 目标单元格 */
    void MoveSelectedItemsToCell(GridCell targetCell);
    /** @brief 更新拖拽组的原点位置。 */
    void UpdateDragGroupOrigin();
    /**
     * @brief 获取拖拽的目标点（考虑吸附效果）。
     * @param current 当前鼠标坐标
     * @return 调整后的目标点
     */
    POINT GetDragTargetPoint(POINT current) const;
    /** @brief 按来源锚定语义解析桌面请求格。 */
    GridCell ResolveDesktopRequestCell(
        const DragSourceList& sourceList, POINT current) const;
    /** @brief 按当前目标与拖拽热点刷新桌面放置反馈的语义网格。 */
    void RefreshDragPresentationAnchor();
    /** @brief 为选中的桌面项创建拖拽数据对象。 @return COM 数据对象 */
    ComPtr<IDataObject> CreateSelectedDataObject() const;
    /**
     * @brief 为指定路径列表创建文件拖拽数据对象。
     * @param paths 文件路径列表
     * @return COM 数据对象
     */
    static ComPtr<IDataObject> CreateFileDropDataObject(const std::vector<std::wstring>& paths);
    static ComPtr<IDataObject> CreateShellItemDragData(
        const std::wstring& path, PCIDLIST_ABSOLUTE shellId = nullptr, int dragIconSize = 0);
    /**
     * @brief 为指定项列表创建拖拽数据对象。
     * @param sourceItems 源项指针列表
     * @return COM 数据对象
     */
    ComPtr<IDataObject> CreateDataObjectForItems(const std::vector<Item*>& sourceItems) const;
    /**
     * @brief 根据键值查找桌面项的索引。
     * @param key 桌面项键值
     * @return 索引，未找到返回 -1
     */
    size_t FindItemIndexByKey(const std::wstring& key) const;
    /** @brief 重建桌面项目布局键索引。 */
    void RefreshDesktopItemIndexCache();
    /** @brief 重建所有桌面型组件已收纳键缓存。 */
    void RefreshCollectedKeysCache();
    /**
     * @brief 从所有部件中移除指定的桌面键值。
     * @param keys 需要移除的键值列表
     */
    void RemoveDesktopKeysFromWidgets(const std::vector<std::wstring>& keys);
    /** @brief 快照当前桌面键值集合。 @return 桌面键值集合 */
    std::unordered_set<std::wstring> SnapshotDesktopKeys() const;
    /**
     * @brief 构建拖拽源列表。
     * @param sourceItems 源项指针列表
     * @param origin 来源容器
     * @return 拖拽源列表
     */
    DragSourceList BuildDragSourceList(const std::vector<Item*>& sourceItems, Container* origin) const;
    /**
     * @brief 构建放置预览列表。
     * @param sourceList 拖拽源列表
     * @param target 目标容器
     * @param targetSlot 目标槽位
     * @param region 命中区域
     * @param mods 修饰键
     * @param dropPoint 放置坐标
     * @return 放置预览列表
     */
    DropPreviewList BuildDropPreviewList(const DragSourceList& sourceList, Container* target,
        Slot* targetSlot, HitRegion region, int mods, POINT dropPoint) const;
    /**
     * @brief 构建外部拖拽到桌面的放置预览。
     * @param targetCell 目标单元格
     * @param count 项目数量
     * @return 放置预览列表
     */
    DropPreviewList BuildExternalDesktopPreviewList(GridCell targetCell, size_t count,
        std::optional<POINT> point = std::nullopt) const;
    /**
     * @brief 执行完整的放置流水线（包括内部移动和外部文件放置）。
     * @param sourceList 拖拽源列表
     * @param preview 放置预览
     * @return 操作是否成功
     */
    using FileOperationCompletion = std::function<void(bool)>;
    bool ExecuteDropPipeline(const DragSourceList& sourceList,
        const DropPreviewList& preview,
        FileOperationCompletion completion = {},
        bool executeSynchronously = false,
        std::shared_ptr<snowdesktop::ShellFileOperationResult> result = {},
        const std::function<bool(const DesktopWidget*)>& stagedTargetIsCurrent = {});
    /**
     * @brief 执行内部拖拽放置计划。
     * @param sourceList 拖拽源列表
     * @param preview 放置预览
     * @return 操作是否成功
     */
    bool ExecuteInternalDropPlan(const DragSourceList& sourceList, const DropPreviewList& preview);
    void SelectInternalDropResults(const DragSourceList& sources, const DropPreviewList& preview,
        const std::wstring& widgetId);
    /**
     * @brief 执行基于文件的拖拽放置计划（来自外部或内部文件）。
     * @param sourceList 拖拽源列表
     * @param preview 放置预览
     * @return 操作是否成功
     */
    bool ExecuteFileBackedDropPlan(const DragSourceList& sourceList,
        const DropPreviewList& preview,
        FileOperationCompletion completion = {},
        bool executeSynchronously = false,
        std::shared_ptr<snowdesktop::ShellFileOperationResult> result = {});
    /**
     * @brief 将文件实际写入桌面（从源列表物化）。
     * @param sourceList 拖拽源列表
     * @param action 放置动作
     * @param duplicateDesktopCopyNames 是否去重同名文件
     * @param[out] createdPathsBySource 可选，源索引到创建路径的映射
     * @return 操作是否成功
     */
    bool MaterializeFilesToDesktop(const DragSourceList& sourceList, DropAction action,
        bool duplicateDesktopCopyNames,
        std::unordered_map<size_t, std::wstring>* createdPathsBySource,
        FileOperationCompletion completion,
        bool executeSynchronously = false,
        std::shared_ptr<snowdesktop::ShellFileOperationResult> result = {},
        const std::wstring& destinationOverride = {});
    /**
     * @brief 将文件写入指定的目标文件夹。
     * @param sourceList 拖拽源列表
     * @param folder 目标文件夹路径
     * @param action 放置动作
     * @return 操作是否成功
     */
    bool MaterializeFilesToFolder(const DragSourceList& sourceList, const std::wstring& folder,
        DropAction action, FileOperationCompletion completion,
        bool executeSynchronously = false,
        std::shared_ptr<snowdesktop::ShellFileOperationResult> result = {});
    /**
     * @brief 目标文件夹是否为某个源文件夹自身或其子目录（含 .lnk 解析）。
     *
     * 与 Explorer 一致：文件夹不能拖入它自身或它内部的子目录，
     * 否则 Shell 会把文件夹递归复制进自己。
     * @param sourcePaths 拖拽源路径列表
     * @param targetFolder 目标文件夹路径
     * @return 命中自包含时返回 true
     */
    bool IsSelfContainedFolderDrop(const std::vector<std::wstring>& sourcePaths,
        const std::wstring& targetFolder) const;
    /** @brief 将路径操作加入独立 Shell STA 队列。 */
    bool QueueShellFileOperation(
        std::vector<snowdesktop::ShellFileOperationStep> steps,
        FileOperationCompletion completion);
    /** @brief 将通用 Shell 文件操作请求加入独立 STA 队列。 */
    bool QueueShellFileOperation(
        snowdesktop::ShellFileOperationRequest request,
        FileOperationCompletion completion,
        std::function<void()> readOutputsOnWorker = {});
    bool DispatchMaterializedFileOperation(snowdesktop::ShellFileOperationRequest request,
        FileOperationCompletion completion, bool synchronously);
    bool QueueFileDeletion(std::vector<std::wstring> paths, bool permanentDelete,
        FILEOP_FLAGS extraRecycleFlags = 0, std::wstring refreshFolder = {});
    static constexpr UINT kFileUndoCommand = 42990;
    static constexpr UINT kFileRedoCommand = 42991;
    bool CanApplyFileHistory(bool redo) const;
    bool QueueFileHistory(bool redo);
    void AppendFileHistoryMenu(HMENU menu);
    std::optional<DWORD> TryDropShellNamespaceFiles(
        IDataObject* source, POINT point, DWORD keys, DWORD allowedEffects);
    /** @brief 将路径型 IDropTarget 放置加入独立 Shell STA 队列。 */
    bool QueueShellDrop(
        std::vector<std::wstring> sourcePaths,
        std::wstring targetParsingName,
        DWORD keyState,
        POINTL screenPoint,
        DWORD allowedEffects,
        FileOperationCompletion completion, bool recycleTarget = false);
    bool IsRecycleDropTarget(Item* item) const;
    /** @brief 按 OLE 异步协议将原始数据对象 marshal 到 Shell STA。 */
    bool QueueAsyncShellDrop(
        IDataObject* dataObject,
        std::wstring targetParsingName,
        DWORD keyState,
        POINTL screenPoint,
        DWORD allowedEffects,
        FileOperationCompletion completion,
        std::function<bool(IDataObject*)> dataObjectPreflight = {},
        bool allowSynchronousClipboardSource = false,
        snowdesktop::ShellDropRequest::ClipboardTracking clipboardTracking = {});
    /** @brief 为路径型外部放置建立一次 OLE 异步完成通知。 */
    bool PrepareOleAsyncFileOperation(
        IDataObject* dataObject,
        DWORD completionEffect,
        FileOperationCompletion completion,
        FileOperationCompletion& asyncCompletion);
    /** @brief 向 Shell 数据源报告目标已完成的拖放效果。 */
    static void ReportPerformedDropEffect(
        IDataObject* dataObject, DWORD effect);
    /** @brief 在 UI 线程处理 Shell 文件操作完成通知。 */
    void OnShellFileOperationCompleted(LPARAM lParam);
    /** @brief 停止文件操作线程并清理未投递的 UI 完成通知。 */
    void StopShellFileOperationWorker();
    struct UrlDropReplacementShortcut
    {
        std::wstring path;
        DWORD volumeSerialNumber = 0;
        DWORD fileIndexHigh = 0;
        DWORD fileIndexLow = 0;
        bool identityValid = false;
    };
    /** @brief 排队识别并下载一个仅提供 URL 的桌面资源。 */
    bool QueueUrlDropDownload(
        std::vector<std::wstring> urls, DropPreviewList preview,
        std::vector<UrlDropReplacementShortcut>
            replacementShortcuts = {},
        std::wstring shortcutFallbackUrl = {});
    /** @brief 按目标与文件身份核验并删除本次 Shell 新建的快捷方式。 */
    static bool RemoveMatchingUrlDropShortcuts(
        const std::vector<UrlDropReplacementShortcut>& shortcuts,
        const std::wstring& expectedTarget);
    /** @brief 在 UI 线程完成 URL 资源的桌面落位。 */
    void OnUrlDropDownloadCompleted(LPARAM lParam);
    /** @brief 停止 URL 下载线程并清理尚未处理的完成消息。 */
    void StopUrlDropDownloadWorker();
    void AppendWebsiteIconMenu(HMENU menu, const std::wstring& path);
    void FetchWebsiteIcon(const std::wstring& path);
    void OnWebsiteIconReady();
    void StopWebsiteIconWorker();
    /**
     * @brief 缓存待处理的放置信息（用于外壳刷新后恢复）。
     * @param sourceList 拖拽源列表
     * @param preview 放置预览
     * @param existingKeys 现有的桌面键快照
     * @param createdPathsBySource 可选，已创建路径的映射
     */
    void CaptureDesktopLargeIconCopies(PendingLandingCache& cache, const DragSourceList& sources) const;
    PendingLandingCache BuildPendingLandingCache(const DragSourceList& sourceList,
        const DropPreviewList& preview, const std::unordered_set<std::wstring>& existingKeys,
        const std::unordered_map<size_t, std::wstring>* createdPathsBySource = nullptr);
    void StorePendingLandingCache(const DragSourceList& sourceList, const DropPreviewList& preview,
        const std::unordered_set<std::wstring>& existingKeys,
        const std::unordered_map<size_t, std::wstring>* createdPathsBySource = nullptr);
    std::wstring PendingFolderPopupId() const;
    PendingFolderPlacement BuildPendingFolderPlacement(
        const DesktopWidget& targetWidget,
        size_t insertIndex,
        const DragSourceList* sourceList = nullptr) const;
    void ActivatePendingFolderPlacement(
        PendingFolderPlacement placement);
    /**
     * @brief 判断拖拽是否为基于文件的放置。
     * @param sourceList 拖拽源列表
     * @param targetKind 目标类型
     * @param action 放置动作
     * @return 基于文件返回 true
     */
    bool IsDropFileBacked(const DragSourceList& sourceList, DropTargetKind targetKind,
        DropAction action) const;
    /** @brief 判断拖拽是否来自开启自动收集的桌面文件组件。 */
    bool IsAutoCollectFileCategorySource(const DragSourceList& sourceList) const;
    /** @brief 在 D2D 上下文中绘制桌面放置预览列表。 @param ctx D2D 上下文 @param preview 放置预览列表 */
    void DrawDesktopDropPreviewList(ID2D1DeviceContext* ctx, const DropPreviewList& preview);
    void DrawDesktopFileMarker(ID2D1DeviceContext* context, const RECT& bounds, bool insertion);
    /** @brief 获取或重建缓存的桌面放置预览（位置/动作不变时复用缓存，避免每帧重建）。 */
    const DropPreviewList& GetCachedDesktopDropPreview(bool hasItemDrag, const DragSourceList& sourceList,
        Container* target, Slot* slot, HitRegion region, int mods, POINT dragPoint);

    // ── Rendering helpers ───────────────────────────────────
    snowdesktop::PageItemVisualMetrics GetPageItemVisualMetrics(
        const GridPage& page) const;
    snowdesktop::PageItemVisualMetrics GetItemVisualMetrics(
        RECT bounds, int componentTitleLines = 0) const;
    /** @brief 从项边界矩形计算图标区域。 @param bounds 项边界 @return 图标矩形 */
    RECT GetItemIconRect(RECT bounds, int componentTitleLines = 0) const;
    /** @brief 从快捷导航项边界计算图标区域（独立于桌面网格缩放）。 @param bounds 项边界 @return 图标矩形 */
    RECT GetQuickNavItemIconRect(RECT bounds) const;
    /** @brief 从项边界矩形计算文本区域。 @param bounds 项边界 @param expanded 是否展开 @return 文本矩形 */
    RECT GetItemTextRect(RECT bounds, bool expanded, int componentTitleLines = 0) const;
    RECT GetItemRenameRect(RECT bounds, int componentTitleLines = 0) const;
    bool IsRenamingItem(const DesktopItem* item) const;
    bool IsRenamingItem(const FolderEntry* entry) const;
    /** @brief 获取项目所在网格单元相对于 92x116 基准尺寸的布局缩放比例。 */
    float GetItemLayoutScale(RECT bounds) const;
    bool UpdateWidgetHandleCursor(POINT point);
    /** @brief 从项边界矩形计算选中框区域。 @param bounds 项边界 @param expanded 是否展开 @return 选中框矩形 */
    RECT GetItemSelectionRect(RECT bounds, bool expanded, int componentTitleLines = 0) const;
    /**
     * @brief 绘制圆角矩形。
     * @param ctx D2D 上下文
     * @param rect 矩形区域
     * @param radius 圆角半径
     * @param fill 填充色
     * @param stroke 边框色
     * @param strokeWidth 边框宽度
     */
    void DrawD2DRoundedRectangle(ID2D1RenderTarget* ctx, RECT rect, float radius,
        D2D1_COLOR_F fill, D2D1_COLOR_F stroke, float strokeWidth = 1.0f);
    /**
     * @brief 使用亚像素矩形绘制圆角填充与边框。
     */
    void DrawD2DRoundedRectangle(ID2D1RenderTarget* ctx,
        D2D1_RECT_F rect, float radius,
        D2D1_COLOR_F fill, D2D1_COLOR_F stroke,
        float strokeWidth = 1.0f);
    /**
     * @brief 绘制填充矩形。
     * @param ctx D2D 上下文
     * @param rect 矩形区域
     * @param fill 填充色
     * @param stroke 边框色
     */
    void DrawD2DFilledRectangle(ID2D1RenderTarget* ctx, RECT rect,
        D2D1_COLOR_F fill, D2D1_COLOR_F stroke);
    /** @brief 绘制 1 像素分隔线（水平或垂直细矩形）。 @param ctx D2D 上下文 @param rect 分隔线矩形 @param color 颜色 */
    void DrawD2DSeparator(ID2D1RenderTarget* ctx, RECT rect, const D2D1_COLOR_F& color);
    /**
     * @brief 绘制项的文字标签。
     * @param ctx D2D 上下文
     * @param bounds 边界矩形
     * @param text 文字内容
     * @param selected 是否选中
     * @param opacity 透明度
     * @param componentPanel 标题位于组件面板内，毛玻璃下使用轻阴影
     */
    void DrawItemText(ID2D1RenderTarget* ctx, RECT bounds,
        const std::wstring& text, bool selected, float opacity = 1.0f,
        bool lightTheme = false, bool componentPanel = false, int titleLines = 0);
    void DrawItemSelectionBackground(ID2D1RenderTarget* ctx, RECT bounds,
        int state, bool lightTheme, float opacity = 1.0f, int titleLines = 0);
    int ResolveItemTitleLines(const DesktopWidget* widget = nullptr, bool popupHosted = false) const;
    /**
     * @brief 快捷导航大图标下标签的自绘文本（不依赖桌面 DrawItemText）。
     * 使用 quickNavigation_->itemTextFormat（变量字体 + 细字重），居中、可换行。
     */
    void DrawQuickNavItemText(ID2D1RenderTarget* ctx, RECT bounds,
        const std::wstring& text, bool selected, bool lightTheme);
    void DrawComponentListTitle(ID2D1DeviceContext* context, RECT textRect,
        const std::wstring& text, float scale, float fontSize, bool lightTheme,
        const snowdesktop::ItemTitleRenderer::ScrollOffset& scrollOffset);
    /**
     * @brief 使用指定格式绘制 D2D 文字。
     * @param ctx D2D 上下文
     * @param text 文字内容
     * @param rect 绘制矩形
     * @param format 文字格式
     * @param color 文字颜色
     * @param wordWrapping 换行模式，默认保持单行
     */
    void DrawD2DText(ID2D1RenderTarget* ctx, const std::wstring& text,
        RECT rect, IDWriteTextFormat* format, const D2D1_COLOR_F& color,
        DWRITE_WORD_WRAPPING wordWrapping = DWRITE_WORD_WRAPPING_NO_WRAP);
    /**
     * @brief 绘制带省略号（可选）的单行文本，覆盖对齐方式。
     * @param ctx D2D 上下文
     * @param text 文本
     * @param rect 矩形
     * @param format 基础文本格式（字号/字重）
     * @param color 颜色
     * @param hAlign 水平对齐
     * @param vAlign 垂直对齐
     * @param ellipsis 是否启用末尾省略号
     * @param cachedLayout 可选的已配置文字布局；其对齐与省略设置由调用方负责
     */
    void DrawD2DTextEllipsis(ID2D1RenderTarget* ctx, const std::wstring& text,
        RECT rect, IDWriteTextFormat* format, const D2D1_COLOR_F& color,
        DWRITE_TEXT_ALIGNMENT hAlign = DWRITE_TEXT_ALIGNMENT_LEADING,
        DWRITE_PARAGRAPH_ALIGNMENT vAlign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER, bool ellipsis = true,
        IDWriteTextLayout* cachedLayout = nullptr);
    /**
     * @brief 绘制集合弹出面板内容。
     * @param ctx D2D 上下文
     * @param applyAnimation 是否应用当前缩放动画
     * @param preparedRect 已为当前快照计算好的面板位置
     */
    void DrawCollectionPopup(
        ID2D1DeviceContext* ctx,
        bool applyAnimation = true, const RECT* preparedRect = nullptr,
        snowdesktop::CollectionPopupIconMaterials::PaintResult* popupIcons = nullptr);
    std::span<const snowdesktop::PanelBackdropIcon> CollectionPopupIconBackdrops() const;
    void PublishCollectionPopupIconBackdrops(snowdesktop::CollectionPopupIconMaterials::Icons icons);
    void PublishCollectionPopupFanBackdrops();
    RECT GetLuaWidgetPanelLayoutRect() const;
    RECT GetLuaWidgetPanelRect() const;
    bool IsPointOccludedByLuaWidgetPanel(POINT point) const;
    RECT GetLuaWidgetPanelReservedRect() const;
    bool LuaWidgetPanelContains(const RECT& panel, POINT point) const;
    POINT GetLuaWidgetPanelAnimationAnchor(const RECT& panel) const;
    RECT GetLuaWidgetPanelSlideViewport(RECT panel) const;
    POINT GetLuaWidgetPanelSlideTravel(const RECT& panel) const;
    POINT GetLuaWidgetPanelSlideOffset(const RECT& panel) const;
    RECT GetLuaWidgetPanelVisualRect() const;
    RECT GetLuaWidgetPanelContentRect() const;
    RECT GetLuaWidgetPanelCloseRect() const;
    const PersonalizationSettings& GetLuaWidgetPanelAppearance() const;
    void DrawLuaWidgetPanel(
        ID2D1DeviceContext* ctx,
        bool applyAnimation = true);
    void PrepareLuaWidgetPanelAnimationCache();
    void ResetLuaWidgetPanelAnimationCache();
    void OpenLuaWidgetPanel(
        const LuaWidgetPanelRequest& request);
    void RefreshLuaWidgetPanel(const LuaWidgetPanelRequest& request);
    void DismissPopupsForDrag(bool keepTray = false);
    void CloseLuaWidgetPanel(
        const std::wstring& widgetId = L"",
        const char* reason = "dismissed");
    void FinalizeCloseLuaWidgetPanel(
        bool allowPendingOpen = true);
    void ReleaseLuaWidgetPanelCaptureIfOwned();
    void ForgetLuaWidgetPanelCapture(HWND hostWindow);
    /** @brief 在动画开始前将完整弹窗录制到 GPU 位图。 */
    void PrepareCollectionPopupAnimationCache();
    bool DrawCollectionPopupAnimationCache(const RECT* preparedRect = nullptr);
    void RefreshCollectionPopupAnimationContent();
    /** @brief 撤下弹窗动画并使旧内容失效，保留有界的可复用存储。 */
    void ResetCollectionPopupAnimationCache();
    struct FolderPreviewTarget
    {
        std::wstring path;
        std::wstring sourceStamp;
        std::wstring desktopKey;
        std::wstring sourceId;
        std::wstring hostId;
        std::wstring rendererId;
        std::optional<RECT> inlineBounds;
        POINT anchor{};
        bool knownDirectory = false;
        bool knownFile = false;
        bool directoryShortcut = false;
        bool inPopup = false;
        bool temporary = false;
    };
    static constexpr UINT kContextFolderPreviewOpen = 41074;
    std::optional<FolderPreviewTarget> FindFolderPreviewTarget(
        POINT point, bool keyboard = false, bool duringDrag = false);
    void AppendFolderPreviewOpenMenuItem(HMENU menu, POINT point, const std::wstring& path);
    bool TryFolderPreviewDoubleClick(POINT point, WPARAM keyState, const std::wstring& menuPath = {});
    bool TryFolderPreviewActivation(POINT point, WPARAM keyState, const std::wstring& menuPath, bool keyboard,
        std::uint64_t dragRequest = 0, std::optional<FolderPreviewTarget> rendererTarget = {});
    bool UpdateFolderPreviewDragDwell(POINT point);
    void CancelFolderPreviewDragDwell();
    void ResolveFolderPreviewOverflowDrop(POINT point);
    void ClearInlineFolderPreviewSelectionOutside(POINT point);
    bool HandleFolderPreviewHeaderPress(POINT point, bool keyboard = false);
    bool HandleFolderPreviewHeaderKey(WPARAM key, bool shift, bool repeated);
    bool ClearFolderPreviewHeaderFocus();
    bool RetainsInlineFolderPreview(const DesktopWidget& owner) const;
    bool IsFolderPreviewContentPrivate(const RECT& panel) const;
    bool SelectDockFolderPopupKeyboardItem(size_t visibleIndex, bool present = true);
    void SetFolderPreviewSearchOpen(bool open);
    bool HasFocusedFolderPreviewSearch() const;
    bool IsFolderPreviewSearchImeWindow(HWND window) const;
    float GetFolderPreviewInsertionPad(const RECT& popup, size_t index, bool after) const;
    void SyncFolderPreviewSortToOtherViews();
    bool HandleFolderPreviewBreadcrumbContextMenu(POINT point, bool show);
    UINT TrackFolderPreviewPathMenu(HMENU menu, POINT screenPoint, bool textOnly);
    void ShowFolderPreviewDirectory(const std::wstring& path, bool fromFan = false, bool present = true,
        bool keyboard = false);
    bool NavigateFolderPreviewBack(bool keyboard = false);
    void DiscardFolderPreview();
    void SaveFolderPreviewView();
    void SuspendDockFolderPreviewHome(snowdesktop::folder_preview::Session& session);
    bool ResumeFolderPreviewForPopup(const std::wstring& hostId, const std::wstring& sourceId);
    void ResumeInlineFolderPreview();
    void SuspendInlineFolderPreview();
    const DesktopWidget* FindInactiveInlineFolderPreviewHostAtPoint(POINT point) const;
    void ActivateInlineFolderPreviewAtPoint(POINT point, bool duringDrag = false);
    void SwapInlineFolderPreview(snowdesktop::folder_preview::InlinePreview& view);
    void RefreshInactiveInlineFolderPreviews(const snowdesktop::shell_refresh::Snapshot& snapshot);
    class InlineFolderPreviewProjection
    {
    public:
        InlineFolderPreviewProjection(DesktopApp* app, const std::wstring& hostId);
        ~InlineFolderPreviewProjection();
        InlineFolderPreviewProjection(const InlineFolderPreviewProjection&) = delete;
        InlineFolderPreviewProjection& operator=(const InlineFolderPreviewProjection&) = delete;
    private:
        DesktopApp* app_;
        snowdesktop::folder_preview::InlinePreview* view_ = nullptr;
    };
    void RestoreFolderPreviewHome(bool present);
    const snowdesktop::popup_resize_transition::Transition* GetCollectionPopupResizeTransition() const;
    snowdesktop::popup_resize_transition::Geometry GetPresentedCollectionPopupGeometry() const;
    void StartFolderPreviewPopupResize(snowdesktop::popup_resize_transition::Geometry before);
    void InvalidateCollectionPopupContent();
    void InvalidateCollectionPopupControls(bool immediate = false);
    void InvalidateWidgetControls(const WidgetContainer& owner, bool immediate = false);
    void PrepareWidgetSearchFocus(ScrollingItemWidget& target, bool selectOwner);
    void UpdateWidgetControlSelection(const DesktopWidget* nextOwner, const std::function<void()>& update,
        bool refreshPopup = true);
    bool PrepareCompositionAnimationOverlay(
        UiCompositionAnimationOverlay& overlay,
        const DragRenderCache& cache,
        const RECT& bounds,
        UiCompositionAnimationHost host);
    bool UpdateCompositionAnimationOverlayContent(
        UiCompositionAnimationOverlay& overlay,
        const DragRenderCache& cache);
    DesktopBackdropCompositor& AnimationHighlightCompositor(const UiCompositionAnimationOverlay& overlay);
    bool UpdateCompositionAnimationOverlay(
        UiCompositionAnimationOverlay& overlay,
        float scale, POINT anchor, float opacity,
        bool commit = true);
    bool AnimateCompositionAnimationOverlay(
        UiCompositionAnimationOverlay& overlay,
        float fromScale, float toScale,
        POINT anchor,
        float fromOpacity, float toOpacity,
        UINT durationMilliseconds,
        float normalizedScaleStartSlope = 0.0f,
        const snowdesktop::popup_motion_curve::Timeline* springTimeline = nullptr);
    bool QueueWidgetMarqueeComposition(
        const std::wstring& widgetId,
        const std::vector<snowdesktop::widget_runtime::NativeMarqueeText>& marquees,
        bool reducedMotion);
    bool FlushPendingWidgetMarqueeComposition();
    bool SyncWidgetMarqueeCompositionVisibility();
    void ResetWidgetMarqueeComposition();
    enum class WidgetCompositionRequest { Refresh, Present };
    bool QueueDesktopWidgetComposition(
        const std::wstring& widgetId, std::optional<RECT> damage = std::nullopt,
        WidgetCompositionRequest request = WidgetCompositionRequest::Refresh);
    void QueueWidgetDragRestoration();
    void UpdateDesktopWidgetCoverage(std::vector<RECT> coverage);
    bool SyncDesktopWidgetOcclusion(const DesktopWidget& widget, const RECT& bounds);
    void PauseWidgetMarqueeComposition(const std::wstring& widgetId);
    bool PresentQueuedDesktopWidgetComposition(bool passivePointerFrame = false,
        bool yieldToPopupResize = true);
    bool FlushPendingDesktopWidgetComposition(bool yieldToPopupResize = false,
        bool* srgbDamageOnly = nullptr);
    bool DeferRetainedDesktopWidgetCompositionForPopupResize();
    bool DeferWidgetUpdateDuringPopup(const DesktopWidget& widget,
        const DesktopWidgetCompositionItem& item, const RECT& bounds, std::optional<RECT> damage);
    void ReleaseWidgetUpdatesAfterPopup();
    void ScheduleDeferredDesktopWidgetPresentation();
    void FinishDesktopCompositionPaint();
    bool StartDesktopWidgetHoverRoll(DesktopWidgetCompositionItem& item,
        const RECT& frame, LONG collapsedHeight, float radius,
        const snowdesktop::popup_motion_curve::Timeline& timeline);
    void DrainDesktopWidgetSurfaceResults();
    bool HasDesktopWidgetComposition(
        const std::wstring& widgetId) const;
    bool DesktopWidgetHoverFadeEnabled() const;
    bool SubmitDesktopWidgetFadeOut(DesktopWidgetCompositionItem& item);
    bool SyncDesktopWidgetPresentationVisibility(const DesktopWidget& widget,
        const RECT& bounds, bool visible, bool animate);
    void StartDesktopWidgetHoverFade(DesktopWidgetCompositionItem& item, bool visible);
    bool AdvanceDesktopWidgetHoverFades(double nowMilliseconds);
    void SetDesktopWidgetCompositionVisible(
        const std::wstring& widgetId,
        bool visible,
        const RECT& bounds,
        bool retainOnHeightChange = false);
    void KeepDesktopWidgetBackdropPanels();
    void LogDesktopWidgetBackdropState(const wchar_t* phase) const;
    void RemoveDesktopWidgetComposition(
        const std::wstring& widgetId,
        bool invalidateRoot = true);
    void PruneDesktopWidgetCompositions();
    void TrimHiddenDesktopWidgetSurfaces();
    std::uint64_t GetDesktopWidgetSurfaceBytes(
        const std::wstring& widgetId) const;
    bool SyncDesktopWidgetCompositionZOrder();
    void ResetDesktopWidgetComposition();
    bool CommitCompositionAnimationFrame();
    bool FlushPendingCompositionCommit();
    /** @brief 提交并等待桌面/悬浮 Dock 的 DComp 状态真正越过呈现边界。 */
    bool WaitForCompositionPresentation(
        const wchar_t* diagnosticContext);
    /** @brief 将快捷导航视觉更新排入其独立的 DComp 提交通道。 */
    bool CommitQuickNavigationCompositionFrame();
    /** @brief 提交快捷导航独立 DComp 通道中积累的视觉更新。 */
    bool FlushPendingQuickNavigationCompositionCommit();
    void ClearDesktopBehindCompositionAnimation(
        const RECT& bounds);
    /** @brief 在撤下动画快照层前，将最终静态内容提交到桌面 surface。 */
    void PrepareCompositionAnimationOverlayRetirement(
        UiCompositionAnimationOverlay& overlay,
        const RECT& bounds);
    void ResetCompositionAnimationOverlay(
        UiCompositionAnimationOverlay& overlay);
    bool UpdateCollectionPopupCompositionAnimation(
        bool commit = true);
    bool UpdateLuaWidgetPanelCompositionAnimation(
        bool commit = true);
    bool StartCollectionPopupCompositionAnimation();
    void ContinueCollectionPopupSwitch();
    bool StartLuaWidgetPanelCompositionAnimation();
    bool TryStartLuaWidgetPanelCompositionAnimation(bool sliding);
    void DrawDockEntry(ID2D1DeviceContext* ctx, const DockEntry& entry, RECT rect, int state,
        int requestedIconSize = 0, const DesktopWidget* widgetSource = nullptr,
        snowdesktop::WidgetPreviewScene* previewScene = nullptr, HMONITOR dockMonitor = nullptr);
    void OnDockFolderIconLoaded(const std::wstring& iconCacheKey,
        std::uint64_t ticket, HBITMAP source, bool refined);
    void RegisterIconBackdrop(ID2D1RenderTarget* target, RECT frame,
        float opacity, std::uintptr_t ownerKey, const snowdesktop::IconBeautifySettings* style = nullptr,
        bool shareWidgetBackdrop = false);
    void DrawBeautifiedIconPlate(ID2D1RenderTarget* ctx, RECT rect,
        D2D1_COLOR_F fill, D2D1_COLOR_F border, float strokeWidth, std::uintptr_t ownerKey = 0,
        bool roundedRectangle = false, float opacity = 1.0f);
    void DrawPrivacyFaIcon(ID2D1DeviceContext* ctx, RECT rect, bool directory,
        bool useBitmap = true, float opacity = 1.0f);
    bool DrawDockControlBackground(ID2D1DeviceContext* ctx, RECT rect, int state,
        bool forceWhiteStyle = false, std::uintptr_t ownerKey = 0, HMONITOR dockMonitor = nullptr,
        bool titleGroup = false, float opacity = 1.0f);
    void DrawDockSelectionIndicator(
        ID2D1DeviceContext* ctx, RECT iconRect, bool lightTheme, HMONITOR monitor = nullptr);
    void DrawDockRunningApp(ID2D1DeviceContext* ctx,
        const DockRunningAppInfo& app, RECT rect, int state, int requestedIconSize,
        HMONITOR dockMonitor, float presence);
    void DrawDockAttentionDot(ID2D1DeviceContext* ctx, RECT iconRect, float opacity = 1.0f);
    /** @brief 将 RECT 转换为 D2D1_RECT_F。 @param r 输入矩形 @return D2D 矩形 */
    static D2D1_RECT_F ToD2DRect(const RECT& r);

    // D2D bitmap cache — public for Item::Draw
    /**
     * @brief 获取或创建与 HBITMAP 关联的 D2D 位图。
     * @param hbm GDI 位图句柄
     * @return D2D 位图指针，失败返回 nullptr
     */
    ID2D1Bitmap1* GetOrCreateD2DBitmap(HBITMAP hbm);
    ID2D1Bitmap1* GetOrCreateD2DBitmap(HBITMAP hbm, bool beautify);
    ID2D1Bitmap* GetOrCreateD2DBitmap(
        ID2D1RenderTarget* target, HBITMAP hbm, bool beautify);
    ComPtr<ID2D1Bitmap1> CreateD2DBitmapFromHBitmap(HBITMAP hbm, bool beautify, bool managedAlpha = false);
    ID2D1Bitmap* GetOrCreateManagedD2DBitmap(ID2D1RenderTarget* target, HBITMAP bitmap, bool beautify);
    IconLibraryHostState& EnsureIconLibrary();
    snowdesktop::IconLibrarySnapshot EditIconLibrary(snowdesktop::IconLibraryRequest request);
    void DrainIconLibrary();
    void OpenDockIconLibrary(const std::wstring& widgetId);
    void OpenIconOverrideLibrary(const std::wstring& target);
    bool IsIconOverrideTarget(const std::wstring& target) const;
    std::wstring IconOverrideTargetName(const std::wstring& target) const;
    bool SetIconOverride(const std::wstring& target, const std::string& assetId);
    HMENU AppendIconOverrideMenu(HMENU menu, const std::wstring& identity);
    bool ExecuteIconOverrideMenu(UINT command, const std::wstring& identity);
    ID2D1Bitmap* GetSmallCustomIcon(ID2D1RenderTarget* context, std::wstring_view identity, int pixels);
    std::unordered_map<std::wstring, std::string> iconOverrides_;
    std::map<std::wstring, snowdesktop::IconAppearanceRecord> iconAppearanceOverrides_;
    snowdesktop::icon_customization::MissingTargets missingIconTargets_;
    std::uint64_t iconCustomizationRevision_ = 0;
    ULONGLONG nextIconCustomizationProbe_ = 0;
    bool iconAppearanceReferencesDirty_ = false;
    void ScheduleIconCustomizationCleanup();
    bool FlushExpiredIconCustomizations();
    bool SaveIconAppearanceReferences();
    bool IsActiveIconCustomization(const std::wstring& target) const;
    snowdesktop::icon_appearance::EditPreview iconAppearancePreview_;
    std::uint64_t iconAppearanceRevision_ = 1, iconAppearanceSession_ = 0;
    std::wstring iconAppearanceTarget_;
    snowdesktop::IconAppearanceSnapshot EditIconAppearance(snowdesktop::IconAppearanceRequest request);
    void OpenIconAppearance(const std::wstring& target);
    std::wstring ResolveIconTarget(std::wstring_view identity) const;
    const snowdesktop::IconAppearanceRecord* FindIconAppearance(std::wstring_view target) const;
    snowdesktop::IconBeautifySettings ResolveIconAppearance(std::wstring_view identity, bool media = false) const;
    ID2D1Bitmap* GetTargetIconBitmap(ID2D1RenderTarget* context, HBITMAP bitmap,
        std::wstring_view identity, bool media = false);
    ID2D1Bitmap* GetStyledD2DBitmap(ID2D1RenderTarget* context, HBITMAP bitmap,
        const snowdesktop::IconBeautifySettings& style, bool managedAlpha = false, bool nativeControlSource = false);
    ComPtr<ID2D1Bitmap1> CreateStyledD2DBitmap(HBITMAP bitmap,
        const snowdesktop::IconBeautifySettings& style, bool managedAlpha = false, bool nativeControlSource = false);
    ComPtr<ID2D1Bitmap1> UploadStyledIconPixels(const snowdesktop::icon_styled_pixels::Prepared& prepared);
    void WarmStyledIconBitmap(HBITMAP bitmap,
        const std::shared_ptr<const snowdesktop::icon_styled_pixels::Prepared>& prepared,
        const snowdesktop::IconBeautifySettings& currentStyle,
        bool managedAlpha = false, bool nativeControlSource = false);
    snowdesktop::icon_appearance::StyleIdentities iconStyleCache_;
    snowdesktop::icon_styled_pixels::Cache preparedIconPixels_;
    std::map<std::tuple<std::uintptr_t, size_t, bool, bool>, ComPtr<ID2D1Bitmap1>> styledIconCache_;
    std::unordered_map<ID2D1Bitmap*, snowdesktop::IconBeautifySettings> iconBitmapStyles_;
    void ClearStyledIconCache();
    void RecordIconTextResources() const;
    void RecordIconLibraryResources() const;
    snowdesktop::icon_image::Image MakeDockControlIconSource(std::wstring_view target, bool light) const;
    std::map<std::wstring, std::shared_ptr<snowdesktop::BackgroundBitmap>> iconControlSources_;
    struct DockAppearanceImage { std::vector<std::uintptr_t> sources; ComPtr<ID2D1Bitmap1> bitmap; };
    std::map<std::wstring, DockAppearanceImage> dockAppearanceImages_;
    void ClearDockAppearanceImages();
    void DrawDockGroupBadge(ID2D1DeviceContext* ctx, RECT iconRect);
    bool drawingIconAppearanceSource_ = false;
    bool DrawIndependentDockIcon(ID2D1DeviceContext* ctx, const DockEntry& entry, RECT target, int state);
    snowdesktop::icon_image::Image CaptureDockIconSource(ID2D1DeviceContext* ctx, const DockEntry& entry);
    bool SetDockIconAsset(const std::wstring& widgetId, const std::string& assetId);
    bool ApplyLargeIconLibraryAsset(const snowdesktop::LargeIconSettingsRequest& request, const std::string& id);
    bool ImportLargeIconLibraryAsset(const snowdesktop::LargeIconSettingsRequest& request);
    ID2D1Bitmap* GetDockCustomIcon(ID2D1RenderTarget* context, const std::string& id, int pixels, std::wstring_view identity = {});
    ID2D1DeviceContext* GetIconShadowRecorder();
    void DrawDockControlSubjectShadow(ID2D1DeviceContext* target, RECT bounds, float scale,
        const std::function<void(ID2D1DeviceContext*)>& drawSubject);
    void DrawIconShadow(ID2D1RenderTarget* target, RECT bounds, float scale, int strength,
        int subjectStrength, const std::function<void(ID2D1DeviceContext*)>& drawIcon,
        snowdesktop::icon_shadow::BitmapSource source);
    template<class Target, class DrawIcon>
    void DrawIconWithShadows(Target* target, RECT bounds, float scale, int strength,
        const DrawIcon& drawIcon, snowdesktop::icon_shadow::BitmapSource source = {})
    {
        const int subject = drawingIconAppearanceSource_ ? 0 : iconShadows_.SubjectStrength(strength);
        if (strength > 0)
            DrawIconShadow(target, bounds, scale, strength, subject, drawIcon, source);
        if (subject > 0)
        {
            snowdesktop::icon_shadow::SubjectScope subjectScope(target, subject);
            drawIcon(target);
            return;
        }
        drawIcon(target);
    }
    void DrawIconBitmap(ID2D1RenderTarget* target, ID2D1Bitmap* bitmap,
        RECT destination, float opacity = 1.0f,
        std::uintptr_t ownerKey = 0, bool preserveAspectRatio = true, bool shareWidgetBackdrop = false);
    bool DrawLuaCollectionIcon(ID2D1DeviceContext* context, const LuaCollectionIconSource& source,
        RECT bounds, RECT clip, float opacity, LuaCollectionIconPass pass, ID2D1Bitmap* fallback);
    std::uintptr_t GetD2DIconCacheKey(HBITMAP hbm, bool beautified) const;
    void EraseD2DIconCacheForBitmap(HBITMAP hbm);
    bool ShouldBeautifyIconBitmap(bool iconIsMediaThumbnail) const;

    /**
     * @brief 在指定矩形上绘制快捷方式箭头叠加层。
     * @param ctx D2D 上下文
     * @param iconRect 图标区域矩形（逻辑像素）
     * @param alpha 整体透明度
     */
    void DrawShortcutArrowOverlay(ID2D1RenderTarget* ctx, RECT iconRect, float alpha);

    // ── Async Icon Loading ──────────────────────────────────
    void StartIconLoader();
    void QueueSystemIconBitmap(int index, int size, bool beautify, std::uint64_t key, bool quick);
    void InvalidateSystemIconConsumers(std::uint64_t key);
    void StopIconLoader();
    void BeginIconLoadGeneration();
    void CancelDockFolderPopupIconLoads();
    void CancelInlineFolderPreviewIconLoads(const std::wstring& hostId);
    int GetShellIconBitmapSizeForPage(const std::wstring& pageId) const;
    int GetMaximumShellIconBitmapSize() const;
    void RefreshIconBitmapResolution();
    void EnqueueIconLoad(IconLoadTask task);
    bool OnIconLoaded(WPARAM wParam, LPARAM lParam);
    void InvalidateDesktopItemIconConsumers(const DesktopItem& item, bool iconChanged, bool systemIconChanged);
    void InvalidateDesktopIconPixels(const DesktopItem& item, bool systemIconChanged);
    void DrawPlaceholderIcon(ID2D1RenderTarget* ctx, int sysIconIndex, RECT iconRect,
        float alpha, bool allowBeautify = true);
    /** @brief 绘制与应用稳定身份绑定的快捷导航应用图标快照。 */
    void DrawQuickNavAppIcon(ID2D1RenderTarget* ctx,
        const QuickNavigationAppEntry& entry, RECT dstRect);
    /** @brief 绘制快捷导航行内系统图标（EXTRALARGE 源，缩放填满 dstRect）。 */
    void DrawQuickNavSysIcon(ID2D1RenderTarget* ctx, int sysIconIndex, RECT dstRect);
    void DrawQuickNavResultBitmap(ID2D1RenderTarget* target, ID2D1Bitmap* bitmap, RECT bounds);

    // ── Filtering ───────────────────────────────────────────
    /**
     * @brief 获取桌面项的稳定布局键值，用于跨外壳刷新保持定位。
     * @param pidl 项的 PIDL
     * @param parsingName 解析名称
     * @param desktopIconClsid 可选的桌面图标 CLSID
     * @return 稳定的布局键值
     */
    std::wstring GetStableLayoutKey(PCIDLIST_ABSOLUTE pidl,
        const std::wstring& parsingName, const std::wstring& desktopIconClsid = {});
    /** @brief 将快捷方式箭头叠加到位图上。 @param bitmap 位图句柄 @param bitmapSize 位图尺寸 */
    static void ApplyShortcutArrowToBitmap(HBITMAP bitmap, SIZE bitmapSize);
    /** @brief 注册外壳变更通知，监听文件系统变化。 */
    void RegisterShellChangeNotifications();
    /** @brief 异步检测回收站空/满状态，状态切换时触发桌面刷新。 */
    void CheckRecycleBinStatus();
    /** @brief 启动回收站目录文件系统监听线程。 */
    void StartRecycleBinWatcher();
    /** @brief 停止回收站目录文件系统监听线程。 */
    void StopRecycleBinWatcher();
    /** @brief 回收站目录监听线程入口。 */
    static DWORD WINAPI RecycleBinWatcherThreadProc(LPVOID param);

    // ── Layout serialization helpers ───────────────────────
    /**
     * @brief 从 JSON 字符串解析部件类型。
     * @param type JSON 中的类型字符串
     * @return 对应的 DesktopWidgetType 枚举值
     */
    DesktopWidgetType WidgetTypeFromJson(const std::wstring& type) const;
    /**
     * @brief 将部件类型序列化为 JSON 字符串。
     * @param type 部件类型枚举值
     * @return JSON 类型字符串
     */
    std::wstring WidgetTypeToJson(DesktopWidgetType type) const;

    // ── Widget helpers ──────────────────────────────────────
    /** @brief 生成新的唯一部件 ID。 @return 部件 ID 字符串 */
    std::wstring MakeNewWidgetId() const;
    /** @brief 判断组件是否允许通过宿主界面重命名。 */
    bool CanRenameWidget(const DesktopWidget& widget) const;
    /** @brief 根据组件类型或 Lua 清单初始化网格尺寸限制。 */
    void ConfigureWidgetGridLimits(DesktopWidget& widget) const;
    bool ResolveLuaStackGridLimits(DesktopWidget& widget) const;
    std::optional<GridSpan> ResolveBarWidgetDesktopSpan(const DesktopWidget& widget, const GridPage* page = nullptr) const;
    void CaptureWidgetPackageSource(DesktopWidget& widget) const;
    DesktopWidget BuildNativeStorageWidget(DesktopWidgetType type) const;
    /** @brief 将组件跨度限制在组件声明和当前页面允许的范围内。 */
    GridSpan ClampWidgetGridSpan(const DesktopWidget& widget, GridSpan span,
        int availableColumns, int availableRows) const;
    /**
     * @brief 将部件添加到网格中。
     * @param widget 部件对象（移动语义）
     * @param span 网格跨度
     */
    void AddWidgetToGrid(DesktopWidget&& widget, GridSpan span);
    /** @brief 在指定屏幕位置创建集合部件。 @param screenPoint 屏幕坐标 */
    void AddCollectionWidgetAt(POINT screenPoint);
    /** @brief 在指定屏幕位置创建集合组部件。 @param screenPoint 屏幕坐标 */
    void AddCollectionGroupWidgetAt(POINT screenPoint);
    void AddFileGroupWidgetAt(POINT screenPoint);
    /** @brief 在指定屏幕位置创建文件分类部件。 @param screenPoint 屏幕坐标 */
    void AddFileCategoryWidgetAt(POINT screenPoint);
    /** @brief 在指定屏幕位置创建文件夹映射部件。 @param screenPoint 屏幕坐标 */
    void AddFolderMappingWidgetAt(POINT screenPoint);
    /** @brief 在指定屏幕位置创建 Lua 脚本部件。 @param screenPoint 屏幕坐标 @param scriptFilename 脚本文件名 */
    bool AddLuaWidgetAt(POINT screenPoint, const std::wstring& packageId);
    DesktopWidget* ResolveLuaWidgetContent(DesktopWidget* widget) const;
    const DesktopWidget* ResolveLuaWidgetContent(const DesktopWidget* widget) const;
    const DesktopWidget& ResolveLuaWidgetFrameOwner(const DesktopWidget& widget) const;
    const DesktopWidget* ResolveDesktopStackMember(const DesktopWidget& stack) const;
    bool IsPresentedStackStorage(const DesktopWidget& widget) const;
    void RefreshDesktopStackStorageProjection();
    void UpdateDesktopStackStorageDrag();
    void SetDesktopStackStorageDrag(bool reveal, bool componentDrag = false);
    bool ResolveStackMemberGridLimits(const DesktopWidget& member, DesktopWidget& limits) const;
    bool IsLuaDesktopSurface(const DesktopWidget& widget) const;
    bool CanStackLuaWidgets(size_t source, size_t target,
        const snowdesktop::lua_stack::MemberDrag* memberDrag = nullptr) const;
    bool CommitLuaWidgetStack(size_t source, size_t target,
        const snowdesktop::lua_stack::MemberDrag* memberDrag = nullptr);
    bool WantsLuaStackMemberDrag() const;
    bool SelectLuaStackMember(std::wstring stackId, std::wstring memberId);
    bool ScrollLuaWidgetStack(const std::wstring& stackId, int delta);
    bool StepLuaWidgetStack(const std::wstring& stackId, int step);
    bool ReleaseLuaStackMember(const std::wstring& stackId, std::wstring_view expectedMemberId);
    bool CommitLuaStackMemberDrag(GridCell targetCell, const snowdesktop::lua_stack::MemberDrag* barMember = nullptr);
    bool RemoveLuaStackMember(const std::wstring& stackId, POINT screenPoint,
        std::wstring_view expectedMemberId = {});
    bool IsLuaStackIndicatorVisible() const;
    RECT DockStackIndicatorBounds(std::wstring_view stackId, HMONITOR monitor) const;
    void AvoidDockStackTooltip(std::wstring_view stackId, RECT screenTooltip);
    bool IsLuaStackIndicatorOccluded(const RECT& bounds) const;
    bool IsPointOnLuaDockStackIndicator(POINT point, HMONITOR monitor = nullptr) const;
    void UpdateLuaStackIndicator(POINT point, std::wstring_view changedStack = {},
        std::optional<LuaWidgetBarPopupAnchor> dockAnchor = {});
    void HideLuaStackIndicator();
    void InvalidateLuaStackHoverVisibility(const std::wstring& stackId);
    bool HandleLuaStackIndicatorPointer(POINT point, bool pressed);
    void DrawLuaStackIndicator(ID2D1DeviceContext* context);
    struct LuaStackIndicatorState
    {
        std::wstring stackId;
        std::wstring pressedMember;
        RECT bounds{};
        RECT bridge{};
        RECT dockTooltip{};
        std::optional<LuaWidgetBarPopupAnchor> dockAnchor;
        float scale = 1.f;
        size_t first = 0;
        size_t visibleCount = 0;
        int pitch = 16;
        int padding = 8;
        ULONGLONG hideAfter = 0;
        snowdesktop::UiScheduleToken pageFeedbackTimer = {};
    } luaStackIndicator_;
    snowdesktop::lua_stack::WheelGesture luaStackWheel_;
    snowdesktop::lua_stack::MemberDrag luaStackMemberDrag_;
    bool revealDesktopStackStorage_ = false;
    bool revealUnboundStackStorage_ = false;
    void BeginLuaWidgetConsent(POINT screenPoint,
        const std::wstring& packageId,
        const std::wstring& targetWidgetId, std::function<void()> createOnGrant = {});
    void NotifyLuaWidgetConsentDialogOpened(
        WPARAM sessionId, LPARAM dialogWindow);
    void CompleteLuaWidgetConsent(WPARAM choice, LPARAM sessionId);
    /**
     * @brief 放置部件并位移冲突项。
     * @param widgetIndex 部件索引
     * @param targetCell 目标单元格
     * @param targetSpan 目标跨度
     * @param isMove 是否为移动操作
     */
    bool PlaceWidgetWithDisplacement(size_t widgetIndex, GridCell targetCell, GridSpan targetSpan, bool isMove = false);
    RECT GetWidgetPlacementTargetRect(const DesktopWidget& widget) const;
    size_t HitTestWidgetPairTarget(POINT point, size_t sourceIndex,
        std::wstring_view sourceGroupId = {}, const snowdesktop::lua_stack::MemberDrag* memberDrag = nullptr) const;
    std::optional<GridSpan> GetWidgetPairGroupSpan(size_t sourceIndex, size_t targetIndex,
        std::wstring_view sourceGroupId = {}) const;
    bool CommitWidgetPairDrop(size_t sourceIndex, size_t targetIndex,
        snowdesktop::widget_pair_drop::Action action, std::wstring_view sourceGroupId = {});
    snowdesktop::widget_pair_drag::Source GetWidgetPairDragSource() const;
    snowdesktop::widget_pair_drop::Action ResolveWidgetPairAction(
        const snowdesktop::widget_pair_drag::Source& source, size_t target, int mods, std::wstring& hint) const;
    size_t MovingWidgetIndex() const;
    void UpdateWidgetGroupPlacement(size_t group, POINT point);
    void SetWidgetDockPlacement(DockContainer* dock, size_t insertion = 0);
    bool RouteNativeStoragePlacement(size_t index, POINT screen, bool commit, bool explicitMove = false);
    bool ReturnNativeStorageWidget(POINT point, RECT* preview);
    bool UpdateWidgetPairDragHint(POINT point, int mods);
    bool TryCommitWidgetPairDragDrop(POINT point, int mods);
    void DissolveSingleItemWidgetGroups();
    void FinishWidgetGroupTransitions();
    snowdesktop::WidgetGroupTransition widgetGroupTransition_;
    bool AddCollectionToGroup(size_t collectionIndex, size_t groupIndex,
        size_t insertIndex = static_cast<size_t>(-1));
    bool ReleaseCollectionFromGroup(const std::wstring& collectionId,
        GridCell preferredCell);
    void ReleaseCollectionGroupChildren(size_t groupIndex);
    /** @brief 删除桌面项目容器前，将其成员依次放回可用网格空位。 */
    void ReleaseDesktopItemsFromWidget(size_t widgetIndex);
    size_t HitTestCollectionGroupIndex(POINT point,
        size_t excludeWidgetIndex = static_cast<size_t>(-1)) const;
    bool AddWidgetToFileGroup(size_t childIndex, size_t groupIndex,
        size_t insertIndex = static_cast<size_t>(-1));
    bool MoveWidgetSourcesToGroup(
        const std::vector<Item*>& sourceItems, size_t groupIndex, size_t insertIndex,
        std::optional<std::uint64_t> selectionRevision = {});
    DropReceipt DropDesktopWidgetIconsIntoGroup(WidgetContainer* group, const ItemDrop& drop);
    bool ReleaseWidgetFromFileGroup(const std::wstring& childId,
        GridCell preferredCell);
    /** @brief 计算从文件组释放子组件到桌面的落点（与 ReleaseWidgetFromFileGroup 完全一致）。
     *  @param childIndex 子组件索引
     *  @param preferredCell 首选网格单元格
     *  @param[in,out] usedSlots 已占用集合；首次为空时自动按当前场景填充
     *  @param[out] outSpan 子组件实际使用的网格跨度
     *  @return 落点；首选格被占用或无有效页时返回 nullopt（不做就近搜索，
     *          与桌面文件组件标签的精确落位一致） */
    std::optional<GridCell> FindFileGroupReleaseLanding(
        size_t childIndex, GridCell preferredCell,
        std::unordered_set<std::wstring>& usedSlots,
        GridSpan* outSpan) const;
    void ReleaseFileGroupChildren(size_t groupIndex);
    size_t HitTestFileGroupIndex(POINT point,
        size_t excludeWidgetIndex = static_cast<size_t>(-1)) const;
    /** @brief 枚举文件夹映射部件中的条目。 @param widget 部件引用 */
    void EnumerateFolderMappingEntries(
        DesktopWidget& widget,
        bool enqueueIconLoads = true,
        const snowdesktop::shell_refresh::FolderSnapshot* snapshot = nullptr,
        const snowdesktop::folder_preview::Session* inlinePreview = nullptr);
    /** @brief 刷新文件夹映射部件的内容。 @param widgetIndex 部件索引 */
    void RefreshFolderMappingWidget(size_t widgetIndex);
    struct FileCollectionCount
    {
        std::wstring widgetId;
        size_t count = 0;
    };
    using FileCollectionCounts = std::vector<FileCollectionCount>;
    size_t CollectFileCategoryWidget(size_t widgetIndex);
    void QueueFileCollectionHint(const FileCollectionCounts& counts);
    void ShowPendingFileCollectionHint();
    /** @brief 应用自动收集，可把数量交给调用方在事务成功后反馈。 */
    bool ApplyAutoCollectFileCategoryWidgets(FileCollectionCounts* deferredCounts = nullptr);
    /** @brief 新选择的收纳类别从其他自动收纳组件中取消。 */
    bool EnforceAutoCollectFileCategorySelection(size_t activeWidgetIndex);
    /**
     * @brief 在指定位置打开集合弹出面板。
     * @param widgetIndex 部件索引
     * @param anchorPoint 锚点坐标
     * @param categoryId 可选的分类 ID
     */
    void OpenCollectionPopupAt(size_t widgetIndex, POINT anchorPoint,
        const std::wstring& categoryId = L"",
        bool closingStartedByCurrentPress = false,
        HWND menuReturnForeground = nullptr);
    void OpenDockFolderPopupAt(size_t entryIndex, POINT anchorPoint,
        size_t mappingWidgetIndex = static_cast<size_t>(-1));
    void ClearDockFolderPopupEntries();
    bool HasActiveContextMenuSession() const;
    void DismissActiveContextMenuForPopupTransition();
    bool TryActivateDockPopupFromMenuPointerPress(
        POINT desktopPoint, POINT screenPoint,
        bool suppressPointerRelease);
    bool IsDockFolderPopupOpen() const
    {
        return dockFolderPopupOpen_ &&
            popupAnimation_.IsInteractive();
    }
    bool IsCollectionPopupInteractive() const
    {
        return GetOpenPopupWidget() != nullptr &&
            popupAnimation_.IsInteractive();
    }
    bool IsCollectionPopupKeyboardTarget() const
    {
        return IsCollectionPopupInteractive() && (!folderPreview_ || folderPreview_->keyboardFocused);
    }
    const std::wstring& GetDockFolderPopupEntrySourceId() const
    {
        return folderPreview_ && folderPreview_->folderHome ? folderPreview_->folderHome->dockSourceId : dockFolderPopupSourceId_;
    }
    DesktopWidget* ResolveWidgetContentViewData(DesktopWidget* widget) const;
    const DesktopWidget* ResolveWidgetContentViewData(const DesktopWidget* widget) const
    {
        return ResolveWidgetContentViewData(const_cast<DesktopWidget*>(widget));
    }
    DesktopWidget* GetOpenPopupWidget();
    const DesktopWidget* GetOpenPopupWidget() const;
    bool IsCollectionPopupForRenderer(const DesktopWidget& owner) const;
    size_t GetPopupItemCount(const DesktopWidget& widget) const;
    ScrollingItemWidget* GetCategorizedPopupView() const;
    ScrollingItemWidget* GetGroupPopupView() const;
    bool UsesCategorizedPopupControls(const DesktopWidget& widget) const;
    size_t GetPopupFolderEntryIndex(const DesktopWidget& widget, size_t visibleIndex) const;
    RECT GetCollectionPopupControlsRect(const RECT& popup) const;
    RECT GetCategorizedPopupFrame(const RECT& popup) const;
    bool UsesCollectionPopupFan(const DesktopWidget& widget) const;
    bool UsesCollectionPopupList(const DesktopWidget& widget) const;
    bool NeedsCollectionPopupMaterialPanel(const DesktopWidget& widget) const;
    bool CollectionPopupFanRootAbove() const;
    RECT GetCollectionPopupFanWorkArea(const DesktopWidget& widget) const;
    size_t GetCollectionPopupFanVisibleCount(const RECT& popup) const;
    std::wstring GetCollectionPopupFanLabel(size_t index) const;
    IDWriteTextLayout* GetCollectionPopupFanTextLayout(const std::wstring& text,
        float width, float height, bool ellipsis) const;
    snowdesktop::collection_popup_layout::FanItem GetCollectionPopupFanItem(
        const RECT& popup, size_t index, const FolderEntry* pendingFile = nullptr) const;
    bool HitTestCollectionPopupItem(const RECT& popup, size_t index, POINT point) const;
    bool HitTestCollectionPopupFanScroll(const RECT& popup, POINT point) const;
    bool StartCollectionPopupFanFold(std::function<void()> complete);
    void CancelCollectionPopupFanFold();
    // True when the caller must wait for the panel before using its layout.
    bool ShowAllCollectionPopupItems(std::function<void()> resume = {});
    void ExpandCollectionPopupFan();
    double GetCollectionPopupFanScrollOffset(const RECT& popup) const;
    bool IsCollectionPopupFanItemVisible(const RECT& popup, size_t index) const;
    void ScrollCollectionPopupFan(double amount);
    void EnsureCollectionPopupFanItemVisible(size_t index);
    void ResetCollectionPopupFanScroll();
    std::vector<Item*>
        GetDockFolderPopupSelectedItems();
    /** @brief 判断放置目标是否会改变当前打开的 Dock 文件夹弹窗。 */
    bool IsOpenDockFolderPopupDropTarget(
        const Container* targetContainer,
        const Item* targetItem) const;
    /**
     * @brief 在替换 Dock 文件夹弹窗运行时对象前保存活动拖拽来源。
     * @return 当前拖拽来源来自该弹窗且已完成稳定重绑定或安全结束时返回 true。
     */
    bool PreserveDockFolderPopupDragSourceForTransition();
    /** @brief 释放拖拽期间保存的 Dock 文件夹弹窗来源快照。 */
    void ClearDockFolderPopupDragSourceSnapshot();
    void RefreshDockFolderPopup(
        const snowdesktop::shell_refresh::FolderSnapshot* snapshot = nullptr,
        bool present = true);
    void ApplyDockFolderPopupSnapshots(const snowdesktop::shell_refresh::Snapshot& snapshot);
    void RefreshDockFolderPopupGeometry(bool present = true);
    /** @brief 刷新当前悬浮 Dock 集合弹窗的几何与宿主裁剪。 */
    void RefreshOpenCollectionPopupGeometry();
    void CommitDockFolderPopupStateToSource();
    void AppendDockFolderPopupDisplayMenu(HMENU menu);
    bool ExecuteDockFolderPopupDisplayCommand(UINT command);
    FolderMapping* GetHostedFolderMappingPopupView(const RECT& popup) const;
    const DesktopWidget* GetInlineFolderPreviewData(const DesktopWidget& host) const;
    snowdesktop::folder_preview::NavigationRow GetFolderPreviewNavigationRow(const RECT& panel) const;
    std::vector<snowdesktop::folder_preview::Breadcrumb> GetFolderPreviewBreadcrumbs(const RECT& popup) const;
    void OpenFolderPreviewPath(const std::wstring& path, bool fromFan = false, bool keyboard = false);
    DesktopWidget* GetFolderPreviewComponent();
    void CommitFolderPreviewDisplaySettings();
    void SortDockFolderPopupContents(int mode, bool ascending);
    void ShowDockFolderPopupSortMenu(POINT screenPoint);
    void ShowDockFolderPopupContextMenu(
        POINT screenPoint,
        std::optional<size_t> memberIndex =
            std::nullopt);
    /** @brief 关闭集合弹出面板。 */
    enum class CollectionPopupCloseReason { Dismiss, MouseLeave };
    void CloseCollectionPopup(
        bool clearSelection = true, bool returnKeyboardFocus = false,
        CollectionPopupCloseReason reason = CollectionPopupCloseReason::Dismiss);
    /** Start closing while retaining a passive hover request for revalidation. */
    void BeginCollectionPopupClose(bool clearSelection);
    void FinalizeCloseCollectionPopup();
    /** @brief Esc 优先处理前景弹窗，保留仍按住的拖拽及其来源。 */
    bool TryDismissPopupForEscape();
    void StartCollectionPopupAnimation(
        bool reverseClosingAnimation = false, bool fromFan = false,
        HMONITOR deferredDockPromotion = nullptr);
    void InvalidateCollectionPopupAnimation(
        bool invalidateStaticScene = false);
    RECT GetCollectionPopupDesktopFootprint(RECT previousBounds) const;
    void InvalidateCollectionPopupDesktopScene(RECT previousBounds = {});
    /**
     * @brief 判断坐标点是否位于当前打开的弹出面板内。
     * @param point 客户端坐标
     * @return 在面板内返回 true
     */
    bool IsPointInsideOpenPopup(POINT point) const;
    /**
     * @brief 判断坐标点是否被当前打开的弹出面板遮挡。
     * 与 IsPointInsideOpenPopup 不同，这里以弹窗可见性为准（含开/关动画全程），
     * 用于阻止被遮挡元素的 hover、右键与双击穿透。
     * @param point 客户端坐标
     * @return 被可见弹窗遮挡返回 true
     */
    bool IsPointOccludedByOpenPopup(POINT point) const;
    /**
     * @brief 获取指定部件中弹出面板要显示的项键列表。
     * @param widget 部件引用
     * @return 项键值列表
     */
    std::vector<std::wstring> GetPopupItemKeys(const DesktopWidget& widget) const;
    const std::vector<std::wstring>& GetPopupItemKeysView(const DesktopWidget& widget) const;
    /** @brief 获取快速导航面板中的集合部件索引列表。 @return 部件索引列表 */
    std::vector<size_t> GetQuickNavigationCollectionIndices() const;
    /** @brief 获取快速导航面板中的桌面项键值列表。 @return 项键值列表 */
    std::vector<std::wstring> GetQuickNavigationItemKeys() const;
    /** @brief 获取快速导航面板的所有条目。 @return 条目列表 */
    std::vector<QuickNavigationEntry> GetQuickNavigationEntries() const;
    /** @brief 获取快速导航面板的外层矩形。 @return 外层矩形 */
    RECT GetQuickNavigationRect() const;
    /** @brief 获取快速导航面板中搜索框的矩形。 @param overlay 面板矩形 @return 搜索框矩形 */
    RECT GetQuickNavigationSearchRect(const RECT& overlay) const;
    /** @brief 获取快速导航面板中标签页的矩形。 @param overlay 面板矩形 @return 标签页矩形 */
    RECT GetQuickNavigationTabsRect(const RECT& overlay) const;
    /** @brief 获取快速导航面板中内容区域的矩形。 @param overlay 面板矩形 @return 内容矩形 */
    RECT GetQuickNavigationContentRect(const RECT& overlay) const;
    /** @brief 获取快速导航面板中标签栏内容的宽度。 @param overlay 面板矩形 @return 内容宽度 */
    int GetQuickNavigationTabStripContentWidth(const RECT& overlay) const;
    /** @brief 获取快速导航面板中标签页的最大滚动偏移。 @param overlay 面板矩形 @return 最大滚动偏移 */
    int GetQuickNavigationMaxTabScrollOffset(const RECT& overlay) const;
    /** @brief 获取快速导航面板中指定标签页的矩形。 @param overlay 面板矩形 @param tabIndex 标签索引 @return 标签矩形 */
    RECT GetQuickNavigationTabRect(const RECT& overlay, size_t tabIndex) const;
    /** @brief 获取快速导航面板中指定项的矩形。 @param overlay 面板矩形 @param linearIndex 项索引 @return 项矩形 */
    RECT GetQuickNavigationItemRect(const RECT& overlay, size_t linearIndex) const;
    std::vector<RECT> GetQuickNavigationItemRects(
        const RECT& overlay,
        const QuickNavigationContentModel& model) const;
    /** @brief 获取快速导航面板中的列数。 @param overlay 面板矩形 @return 列数 */
    int GetQuickNavigationColumnCount(const RECT& overlay) const;
    /** @brief 获取快速导航面板中项之间的间距。 @param overlay 面板矩形 @return 间距 */
    int GetQuickNavigationGap(const RECT& overlay) const;
    /** @brief 获取快速导航面板中内容的最大滚动偏移。 @param overlay 面板矩形 @return 最大滚动偏移 */
    int GetQuickNavigationMaxScrollOffset(const RECT& overlay) const;
    int GetQuickNavigationMaxScrollOffset(const RECT& overlay,
        const QuickNavigationContentModel& model) const;
    int GetQuickNavigationContentHeight(const RECT& overlay) const;
    int GetQuickNavigationContentHeight(const RECT& overlay,
        const QuickNavigationContentModel& model) const;
    bool GetQuickNavigationScrollbarGeometry(const RECT& overlay,
        RECT& outTrack, RECT& outThumb, int& outMaxScroll, int& outContentHeight) const;
    bool GetQuickNavigationScrollbarGeometry(const RECT& overlay,
        const QuickNavigationContentModel& model,
        RECT& outTrack, RECT& outThumb, int& outMaxScroll, int& outContentHeight) const;
    QuickNavigationPointerTarget
        HitTestQuickNavigationPointerTarget(
            POINT point) const;
    /** @brief 处理快速导航面板的点击事件。 @param point 点击坐标 @return 是否已处理 */
    bool HandleQuickNavigationClick(POINT point);
    std::optional<snowdesktop::quick_navigation::ItemTarget> GetQuickNavigationItemAtPoint(POINT point) const;
    std::optional<size_t> GetQuickNavigationFavoriteDropTarget(
        const RECT& overlay, const QuickNavigationContentModel& model,
        const std::vector<RECT>& rects, POINT point) const;
    bool BeginQuickNavigationItemPress(POINT point);
    bool UpdateQuickNavigationItemPress(POINT point, bool primaryHeld);
    void RunQuickNavigationExternalDrag(IDataObject* data, DWORD allowed);
    bool EndQuickNavigationItemPress(POINT point);
    bool CancelQuickNavigationItemPress();
    bool HandleQuickNavigationRightClick(POINT point, POINT screenPoint);
    bool TryGetQuickNavigationEverythingEntryAtPoint(POINT point, QuickNavigationEverythingEntry& outEntry) const;
    void ShowQuickNavigationEverythingContextMenu(const QuickNavigationEverythingEntry& entry, POINT screenPoint);
    bool CopyTextToClipboard(const std::wstring& text);
    /** @brief 获取集合弹出面板的矩形。 @param widget 部件引用 @return 面板矩形 */
    RECT GetCollectionPopupRect(const DesktopWidget& widget) const;
    const GridPage* ResolveCollectionPopupPage(
        const DesktopWidget& widget) const;
    snowdesktop::collection_popup_layout::Metrics
        GetCollectionPopupLayoutMetrics(
            const DesktopWidget& widget) const;
    snowdesktop::collection_popup_layout::Metrics
        GetOpenCollectionPopupLayoutMetrics() const;
    IDWriteTextFormat* GetCollectionPopupTextFormat(float scale, bool title);
    RECT GetDockFolderPopupSortButtonRect(const RECT& popup) const;
    RECT GetCollectionPopupDetailsHeaderRect(
        const RECT& popup) const;
    snowdesktop::list_detail_rules::Column
        HitTestCollectionPopupDetailsDivider(
            POINT point, const RECT& popup) const;
    /** @brief 获取集合弹出面板中内容区域的矩形。 @param popup 面板矩形 @return 内容矩形 */
    RECT GetCollectionPopupContentRect(const RECT& popup) const;
    std::pair<RECT, int> GetCollectionPopupScrollbarLayout(const RECT& popup) const;
    /** @brief 获取集合弹出面板中的列数。 @param popup 面板矩形 @return 列数 */
    int GetCollectionPopupColumnCount(const RECT& popup) const;
    /** @brief 获取集合弹出面板中的行数。 @param widget 部件引用 @param popup 面板矩形 @return 行数 */
    int GetCollectionPopupRowCount(const DesktopWidget& widget, const RECT& popup) const;
    int GetCollectionPopupContentHeight(const DesktopWidget& widget, const RECT& popup, const RECT& content) const;
    /** @brief 获取集合弹出面板中内容的最大滚动偏移。 @param widget 部件引用 @param popup 面板矩形 @return 最大滚动偏移 */
    int GetCollectionPopupMaxScrollOffset(const DesktopWidget& widget, const RECT& popup) const;
    /** @brief 获取集合弹出面板中指定项的矩形。 @param popup 面板矩形 @param linearIndex 项索引 @return 项矩形 */
    RECT GetCollectionPopupItemRect(const RECT& popup, size_t linearIndex) const;
    RECT GetCollectionPopupItemIconRect(const RECT& itemRect) const;
    RECT GetCollectionPopupFanDragBounds(const Item* item) const;
    bool HitTestCollectionPopupHandoff(const RECT& popup, size_t index, POINT point) const;
    RECT GetCollectionPopupItemTextRect(const RECT& itemRect) const;
    /** @brief 处理滚轮消息，触屏平移可指定开始时命中的扇形或下层。 */
    void OnMouseWheel(WPARAM wp, LPARAM lp, std::optional<bool> touchFanTarget = std::nullopt);
    /**
     * @brief 在鼠标坐标处刷新拖拽目标状态。
     * @param clientPoint 客户端坐标
     * @param mods 修饰键状态
     */
    void RefreshDragTargetAt(POINT clientPoint, int mods);
    std::wstring GetCurrentDragTargetHint(int mods, std::optional<DWORD> negotiatedEffect = std::nullopt) const;
    /**
     * @brief 仅按给定坐标更新拖拽 point 和 target，不触发导航、提示或呈现。
     * @note 用于 button-up/OLE Drop 的最终坐标重新命中。
     */
    void ResolveCurrentDragTargetAt(POINT clientPoint, bool committing = false);
    /**
     * @brief 获取独立模式部件的框架矩形。
     * @param widget 部件引用
     * @return 框架矩形
    */
    RECT GetStandaloneWidgetFrameRect(const DesktopWidget& widget) const;
    RECT GetDesktopWidgetHoverFrameRect(const DesktopWidget& widget, const RECT& visibleFrame) const;
    RECT GetExpandedWidgetFrameRect(const DesktopWidget& widget) const;
    RECT GetCollapsedWidgetFrameRect(const DesktopWidget& widget, const RECT& fullFrame) const;
    bool IsWidgetCollapsed(const DesktopWidget& widget) const;
    bool CanFoldWidget(const DesktopWidget& widget) const;
    float GetWidgetExpansionProgress(const DesktopWidget& widget) const;
    bool IsWidgetHoverExpansionAnimating(const DesktopWidget& widget) const;
    void UpdateWidgetHoverExpansion(POINT point);
    bool AdvanceWidgetHoverExpansion(double nowMilliseconds, bool finish = false);
    std::unordered_map<std::wstring, snowdesktop::popup_animation_rules::State> widgetHoverExpansion_;
    snowdesktop::UiScheduleToken widgetHoverExpansionFrameToken_ = 0;
    std::wstring hoverExpansionSuppressedWidgetId_;
    void ToggleWidgetCollapsed(size_t widgetIndex);
    RECT GetLuaWidgetHostActionRect(const DesktopWidget& widget) const;
    float GetWidgetCellScale(const DesktopWidget& widget) const;
    int GetComponentEdgeMargin(const GridPage& page, bool vertical) const;
    /**
     * @brief 获取独立模式部件的移动手柄矩形。
     * @param widget 部件引用
     * @return 移动手柄矩形
     */
    RECT GetStandaloneWidgetMoveHandleRect(const DesktopWidget& widget) const;
    /**
     * @brief 获取无底栏独立模式部件的紧凑移动手柄矩形。
     * @param widget 部件引用
     * @return 左下角移动手柄矩形
     */
    RECT GetStandaloneWidgetCompactMoveHandleRect(const DesktopWidget& widget) const;
    /**
     * @brief 获取独立模式部件的缩放手柄矩形。
     * @param widget 部件引用
     * @return 缩放手柄矩形
     */
    RECT GetStandaloneWidgetResizeHandleRect(const DesktopWidget& widget) const;
    /**
     * @brief 对独立模式部件进行命中测试。
     * @param widgetIndex 部件索引
     * @param pt 坐标点
     * @return 命中区域类型
     */
    WidgetHit HitTestStandaloneWidget(size_t widgetIndex, POINT pt) const;
    /**
     * @brief 对独立模式部件进行命中测试，返回部件索引。
     * @param pt 坐标点
     * @return 部件索引，未命中返回 -1
     */
    size_t HitTestStandaloneWidgetIndex(POINT pt) const;
    /** @brief 显示部件编辑器宿主窗口。 @param widgetIndex 部件索引 */
    void ShowWidgetEditorHost(size_t widgetIndex);
    void DeleteWidgetFromContextMenu(const std::wstring& widgetId, const std::wstring& packageId,
        DesktopWidgetType type, POINT screenPoint,
        std::optional<snowdesktop::WidgetBarPosition> requiredBarPosition = {});
    /**
     * @brief 构建 Lua 桌面快照信息列表。
     * @param selectedOnly 是否仅包含选中项
     * @return Lua 桌面项信息列表
     */
    std::vector<LuaDesktopItemInfo> BuildLuaDesktopSnapshot(bool selectedOnly) const;
    std::vector<LuaDesktopItemInfo> BuildLuaApplicationSearch(
        const std::string& query, int maxResults);
    LuaApplicationCatalogSnapshot BuildLuaApplicationCatalog();
    std::string BuildLuaApplicationIndexStatus();
    std::vector<LuaDesktopItemInfo> BuildLuaEverythingSearch(const std::string& query, int maxResults) const;
    bool CommitLuaLogicalSlotDrop(const std::wstring& widgetId,
        const std::string& slotId, const std::vector<Item*>& sourceItems,
        std::size_t targetIndex);
    bool OpenLuaLogicalSlotPicker(const LogicalSlotPickerRequest& request);
    ScrollingItemWidget* FindLuaCollectionGroup(const std::wstring& rendererId) const;
    std::vector<LuaCollectionSource> GetLuaCollectionSources(const std::wstring& rendererId) const;
    bool SelectLuaCollectionSource(const std::wstring& rendererId, std::uint64_t token, std::string_view reference);
    void ShowLogicalCollectionPopup(const LogicalSlotPickerRequest& request, POINT screenPoint);
    bool IsLuaLogicalSlotPickerOpen() const;
    bool LuaLogicalSlotPickerAccepts(std::string_view kind) const;
    bool LuaLogicalSlotPickerAcceptsType(std::string_view type) const;
    std::optional<snowdesktop::widget_runtime::LogicalSlotItem>
        BuildLuaLogicalSlotPickerCandidate(
            const QuickNavigationEntry& entry) const;
    std::optional<snowdesktop::widget_runtime::LogicalSlotItem>
        BuildLuaLogicalSlotPickerCandidate(
            const QuickNavigationAppEntry& entry) const;
    std::optional<snowdesktop::widget_runtime::LogicalSlotItem>
        BuildLuaLogicalSlotPickerCandidate(
            const QuickNavigationEverythingEntry& entry) const;
    bool CanPickLuaLogicalSlotEntry(
        const QuickNavigationEntry& entry) const;
    bool CommitLuaLogicalSlotPickerCandidate(
        snowdesktop::widget_runtime::LogicalSlotItem candidate);
    /** @brief 通过 Lua 脚本提交路径打开请求。 @param path 要打开的路径 @return 请求是否已接受 */
    bool LuaOpenPath(const std::wstring& path);
    /** @brief 通过 Lua 脚本在资源管理器中显示指定路径。 @param path 路径 @return 操作是否成功 */
    bool LuaRevealPath(const std::wstring& path);
    /** @brief 通过 Lua 脚本设置部件标题。 @param widgetId 部件 ID @param title 标题文字 */
    void LuaSetWidgetTitle(const std::wstring& widgetId, const std::wstring& title);
    /** @brief 开始 Lua 内联文本编辑。 @param request 编辑请求参数 */
    void BeginLuaInlineTextEdit(const LuaInlineTextEditRequest& request);
    /** @brief 提交或取消 Lua 内联文本编辑。 @param cancel true 取消，false 提交 */
    void CommitLuaInlineTextEdit(bool cancel);
    /**
     * @brief 获取可见的集合项边界矩形。
     * @param itemIndex 项索引
     * @param[out] visibilityWidgetIndex 实际显示该项的组件索引，可选
     * @return 边界矩形
     */
    RECT GetVisibleCollectionItemBounds(size_t itemIndex,
        size_t* visibilityWidgetIndex = nullptr) const;
    /** @brief 将分组子组件解析为实际显示并参与悬浮可见性的宿主组件。 */
    size_t ResolveRenameVisibilityWidgetIndex(size_t widgetIndex) const;
    /**
     * @brief 查找当前选中的单个文件夹条目。
     * @param[out] widgetIndex 部件索引
     * @param[out] memberIndex 成员索引
     * @return 是否找到
     */
    bool FindSingleSelectedFolderEntry(size_t& widgetIndex, size_t& memberIndex) const;
    /**
     * @brief 获取文件夹条目重命名编辑框的矩形。
     * @param widgetIndex 部件索引
     * @param memberIndex 成员索引
     * @return 编辑框矩形
     */
    RECT GetFolderEntryRenameRect(size_t widgetIndex, size_t memberIndex) const;
    /** @brief 开始重命名文件夹条目。 @param widgetIndex 部件索引 @param memberIndex 成员索引 */
    void BeginRenameFolderEntry(size_t widgetIndex, size_t memberIndex,
        std::optional<RendererRenameAnchor> rendererAnchor = std::nullopt);
    void BeginRenameSearchResult(const std::wstring& path);
    void BeginFolderEntryRenameEditor(const FolderEntry& entry, RECT rect, size_t owner, bool listMode);
    void BeginRenameDockFolderPopupEntry(size_t memberIndex);
    /** @brief 提交或取消文件夹条目重命名。 @param newName 新名称 @param cancel true 取消 */
    void CommitFolderEntryRename(const std::wstring& newName, bool cancel);

    // ── Member variables ────────────────────────────────────
    /** @brief 应用程序实例句柄 */
    HINSTANCE instance_ = nullptr;
    snowdesktop::UiAnimationScheduler uiAnimationScheduler_;
    snowdesktop::UiScheduleToken popupAnimationFrameToken_ = 0;
    snowdesktop::UiScheduleToken luaPanelAnimationFrameToken_ = 0;
    std::unique_ptr<snowdesktop::quick_navigation::State> quickNavigation_;

    snowdesktop::UiScheduleToken dockBounceAnimationFrameToken_ = 0;
    snowdesktop::UiScheduleToken dockRunningAnimationFrameToken_ = 0;
    snowdesktop::UiScheduleToken dockMagnificationAnimationFrameToken_ = 0;
    snowdesktop::UiScheduleToken dockDocumentSelectionToken_ = 0;
    RECT dockAnimationDesktopDirty_{};
    snowdesktop::UiScheduleToken pageNotifyAnimationFrameToken_ = 0;
    float pageNotifyOpacity_ = 0.f;
    snowdesktop::UiScheduleToken pointerRecoveryFrameToken_ = 0;
    snowdesktop::UiScheduleToken listTitleHoverFrameToken_ = 0;
    std::wstring listTitleHoverOwner_, listTitleHoverKey_;
    RECT listTitleHoverRect_{};
    bool listTitleHoverPopup_ = false;
    double listTitleHoverStarted_ = 0.0;
    bool compositionCommitPending_ = false;
    ULONGLONG desktopInteractionTraceId_ = 0;
    ULONGLONG desktopInteractionTraceUntil_ = 0;
    unsigned desktopInteractionTraceEvents_ = 0;
    unsigned desktopInteractionTraceFrames_ = 0;

    // 指针反馈同步提交的兜底：仅当当前 WM_PAINT/合成绘制重入时，才把帧交给
    // UiAnimationScheduler 补绘。常规指针路径必须直接 UpdateWindow，不能把
    // 拖拽/Dock hover 也改成异步调度（f29a882 曾引入该回归）。
    bool desktopPointerPresentPending_ = false;
    bool floatingDockPointerPresentPending_ = false;
    /** @brief 桌面覆盖窗口句柄 */
    HWND hwnd_ = nullptr;
    std::unique_ptr<snowdesktop::screen_time::Tracker> screenTime_;
    HPOWERNOTIFY screenTimeDisplayNotify_ = nullptr;
    bool screenTimeSessionRegistered_ = false;
    /** @brief 虚拟桌面区域（左、上、宽、高） */
    int virtualLeft_ = 0, virtualTop_ = 0, virtualWidth_ = 0, virtualHeight_ = 0;

    /** @name D3D / D2D / DComp 图形资源 */
    /** @{ */
    ComPtr<ID3D11Device> d3dDevice_;
    ComPtr<ID3D11DeviceContext> d3dImmediateContext_;
    ComPtr<ID2D1Factory1> d2dFactory_;
    ID2D1Factory1* GetD2DFactory() const { return d2dFactory_.Get(); }
    IDWriteFactory* GetDWriteFactory() const { return dwriteFactory_.Get(); }
    ComPtr<ID2D1Device> d2dDevice_;
    ComPtr<ID2D1DeviceContext> d2dContext_;
    /** @brief 共享的 Direct2D 基础绘制与纯色画刷。 */
    snowdesktop::D2DDrawing drawing_;
    /** @brief 每个 D2D 上下文各自缓存深/浅两种平铺亚克力噪点画刷。 */
    std::unordered_map<std::uintptr_t, ComPtr<ID2D1BitmapBrush1>>
        acrylicNoiseBrushCache_;
    ComPtr<IDCompositionDesktopDevice> dcompDevice_;
    ComPtr<IDCompositionTarget> dcompTarget_;
    ComPtr<IDCompositionVisual2> dcompVisual_;
    struct DesktopOutputComposition
    {
        struct Layer
        {
            bool initialized = false;
        };
        RECT bounds{};
        Layer background;
        Layer foreground;
    };
    RECT desktopOutputClientBounds_{};
    POINT desktopOutputScreenOrigin_{};
    std::vector<DesktopOutputComposition> desktopOutputCompositions_;
    std::uint64_t desktopOutputGeneration_ = 0;
    ComPtr<ID2D1DeviceContext> desktopSceneRecorder_;
    ComPtr<IDCompositionVisual2> desktopBackgroundCompositionVisual_;
    ComPtr<IDCompositionVisual2> desktopForegroundCompositionVisual_;
    snowdesktop::InlineTooltipPaintDamage desktopForegroundTooltipDamage_;
    ComPtr<IDCompositionVisual2> desktopWidgetCompositionLayer_;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetSurfaceRenderer>
        widgetSurfaceRenderer_;
    bool widgetSurfaceRendererUnavailable_ = false;
    std::unordered_map<std::wstring, DesktopWidgetCompositionItem>
        desktopWidgetCompositionItems_;
    std::unordered_map<std::wstring, std::optional<RECT>>
        pendingDesktopWidgetCompositions_;
    std::unordered_map<std::wstring, std::optional<RECT>> popupDeferredWidgetUpdates_;
    snowdesktop::UiScheduleToken popupDeferredWidgetToken_ = 0;
    bool widgetRuntimeMaintenanceActive_ = false;
    snowdesktop::UiScheduleToken barWidgetCatalogueTask_ = 0;
    bool barWidgetCatalogueFilesChanged_ = false;
    std::vector<RECT> desktopWidgetCoverage_;
    std::vector<std::wstring> desktopWidgetCompositionZOrder_;
    std::unordered_map<std::wstring,
        std::unordered_map<std::string, WidgetMarqueeCompositionItem>>
        widgetMarqueeCompositionItems_;
    std::unordered_map<std::wstring, PendingWidgetMarqueeComposition>
        pendingWidgetMarqueeCompositions_;
    snowdesktop::GraphicsDeviceRecovery graphicsDeviceRecovery_;
    bool compositionRenderRecoveryPending_ = false;
    bool compositionPaintInProgress_ = false;
    bool desktopWidgetCompositionFailurePending_ = false;
    bool desktopWidgetCompositionDrawInProgress_ = false;
    snowdesktop::WidgetIconBackdrops* desktopWidgetIconBackdropsDrawing_ = nullptr;
    bool desktopWidgetPointerBatchActive_ = false;
    ULONGLONG desktopWidgetLastPointerPresentTick_ = 0;
    snowdesktop::UiScheduleToken desktopWidgetHoverTailToken_ = 0;
    snowdesktop::UiScheduleToken deferredDesktopWidgetPresentationToken_ = 0;
    bool desktopWidgetPresentationBlocked_ = false;
    snowdesktop::UiScheduleToken desktopWidgetPopupResizeTailToken_ = 0;
    snowdesktop::UiScheduleToken desktopWidgetHoverFadeFrameToken_ = 0;
    bool desktopWidgetHoverFadePending_ = false;
    bool hiddenWidgetSurfaceMaintenancePending_ = false;
    std::uint64_t widgetSurfaceReclaimCount_ = 0;
    std::uint64_t widgetSurfaceReclaimedBytes_ = 0;
    bool desktopWidgetBackdropRequestedDuringDraw_ = false;
    float desktopWidgetBackdropCornerRadiusDuringDraw_ = 0.0f;
    float desktopWidgetBackdropBlurRadiusDuringDraw_ = 0.0f;
    /** @brief DWM 原生 backdrop 子窗口。 */
    DesktopBackdropCompositor desktopBackdropCompositor_;
    struct DesktopSrgbTile
    {
        std::uintptr_t key = 0;
        RECT frame{};
    };
    std::vector<DesktopSrgbTile> desktopSrgbTiles_;
    std::vector<DesktopSrgbTile> foregroundSrgbTiles_;
    std::uintptr_t nextDesktopSrgbKey_ = 1;
    /** @brief 拖拽静态场景变化后，下一帧必须完整核对原生毛玻璃面板。 */
    bool desktopBackdropFullCollectionPending_ = false;
    /** @brief 是否已经记录过本次合成目标的首个原生玻璃面板。 */
    bool nativeGlassPanelReadyLogged_ = false;
    ComPtr<IDWriteFactory> dwriteFactory_;
    snowdesktop::ItemTitleRenderer itemTitleRenderer_;
    ComPtr<IDWriteTextFormat> collectionPopupTitleTextFormat_;
    ComPtr<IDWriteTextFormat> collectionPopupControlTextFormat_;
    snowdesktop::ScrollContentFadeCache collectionPopupScrollFadeCache_;
    std::uint64_t collectionPopupFontRevision_ = 0;
    ComPtr<IDWriteTextFormat> fanTitleTextFormat_;
    mutable ComPtr<IDWriteTextFormat> popupFanCachedTextFormat_;
    mutable std::unordered_map<std::wstring, ComPtr<IDWriteTextLayout>> popupFanTextLayouts_;
    ComPtr<ID2D1DeviceContext> iconShadowRecorder_;
    snowdesktop::BoundedLruCache<snowdesktop::icon_shadow::BitmapKey, snowdesktop::icon_shadow::Drawing>
        bitmapIconShadows_{96};
    std::unordered_map<std::wstring, snowdesktop::icon_shadow::Drawing> popupFanIconDrawings_;
    std::vector<PopupFanBackdrop> popupFanBackdropCandidates_;
    std::size_t popupFanBackdropCount_ = 0;
    RECT popupFanBackdropViewport_{};
    ComPtr<IDWriteTextFormat> listItemTextFormat_;
    ComPtr<IDWriteTextFormat> navTabTextFormat_;
    ComPtr<IDWriteTextFormat> fileCategoryTabTextFormat_;
    ComPtr<IDWriteTextFormat> faTextFormat_;
    ComPtr<IDWriteTextFormat> fluentIconTextFormat_;
    ComPtr<ID2D1Bitmap1> privacyFileIconBitmap_;
    ComPtr<ID2D1Bitmap1> privacyFolderIconBitmap_;
    HANDLE faFontHandle_ = nullptr;
    HANDLE fluentIconFontHandle_ = nullptr;
    UINT menuIconDpi_ = USER_DEFAULT_SCREEN_DPI;
    bool menuLightTheme_ = true;
    int menuAppearanceStyle_ = 0;
    struct MenuIconEntry
    {
        ~MenuIconEntry()
        {
            if (imageBitmap) DeleteObject(imageBitmap);
        }
        HMENU menu = nullptr;
        UINT position = 0;
        std::wstring glyph;
        HBITMAP imageBitmap = nullptr;
        snowdesktop::menu_icon::BuiltinIcon builtinIcon =
            snowdesktop::menu_icon::BuiltinIcon::None;
        bool fontAwesome = false;
        bool quickAction = false;
        bool inlineAction = false;
        bool inlinePrimary = false;
        UINT inlineGroup = 0;
        bool compactInlineAction = false;
        bool measureInlineToContent = false;
        bool horizontalScrollAction = false;
        bool textInput = false;
        std::wstring inputText;
        snowdesktop::MenuQuickIcon quickIcon =
            snowdesktop::MenuQuickIcon::FontGlyph;
    };
    std::vector<std::unique_ptr<MenuIconEntry>> menuIconPool_;
    bool RefreshLuaWidgetContextMenuItems(const std::wstring& widgetId,
        const std::vector<LuaWidgetMenuItem>& previous, const std::vector<LuaWidgetMenuItem>& updated,
        std::vector<LuaWidgetMenuItem>& actions, std::vector<std::unique_ptr<MenuIconEntry>>& refreshIcons,
        std::vector<snowdesktop::modern_menu::Item>& visibleItems);
    class SettingsHostActionsAdapter;
    std::unique_ptr<snowdesktop::SettingsHostActions> settingsHostActions_;
    std::unique_ptr<snowdesktop::SettingsController> settingsController_;
    std::shared_ptr<snowdesktop::widget_runtime::WidgetSystemDataProvider>
        systemDataProvider_;
    std::unique_ptr<snowdesktop::StatusBar> statusBar_;
    std::shared_ptr<snowdesktop::tray::Service> dockTrayService_;
    snowdesktop::UiScheduleToken statusBarActivationToken_ = 0;
    snowdesktop::TaskViewTransitionGuard statusBarTaskViewTransition_;
    std::shared_ptr<std::uint64_t> statusBarActivationGeneration_ = std::make_shared<std::uint64_t>(0);
    std::weak_ptr<StatusBarActivationHold> pendingInputMethodSelection_;
    HMONITOR statusBarActivationMonitor_ = nullptr;
    HMONITOR statusBarMenuMonitor_ = nullptr;
    HWND statusBarMenuOwner_ = nullptr;
    snowdesktop::StatusBarAction statusBarMenuAction_ = snowdesktop::StatusBarAction::None;
    HMONITOR statusBarQuickNavigationMonitor_ = nullptr;
    std::unique_ptr<snowdesktop::SystemPanel> systemPanel_;
    void InitializeLuaFloatingWindows();
    void RefreshNativeWidgets();
    bool IsNativeStorageCard(const DesktopWidget& widget) const;
    std::vector<snowdesktop::PageLayoutEntry> CaptureNativeWidgetPages() const;
    WidgetContainer* NativeStorageContainer(const std::wstring& id) const;
    HWND nativeStorageInput_ = nullptr; // Scoped source for desktop capture and context menus.
    LRESULT HandleNativeStorageInput(HWND window, const std::wstring& id,
        UINT message, WPARAM keys, LPARAM parameter, POINT screen);
    void InvalidateNativeStorageAt(POINT point);
    void ProjectNativeStorage(std::span<const snowdesktop::native_widgets::Item> items);
    void ProjectNativeStorageItem(DesktopWidget& widget, const snowdesktop::native_widgets::Item* view);
    void DrawNativeStorage(const snowdesktop::native_widgets::Item& item,
        ID2D1DeviceContext* context, POINT offset, snowdesktop::widget_runtime::WidgetSurfacePaint* paint);
    bool MoveWidgetToNativeDesktop(const std::wstring& id, POINT screen,
        const snowdesktop::lua_stack::MemberDrag* member, bool automatic = false, RECT* preview = nullptr);
    bool CanDropBarWidgetOnNativeDesktop(POINT screen) const;
    std::wstring NativeWidgetStackTarget(const std::wstring& source, POINT screen,
        const snowdesktop::lua_stack::MemberDrag* member) const;
    std::shared_ptr<NativeWidgetLayer> nativeWidgets_;
    std::function<bool(UINT)> AppendFloatingMenu(HMENU menu, const std::wstring& widgetId);
    std::unique_ptr<WidgetEngine> widgetEngine_;
    std::shared_ptr<LuaFloatingWindows> luaFloatingWindows_;
    std::unique_ptr<snowdesktop::widget_runtime::IWidgetSettingsBackend>
        widgetSettingsBackend_;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetSettingsService>
        widgetSettingsService_;
    std::unique_ptr<SettingsWindow> settingsWindow_;
    snowdesktop::LargeIconEditSession largeIconEdit_;
    std::vector<std::wstring> largeIconSettingsKeys_;
    std::uint64_t largeIconSessionSerial_ = 0;
    std::unique_ptr<snowdesktop::LargeIconAssets> largeIconAssets_;
    std::unordered_map<std::uint64_t, std::uint64_t> luaGameArtworkRequests_;
    snowdesktop::LargeIconAssets& LargeIconAssetService();
    bool RequestLuaGameArtwork(std::uint64_t task, const LuaGameArtworkRequest& artwork);
    bool CancelLuaGameArtwork(std::uint64_t task);
    std::shared_ptr<IconLibraryHostState> iconLibraryState_;
    struct LargeIconRuntime
    {
        int sourceContent = -1;
        std::string sourceReference;
        RECT backdropFrame{};
        std::shared_ptr<snowdesktop::LargeIconAsset> asset;
        std::wstring signature;
        std::uint64_t generation = 0;
        std::array<std::shared_ptr<snowdesktop::LargeIconAsset>, 2> previews;
        std::array<std::wstring, 2> previewSignatures;
        std::array<std::uint64_t, 2> previewGenerations{};
        double retryAt = 0;
        snowdesktop::LargeIconMotion motion;
        std::shared_ptr<snowdesktop::large_icon_renderer::CardResources> cardResources;
        bool pending = false;
        bool visible = false;
        std::string error;
    };
    std::unordered_map<std::wstring, LargeIconRuntime> largeIconRuntime_;
    std::wstring largeIconMenuKey_;
    class LargeIconMenuScope
    {
    public:
        LargeIconMenuScope(DesktopApp& app, std::wstring key);
        ~LargeIconMenuScope();
        LargeIconMenuScope(const LargeIconMenuScope&) = delete;
        LargeIconMenuScope& operator=(const LargeIconMenuScope&) = delete;
    private:
        DesktopApp& app_;
        std::wstring previousKey_;
    };
    std::uint64_t largeIconAssetSerial_ = 0;
    snowdesktop::UiScheduleToken largeIconAnimationToken_ = 0;
    struct LargeIconGesture
    {
        std::wstring key;
        snowdesktop::LargeIconConfig config;
        GridCell cell;
        bool creating = false, resizing = false, valid = false;
        POINT resizePointerOffset{};
    };
    std::optional<LargeIconGesture> largeIconGesture_;
    std::vector<std::wstring> largeIconSettingsPickKeys_;
    std::wstring largeIconSettingsPickSource_;
    std::unique_ptr<snowdesktop::steam_entitlement::Service>
        steamEntitlementService_;
    snowdesktop::settings::HomeAboutStatusSequence homeAboutStatusSequence_;
    std::unique_ptr<snowdesktop::WidgetAccessibilityProviderHost>
        widgetAccessibilityProvider_;
    struct PendingLuaWidgetConsent
    {
        std::uint64_t sessionId = 0;
        POINT screenPoint{};
        std::wstring packageId;
        std::wstring targetWidgetId;
        snowdesktop::widget::PackageSourceRef source;
        std::vector<std::string> requestedPermissions;
        std::vector<std::string> requestedOptionalPermissions;
        std::vector<std::string> requestedNetworkDomains;
        ULONGLONG startedAt = 0;
        HWND dialogWindow = nullptr;
        std::function<void()> createOnGrant;
    };
    std::optional<PendingLuaWidgetConsent> pendingLuaWidgetConsent_;
    std::uint64_t nextLuaWidgetConsentSessionId_ = 0;
    std::shared_ptr<SteamWorkshopSubscriptionPollState>
        steamWorkshopSubscriptionPollState_;
    DWORD steamWorkshopSubscriptionLastQueryTick_ = 0;
    std::string steamWorkshopSubscriptionLastError_;
    HANDLE steamWorkshopWatcherThread_ = nullptr;
    HANDLE steamWorkshopWatcherStopEvent_ = nullptr;
    std::atomic<bool> steamWorkshopWatcherActive_{ false };
    NavigationSettings navigationSettings_;

    using QuickNavigationMenu = snowdesktop::quick_navigation::Menu;

    GeneralSettings generalSettings_;
    DockSettings dockSettings_;
    PersonalizationSettings personalizationSettings_ =
        PersonalizationSettings::DarkPreset();
    bool dockSettingsLayoutCommitPending_ = false;
    CategorySettings categorySettings_ = CategorySettings::Defaults();

    bool collectionPopupLightTheme_ = false;
    bool collectionPopupGlassTheme_ = false;
    float collectionPopupBlurRadius_ = 24.0f;
    PersonalizationSettings collectionPopupAppearance_ =
        MakeCollectionPopupAppearancePreset(kAppearancePresetDark);
    PersonalizationSettings barPanelPopupAppearance_ = collectionPopupAppearance_;
    bool desktopIconsHidden_ = false;
    // Engaged while a drag temporarily shows hidden desktop items.
    std::optional<bool> restoreDesktopIconsHiddenAfterDrag_;
    snowdesktop::desktop_idle_hide::State desktopIdleHide_;
    bool navigationHotkeyRegistered_ = false;
    bool floatingDockHotkeyRegistered_ = false;
    /** @} */

    /** @name Shell 外壳相关 */
    /** @{ */
    ComPtr<IShellFolder> desktopFolder_;
    Pidl desktopPidl_;
    Pidl recycleBinPidl_;
    DesktopWindows desktopWindows_{};
    snowdesktop::ExplorerIconVisibility explorerIconVisibility_;
    ULONG shellChangeRegId_ = 0;
    snowdesktop::shell_refresh::FolderNotifications folderNotifications_;
    bool reloading_ = false;
    /** @} */

    /** @name 数据模型 */
    /** @{ */
    std::vector<DesktopItem> items_;
    std::optional<int> desktopAutoArrangeMode_;
    bool desktopAutoArrangeAscending_ = true;
    std::unordered_map<std::wstring, size_t> itemIndexByKeyCache_;
    std::vector<GridPage> gridPages_;
    std::vector<DesktopWidget> widgets_;
    std::vector<DockEntry> dockEntries_;
    std::wstring desktopContentManagedDirectory_;
    std::unordered_map<std::wstring, std::string> desktopContentFileIdentities_;
    bool dockContentMigrationInFlight_ = false;
    // A pending layout write may be superseded by a later edit. Only the
    // matching durable snapshot may release its prepared file moves.
    struct DesktopContentCheckpoint
    {
        enum class Outcome { Pending, Saved, Failed, Superseded };
        std::uint64_t revision = 0;
        Outcome outcome = Outcome::Pending;
        std::function<void(Outcome)> complete;
    };
    DesktopContentCheckpoint desktopContentCheckpoint_;
    std::uint64_t nextDesktopContentCheck_ = 0;
    // Folder classification participates in Dock layout, hit-testing and
    // painting. Resolving a .lnk uses Shell COM and querying a system folder
    // icon can touch the Shell namespace, so neither operation may run once
    // per frame.
    mutable snowdesktop::dock_refresh_cache::Cache<
        snowdesktop::item_location::FolderTarget>
        dockFolderTargetCache_;
    snowdesktop::dock_refresh_cache::Cache<ComPtr<ID2D1Bitmap1>> dockFolderBitmapCache_;
    snowdesktop::dock_drop_rules::MaterializedPathReservations
        pendingDesktopMaterializedPaths_;
    std::unordered_map<std::wstring, DockUsageRecord> dockUsageStats_;
    snowdesktop::dock_refresh_cache::Cache<DockAppIdentity> dockAppIdentityCache_;
    std::unordered_map<std::wstring, DockWindowInfo> dockRunningWindows_;
    std::unordered_map<HWND, std::wstring> dockTaskWindowTitles_;
    snowdesktop::dock_window_attention::Tracker dockWindowAttention_;
    UINT dockShellHookMessage_ = 0;
    HWND dockShellHookWindow_ = nullptr;
    std::vector<DockRunningAppInfo> dockUnpinnedRunningApps_;
    bool dockRunningAppsInitialized_ = false;
    using DockWindowActivationObservation =
        snowdesktop::dock_window_rules::DockWindowActivationObservation;
    std::unordered_map<HWND, DockWindowActivationObservation>
        dockWindowActivationObservations_;
    // Only pending callbacks and the retry timer keep an intent alive.
    std::weak_ptr<snowdesktop::dock_window_rules::ActivationIntent> dockActivationIntent_;
    snowdesktop::UiScheduleToken
        dockWindowActivationObservationToken_ = 0;
    std::unique_ptr<DockWindowPreview> dockWindowPreview_;
    std::unique_ptr<DockWindowTransition>
        dockWindowTransition_;
    std::unique_ptr<snowdesktop::WindowEdgeReveal> windowEdgeReveal_;
    std::optional<POINT> windowEdgeRevealPress_;
    std::unique_ptr<DockExternalMinimize> dockExternalMinimize_;
    bool dockWindowTransitionLayerUpdateActive_ = false;
    struct DockLaunchBounceState
    {
        double startTimeMs = 0.0;
        bool stopRequested = false;
        HWND observedForeground = nullptr;
        double elapsedMs = 0.0;
    };
    std::unordered_map<std::wstring, DockLaunchBounceState>
        dockLaunchBounces_;
    DockPreviewHoverController dockWindowPreviewHover_;
    std::wstring dockWindowPreviewKey_;
    DockAppIdentity dockWindowPreviewIdentity_;
    HMONITOR dockWindowPreviewRunningAreaMonitor_ = nullptr;
    RECT dockWindowPreviewAnchorScreen_{};
    RECT dockWindowPreviewActionAnchorScreen_{};
    DWORD systemTaskbarBackdropRefreshTick_ = 0;
    DWORD windowObservationTick_ = 0;
    std::optional<DWORD> resizeObservationDeferredSince_;
    DWORD systemTaskbarBackdropForegroundTick_ = 0;
    HWINEVENTHOOK dockForegroundEventHook_ = nullptr;
    std::vector<HWINEVENTHOOK> systemTaskbarWindowEventHooks_;
    inline static std::atomic<HWND> dockForegroundWindow_{ nullptr };
    inline static std::atomic<HWND> dockPreviousForegroundWindow_{ nullptr };
    inline static std::atomic<DWORD> dockForegroundChangedTick_{ 0 };
    inline static std::atomic<ULONGLONG>
        dockSystemMinimizeStartedTick_{ 0 };
    inline static std::atomic<HWND>
        dockForegroundNotificationWindow_{ nullptr };
    inline static std::atomic<DWORD> windowObservationRevision_{ 0 };
    inline static std::atomic<DWORD> dockWindowListChangedTick_{ 0 };
    inline static std::mutex windowPlacementMutex_;
    inline static std::unordered_map<HWND,
        snowdesktop::window_observation::WindowPlacement>
        observedWindowPlacements_;
    DWORD observedWindowRevision_ = 0;
    bool windowObservationInProgress_ = false;
    HWND desktopOcclusionWindow_ = nullptr;
    std::unordered_map<HWND, RECT> desktopOccluders_;
    std::unordered_map<HWND, DWORD> pendingDesktopBackdropMoves_;
    bool desktopBackdropMovementPosted_ = false;
    ULONGLONG lastDesktopBackdropTraceTick_ = 0;
    std::uint64_t monitorSceneRevision_ = 0;
    std::uint64_t taskbarAppliedMonitorSceneRevision_ = 0;
    DWORD taskbarObservedShellRevision_ = 0;
    DWORD dockRunningWindowsForegroundTick_ = 0;
    DWORD desktopHoverForegroundObservedTick_ = 0;
    DWORD dockRunningWindowsStateTick_ = 0;
    DWORD dockRunningWindowsRefreshTick_ = 0;
    snowdesktop::dock_window_thumbnail::ThumbnailCache dockWindowThumbnails_;
    snowdesktop::UiScheduleToken dockDiscoveryRetryToken_ = 0;
    snowdesktop::UiScheduleToken reservedLayerCheckToken_ = 0;
    snowdesktop::UiScheduleToken reservedLayerSettleToken_ = 0;
    bool reservedLayerStartupChecksStarted_ = false;
    ULONGLONG reservedLayerCheckCooldownUntil_ = 0;
    bool reservedLayerCheckActive_ = false;
    double dockDiscoveryDeferUntil_ = 0.0;
    bool dockProcessSnapshotPending_ = false;
    double dockProcessSnapshotTime_ = 0.0;
    std::shared_ptr<snowdesktop::dock_process_discovery::Snapshot> dockProcessSnapshot_;
    // Shell Show Desktop transition, consumed by the Dock layer policy and the
    // independent status bar presentation guard.
    bool systemShowDesktopLayerGuardActive_ = false;
    ULONGLONG systemShowDesktopLastProtectedForegroundTick_ = 0;
    std::unordered_map<HMONITOR, snowdesktop::window_observation::MonitorState>
        observedMonitorWindows_;
    std::vector<HWND> systemTaskbarWindows_;
    ComPtr<IAppVisibility> taskbarAppVisibility_;
    bool taskbarAppVisibilityAttempted_ = false;
    std::unique_ptr<SearchVisibilityDetector> taskbarSearchVisibility_;
    bool systemTaskbarShellUiActive_ = false;
    std::unique_ptr<snowdesktop::NativeStartMenu> dockStartMenu_;
    HMONITOR dockStartMenuHeldMonitor_ = nullptr;
    bool dockStartMenuWasPromoted_ = false;
    HMONITOR systemTaskbarShellUiMonitor_ = nullptr;
    bool systemTaskbarTaskViewActive_ = false;
    UINT systemTaskbarTaskViewStateMsg_ = 0;
    std::vector<RECT> dockAreas_;
    std::vector<std::pair<HMONITOR, size_t>> dockAreaTargets_;
    std::unique_ptr<snowdesktop::DockAppBars> dockAppBars_;
    std::vector<std::pair<RECT, UINT>> dockReservedAreas_; // Excludes the AppBar's own reservation.
    std::unordered_map<HMONITOR, BarMonitorRole> barMonitorRoles_;
    bool dockWorkAreaReservationApplied_ = false;
    DockContainer* dockPressedContainer_ = nullptr;
    RECT dockPressedVisualBounds_{};
    int dockPressedRunningIconSize_ = 0;
    size_t dockPressedEntry_ = static_cast<size_t>(-1);
    size_t dockPressedFrequentItem_ = static_cast<size_t>(-1);
    std::wstring dockPressedRunningAppKey_;
    std::optional<DockMiddleClickEntry> dockPressedMiddleClickEntry_;
    std::shared_ptr<DockRunningDragState> dockRunningDrag_;
    std::uint64_t dockRunningDragSerial_ = 0;
    snowdesktop::dock_window_rules::DockClickAction
        dockPressedWindowAction_ =
            snowdesktop::dock_window_rules::DockClickAction::None;
    HWND dockPressedTargetWindow_ = nullptr;
    HWND dockPressedTitleWindow_ = nullptr;
    bool dockPressedClosedCollectionPopup_ = false;
    size_t dockPendingDoubleClickEntry_ = static_cast<size_t>(-1);
    size_t dockPendingDoubleClickFrequentItem_ = static_cast<size_t>(-1);
    DWORD dockPendingDoubleClickTick_ = 0;
    size_t dockSuppressClickReleaseEntry_ =
        static_cast<size_t>(-1);
    std::unordered_map<std::wstring, LayoutRecord> layoutRecords_;
    std::unordered_map<std::wstring, bool> settingsIconVisibility_;
    std::unordered_map<std::wstring, GridSpan> nativePageGrids_;
    std::unordered_map<std::wstring, int> savedPageColumns_;
    std::unordered_map<std::wstring, int> savedPageRows_;
    std::unordered_map<std::wstring, std::wstring> savedPageNames_;
    std::uint64_t pageMutationRevision_ = 0;
    bool pageMutationActive_ = false;
    std::vector<std::wstring> savedPageIds_;
    std::unordered_map<std::wstring, std::string> pageIdentities_;
    bool desktopItemsReady_ = false;
    bool initializeGridFromWindows_ = false;
    std::filesystem::path initializationExperimentDirectory_;
    bool usageGuideExpanded_ = true;
    bool usageGuideWelcomePending_ = false;
    bool usageGuideWelcomeQueued_ = false;
    std::optional<snowdesktop::usage_guide::Topic> usageGuideTopic_;
    snowdesktop::usage_guide::PanelPlacement usageGuidePlacement_;
    RECT usageGuideFrame_{};
    bool usageGuideWaitingForDesktop_ = false;
    RECT usageGuidePauseRect_{}, usageGuideSettingsRect_{}, usageGuideOpenSettingsRect_{};
    int usageGuidePressedButton_ = 0;
    snowdesktop::usage_guide::PanelScroll usageGuideScroll_;
    RECT usageGuideBodyRect_{}, usageGuideScrollTrack_{}, usageGuideScrollThumb_{};
    void ScrollUsageGuide(int delta);
    void RefreshUsageGuideReference();
    bool IsUsageGuideVisible() const;
    bool IsPointInUsageGuide(POINT point) const;
    bool HandleUsageGuidePointerMove(POINT point);
    void DrawUsageGuideHintOverlay(ID2D1DeviceContext* ctx, const RECT* updateRect = nullptr);
    bool HandleUsageGuidePointerDown(POINT point);
    bool HandleUsageGuidePointerUp(POINT point);
    void LoadUsageGuidePreferences();
    void ShowUsageGuideWelcome();
    snowdesktop::SettingsActionResult StartUsageGuidePractice(snowdesktop::usage_guide::Topic topic);
    snowdesktop::SettingsActionResult SetUsageGuideExpanded(bool expanded);
    RECT layoutWorkArea_{};
    float iconSpacingScale_ = 1.0f;
    bool iconSpacingPreviewActive_ = false;
    float scrollingIconSpacingYScale_ = 1.0f;
    float listRowSpacingScale_ = 1.0f;
    bool contentSpacingPreviewActive_ = false;
    float itemIconSizeScale_ = kDefaultItemIconSizeScale;
    float desktopIconOpacity_ = 1.0f;
    float exposedWidgetIconOpacity_ = 1.0f;
    bool iconAppearancePreviewActive_ = false;
    bool itemIconSizePreviewActive_ = false;
    float itemFontSizeCu_ = kDefaultItemFontSizeCu;
    bool itemFontSizePreviewActive_ = false;
    float listItemFontSizeCu_ = kDefaultItemFontSizeCu;
    bool listItemFontSizePreviewActive_ = false;
    float fanTitleFontSizeCu_ = kDefaultItemFontSizeCu;
    bool fanTitleFontSizePreviewActive_ = false;
    DWRITE_FONT_WEIGHT itemFontWeight_ = static_cast<DWRITE_FONT_WEIGHT>(
        snowdesktop::font_weight_rules::kDefaultWeight);
    bool itemFontWeightPreviewActive_ = false;
    int desktopTitleLines_ = 2;
    int largeFolderTitleLines_ = 2;
    int scrollingTitleLines_ = 2;
    bool titleEllipsis_ = true;
    int shortcutArrowMode_ = 0;
    bool groupComponentBadges_ = true;
    bool beautifyFileThumbnails_ = false;
    snowdesktop::IconShadowSettings iconShadows_;
    snowdesktop::IconBeautifySettings iconBeautifySettings_{};
    std::wstring primaryMonitorId_;
    std::wstring firstPageMonitorId_;   // 持久化：锁定显示首屏的显示器
    std::wstring lastPageMonitorId_;    // 持久化：锁定显示末屏/翻页区的显示器
    std::wstring lastMonitorPageId_;    // 运行时：末屏当前显示的 pageId（savedPageIds_[N-1+pageOffset_]）
    int pageOffset_ = 0;
    // ── 键盘导航状态 ──
    bool keyboardNavInsideWidget_ = false;
    snowdesktop::type_to_select::Session typeToSelectSession_;
    bool typeToSelectImeComposing_ = false;
    bool typeToSelectSuppressChar_ = false;
    size_t keyboardNavWidgetIndex_ = static_cast<size_t>(-1);
    int keyboardNavMemberIndex_ = -1;
    bool keyboardNavVisualFocus_ = false;
    bool keyboardNavSearchBox_ = false;
    bool keyboardNavCollectionGroupTabs_ = false;
    bool keyboardNavFileGroupCategoryTabs_ = false;
    int navHoverSide_ = 0;
    bool navHotEdgeHover_ = false;
    bool navHotEdgeCreatesPage_ = false;
    std::unordered_set<std::wstring> temporaryDragPageGuides_;
    snowdesktop::UiScheduleToken dragPageCleanupToken_ = 0;
    bool dragPagePrunePending_ = false;
    bool navHotEdgeHintVisible_ = false;
    snowdesktop::NativeTooltip navHotEdgeTooltip_;
    snowdesktop::NativeTooltip dockTitleTooltip_;
    snowdesktop::NativeTooltip pageNotifyTooltip_;
    snowdesktop::NativeTooltip luaWidgetTooltip_;
    unsigned luaTooltipPressDepth_ = 0;
    bool luaTooltipSyncPending_ = false;
    snowdesktop::NativeTooltip operationHint_;
    OperationHint operationHintKind_ = OperationHint::None;
    snowdesktop::UiScheduleToken operationHintDismissToken_ = 0;
    FileCollectionCounts pendingFileCollectionCounts_;
    snowdesktop::UiScheduleToken fileCollectionHintToken_ = 0;
    snowdesktop::UiScheduleToken navHotEdgeHintToken_ = 0;
    DWORD navAutoFlipTick_ = 0;
    int navAutoFlipDir_ = 0;
    // ── 换页通知覆盖层（电视台换台式角标） ──
    snowdesktop::UiScheduleToken pageNotifyFadeOutToken_ = 0;
    bool pageNotifyActive_ = false;
    POINT lastContextMenuScreenPoint_{};
    /** @} */

    /** @name 控制窗口（托盘图标所有权 + 桌面宿主监听） */
    /** @{ */
    HWND controlHwnd_ = nullptr;
    using ShellFileOperationUiCompletion = snowdesktop::ShellFileOperationUiCompletion;
    struct UrlDropDownloadUiCompletion
    {
        snowdesktop::UrlDropDownloadResult result;
        DropPreviewList preview;
        std::vector<UrlDropReplacementShortcut> replacementShortcuts;
        std::vector<std::wstring> remainingUrls;
        std::wstring shortcutFallbackUrl;
        std::uint64_t visualId = 0;
    };
    snowdesktop::ShellLaunchWorker shellLaunchWorker_;
    snowdesktop::file_preview::Service filePreview_;
    snowdesktop::ShellLaunchWorker shellElevationWorker_{
        &snowdesktop::ShellLaunchWorker::ExecuteRunAsAdministrator };
    snowdesktop::ShellFileOperationWorker shellFileOperationWorker_;
    snowdesktop::ShellFileOperationWorker externalSlotReadWorker_;
    std::stop_source externalSlotReadStopSource_;
    snowdesktop::UrlDropDownloadWorker urlDropDownloadWorker_;
    struct WebsiteIconCompletion
    {
        snowdesktop::website_icon::Shortcut shortcut;
        std::filesystem::path icon;
    };
    std::jthread websiteIconWorker_;
    std::wstring websiteIconPendingPath_;
    std::mutex websiteIconMutex_;
    std::optional<WebsiteIconCompletion> websiteIconCompletion_;
    HWND inputHwnd_ = nullptr;
    HWND floatingDockInputHwnd_ = nullptr;

    // Convenience aliases for the selected interaction Host. Each display
    // owns an independent PersistentDockHost and never transfers resources.
    HWND floatingDockHwnd_ = nullptr;
    HWND floatingPopupHwnd_ = nullptr;
    HWND dragPreviewHwnd_ = nullptr;
    HWND floatingDockHotkeyHwnd_ = nullptr;
    HWND desktopPassthroughHotkeyHwnd_ = nullptr;
    struct GameModeRuntime
    {
        bool manual = false;
        bool active = false;
        GameModeTrigger trigger = GameModeTrigger::None;
        bool dockMasked = false;
        bool informationMasked = false;
        bool reclaimResources = false;
        ULONGLONG reclaimAt = 0;
        RECT hoveredPauseButton{};
        bool refreshQueued = false;
        bool hotkeyRegistered = false;
        UINT hotkeyModifiers = 0;
        UINT hotkeyVirtualKey = 0;
        DWORD suppressedProcess = 0;
        HWND observedWindow = nullptr;
        DWORD observedProcess = 0;
        std::wstring executable;
    } gameMode_;
    HWND floatingDockEdgeSwipeHwnd_ = nullptr;
    snowdesktop::LowLevelMouseHook floatingDockEdgeSwipeMouseHook_;
    inline static std::atomic<bool>
        floatingDockEdgeSwipeMouseActivity_{ false };
    snowdesktop::floating_dock_rules::EdgeSwipeDetector
        floatingDockEdgeSwipeDetector_;
    UINT floatingDockPointerButtonsDown_ = 0;
    snowdesktop::floating_dock_rules::WindowActionOutsidePress floatingDockOutsidePress_;
    snowdesktop::floating_dock_rules::ExternalPointerDrag floatingDockExternalPointerDrag_;
    bool nativeExternalDragReveal_ = false;
    DockContainer* floatingDockContainer_ = nullptr;
    HMONITOR floatingDockMonitor_ = nullptr;
    RECT floatingDockHoverHandoffRect_{};
    // Aggregate cache: true when at least one per-monitor Host is promoted.
    // It is not the owner of promotion; PersistentDockHost::promoted is.
    bool floatingDockVisible_ = false;
    // 每屏 DockHost 在桌面态也持续拥有唯一视觉；visible 不再等同于
    // 单一 Host 所有权，也不等同于 HWND/合成资源的生命周期。
    bool floatingDockHostActive_ = false;
    bool floatingDockKeyboardSessionActive_ = false;
    bool floatingDockInputForegroundSeen_ = false;
    bool floatingDockInputDeactivated_ = false;
    bool floatingDockPromotionInputUpdateActive_ = false;
    snowdesktop::UiScheduleToken floatingDockPromotionInputToken_ = 0;
    HWND floatingDockLogicalForegroundWindow_ = nullptr;
    int shellPopupMenuLayerDepth_ = 0;
    std::atomic<HWND> shellPopupTrackerOwnerHwnd_{ nullptr };
    std::atomic<bool> shellPopupTrackerCancelRequested_{ false };
    static constexpr size_t kShellHoverTraceCapacity = 2048;
    std::array<ShellHoverTraceEntry,
        kShellHoverTraceCapacity> shellHoverTrace_{};
    size_t shellHoverTraceWriteIndex_ = 0;
    size_t shellHoverTraceCount_ = 0;
    ULONGLONG shellHoverTraceStartTick_ = 0;
    ULONGLONG shellHoverTraceMenuEndTick_ = 0;
    bool shellHoverTraceActive_ = false;
    bool shellHoverTraceWrapped_ = false;
    bool shellHoverTraceObservedDisabledOwner_ = false;
    // Queued worker operations that have not yet reported completion on the
    // UI thread. The last completion restores the floating keyboard session.
    int shellFileOperationInFlight_ = 0;
    // Shell notifications and operation completions share one quiet-period
    // refresh. Never rebuild the complete desktop model while an operation is
    // still producing change notifications.
    bool shellReloadPending_ = false;
    snowdesktop::shell_refresh::FolderRefreshScope shellRefreshScope_;
    snowdesktop::layout_reload::State layoutReload_;
    std::function<void(snowdesktop::SettingsActionResult)> layoutRestoreCompletion_;
    snowdesktop::shell_refresh::Revision shellRefreshRevision_;
    snowdesktop::shell_refresh::MetadataCache shellMetadataCache_;
    std::shared_ptr<snowdesktop::shell_refresh::Snapshot> readyShellRefresh_;
    snowdesktop::shell_refresh::StartupRead initialShellRead_{snowdesktop::shell_refresh::Read};
    snowdesktop::shell_refresh::StartupRead initialLocalReads_[2]{
        snowdesktop::shell_refresh::StartupRead([](const auto& request, auto& snapshot) {
            return snowdesktop::shell_refresh::ReadLocalDesktop(request, snapshot, false);
        }),
        snowdesktop::shell_refresh::StartupRead([](const auto& request, auto& snapshot) {
            return snowdesktop::shell_refresh::ReadLocalDesktop(request, snapshot, true);
        })};
    bool initialShellReadPending_ = false;
    std::uint64_t initialShellReadRevision_ = 0;
    std::uint64_t initialLocalReadRevisions_[2]{};
    bool shellDockFolderPopupRefreshPending_ = false;
    // Persistent top-level Hosts own every Dock visual in both desktop and
    // floating Z-order bands.
    bool persistentDockHostOwnsVisual_ = false;
    std::vector<std::unique_ptr<PersistentDockHost>>
        persistentDockHosts_;
    PersistentDockHost* floatingDockHost_ = nullptr;
    PersistentDockHost* rightButtonDownDockHost_ = nullptr;
    PersistentDockHost* handlingPersistentDockHost_ = nullptr;
    PersistentDockHost* renderingPersistentDockHost_ = nullptr;
    bool floatingDockHoverHandoffPending_ = false;
    std::function<void()> floatingDockPostCloseAction_;
    bool renderingFloatingDock_ = false;
    bool handlingFloatingDockInput_ = false;
    bool renderingFloatingPopup_ = false;
    snowdesktop::BoundedLruCache<std::uint64_t, ComPtr<ID2D1Bitmap1>> iconReflectionCache_{64};
    bool handlingFloatingPopupInput_ = false;
    /** @brief 浮动 Dock 被动 hover 最近一次同步提交时刻（8ms 限频用）。 */
    ULONGLONG floatingDockLastPointerPresentTick_ = 0;
    snowdesktop::UiScheduleToken floatingDockHoverTailToken_ = 0;
    POINT floatingDockLastPointerPresentPoint_{ LONG_MIN, LONG_MIN };
    const void* floatingDockHoverTargetOwner_ = nullptr;
    size_t floatingDockHoverTargetIndex_ = 0;
    int floatingDockHoverTargetKind_ = 0;
    ComPtr<IDCompositionTarget> dragPreviewDcompTarget_;
    DesktopBackdropCompositor dragPreviewHighlights_;
    HMONITOR dragPreviewMaterialMonitor_ = nullptr;
    ComPtr<IDCompositionVisual2> dragPreviewDcompVisual_;
    ComPtr<IDCompositionSurface> dragPreviewDcompSurface_;
    RECT dragPreviewContentBounds_{};
    RECT nativeWidgetDropPreview_{};
    enum class NativeWidgetPreviewKind { Single, WholeStack, Combine };
    NativeWidgetPreviewKind nativeWidgetPreviewKind_ = NativeWidgetPreviewKind::Single;
    RECT dragPreviewWindowBounds_{};
    bool dragPreviewWindowBoundsValid_ = false;
    UINT dragPreviewCompWidth_ = 0;
    UINT dragPreviewCompHeight_ = 0;
    std::vector<std::size_t> dragPreviewItemIndices_;
    std::vector<RECT> dragPreviewItemBounds_;
    std::uint64_t dragPreviewRenderRevision_ = 0;
    bool dragPreviewCompositionPaintInProgress_ = false;
    struct TrayDragPreview
    {
        HWND captureOwner = nullptr;
        POINT screen{};
        UINT width = 0, height = 0, iconSize = 0;
        std::vector<std::uint32_t> pixels;
        bool accepted = false, dirty = true;
    };
    std::optional<TrayDragPreview> trayDragPreview_;
    ComPtr<IDCompositionTarget> floatingPopupDcompTarget_;
    ComPtr<IDCompositionVisual2> floatingPopupDcompVisual_;
    ComPtr<IDCompositionVisual2> floatingPopupDcompLiveVisual_;
    snowdesktop::FloatingPopupCompositionSurfaces floatingPopupSurfaces_;
    ComPtr<IDCompositionVisual2> floatingStackIndicatorVisual_;
    // Desktop coordinates. The HWND itself stays at the virtual desktop origin.
    RECT floatingPopupContentBounds_{};
    RECT floatingPopupCollectionRegion_{};
    // During captured drags the HWND can cover more than the current panel.
    RECT floatingPopupCollectionFence_{};
    RECT floatingPopupLuaPanelRegion_{};
    int floatingPopupLuaPanelRadius_ = 0;
    RECT floatingStackIndicatorRegion_{};
    bool floatingPopupModalRegion_ = false;
    bool floatingPopupCompositionPaintInProgress_ = false;
    bool floatingPopupBackdropUpdatePending_ = false;
    unsigned floatingPopupPresentationRetryCount_ = 0;
    bool floatingPopupDropTargetRegistered_ = false;
    snowdesktop::LowLevelMouseHook floatingPopupMouseHook_;
    std::uint32_t floatingPopupMouseHookGeneration_ = 0;
    std::optional<std::uint32_t> dockCollectionMouseLeaveGeneration_;
    DWORD floatingPopupPointerGenerationStartedAt_ = 0;
    HWND collectionPopupMenuReturnForeground_ = nullptr;
    inline static std::atomic<HWND>
        floatingPopupMouseHookNotificationWindow_{ nullptr };
    inline static std::atomic<std::uint32_t>
        floatingPopupMouseHookActiveGeneration_{ 0 };
    /** @brief 集合组件与 Dock 弹窗窗口下方的原生毛玻璃层。 */
    DesktopBackdropCompositor collectionPopupBackdropCompositor_;

    static LRESULT CALLBACK ControlWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleControlMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK InputWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleInputMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    HWND navigationHotkeyHwnd_ = nullptr;
    UINT taskbarRestartMsg_ = 0;
    // Explorer owns the parent of the desktop overlay. Recreate the overlay
    // and its DirectComposition target after TaskbarCreated instead of
    // trusting a child HWND that Windows may have reparented automatically.
    bool explorerDesktopRecreatePending_ = false;
    bool desktopHostRecoveryInProgress_ = false;
    DWORD desktopHostExplorerProcessId_ = 0;
    struct DesktopHostSettleCheck
    {
        HWND host = nullptr;
        snowdesktop::UiScheduleToken token = 0;
    } desktopHostSettleCheck_;
    DWORD observedExplorerProcessId_ = 0;
    std::unique_ptr<snowdesktop::ExplorerRecoveryOverlay> explorerRecovery_;
    bool exitRequested_ = false;
    std::unique_ptr<snowdesktop::single_instance::PreparedRestart> preparedRestart_;
    bool startupInitializationComplete_ = false;
    snowdesktop::control::Server applicationControl_;
    std::unique_ptr<snowdesktop::app_control::Runtime> applicationControlRuntime_;
    bool desktopStartupPresentationPending_ = true;
    snowdesktop::settings_window_open_rules::RequestState
        settingsWindowOpenRequest_;
    bool settingsWindowOpening_ = false;
    snowdesktop::AutoStartQueryResult settingsAutoStartState_;
    std::uint64_t settingsAutoStartMutationRevision_ = 0;
    bool customDesktopVisible_ = true;
    static constexpr wchar_t kNativeDesktopArrangeWorkKey[] = L"arrange-native-desktop";
    HWND nativeDesktopArrangeMenu_ = nullptr;
    bool nativeDesktopArrangeInFlight_ = false;
    std::uint64_t nativeDesktopDropSerial_ = 0;
    // Transient Explorer placement only. File ownership lives in the ordinary layout.
    struct NativeDesktopDrop
    {
        std::vector<std::wstring> paths;
        POINT screenPoint{};
    };
    std::vector<NativeDesktopDrop> nativeDesktopDrops_;
    struct NativeDesktopArrangeRequest
    {
        snowdesktop::windows_desktop_layout::ArrangeOptions options;
        bool keepMenuOpen;
    };
    std::deque<NativeDesktopArrangeRequest> nativeDesktopArrangePending_;
    DWORD nativeDesktopLayoutExplorerProcessId_ = 0;
    std::stop_source nativeDesktopLayoutLifetime_;
    bool dockDragDesktopRevealed_ = false;
    bool dockDragPreviousIconsHidden_ = false;
    bool desktopPassthroughHotkeyRegistered_ = false;
    bool desktopPassthroughActive_ = false;
    snowdesktop::DesktopPassthroughIndicator desktopPassthroughIndicator_;
    snowdesktop::DesktopModifierPassthrough desktopModifierPassthrough_;
    bool updatingDisplayTopology_ = false;
    snowdesktop::display_topology_refresh::RefreshDebounce displayTopologyDebounce_;
    bool displayTopologyWindowSyncPending_ = false;
    std::wstring displayTopologySignature_;
    std::wstring settledMonitorLayout_;
    std::unordered_set<std::wstring> displayTopologyHiddenPageIds_;
    /** @} */

    /** @name 托盘图标 */
    /** @{ */
    TrayIconController trayIconController_;
    WidgetNotificationPresenter widgetNotificationPresenter_;
    /** @} */

    /** @name 鼠标/交互状态 */
    /** @{ */
    // No pointer hover exists until the visible desktop surface has sampled
    // the real cursor. Treating the zero-initialized point as input makes the
    // first frame spuriously hover whatever happens to occupy (0, 0).
    POINT lastMousePoint_{ LONG_MIN, LONG_MIN };
    SelectionController selectionController_;
    std::wstring pendingPlainSelectionScope_;
    bool ClearSelectionModel(const DesktopWidget* localWidget = nullptr);
    void ClearItemSelection();
    bool CompleteItemSelectionClick(WPARAM keys, POINT point);
    bool BeginDropResultSelection(std::optional<std::uint64_t> revision);
    // 组件统一调度令牌：token -> widgetId（manifest 刷新与命名定时器共用）
    std::unordered_map<UINT_PTR, std::wstring> widgetTimerIds_;
    bool mouseDown_ = false;
    bool rightButtonItemDrag_ = false;
    bool suppressRightButtonUp_ = false;
    // Native OLE hand-off releases capture synchronously while retaining the
    // drag session. Its WM_CAPTURECHANGED must not be treated as an abort.
    unsigned expectedCaptureReleaseDepth_ = 0;
    POINT mouseDownPoint_{};
    Item* mouseDownHit_ = nullptr;
    WidgetHit pendingWidgetButtonAction_ = WidgetHit::None;
    bool pendingWidgetButtonClosedPopup_ = false;
    bool desktopCollectionOpenPressHandled_ = false;
    bool marqueeActive_ = false;
    bool marqueeFullPresentPending_ = false;
    RECT marqueeRect_{};
    size_t marqueeWidgetIndex_ = static_cast<size_t>(-1);
    bool marqueeDockFolderPopup_ = false;
    POINT marqueeAnchorPoint_{};
    int marqueeInitialScrollOffset_ = 0;
    std::unordered_set<std::wstring> marqueeInitialKeys_;
    size_t pendingCtrlToggleDesktopIndex_ = static_cast<size_t>(-1);
    size_t pendingCtrlToggleWidgetIndex_ = static_cast<size_t>(-1);
    Item*  pendingCtrlToggleWidgetItem_ = nullptr;
    /** @} */

    /** @name 拖拽状态 */
    /** @{ */
    struct BarWidgetPointerPress
    {
        std::wstring id;
        HWND window = nullptr;
        POINT start{};
        UINT buttonMask = 0;
        bool dragging = false;
        POINT lastPoint{};
        std::wstring contentId;
        snowdesktop::lua_stack::MemberDrag memberDrag{};
        snowdesktop::lua_stack::MemberDrag desktopMemberDrag{};
        // Engaged during a split preview, even if its replacement cannot be loaded.
        std::optional<std::wstring> retainedStackMemberId{};
        DWORD pressTime = 0;
        bool doubleClick = false;

        const std::wstring& DraggedId() const { return memberDrag.Armed() ? contentId : id; }
        const snowdesktop::lua_stack::MemberDrag* Member() const { return memberDrag.Armed() ? &memberDrag : nullptr; }
        const std::wstring& DesktopDraggedId() const { return DesktopMember() ? contentId : id; }
        const snowdesktop::lua_stack::MemberDrag* DesktopMember() const
        {
            if (const auto* member = Member()) return member;
            return desktopMemberDrag.Armed() ? &desktopMemberDrag : nullptr;
        }
    };
    BarWidgetPointerPress barWidgetPointer_;
    struct BarWidgetClick
    {
        HWND window = nullptr;
        std::wstring id;
        std::wstring contentId;
        DWORD pressTime = 0;
    };
    BarWidgetClick lastBarWidgetClick_;
    std::optional<snowdesktop::BarWidgetDropTarget> barWidgetDrop_;
    snowdesktop::BarWidgetDropCapabilities barWidgetDropGuides_;
    std::optional<GridCell> barWidgetDesktopDropCell_;
    std::wstring barWidgetDesktopStackTarget_;
    bool barWidgetDesktopPreview_ = false;
    bool barWidgetRevealHidden_ = false;
    snowdesktop::UiScheduleToken barWidgetRevealTracker_ = 0;
    bool barWidgetRefreshScheduled_ = false;
    std::unordered_set<std::wstring> dockWidgetRefreshPending_;
    std::unordered_set<std::wstring> statusBarRefreshPending_;
    DragSession dragSession_;
    bool dragIconsOnly_ = false;
    DragDropController dragDropController_{dragSession_};
    DragRenderCache dragRenderCache_;
    mutable snowdesktop::desktop_drop_cache::
        BestCellEntry bestDropCellCache_;
    std::uint64_t presentedDragFeedbackRevision_ = 0;
    bool presentedGridOutsidePopup_ = false;
    int presentedDragNavHoverSide_ = 0;
    int presentedDragNavHintSide_ = 0;
    RECT presentedDragNavHintBounds_{};
    enum class PointerInteractionKind : std::uint8_t { None, Item, Widget, Marquee };
    bool presentingPointerInteractionFrame_ = false;
    PointerInteractionKind presentedPointerInteractionKind_ = PointerInteractionKind::None;
    RECT presentedPointerInteractionBounds_{};
    bool presentedPointerInteractionBoundsReliable_ = false;
    bool presentedPointerInteractionHidden_ = false;
    int dragGroupOriginX_ = 0;
    int dragGroupOriginY_ = 0;
    // ── 拖放预览缓存（避免每帧重建 BuildDropPreviewList） ──
    DropPreviewList cachedDropPreview_;
    POINT cachedDropPreviewPoint_{ -1, -1 };
    int cachedDropPreviewMods_ = -1;
    Container* cachedDropPreviewTarget_ = nullptr;
    Slot* cachedDropPreviewSlot_ = nullptr;
    HitRegion cachedDropPreviewRegion_ = HitRegion::None;
    bool cachedDropPreviewHasItems_ = false;
    size_t cachedDropPreviewSourceCount_ = static_cast<size_t>(-1);
    std::uint64_t cachedDropPreviewSceneRevision_ = 0;
    size_t cachedDropPreviewExternalCount_ = 0;
    /** @} */

    /** @name 部件拖拽/缩放状态 */
    /** @{ */
    size_t mouseDownWidgetIndex_ = static_cast<size_t>(-1);
    // Native group popups share the owner's index with the Lua desktop face.
    bool luaDesktopContentPressed_ = false;
    bool draggingWidget_ = false;
    bool resizingWidget_ = false;
    enum class WidgetAction { None, PendingMove, PendingResize, Move, Resize };
    WidgetAction widgetAction_ = WidgetAction::None;
    bool middleButtonWidgetMove_ = false;
    bool detailColumnResizeActive_ = false;
    bool detailColumnResizePopup_ = false;
    bool widgetScrollbarDragging_ = false;
    WidgetContainer* widgetScrollbarDragContainer_ = nullptr;
    int widgetScrollbarDragStartY_ = 0;
    int widgetScrollbarDragStartOffset_ = 0;
    bool popupScrollbarDragging_ = false;
    int popupScrollbarDragStartY_ = 0;
    int popupScrollbarDragStartOffset_ = 0;
    snowdesktop::list_detail_rules::Column detailColumnResizeColumn_ =
        snowdesktop::list_detail_rules::Column::None;
    int detailColumnResizeHeaderLeft_ = 0;
    int detailColumnResizeHeaderWidth_ = 1;
    GridCell widgetDragOriginalCell_{};
    GridSpan widgetDragOriginalSpan_{};
    GridDragAnchor widgetDragAnchor_{};
    GridCell widgetPreviewCell_{};
    GridSpan widgetPreviewSpan_{};
    snowdesktop::widget_composition_layer_rules::WidgetDragFeedbackState
        presentedWidgetDragFeedback_{};
    bool widgetPreviewOccupied_ = false;
    // Native cards own capture outside the software desktop's pointer session.
    std::wstring nativeStorageDragId_;
    bool widgetDockTarget_ = false;
    DockContainer* widgetDockTargetContainer_ = nullptr;
    size_t widgetDockInsertIndex_ = 0;
    size_t widgetCollectionGroupTargetIndex_ = static_cast<size_t>(-1);
    size_t widgetPairTargetIndex_ = static_cast<size_t>(-1);
    snowdesktop::widget_pair_drop::Action widgetPairAction_ =
        snowdesktop::widget_pair_drop::Action::None;
    size_t widgetCollectionGroupInsertIndex_ = static_cast<size_t>(-1);
    size_t dockHandoffDwellIndex_ = static_cast<size_t>(-1);
    DWORD dockHandoffDwellStartTick_ = 0;
    bool dockHandoffDwellReady_ = false;
    std::wstring compactCollectionHandoffWidgetId_;
    size_t compactCollectionHandoffIndex_ = static_cast<size_t>(-1);
    DWORD compactCollectionHandoffStartTick_ = 0;
    bool compactCollectionHandoffReady_ = false;
    /** @} */

    /** @name OLE 拖拽状态 */
    /** @{ */
    ComPtr<OleDragDropAdapter> oleDragDropAdapter_;
    bool dropTargetRegistered_ = false;
    bool externalOleDragLeavePending_ = false;
    std::uint64_t externalOleDragLeaveDeadline_ = 0;
    /** @} */

    OleDragDropAdapter* EnsureOleDragDropAdapter();
    void CancelPendingExternalOleDragLeave();
    void FinalizePendingExternalOleDragLeave();
    HRESULT HandleExternalOleDragLeave(bool pointerOnDesktopSurface);
    size_t HitTestLuaFileDropTarget(POINT point) const;
    struct WidgetTextDragSource
    {
        std::wstring widgetId;
        std::string controlId;
        std::string surface;
        snowdesktop::text_input::DragSelection selection;
        std::optional<std::uint32_t> popupGeneration;
    };
    struct LuaTextDropSurface
    {
        std::wstring widgetId;
        std::string surface;
        POINT local{};
    };
    std::optional<LuaTextDropSurface> FindLuaTextDropSurface(POINT point) const;
    ScrollingItemWidget* FindNativeSearchTextDropSurface(
        POINT point, std::optional<RECT>& popupFrame) const;
    const RECT* GetNativeSearchTextDropCaret(const ScrollingItemWidget& view,
        const RECT& searchRect) const;
    bool IsWidgetTextComposing() const;
    const snowdesktop::text_input::DragSelection* WidgetTextMoveSelection(
        std::wstring_view widgetId, std::string_view controlId, std::string_view surface) const;
    void InvalidateNativeSearchTextDrop(const std::wstring& widgetId, bool popup);
    bool ClearWidgetTextDropPreview();
    bool IsWidgetTextFileDropOccluded(POINT point) const;
    bool HandleWidgetTextDragHover(POINT point, DWORD keyState, DWORD& effect);
    std::optional<bool> DeliverWidgetTextDrop(POINT point, IDataObject* source,
        bool copyAllowed);
    bool TryStartWidgetContentDrag(POINT point, WPARAM keys);
    void RunWidgetTextDrag(WidgetTextDragSource dragSource);
    void RunWidgetImageDrag(IDataObject* data);
    bool DeliverLuaFileDrop(POINT point, const std::vector<std::wstring>& paths);
    bool externalLuaFileDropAvailable_ = false;
    bool externalOwnedContent_ = false;
    bool externalWidgetTextAvailable_ = false;
    std::optional<WidgetTextDragSource> widgetTextDragSource_;
    bool widgetImageDragActive_ = false;
    bool widgetTextDropMovesSelection_ = false;
    struct NativeSearchTextDropPreview
    {
        std::wstring widgetId;
        RECT searchRect{};
        RECT caret{};
        bool popup = false;
    };
    std::optional<NativeSearchTextDropPreview> nativeSearchTextDropPreview_;
    std::vector<std::wstring> externalFileDropPaths_;
    std::unordered_map<std::wstring, std::optional<std::wstring>> searchDropHandoffPaths_;
    std::unordered_map<std::wstring, std::optional<FILE_ID_INFO>> searchDropDirectoryIds_;
    DWORD ExternalFileDropPreferredEffect(POINT point) const;
    bool BeginSystemIconDrop(IDataObject* dataObject, POINT point, DWORD allowed);
    DWORD UpdateSystemIconDrop(POINT point, DWORD keys, DWORD allowed, bool commit);
    HRESULT HandleOleDragEnter(IDataObject* dataObject,
        DWORD keyState, POINTL point, DWORD* effect) override;
    HRESULT HandleOleDragOver(
        DWORD keyState, POINTL point, DWORD* effect) override;
    HRESULT HandleOleDragLeave() override;
    HRESULT HandleOleDrop(IDataObject* dataObject,
        DWORD keyState, POINTL point, DWORD* effect) override;
    HRESULT HandleOleDropWithMenu(IDataObject* dataObject,
        DWORD keyState, POINTL point, DWORD* effect,
        const RightDragMenuPresenter& presentMenu);
    struct ExternalSlotDestination
    {
        DropPreviewList preview;
        std::wstring widgetId;
        DesktopWidgetType widgetType{};
        std::wstring folderPath;
        std::wstring luaWidgetId;
        std::string luaSlotId;
        POINT dropScreenPoint{};
        size_t insertIndex = 0;
        bool dockFolderPopup = false;
        std::optional<PendingFolderPlacement::PreviewSort> folderPreviewSort;
        std::optional<std::uint64_t> selectionRevision;
        bool volumeDefault = false;
        std::optional<snowdesktop::widget_runtime::WidgetFileDropTarget> fileDropTarget;
    };
    winrt::fire_and_forget RunClipboardContentAction(ExternalSlotDestination destination,
        snowdesktop::clipboard_menu_actions::Action action);
    std::shared_ptr<int> clipboardOcrLifetime_ = std::make_shared<int>(0);
    std::optional<ExternalSlotDestination> CaptureWidgetPasteDestination(
        const DesktopWidget& widget, bool folderPopup = false) const;
    bool HandleClipboardMenuCommand(UINT command, const ExternalSlotDestination& destination);
    std::optional<ExternalSlotDestination> CaptureExternalSlotDestination(
        POINT point, DWORD keyState);
    DWORD DropExternalSlotContent(IDataObject* dataObject,
        ExternalSlotDestination destination, DWORD allowedEffects,
        bool asynchronousSource, const std::vector<std::wstring>& knownPaths);
    bool CommitExternalSlotPaths(const ExternalSlotDestination& destination,
        const std::vector<std::wstring>& paths, bool owned, bool copyOnly,
        FileOperationCompletion completion, bool synchronously,
        std::shared_ptr<snowdesktop::ShellFileOperationResult> result);
    bool CommitExternalApplicationShortcut(
        const snowdesktop::external_drop_content::ApplicationSource& source,
        DropPreviewList preview, FileOperationCompletion completion, bool synchronously);
    HRESULT HandleOleQueryContinueDrag(
        BOOL escapePressed, DWORD keyState) override;
    HRESULT HandleOleGiveFeedback(DWORD effect) override;

    /** @name 待处理放置缓存（源列表 -> 预览在外壳刷新后仍存活） */
    /** @{ */
    std::vector<PendingLandingCache> pendingLandingCaches_;
    snowdesktop::file_drop_presentation::Drag fileDropDrag_;
    bool RouteFileDropPointer(UINT message, POINT point);
    bool ResolveFileDropPointer(POINT point, bool press, bool commit);
    bool ResolveFileDropMember(POINT point, bool press, bool commit, DesktopWidget* popup, size_t index);
    std::uint64_t nextFileDropVisual_ = 0;
    std::uint64_t BeginFileDropVisual(PendingLandingCache cache, bool present,
        const DragSourceList* sources = nullptr, DropAction action = DropAction::Copy,
        const PendingLandingCache* read = nullptr);
    void FinishFileDropRead(std::uint64_t id, DropPreviewList& preview);
    void ContinueFileDropRead(const PendingLandingCache* read, PendingLandingCache& next);
    std::uint64_t BeginFileDropRead(const DropPreviewList& preview, bool present,
        const std::wstring& widgetId = {}, const std::wstring& folderPath = {}, bool popup = false,
        const std::vector<std::wstring>& knownPaths = {});
    void CaptureFileDropAppearance(PendingLandingCache& cache, const DragSourceList& sources);
    bool IsPendingMovedFile(const std::wstring& path, const std::wstring& key = {}) const;
    // The destination can publish before the source directory. Keep the
    // original hidden until each model displaying it has received its own read.
    struct FileRemovalVisibility
    {
        size_t requests = 0;
        bool awaitingDesktop = false;
        std::wstring awaitingFolder;
    };
    std::unordered_map<std::wstring, FileRemovalVisibility> fileRemovalVisibility_;
    std::vector<std::wstring> releasingFileSources_;
    void BeginFileRemovalVisibility(const std::vector<std::wstring>& paths);
    void FinishFileRemovalVisibility(const std::vector<std::wstring>& paths,
        const std::vector<std::wstring>& departed);
    void ApplyFileRemovalRefresh(const snowdesktop::shell_refresh::Snapshot& snapshot);
    void InvalidateFileRemovalViews();
    void HoldReleasingFileSources(DropAction action);
    struct FileDropViewLayout
    {
        const DesktopWidget* model = nullptr;
        std::uint64_t generation = 0;
        size_t memberCount = 0;
        std::wstring folderPath;
        int mode = 0;
        bool ascending = true;
        snowdesktop::file_drop_presentation::Layout layout;
    };
    mutable std::unordered_map<const WidgetContainer*, FileDropViewLayout> fileDropLayouts_;
    const snowdesktop::file_drop_presentation::Layout& FileDropMemberLayout(
        const DesktopWidget& widget, const WidgetContainer* view) const;
    RECT FileDropPopupCell(const RECT& popup, size_t position) const;
    void DrawPendingFile(ID2D1DeviceContext* context, const RECT& cell, FolderEntry* file,
        WidgetContainer* view = nullptr, bool listMode = false, bool light = false);
    PendingLandingCache TakeFileDropVisual(std::uint64_t id);
    void InvalidateFileDropVisual(const PendingLandingCache& cache, bool layoutChanged = false);
    void DrawFileDropPlaceholders(ID2D1DeviceContext* context, const DesktopWidget* widget = nullptr,
        WidgetContainer* view = nullptr, const RECT* popup = nullptr);
    std::vector<PendingNewItemCapture> pendingNewItemCaptures_;
    /** @} */

    /** @brief 将屏幕坐标转换为客户端坐标。 @param screen 屏幕坐标 @return 客户端坐标 */
    POINT ScreenPointToClient(POINTL screen) const;
    /** @brief 判断指定客户端坐标是否位于外部拖拽源窗口之上。 @param clientPoint 客户端坐标 @return 是则返回 true */
    bool IsExternalDropWindowAt(POINT clientPoint) const;
    /** @brief 判断指定窗口是否为已知的桌面表面窗口。 @param window 窗口句柄 @return 是则返回 true */
    bool IsKnownDesktopSurfaceWindow(HWND window) const;
    /** @brief 判断窗口是否属于不含浮动桥接层的基础桌面 hover 表面。 */
    bool IsBaseDesktopHoverSurfaceWindow(HWND window) const;
    /** @brief 判断窗口是否属于会产生桌面 hover 的 SnowDesktop 交互表面。 */
    bool IsDesktopInteractionSurfaceWindow(HWND window) const;
    /** @brief 读取光标并在其位于桌面交互表面时转换为主窗口客户区坐标。 */
    bool TryGetDesktopHoverPointFromCursor(POINT& point) const;
    /** @brief 跳过拖拽预览窗口，读取位于桌面交互表面的真实拖拽点。 */
    bool TryGetNativeDragHoverPointFromCursor(POINT& point) const;
    /** @brief 读取光标并仅在基础桌面表面上转换为主窗口客户区坐标。 */
    bool TryGetBaseDesktopHoverPointFromCursor(POINT& point) const;
    /** @brief 读取光标并仅在其位于可恢复原生拖拽的窗口上时返回客户区坐标。 */
    bool TryGetNativeDragResumePointFromCursor(POINT& point) const;
    /** @brief 判断两个窗口是否位于同一窗口树中。 @param parent 父窗口 @param window 子窗口 @return 是则返回 true */
    static bool IsSameWindowTree(HWND parent, HWND window);
    DWORD CommitInternalDragRelease(POINT clientPoint, DWORD keyState, DWORD allowedEffects);
    DesktopWidget* FindFolderDropSelectionTarget(const std::wstring& path);
    DWORD CommitItemHandoff(Item* targetItem, const ItemDrop& drop, DWORD keyState,
        bool refreshPopup, bool& selectResults);
    /**
     * @brief 根据键盘状态和允许的效果选择拖放效果。
     * @param keyState 键盘修饰键状态
     * @param allowed 允许的拖放效果
     * @return 选择的拖放效果
     */
    DWORD ChooseDropEffect(DWORD keyState, DWORD allowed) const;
    static std::optional<std::wstring> ResolveFileHandoffPath(const std::wstring& path);
    std::optional<std::wstring> SearchDropHandoffPath(const std::wstring& path);
    bool SearchDropReturnsToSource(const std::vector<std::wstring>& paths, const std::wstring& directory);

    /** @brief 回收站状态异步查询共享状态（防并发查询） */
    std::shared_ptr<RecycleBinPollState> recycleBinPollState_;
    /** @brief 回收站轮询当前生效间隔（按查询耗时自适应调整） */
    UINT recycleBinPollIntervalMs_ = kRecycleBinPollIntervalMs;
    /** @brief 回收站目录文件系统监听（事件驱动即时刷新，轮询仅作兜底） */
    HANDLE recycleBinWatcherThread_ = nullptr;
    HANDLE recycleBinWatcherStopEvent_ = nullptr;
    std::atomic<bool> recycleBinWatcherActive_{ false };

    // Paths from the last accepted clipboard read, independent of folder views.
    std::optional<DWORD> clipboardCutSequence_;
    std::unordered_set<std::wstring> clipboardCutPaths_;

    /** @name 重命名编辑控件 */
    /** @{ */
    HWND renameInputWindow_ = nullptr;
    HFONT renameFont_ = nullptr;
    bool renameCommitPending_ = false;
    RenameController renameController_;
    struct RenameClickHit
    {
        RenameClickTarget target;
        RECT label{};
        bool selected = false;
    };
    RenameClickController renameClickController_;
    POINT renameClickPoint_{};
    HWND renameClickForeground_ = nullptr;
    RenameClickHit HitTestRenameClick(POINT point) const;
    bool HasSingleRenameClickSelection() const;
    void BeginRenameClick(WPARAM modifiers, POINT point);
    void CompleteRenameClick(WPARAM modifiers, POINT point);
    void CancelRenameClick();
    void OnRenameClickTimer();
    snowdesktop::rename_edit_layout::EditorLayout renameEditLayout_;
    /** 右键菜单或内联编辑期间强制保持可见的组件 ID。 */
    std::wstring interactionPinnedWidgetId_;
    /** @brief 开始重命名选中的项。 */
    void BeginRenameSelected(
        std::optional<RECT> dockRenameAnchor = std::nullopt,
        std::optional<RendererRenameAnchor> rendererAnchor = std::nullopt);
    enum class RenameAnchorSide { Dock, Above, Below };
    bool BeginAdjacentRename(
        const std::wstring& text, RECT anchorClient,
        int selectionEnd, RenameAnchorSide side = RenameAnchorSide::Dock, const std::wstring& ownerId = {});
    /** @brief 提交或取消重命名操作。 @param cancel true 取消，false 提交 */
    void CommitRename(bool cancel);
    bool QueueRename(snowdesktop::ShellRenameRequest request);
    void ApplyPendingRenames();
    RenameNotificationTracker renameNotifications_;
    std::vector<std::shared_ptr<snowdesktop::ShellRenameResult>> pendingRenames_;
    /** @brief 重命名编辑框的子类化窗口过程。 @param hwnd 窗口句柄 @param message 消息 @param wParam WPARAM @param lParam LPARAM @param subclassId 子类化 ID @param refData 引用数据 @return 消息处理结果 */
    static LRESULT CALLBACK RenameEditSubclassProc(HWND hwnd, UINT message,
        WPARAM wParam, LPARAM lParam, UINT_PTR subclassId, DWORD_PTR refData);
    /** @brief 快速导航搜索框的子类化窗口过程。 @param hwnd 窗口句柄 @param message 消息 @param wParam WPARAM @param lParam LPARAM @param subclassId 子类化 ID @param refData 引用数据 @return 消息处理结果 */
    static LRESULT CALLBACK QuickNavigationSearchSubclassProc(HWND hwnd, UINT message,
        WPARAM wParam, LPARAM lParam, UINT_PTR subclassId, DWORD_PTR refData);
    HWND luaInlineEdit_ = nullptr;
    HFONT luaInlineEditFont_ = nullptr;
    std::wstring luaInlineEditWidgetId_;
    std::string luaInlineEditStorageKey_;
    std::wstring luaInlineEditOriginalText_;
    bool luaInlineEditMultiline_ = false;
    bool luaInlineEditLiveUpdate_ = false;
    COLORREF luaInlineEditTextColor_ = RGB(0, 0, 0);
    COLORREF luaInlineEditBackgroundColor_ = RGB(255, 255, 255);
    HBRUSH luaInlineEditBackgroundBrush_ = nullptr;
    /** @brief Lua 内联编辑框的子类化窗口过程。 @param hwnd 窗口句柄 @param message 消息 @param wParam WPARAM @param lParam LPARAM @param subclassId 子类化 ID @param refData 引用数据 @return 消息处理结果 */
    static LRESULT CALLBACK LuaInlineEditSubclassProc(HWND hwnd, UINT message,
        WPARAM wParam, LPARAM lParam, UINT_PTR subclassId, DWORD_PTR refData);
    /** @brief 将 Lua 内联编辑框的当前内容实时写回小部件存储。 */
    void PreviewLuaInlineTextEdit();
    /** @} */

    /** @name 拖拽提示窗口 */
    /** @{ */
    std::wstring dragHint_;
    HWND hintHwnd_ = nullptr;
    snowdesktop::NativeTooltip dragTooltip_;
    /** @brief 使拖拽提示的文字和绘制缓存失效。 */
    void InvalidateDragHintRaster();
    /** @brief 在客户端坐标位置显示拖拽提示。 @param clientPoint 客户端坐标 @param text 提示文本 */
    void ShowDragHintWindow(POINT clientPoint, const std::wstring& text,
        bool modifierActive = false);
    /** @brief 在屏幕坐标位置显示拖拽提示。 @param screenPoint 屏幕坐标 @param text 提示文本 */
    void ShowDragHintWindowScreen(POINT screenPoint, const std::wstring& text,
        bool modifierActive = false);
    /** @brief 隐藏拖拽提示窗口。 */
    void HideDragHintWindow();
    /** @brief 销毁拖拽提示窗口。 */
    void DestroyDragHintWindow();
    /** @brief 从拖拽数据对象中提取文件路径列表。 @param dataObject 数据对象 @return 路径列表 */
    static std::vector<std::wstring> GetDropPaths(IDataObject* dataObject);
    struct DropReferenceSnapshot
    {
        snowdesktop::drop_text_rules::ResourceCandidates candidates;
        snowdesktop::drop_text_rules::Classification reference;
    };
    static DropReferenceSnapshot ReadDropReferenceSnapshot(
        IDataObject* dataObject, bool literalText = false);
    static std::wstring ReadDroppedUnicodeText(IDataObject* dataObject);
    static std::vector<std::wstring> TryGetNonFileDropPaths(
        IDataObject* dataObject,
        const DropReferenceSnapshot& snapshot);
    static std::vector<std::wstring> TryExtractLocalFileUrlFromDataObject(
        const DropReferenceSnapshot& snapshot);
    static std::vector<std::wstring> TryExtractDataUrlFromDataObject(
        const DropReferenceSnapshot& snapshot);
    static std::vector<std::wstring> TryExtractUrlFromDataObject(
        const DropReferenceSnapshot& snapshot);
    static std::vector<std::wstring> TryExtractImageFromDataObject(
        IDataObject* dataObject, bool allowStreamInput = true);
    static std::vector<std::wstring> TryMaterializeVirtualFilesFromDataObject(
        IDataObject* dataObject,
        const std::vector<snowdesktop::virtual_file_drop::
            VirtualFileDescriptor>& descriptors,
        bool* allEntriesMaterialized);
    static std::vector<std::wstring> TryExtractTextFromDataObject(
        const DropReferenceSnapshot& snapshot);
    static std::vector<std::wstring> StageClipboardTextFile(std::wstring_view text,
        std::string_view html, snowdesktop::clipboard_text_file::Format format);
    static std::wstring ExtractDropUrl(
        const DropReferenceSnapshot& snapshot);
    static std::vector<std::wstring> ExtractDropUrls(
        const DropReferenceSnapshot& snapshot);
    static std::wstring CreateUrlShortcut(const std::wstring& url);
    static std::wstring HandleUrlContent(const std::wstring& url);
    /** @brief 从完整路径中提取文件名。 @param path 完整路径 @return 文件名 */
    static std::wstring FileNameFromPath(const std::wstring& path);
    /** @brief 判断项名与源文件名是否匹配（用于放置后定位）。 @param itemName 项名称 @param srcFileName 源文件名 @return 匹配返回 true */
    static bool MatchPendingName(const std::wstring& itemName, const std::wstring& srcFileName);
    /** @brief 应用待处理的放置操作（外壳刷新后执行）。 */
    bool ApplyPendingPlacement(bool desktopOnly, std::vector<std::wstring>& largeIconCopies);
    std::optional<NewItemRename> ApplyPendingNewItems(
        std::unordered_set<std::wstring>* desktopSlots = nullptr,
        const std::unordered_set<std::wstring>* desktopPaths = nullptr);
    bool HasPendingDesktopNewItems() const;
    std::unordered_set<std::wstring> PendingDesktopNewItemPaths() const;
    void BeginNewItemRename(const std::optional<NewItemRename>& request);
    bool ApplyPendingPlacement(PendingLandingCache& cache,
        std::unordered_set<std::wstring>& claimed, std::vector<std::wstring>& largeIconCopies);
    bool ApplyPendingFolderPlacements(PendingLandingCache& cache,
        DesktopWidget& targetWidget, const std::wstring& widgetId,
        const std::wstring& popupSourceId);
    bool ApplyPendingFolderPlacements(
        DesktopWidget& targetWidget,
        const std::wstring& widgetId,
        const std::wstring& popupSourceId = L"");
    void ApplyPendingFolderPreviewPlacements(const snowdesktop::shell_refresh::FolderSnapshot& snapshot);
    /** @} */

    /** @name 集合弹出面板 */
    /** @{ */
    size_t popupWidgetIndex_ = static_cast<size_t>(-1);
    snowdesktop::popup_animation_rules::State
        popupAnimation_;
    std::function<void()> collectionPopupKeyboardReturn_;
    DragRenderCache popupAnimationRenderCache_;
    snowdesktop::CollectionPopupIconMaterials collectionPopupIconMaterials_;
    RECT popupAnimationCacheRect_{};
    UiCompositionAnimationOverlay popupAnimationOverlay_;
    snowdesktop::UiScheduleToken
        popupAnimationCompletionToken_ = 0;
    bool popupAnimationCompositorDriven_ = false;
    bool popupAnimationContentPending_ = false;
    std::uint64_t popupAnimationContentRevision_ = 0;
    RECT popupRect_{};
    int popupScrollOffset_ = 0;
    // Per-open presentation only; never persisted over the object's preference.
    bool popupFanShowAll_ = false;
    snowdesktop::UiScheduleToken popupFanFoldToken_ = 0;
    float popupFanFoldProgress_ = 0.0f;
    bool popupFanActionFocused_ = false;
    snowdesktop::collection_popup_layout::FanScrollState popupFanScroll_;
    snowdesktop::UiScheduleToken popupFanScrollFrameToken_ = 0;
    bool popupHasAnchor_ = false;
    bool popupAnchoredToDock_ = false;
    // A shared popup keeps its own DockHost association; pointer selection
    // may move to another simultaneously promoted Dock while it remains open.
    PersistentDockHost* collectionPopupDockHost_ = nullptr;
    DockPosition popupDockPosition_ = DockPosition::Bottom;
    POINT popupAnchorPoint_{};
    std::wstring popupPageId_;
    std::wstring popupCategoryId_;
    struct PendingCollectionPopupOpenRequest
    {
        std::wstring widgetId;
        POINT anchorPoint{};
        std::wstring categoryId;
        std::wstring dockSourceId;
        HWND menuReturnForeground = nullptr;
    };
    std::optional<PendingCollectionPopupOpenRequest>
        pendingCollectionPopupOpen_;
    std::unique_ptr<Item> popupMouseDownItem_;
    bool dockFolderPopupOpen_ = false;
    std::optional<snowdesktop::folder_preview::Session> folderPreview_;
    snowdesktop::folder_preview::TargetReads folderPreviewTargetReads_;
    snowdesktop::folder_preview::DragDwell folderPreviewDragDwell_;
    std::unordered_map<std::wstring, snowdesktop::folder_preview::InlinePreview> inactiveInlineFolderPreviews_;
    std::shared_ptr<snowdesktop::popup_resize_transition::Transition> folderPreviewPopupResize_;
    snowdesktop::folder_preview::SortPreferences folderPreviewSort_;
    snowdesktop::folder_preview::ViewPreferences folderPreviewViews_;
    bool dockFolderPopupAvailable_ = false;
    bool dockFolderPopupLoading_ = false;
    size_t dockFolderPopupKnownItemCount_ = 0;
    std::wstring dockFolderPopupSourceId_;
    std::wstring dockFolderPopupMappingWidgetId_;
    DesktopWidget dockFolderPopupWidget_;
    std::unique_ptr<FolderMapping> dockFolderPopupContainer_;
    std::vector<std::unique_ptr<Item>>
        dockFolderPopupDragItems_;
    DesktopWidget dockFolderPopupDragSourceWidget_;
    std::unique_ptr<FolderMapping>
        dockFolderPopupDragSourceContainer_;
    std::vector<std::unique_ptr<Item>>
        dockFolderPopupDragSourceItems_;
    std::vector<bool>
        dockFolderPopupMarqueeInitialSelection_;
    /** @brief 悬停打开：拖拽中悬停在集合"全部"按钮上 */
    PopupDwellController popupDwellController_;
    std::wstring collectionPopupDwellWidgetId_;
    std::wstring collectionPopupDwellSourceIdentity_;
    PopupHoverController popupHoverController_;
    PopupMouseLeaveController popupMouseLeaveController_;
    bool popupMouseLeaveTimerArmed_ = false;
    bool popupHoverTimerArmed_ = false;
    bool collectionPopupDwellTimerArmed_ = false;
    bool collectionPopupDwellTimerObserved_ = false;
    std::wstring collectionPopupDwellTraceSignature_;
    DWORD collectionPopupDwellTraceTick_ = 0;
    size_t collectionGroupTabDwellWidgetIndex_ =
        static_cast<size_t>(-1);
    std::wstring collectionGroupTabDwellId_;
    std::wstring collectionGroupTabDwellWidgetId_;
    std::wstring collectionGroupTabDwellSourceIdentity_;
    DWORD collectionGroupTabDwellTick_ = 0;
    bool collectionGroupTabDwellTimerArmed_ = false;
    snowdesktop::OwnedTransientDragTarget popupDragTarget_;
    /** @} */

    /** @name Lua 组件附加面板 */
    /** @{ */
    LuaWidgetPanelRequest luaWidgetPanelRequest_{};
    snowdesktop::popup_animation_rules::State
        luaWidgetPanelAnimation_;
    DragRenderCache luaWidgetPanelAnimationRenderCache_;
    RECT luaWidgetPanelAnimationCacheRect_{};
    UiCompositionAnimationOverlay luaWidgetPanelAnimationOverlay_;
    snowdesktop::UiScheduleToken
        luaWidgetPanelAnimationCompletionToken_ = 0;
    bool luaWidgetPanelAnimationCompositorDriven_ = false;
    RECT luaWidgetPanelRect_{};
    POINT luaWidgetPanelAnchorPoint_{};
    RECT luaWidgetPanelResizeOrigin_{};
    std::shared_ptr<snowdesktop::popup_resize_transition::Transition> luaWidgetPanelResize_;
    bool luaWidgetPanelMouseDown_ = false;
    std::uint32_t luaPanelOutsidePressGeneration_ = 0;
    HWND luaWidgetPanelCaptureHwnd_ = nullptr;
    bool luaWidgetPanelFinalizing_ = false;
    std::optional<LuaWidgetPanelRequest>
        pendingLuaWidgetPanelOpen_;
    std::function<void()> pendingNativeBarPanelOpen_;
    /** @} */

    /** @name 快速导航 */
    /** @{ */

    // Dock-search sessions retain their source Host so a press on another
    // monitor can retarget the shared panel instead of merely dismissing it.
    PersistentDockHost* quickNavigationDockHost_ = nullptr;

    int QuickNavScale(int px) const;
    void BeginQuickNavigationDesktopItemRename(size_t itemIndex);
    void BeginQuickNavigationFolderEntryRename(
        size_t widgetIndex, size_t entryIndex);
    void BeginQuickNavigationItemRename(
        const std::wstring& name, const std::wstring& filePath, bool isDirectory);
    /** @} */

    /** @name 面向对象系统 */
    /** @{ */
    std::vector<std::unique_ptr<Container>> containers_;
    std::vector<std::unique_ptr<Item>> items_oo_;
    /** @brief 快速部件键值查找缓存（与容器同时重建） */
    std::unordered_set<std::wstring> collectedKeysCache_;
    /** @} */

    /** @brief D2D 位图缓存 */
    std::unordered_map<std::uintptr_t, ComPtr<ID2D1Bitmap1>> d2dIconCache_;
    std::unordered_map<ID2D1Bitmap*, bool> iconGlassBackdrop_;
    /** @brief 从开发资源目录加载的演示应用图标（按稳定视觉身份索引）。 */
    std::array<ComPtr<ID2D1Bitmap1>,
        snowdesktop::demo_mode_rules::kDemoIconAssetCount>
        demoIdentityIconBitmaps_{};
    struct DemoCollectionIdentityCacheEntry
    {
        std::uint64_t signature = 0;
        const snowdesktop::demo_collection_rules::Category* category = nullptr;
        std::size_t subjectSlotOffset = 0;
        std::unordered_map<std::wstring, std::size_t> identitySlots;
    };
    mutable std::unordered_map<std::wstring,
        DemoCollectionIdentityCacheEntry> demoCollectionIdentityCache_;
    mutable bool demoIdentityIconDirectoryResolved_ = false;
    mutable bool demoIdentityAssetsAvailable_ = false;
    mutable std::filesystem::path demoIdentityIconDirectory_;
    mutable std::array<std::filesystem::path,
        snowdesktop::demo_mode_rules::kDemoIconAssetCount>
        demoIdentityIconPaths_{};
    /** @brief 外部演示 PNG 在后台解码、美化，UI 线程只上传 GPU 位图。 */
    std::thread demoIconLoaderThread_;
    std::mutex demoIconLoaderMutex_;
    std::condition_variable demoIconLoaderCv_;
    std::deque<DemoIconLoadTask> demoIconLoaderQueue_;
    std::array<bool, snowdesktop::demo_mode_rules::kDemoIconAssetCount>
        demoIconLoaderPending_{};
    std::array<bool, snowdesktop::demo_mode_rules::kDemoIconAssetCount>
        demoIconLoaderFailed_{};
    std::atomic<bool> demoIconLoaderRunning_{ false };
    std::uint64_t demoIconLoadGeneration_ = 1;
    /** @brief 快捷方式箭头图标的 D2D 位图缓存（惰性初始化） */
    ComPtr<ID2D1Bitmap> shortcutArrowBitmap_;
    SIZE shortcutArrowBitmapSize_{};

    /** @name 异步图标加载 */
    /** @{ */
    snowdesktop::shell_icon_request::Work iconWork_;
    snowdesktop::dock_icon_work::Work dockIconWork_;
    mutable snowdesktop::BackgroundWork shellVisualWork_{4};
    // Fixed application identity must not queue behind Shell artwork/providers.
    snowdesktop::BackgroundWork dockIdentityWork_{2};
    snowdesktop::BackgroundWork shellModelWork_{4};
    snowdesktop::BackgroundWork appIndexWork_{1};
    snowdesktop::BackgroundWork folderReadWork_{4};
    snowdesktop::BackgroundWork networkFolderReadWork_{2};
    snowdesktop::BackgroundWork clipboardReadWork_{1};
    std::vector<snowdesktop::DesktopNamespaceRegistration> trayNamespaceRegistrations_;
    void RefreshTrayNamespaceRegistrations();
    std::unordered_map<std::wstring, std::uint64_t> folderReadVersions_;
    std::unordered_set<std::wstring> folderReadsPending_;
    snowdesktop::shell_refresh::FolderReadRetries folderReadRetries_;
    snowdesktop::shell_refresh::FolderReadDelivery folderReadDelivery_;
    snowdesktop::BackgroundWork& FolderReadWorkerForPath(const std::wstring& path, bool inspectShortcut = false);
    bool QueueFolderRead(const std::wstring& path);
    void RetryFolderReads();
    void QueueIconTask(IconLoadTask task);
    void DrainBackgroundShellWork();
    std::mutex iconLoaderMutex_;
    std::unordered_set<std::wstring> iconLoaderPendingKeys_;
    uint64_t iconLoadSerial_ = 0;
    uint64_t dockFolderPopupIconGeneration_ = 1;

    std::unordered_map<std::uint64_t, ComPtr<ID2D1Bitmap>> placeholderIconCache_;
    snowdesktop::SystemIconPlaceholderDemand systemIconDemand_;
    /** @} */

    /** @name 新建菜单 COM 上下文 */
    /** @{ */
    ComPtr<IContextMenu2> newMenuContextMenu_;
    ComPtr<IContextMenu2> activeContextMenu2_;
    ComPtr<IContextMenu3> activeContextMenu3_;
    std::shared_ptr<snowdesktop::shell_extensions::NativeMenuSession> nativeMenuSession_;
    snowdesktop::UiScheduleToken nativeMenuPollToken_ = 0;
    /** @} */
};
