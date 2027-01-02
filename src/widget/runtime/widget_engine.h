/**
 * @file widget_engine.h
 * @brief 桌面小部件引擎 —— 负责 Lua 小部件的生命周期管理、沙箱执行与渲染调度
 *
 * WidgetEngine 是 SnowDesktop 中小部件子系统的核心模块。它维护一组 Lua 小部件实例，
 * 每个实例运行在独立的沙箱环境中，通过受限的 Lua API 与宿主交互。引擎提供以下核心能力：
 *
 * - 小部件加载/卸载/重载（基于文件监视的按需加载）
 * - Lua 沙箱隔离（受限环境、权限检查、安全 API 注册）
 * - 跨小部件渲染调度（基于 Direct2D 的合成与绘制）
 * - 桌面项目快照、文件打开/揭示、右键菜单等宿主回调桥接
 * - 运行时日志、错误收集与诊断
 * - 内联文本编辑请求的管理
 * - 小部件主题色自定义
 *
 * 设计要点：
 * - 所有 Lua 执行均阻留在引擎线程，回调通过函数指针桥接到外部
 * - 沙箱采用独立 lua_State，预注册只读/受限 API，防止越权
 * - 渲染通过 D2DState 结构管理资源，支持逐小部件独立绘制
 */
#pragma once

namespace snowdesktop::widget_runtime { struct WidgetMultiplayer; class WidgetSharedWork; }
#include "steam/steam_room_status.h"
#include "ui/input/text_input_state.h"
#include "widget_host_requests.h"
#include "widget_agent_actions.h"
#include "widget/view/widget_native_marquee.h"

#include <span>
#include <windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include "theme/personalization.h"
#include "widget/view/widget_surface_theme.h"
#include "system/system_snapshot.h"
#include "platform/http_runtime.h"
#include "system/calendar/calendar_service.h"
#include "system/calendar/calendar_subscription_types.h"
#include "system/calendar/calendar_feishu_types.h"
#include "system/calendar/calendar_display.h"
#include "widget/packages/widget_package_catalog_snapshot.h"
#include "widget/packages/widget_package_paths.h"
#include "widget/packages/widget_package_source.h"
#include "widget/packages/widget_script_manifest.h"
#include "steam/steam_workshop_sync.h"
#include "lua_runtime.h"
#include "widget_instance.h"
#include "widget_layout_context.h"
#include "widget_logical_slot.h"
#include "widget_runtime_diagnostics.h"
#include "widget_host_state.h"
#include "widget_runtime_scheduler.h"
#include "widget_invalidation_batch.h"
#include "widget/data/widget_data_broker.h"
#include "widget/data/widget_clipboard_observer.h"
#include "widget/data/widget_data_snapshot.h"
#include "widget/tasks/widget_task_broker.h"
#include "widget/tasks/widget_task_result_store.h"
#include "widget/tasks/widget_native_task_dispatch.h"
#include "widget/tasks/widget_notification_runtime.h"
#include "widget/tasks/widget_notification_schedule_store.h"
#include "widget/tasks/widget_system_control_tasks.h"
#include "widget/tasks/widget_clipboard_task_dispatch.h"
#include "widget/tasks/widget_network_task_dispatch.h"
#include "widget/tasks/widget_filesystem_handle_store.h"
#include "widget/tasks/widget_filesystem_task_dispatch.h"
#include "widget/tasks/widget_app_task_executor.h"
#include "widget/permissions/widget_trusted_gesture.h"
#include "widget/preview/widget_preview_context.h"
#include "widget/packages/widget_resource_history.h"
#include "widget/data/widget_system_data_provider.h"
#include "widget/data/widget_audio_analysis_provider.h"
#include "widget/view/widget_interaction_region.h"
#include "widget/view/widget_view_tree.h"
#include "widget/view/widget_view_accessibility.h"
#include "widget/view/widget_accessibility_snapshot.h"
#include "widget/view/widget_text_input_rules.h"
#include "widget/view/widget_host_input_state.h"
#include "widget/view/widget_surface_context.h"
#include "widget/storage/widget_secret_store.h"

namespace snowdesktop { struct NativeTooltipTextLayout; }
namespace snowdesktop::widget_menu { struct Entry; struct BarEntry; struct BarCatalogue; }

namespace snowdesktop::widget_runtime
{
struct WidgetImageSpin;
struct WidgetSurfacePaint;
struct WidgetOutlineGeometry;
struct PackageImageSource;
class WidgetAudioOutputTaskExecutor;
class WidgetAudioPlayback;
class WidgetEngineSettingsBackend;
class WidgetFilesystemWatchService;
class WidgetMediaTaskExecutor;
class WidgetNativeTaskExecutor;
}

extern "C" {
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
}

#include <string>
#include <string_view>
#include <vector>
#include <functional>
#include <chrono>
#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>

using Microsoft::WRL::ComPtr;

struct D2DState;

/**
 * @struct LuaWidgetMenuItem
 * @brief 右键菜单项定义，由 Lua 脚本动态生成
 *
 * Lua 小部件可通过回调返回该结构数组，向宿主注册自定义的上下文菜单项。
 */
struct LuaWidgetMenuItem
{
    std::string label;         ///< 菜单项显示文本
    std::string icon;          ///< 可选图标字符
    std::string iconFont = "fa"; ///< "fa" 或 "fluent"
    std::string imageResourceName; ///< 包内 image resource 名称
    bool enabled = true;       ///< 是否可用（灰显）
    bool checked = false;      ///< 是否显示选中标记
    bool keepOpen = false;     ///< 选择后重新查询当前菜单
    bool separator = false;    ///< 是否为分隔线（为 true 时忽略其他字段）
    bool elementContext = false;
    std::string actionId;
    std::string bindingId;
    std::string targetKey;
    std::string surface = "desktop";
    snowdesktop::widget_runtime::InteractionValue contextValue;
    std::uint64_t runtimeToken = 0;
    std::uint64_t floatingGeneration = 0;
    HMONITOR barMonitor = nullptr;
    std::vector<LuaWidgetMenuItem> children; ///< 子菜单；仅叶子项投递动作
};

/**
 * @struct WidgetLogEntry
 * @brief 日志条目，记录小部件运行时的单条日志信息
 *
 * 用于诊断面板日志展示，包含日志键名、级别和消息内容。
 */
using WidgetLogEntry = snowdesktop::widget_runtime::LogEntry;

/**
 * @struct WidgetDiagnosticEntry
 * @brief 诊断条目，描述单个小部件的完整诊断快照
 *
 * 用于调试面板展示，汇总小部件的标识、路径、权限、错误状态及日志。
 * 由 GetWidgetDiagnostics() 收集返回。
 */
struct WidgetDiagnosticEntry
{
    std::wstring widgetId;              ///< 小部件实例 ID
    std::string name;                   ///< 小部件名称
    std::wstring scriptPath;            ///< 脚本文件路径
    std::string packageId;
    std::string packageVersion;
    bool valid = false;                 ///< 是否成功加载并处于有效状态
    bool hasManifest = false;           ///< 是否包含清单文件
    std::vector<std::string> permissions; ///< 已授予的权限列表
    std::string lastError;              ///< 最近一次错误信息
    std::vector<WidgetLogEntry> logs;   ///< 运行时日志列表
    std::size_t memoryBytes = 0;
    std::size_t memoryLimit = 0;
    double lastCallbackMs = 0.0;
    bool executionQuotaExceeded = false;
    bool memoryQuotaExceeded = false;
    bool circuitOpen = false;
    std::vector<snowdesktop::widget_runtime::ViewInspectionNode>
        desktopViewNodes;
    std::vector<snowdesktop::widget_runtime::ViewInspectionNode>
        auxiliaryViewNodes;
    std::string auxiliarySurface;
};





enum class LuaWidgetFilePickerKind
{
    OpenFile,
    SaveFile,
    Folder,
};

struct LuaWidgetFilePickerRequest
{
    LuaWidgetFilePickerKind kind = LuaWidgetFilePickerKind::OpenFile;
    snowdesktop::widget_runtime::WidgetFilesystemHandleAccess access =
        snowdesktop::widget_runtime::WidgetFilesystemHandleAccess::Read;
    std::vector<std::wstring> extensions;
    std::wstring suggestedName;
    bool multiple = false;
};

struct LuaWidgetFilePickerResult
{
    std::filesystem::path path;
    bool canceled = false;
    std::string error;

    explicit operator bool() const noexcept
    {
        return !path.empty() && !canceled && error.empty();
    }
    std::vector<std::filesystem::path> paths;
};

/** Initial host environment for an unpacked authoring preview. */
struct LuaWidgetAuthorPreviewConfiguration
{
    LuaWidgetTheme theme;
    LuaWidgetSurfaceContext surface;
    RECT bounds{};
    int columns = 1;
    int rows = 1;
    int cellWidth = 92;
    int cellHeight = 116;
    int gap = 8;
    int barHeight = 24;
    DWRITE_FONT_WEIGHT fontWeight = DWRITE_FONT_WEIGHT_SEMI_BOLD;
    LuaWidgetPreviewDataState dataState =
        LuaWidgetPreviewDataState::Ready;
};

struct LuaApplicationCatalogSnapshot
{
    std::string state = "unavailable";
    std::vector<snowdesktop::widget_runtime::WidgetAppCatalogEntry> entries;
};

/**
 * @struct WidgetErrorEntry
 * @brief 错误条目，记录引擎或小部件运行时产生的单条错误
 *
 * 用于 GetWidgetErrors() 返回，供外部诊断 UI 展示。
 */
struct WidgetErrorEntry
{
    std::string key;      ///< 错误键名，用于去重或归类
    std::string message;  ///< 错误描述信息
};

/** Host-only geometry and policy snapshot for one committed slotSurface. */
struct LogicalSlotHostSurface
{
    struct ItemRegion
    {
        std::string itemId;
        RECT bounds{};
    };

    std::wstring widgetId;
    std::string slotId;
    snowdesktop::widget_runtime::LogicalSlotKind kind =
        snowdesktop::widget_runtime::LogicalSlotKind::Binding;
    std::uint64_t revision = 0;
    std::size_t capacity = 1;
    std::size_t itemCount = 0;
    bool allowClear = true;
    std::vector<std::string> accepts;
    std::string replacePolicy;
    snowdesktop::widget_runtime::ViewStyle dropStyle;
    RECT bounds{};
    std::vector<ItemRegion> items;
};



struct LuaCollectionSource
{
    std::string reference;
    std::string title;
    bool active = false;
};

class WidgetEngine
{
public:
    /**
     * @brief 默认构造函数
     */
    WidgetEngine();

    /**
     * @brief 析构函数，释放所有小部件实例和 Lua 状态
     */
    ~WidgetEngine();

    // Set before Init. Preview engines never attach live application services.
    void SetSystemDataProvider(std::shared_ptr<
        snowdesktop::widget_runtime::WidgetSystemDataProvider> provider);

    /**
     * @brief 初始化引擎
     * @param d2dContext Direct2D 设备上下文指针
     * @param dwriteFactory DirectWrite 工厂接口指针
     * @return 初始化成功返回 true，否则返回 false
     */
    bool Init(ID2D1DeviceContext* d2dContext, IDWriteFactory* dwriteFactory);
    /** Initialize a render-only engine without live services or disk state. */
    bool InitPreview(ID2D1DeviceContext* d2dContext,
        IDWriteFactory* dwriteFactory);
    bool IsPreviewOnly() const { return previewOnly_; }
    void SetPreviewHistory(std::unique_ptr<snowdesktop::widget_runtime::WidgetResourceHistory> samples)
    {
        if (previewOnly_) previewHistory_ = std::move(samples);
    }
    // Host-internal device lifecycle; does not reload Lua or change the widget API.
    void ResetGraphicsResources(ID2D1DeviceContext* context);

    /**
     * @brief 关闭引擎，释放所有资源，卸载所有已加载的小部件
     */
    void Shutdown();
    // Stop queued device work without destroying objects used by modal callbacks.
    void BeginTaskShutdown();

    using DesktopSnapshotProvider = std::function<std::vector<LuaDesktopItemInfo>()>;
    using ApplicationSearchProvider = std::function<std::vector<LuaDesktopItemInfo>(const std::string&, int)>;
    using ApplicationCatalogProvider =
        std::function<LuaApplicationCatalogSnapshot()>;
    using ApplicationIndexStatusProvider = std::function<std::string()>;
    using EverythingSearchProvider = std::function<std::vector<LuaDesktopItemInfo>(const std::string&, int)>;
    using WidgetSelectedProvider = std::function<bool(const std::wstring&)>;
    using SelectedWidgetPackageProvider = std::function<std::wstring()>;
    using WidgetTitleCallback = std::function<void(const std::wstring&, const std::wstring&)>;
    using InvalidateCallback = snowdesktop::widget_runtime::WidgetInvalidationBatch::Callback;
    using NativeMarqueeSyncCallback = std::function<bool(
        const std::wstring&, const std::vector<LuaWidget::NativeMarqueeText>&,
        bool)>;
    using DesktopPathAction = std::function<bool(const std::wstring&)>;
    using StorageMemberOpen = std::function<bool(const std::wstring&, std::string_view)>;
    using CollectionIconPaint = std::function<bool(ID2D1DeviceContext*, const LuaCollectionIconSource&,
        RECT, RECT, float, LuaCollectionIconPass, ID2D1Bitmap*)>;
    using GameArtworkStart = std::function<bool(std::uint64_t, const LuaGameArtworkRequest&)>;
    using GameArtworkCancel = std::function<bool(std::uint64_t)>;
    using DesktopRefreshCallback = std::function<void()>;
    using InlineTextEditCallback = std::function<void(const LuaInlineTextEditRequest&)>;
    using WidgetPanelOpenCallback = std::function<void(const LuaWidgetPanelRequest&)>;
    using WidgetPanelCloseCallback = std::function<void(const std::wstring&)>;
    using HostInputFocusCallback = std::function<void()>;
    using NotifyCallback = std::function<bool(
        const snowdesktop::widget_runtime::WidgetNotificationHostRequest&)>;
    using FilePickerCallback = std::function<LuaWidgetFilePickerResult(
        const LuaWidgetFilePickerRequest&)>;
    using LogicalSlotPickerCallback =
        std::function<bool(const LogicalSlotPickerRequest&)>;
    using CollectionSourcesCallback = std::function<std::vector<LuaCollectionSource>(const std::wstring&)>;
    using SelectCollectionSourceCallback =
        std::function<bool(const std::wstring&, std::uint64_t, std::string_view)>;
    using WidgetTimerRequestCallback = std::function<UINT_PTR(const std::wstring& widgetId, UINT intervalMs)>;
    using WidgetTimerKillCallback = std::function<void(UINT_PTR timerId)>;
    using AudioAnalysisWakeCallback = std::function<void()>;
    using TaskWakeCallback = std::function<void()>;
    using SystemControlPromptCallback = std::function<snowdesktop::system_control::Result(
        snowdesktop::system_control::Request&, const std::wstring&, std::function<bool()>)>;
    void SetSystemControlPromptCallback(SystemControlPromptCallback callback) { systemControlPromptCallback_ = std::move(callback); }

    /** @brief 设置桌面快照提供者回调 */
    void SetDesktopSnapshotProvider(DesktopSnapshotProvider provider) { desktopSnapshotProvider_ = std::move(provider); }
    /** @brief 设置选中项提供者回调 */
    void SetSelectionProvider(DesktopSnapshotProvider provider) { selectionProvider_ = std::move(provider); }
    /** @brief 设置组件选中状态提供者回调 */
    void SetWidgetSelectedProvider(WidgetSelectedProvider provider) { widgetSelectedProvider_ = std::move(provider); }
    /** @brief 设置当前唯一选中组件的包 UUID 提供者 */
    void SetSelectedWidgetPackageProvider(
        SelectedWidgetPackageProvider provider)
    {
        selectedWidgetPackageProvider_ = std::move(provider);
    }
    void SetApplicationSearchProvider(ApplicationSearchProvider provider) { applicationSearchProvider_ = std::move(provider); }
    void SetApplicationCatalogProvider(ApplicationCatalogProvider provider)
    {
        applicationCatalogProvider_ = std::move(provider);
    }
    void SetApplicationIndexStatusProvider(
        ApplicationIndexStatusProvider provider)
    {
        applicationIndexStatusProvider_ = std::move(provider);
    }
    void SetApplicationLaunchCallback(DesktopPathAction callback)
    {
        applicationLaunchCallback_ = std::move(callback);
    }
    void SetEverythingSearchProvider(EverythingSearchProvider provider) { everythingSearchProvider_ = std::move(provider); }
    /** @brief 设置小部件标题变更回调 */
    void SetWidgetTitleCallback(WidgetTitleCallback callback) { setWidgetTitleCallback_ = std::move(callback); }
    void SetWidgetReloadedCallback(std::function<void(const std::wstring&)> callback)
    {
        widgetReloadedCallback_ = std::move(callback);
    }
    /** @brief 设置失效回调（请求宿主重绘） */
    void SetInvalidateCallback(InvalidateCallback callback) { invalidateCallback_ = std::move(callback); }
    /** @brief 设置桌面合成器滚动文字同步回调。 */
    void SetNativeMarqueeSyncCallback(NativeMarqueeSyncCallback callback)
    {
        nativeMarqueeSyncCallback_ = std::move(callback);
    }
    /** @brief 设置桌面文件打开回调 */
    void SetDesktopOpenCallback(DesktopPathAction callback) { desktopOpenCallback_ = std::move(callback); }
    void SetStorageMemberOpenCallback(StorageMemberOpen callback) { storageMemberOpenCallback_ = std::move(callback); }
    void SetCollectionIconPaint(CollectionIconPaint callback) { collectionIconPaint_ = std::move(callback); }
    void SetGameArtworkCallbacks(GameArtworkStart start, GameArtworkCancel cancel)
    {
        gameArtworkStart_ = std::move(start);
        gameArtworkCancel_ = std::move(cancel);
    }
    void CompleteGameArtworkTask(std::uint64_t id, HBITMAP bitmap, std::string source);
    using HostSettingsPageCallback = std::function<bool(std::string_view)>;
    void SetHostSettingsPageCallback(HostSettingsPageCallback callback)
    {
        hostSettingsPageCallback_ = std::move(callback);
    }
    using DesktopPageSwitch = std::function<bool(std::size_t, std::string_view)>;
    void SetDesktopPageSwitch(DesktopPageSwitch callback) { desktopPageSwitch_ = std::move(callback); }
    void SetDesktopPages(DesktopPagesSnapshot state);
    /** @brief 设置桌面文件揭示回调（在资源管理器中定位） */
    void SetDesktopRevealCallback(DesktopPathAction callback) { desktopRevealCallback_ = std::move(callback); }
    /** @brief 设置桌面刷新回调 */
    void SetDesktopRefreshCallback(DesktopRefreshCallback callback) { desktopRefreshCallback_ = std::move(callback); }
    /** @brief 设置内联文本编辑回调 */
    void SetInlineTextEditCallback(InlineTextEditCallback callback) { inlineTextEditCallback_ = std::move(callback); }
    /** @brief 设置宿主绘制输入框取得键盘焦点时的回调 */
    void SetHostInputFocusCallback(HostInputFocusCallback callback) { hostInputFocusCallback_ = std::move(callback); }
    /** @brief 设置打开组件设置面板回调 */
    void SetOpenWidgetSettingsCallback(WidgetTitleCallback callback) { openWidgetSettingsCallback_ = std::move(callback); }
    void SetWidgetSettingsRefreshCallback(
        std::function<void(const std::wstring&)> callback)
    {
        widgetSettingsRefreshCallback_ = std::move(callback);
    }
    void SetOpenWidgetPanelCallback(WidgetPanelOpenCallback callback) { openWidgetPanelCallback_ = std::move(callback); }
    void SetCloseWidgetPanelCallback(WidgetPanelCloseCallback callback) { closeWidgetPanelCallback_ = std::move(callback); }
    /** @brief 设置系统通知回调 */
    void SetNotifyCallback(NotifyCallback callback) { notifyCallback_ = std::move(callback); }
    /** @brief 将宿主通知操作按钮回传给创建该通知的组件实例。 */
    void OnNotificationAction(std::string_view notificationId,
        std::string_view actionId);
    /** @brief 设置由可信用户动作触发的系统文件选择器回调 */
    void SetFilePickerCallback(FilePickerCallback callback)
    {
        filePickerCallback_ = std::move(callback);
    }
    void SetLogicalSlotPickerCallback(LogicalSlotPickerCallback callback)
    {
        logicalSlotPickerCallback_ = std::move(callback);
    }
    void SetCollectionSourceCallbacks(CollectionSourcesCallback sources, SelectCollectionSourceCallback select)
    {
        collectionSourcesCallback_ = std::move(sources);
        selectCollectionSourceCallback_ = std::move(select);
    }
    /** @brief 设置组件刷新截止时间请求回调（宿主返回统一调度令牌） */
    void SetWidgetTimerRequestCallback(WidgetTimerRequestCallback callback) { widgetTimerRequestCallback_ = std::move(callback); }
    // Desktop hosts can pace animation/data frames independently of named
    // timers. Preview hosts may keep the ordinary timer fallback.
    void SetWidgetAnimationTimerRequestCallback(WidgetTimerRequestCallback callback)
    { widgetAnimationTimerRequestCallback_ = std::move(callback); }
    /** @brief 设置组件独立刷新定时器关闭回调 */
    void SetWidgetTimerKillCallback(WidgetTimerKillCallback callback) { widgetTimerKillCallback_ = std::move(callback); }
    /** @brief 设置音频分析线程发布新快照时的 UI 线程唤醒回调。 */
    void SetAudioAnalysisWakeCallback(AudioAnalysisWakeCallback callback);
    void SetTaskWakeCallback(TaskWakeCallback callback);
    void SetCalendarEventsChangedCallback(std::function<void()> callback)
    { calendarEventsChangedCallback_ = std::move(callback); }
    void ConfigureSteamMultiplayer(std::filesystem::path executable,
        std::function<int()> availability, std::function<void(bool)> openSettings,
        std::function<std::optional<std::size_t>(const std::vector<std::string>&)> chooseFriend,
        std::function<void()> changed);
    snowdesktop::steam_room::Status SteamRoomStatus() const;
    snowdesktop::steam_room::Status ControlSteamRoom(snowdesktop::steam_room::Command command);
    void OpenSteamWidgetInvitation(std::uint64_t lobby);
    /** @brief 主宿主窗口重建后，将组件刷新与命名定时器重新绑定到新 HWND。 */
    void RebindHostTimers();

    /**
     * @brief 确保小部件已加载到沙箱中
     * @param widgetId 小部件实例 ID
     * @param scriptPath Lua 脚本文件路径
     * @return 加载成功或已存在返回 true，否则返回 false
     */
    bool EnsureWidgetLoaded(const std::wstring& widgetId, const std::wstring& scriptPath);
    std::optional<snowdesktop::widget_runtime::AgentActions> ReadWidgetAgentActions(const std::wstring& widgetId);
    bool InvokeWidgetAgentAction(const std::wstring& widgetId, std::string_view action, const JsonValue& arguments);
    /** Load an isolated, side-effect-free instance for the component picker. */
    bool EnsureWidgetPreviewLoaded(const std::wstring& widgetId,
        const std::wstring& packageId,
        const std::unordered_map<std::string, std::string>&
            storageOverrides = {});
    /** Validate and load an unpacked development package without installing it. */
    bool EnsureWidgetDirectoryPreviewLoaded(const std::wstring& widgetId,
        const std::filesystem::path& packageRoot,
        const std::unordered_map<std::string, std::string>&
            storageOverrides = {},
        const LuaWidgetAuthorPreviewConfiguration*
            previewConfiguration = nullptr);

    /**
     * @brief 卸载指定小部件实例
     * @param widgetId 要卸载的小部件 ID
     */
    void UnloadWidget(const std::wstring& widgetId);
    void DeleteWidgetInstance(const std::wstring& widgetId);
    bool RequiresRemovalConfirmation(const std::wstring& widgetId,
        const std::wstring& packageId);
    void RevokeFilesystemHandlesForPackage(
        const std::string& packageId);

    /**
     * @brief 重新加载指定小部件实例
     * @param widgetId 要重新加载的小部件 ID
     * @return 重载成功返回 true，否则返回 false
     */
    bool ReloadWidget(const std::wstring& widgetId,
        bool* deterministicFailure = nullptr);
    bool RetryWidget(const std::wstring& widgetId,
        const std::wstring& packageId);
    bool IgnorePackageImageQuotaAndRetry(const std::wstring& widgetId,
        const std::wstring& packageId);
    snowdesktop::widget_runtime::WidgetHostState GetWidgetHostState(
        const std::wstring& widgetId,
        const std::wstring& packageId) const;
    /** Return a load/render failure without consulting the installed registry. */
    std::optional<snowdesktop::widget_runtime::WidgetHostState>
        GetWidgetRuntimeFailure(const std::wstring& widgetId) const;
    void NotifyLanguageChanged(const std::wstring& widgetId);

    /**
     * @brief 渲染所有已加载的小部件
     * @param context Direct2D 设备上下文
     */
    void RenderAll(ID2D1DeviceContext* context);

    /**
     * @brief 渲染指定小部件实例
     * @param widgetId 小部件实例 ID
     * @param scriptPath Lua 脚本路径
     * @param context Direct2D 设备上下文
     * @param bounds 小部件在桌面栅格中的边界矩形
     */
    bool CanReplayDesktopMarqueeFrame(const std::wstring& widgetId,
        const RECT& bounds, int columns, int rows, ID2D1Device* device) const;
    void RenderWidget(const std::wstring& widgetId, const std::wstring& scriptPath,
        ID2D1DeviceContext* context, RECT bounds, int columns = 1, int rows = 1);
    /** Render the optional decorative layer above the host material tint. */
    bool RenderWidgetBackgroundLayer(const std::wstring& widgetId,
        ID2D1DeviceContext* context, RECT bounds, int columns, int rows,
        float inheritedBlurRadius, float cornerRadius);
    /** Synchronize semantic visibility of one widget's desktop surface. */
    void SetWidgetDesktopVisible(
        const std::wstring& widgetId, bool visible,
        bool keepRuntimeActive = false);
    void SetWidgetDesktopOccluded(const std::wstring& widgetId, bool occluded);
    /** Hide or show the desktop surface of every loaded non-preview widget. */
    void SetAllWidgetDesktopVisible(bool visible);
    // Applies host-owned presentation settings without changing Lua callbacks,
    // accessibility context, named timers, or pending data refresh requests.
    void ApplyHostAnimationPreferences();
    bool RenderWidgetPanel(const std::wstring& widgetId,
        ID2D1DeviceContext* context, RECT bounds,
        std::string_view surface = "panel",
        const RECT* scrollbarBounds = nullptr, bool statusBarPanel = false,
        HMONITOR statusBarMonitor = nullptr, UINT statusBarDpi = 0,
        UINT panelLayoutDpi = 0);
    std::optional<WidgetBarPresentation> GetBarPresentation(
        const std::wstring& widgetId) const;
    void SetWidgetBarVisible(const std::wstring& widgetId, bool visible);
    void SetWidgetSamplingPaused(const std::wstring& widgetId, bool paused);
    void TrimHiddenRenderCaches();
    bool OpenStatusBarWidgetPanel(const std::wstring& widgetId, const LuaWidgetBarPopupAnchor& anchor,
        HMONITOR monitor, UINT dpi, bool keyboard);
    int MeasureWidgetStatusBar(const std::wstring& widgetId, HMONITOR monitor,
        UINT dpi, int thicknessPx, bool merged = false);
    bool RenderWidgetStatusBar(const std::wstring& widgetId, ID2D1DeviceContext* context,
        RECT bounds, HMONITOR monitor, UINT dpi, int contentTheme = -1, bool merged = false);
    int MeasureWidgetDock(const std::wstring& widgetId, HMONITOR monitor,
        UINT dpi, int thicknessPx, bool vertical);
    bool RenderWidgetDock(const std::wstring& widgetId, ID2D1DeviceContext* context,
        RECT bounds, HMONITOR monitor, UINT dpi, bool vertical, int contentTheme = -1);
    struct DockFocusTarget { std::string key; RECT bounds; };
    std::vector<DockFocusTarget> DockFocusTargets(const std::wstring& widgetId, HMONITOR monitor) const;
    void SetDockRegionFocus(const std::wstring& widgetId, HMONITOR monitor, std::string_view key);
    bool RuntimeInvalidateDockContent(const std::wstring& widgetId, RECT local);
    enum class BarActivation { Click, DoubleClick, Keyboard };
    bool InvokeWidgetBarAction(const std::wstring& widgetId, HMONITOR monitor,
        int localX, int localY, bool dock, const LuaWidgetBarPopupAnchor& popupAnchor,
        BarActivation activation, std::string_view keyboardKey = {});
    void TickRuntime();
    /** @brief 在 UI 线程消费一次已合并的音频分析更新。 */
    void OnAudioAnalysisWake();
    void OnTaskWake();
    void DrainPackageImageChanges();
    /**
     * @brief 处理宿主转发的组件调度截止时间到期
     * @param widgetId 触发刷新的小部件实例 ID
     * @param timerId 宿主触发的调度令牌
     *
     * 同时处理旧 manifest.refreshIntervalMs 周期刷新和 v2 schedule 命名计划。
     * 命名定时器只为最近一次到期时间申请单次宿主唤醒，避免全局轮询全部组件。
     */
    void OnWidgetTimer(const std::wstring& widgetId, UINT_PTR timerId);

    /**
     * @brief 查询指定小部件是否启用了自定义主题样式
     * @param widgetId 小部件实例 ID
     * @return 启用了自定义主题返回 true，否则返回 false
     */
    bool HasCustomStyle(const std::wstring& widgetId) const;
    /** Return whether the loaded widget declares a desktop background layer. */
    bool HasBackgroundLayer(const std::wstring& widgetId) const;

    /**
     * @brief 触发小部件的打开回调
     * @param widgetId 小部件实例 ID
     */
    void InvokeOpen(const std::wstring& widgetId,
        bool trustedGesture = false);

    /**
     * @brief 触发小部件被选中的回调
     * @param widgetId 小部件实例 ID
     */
    void InvokeSelected(const std::wstring& widgetId);

    /**
     * @brief 触发小部件的点击回调
     * @param widgetId 小部件实例 ID
     * @param x 点击位置的 x 坐标
     * @param y 点击位置的 y 坐标
     */
    void InvokeClick(const std::wstring& widgetId, int x, int y);

    /**
     * @brief 收起已展开的 view.select，可跳过即将处理本次点击的组件与表面
     */
    bool DismissExpandedSelects(const std::wstring& keepWidgetId = std::wstring(),
        std::string_view keepSurface = {}, std::string_view keepTargetKey = {},
        int x = 0, int y = 0, int button = 1,
        std::optional<std::chrono::steady_clock::time_point> openedBefore = std::nullopt,
        HMONITOR keepMonitor = nullptr);
    bool DismissExpandedSelectsAt(const std::wstring& widgetId,
        std::string_view surface, int x, int y, int button = 1, HMONITOR monitor = nullptr,
        std::optional<std::chrono::steady_clock::time_point> openedBefore = std::nullopt);

    /**
     * @brief 触发小部件的鼠标事件回调
     * @param widgetId 小部件实例 ID
     * @param callbackName 回调函数名称
     * @param x 鼠标 x 坐标
     * @param y 鼠标 y 坐标
     * @param button 鼠标按钮编号（0=左键, 1=右键, 2=中键）
     * @param delta 滚轮滚动量
     */
    void InvokeMouseEvent(const std::wstring& widgetId, const char* callbackName, int x, int y,
        int button = 0, int delta = 0, std::string_view explicitSurface = {});
    bool HasFileDropTarget(const std::wstring& widgetId, int x, int y) const;
    using FileDropTarget = snowdesktop::widget_runtime::WidgetFileDropTarget;
    std::optional<FileDropTarget> CaptureFileDropTarget(
        const std::wstring& widgetId, int x, int y) const;
    bool InvokeFileDrop(const std::wstring& widgetId, int x, int y,
        const std::vector<std::wstring>& paths);
    bool InvokeFileDrop(const FileDropTarget& target,
        const std::vector<std::wstring>& paths);
    bool HasInteractionPointerCapture(const std::wstring& widgetId,
        std::string_view surface = "desktop") const;
    std::shared_ptr<const snowdesktop::widget_runtime::WidgetRuntimeImagePixels>
        TakeInteractionImageDrag(const std::wstring& widgetId, std::string_view surface);
    void CancelInteractionPointerPress(std::string_view surface = {});

    /**
     * @brief 获取指定小部件的右键菜单项列表
     * @param widgetId 小部件实例 ID
     * @return 菜单项数组
     */
    std::vector<LuaWidgetMenuItem> GetContextMenu(
        const std::wstring& widgetId, int x = -1, int y = -1,
        std::string_view surface = "desktop",
        bool componentScopeOnly = false,
        const LuaWidgetMenuItem* refreshTarget = nullptr,
        HMONITOR barMonitor = nullptr, std::string* collectionItem = nullptr,
        std::optional<RECT>* collectionItemAnchor = nullptr);

    bool InvokeMenu(const std::wstring& widgetId,
        const LuaWidgetMenuItem& menuItem, const LuaWidgetBarPopupAnchor* popupAnchor = nullptr);

    /**
     * @brief 通知引擎桌面内容已变更
     * @param reason 变更原因描述字符串
     */
    void NotifyDesktopChanged(const std::string& reason);
    void NotifyCalendarChanged(const std::string& reason);

    /** Read the same per-instance declarations used by the Lua layout helpers. */
    void ReadWidgetChrome(const std::wstring& widgetId, bool& showTitle, bool& bottomBarHover) const;

    /** Resolve the selected host material recipe while retaining custom values. */
    bool ReadCustomAppearance(const std::wstring& widgetId,
        PersonalizationSettings& appearance) const;

    snowdesktop::widget_runtime::WidgetOutlineGeometry ResolveWidgetOutline(
        const std::wstring& widgetId, ID2D1Factory* factory, D2D1_RECT_F frame);
    bool WidgetOutlineContains(const std::wstring& widgetId,
        ID2D1Factory* factory, const RECT& frame, POINT point);

    /** Reads stored/script material values for custom appearance resolution. */
    bool ReadCustomColors(const std::wstring& widgetId,
        float& bgR, float& bgG, float& bgB, float& alpha,
        float& borderR, float& borderG, float& borderB, float& borderAlpha,
        float& borderWidth, bool& edgeHighlightEnabled,
        float& edgeHighlightWidth, float& edgeHighlightStrength,
        float& gradientEndA,
        bool& glassEnabled, bool& acrylicEnabled,
        snowdesktop::PanelGradient* panelGradient = nullptr,
        snowdesktop::EdgeLightSettings* edgeLight = nullptr,
        bool includeStoredValues = true) const;

    /**
     * @brief 获取所有小部件运行时的错误条目列表
     * @return 错误条目数组
     */
    std::vector<WidgetErrorEntry> GetWidgetErrors() const;

    /**
     * @brief 获取所有小部件的完整诊断信息列表
     * @return 诊断条目数组
     */
    std::vector<WidgetDiagnosticEntry> GetWidgetDiagnostics() const;
    // Internal UI-thread probe callback; does no work while capture is off.
    void RecordPerformanceResources() const noexcept;
    std::string GetSystemSnapshotError() const;

    /**
     * @brief 清除所有运行时错误记录
     */
    void ClearWidgetErrors();

    /** @brief 获取所有已加载的小部件列表（只读引用） */
    const std::vector<LuaWidget>& GetWidgets() const { return widgets_; }

    /**
     * @brief 枚举菜单可用组件，复用未变化清单的本地化元数据
     * @return 按组件 ID 排序的名称、搜索文本及来源
     */
    static std::vector<snowdesktop::widget_menu::Entry> ListAvailableMenuEntries();
    const std::vector<snowdesktop::widget_menu::BarEntry>& BarMenuEntries() const;
    bool MaintainBarMenuCatalogue();

    /**
     * @brief 获取小部件的显示名称
     * @param filename 小部件文件名
     * @return 显示名称字符串
     */
    static std::wstring GetWidgetDisplayName(const std::wstring& filename);
    /** @brief 判断标题是否为清单中任一语言的默认组件名。 */
    static bool IsWidgetDefaultName(const std::wstring& filename,
        const std::wstring& title);

    /**
     * @brief 获取小部件的清单元数据
     * @param filename 小部件文件名
     * @return 解析后的清单元数据
     */
    static LuaWidgetManifest GetWidgetManifest(const std::wstring& filename);

    /**
     * @brief 获取小部件在桌面栅格中的默认跨列/跨行数
     * @param filename 小部件文件名
     * @param columns 输出：默认列数
     * @param rows 输出：默认行数
     * @return 成功读取返回 true
     */
    static bool GetWidgetDefaultSpan(const std::wstring& filename, int& columns, int& rows);
    static bool InstallWidgetPackage(const std::wstring& manifestPath,
        std::wstring& error, bool allowSourceChange = false,
        bool allowPermissionExpansion = false,
        snowdesktop::widget::InstalledPackage* installed = nullptr);
    bool InstallAndVerifyWidgetPackage(const std::wstring& path,
        std::wstring& error, bool allowSourceChange = false,
        bool allowPermissionExpansion = false);
    static snowdesktop::widget::ProviderStatus GetStaticWidgetCatalogStatus(
        const std::filesystem::path& catalogPath);
    static void RegisterWidgetPackageSource(
        std::shared_ptr<snowdesktop::widget::IWidgetPackageSource> source);
    static bool ConfigureStaticWidgetCatalog(
        const std::filesystem::path& catalogPath, std::string& error);
    static std::vector<snowdesktop::widget::PackageSourceInfo>
        ListWidgetPackageSources();
    /** Internal host snapshot: retain providers through an asynchronous page close. */
    static std::vector<std::shared_ptr<snowdesktop::widget::IWidgetPackageSource>>
        SnapshotWidgetPackageSourceProviders();
    static std::vector<snowdesktop::widget::PackageDetails>
        QueryWidgetPackageSource(const std::string& providerId,
            const snowdesktop::widget::PackageQuery& query,
            std::string& error);
    static bool IsSteamWorkshopBridgeAvailable();
    static snowdesktop::widget::SteamWorkshopUnsubscribeResult UnsubscribeSteamWorkshopItem(
        const std::string& externalItemId, const std::string& expectedAccountId);
    static snowdesktop::widget::SteamWorkshopSubscriptionSnapshot
        QuerySteamWorkshopSubscriptions(const std::string& locale,
            std::uint64_t diagnosticQueryId = 0,
            const snowdesktop::widget::SteamWorkshopOfflineUninstalls& offlineUninstalls = {},
            bool manualSynchronization = false);
    static snowdesktop::widget::SteamWorkshopOfflineUninstalls GetSteamWorkshopOfflineUninstalls();
    static snowdesktop::widget::SteamWorkshopSubscriptionHistory
        GetSteamWorkshopSubscriptionHistory();
    static snowdesktop::widget::SteamLibrarySubscriptionHistory
        GetSteamWorkshopLibrarySubscriptionHistory();
    static snowdesktop::widget::InstalledPackageCatalog SnapshotWidgetPackageCatalog();
    static snowdesktop::widget::SteamWorkshopSyncPlan PrepareSteamWorkshopSubscriptionArtifacts(
        snowdesktop::widget::SteamWorkshopSubscriptionSnapshot& snapshot,
        const std::vector<snowdesktop::widget::InstalledPackage>& installed,
        const std::filesystem::path& stagingRoot,
        const snowdesktop::widget::SteamWorkshopOfflineUninstalls& offlineUninstalls = {});
    static snowdesktop::widget::SteamWorkshopPackageMetadata
        CachedSteamWorkshopPackageMetadata();
    static std::vector<snowdesktop::widget::SteamWorkshopInstallFailure>
        CachedSteamWorkshopInstallFailures();
    snowdesktop::widget::SteamWorkshopSyncResult
        ApplySteamWorkshopSubscriptions(
            const snowdesktop::widget::SteamWorkshopSubscriptionSnapshot& snapshot,
            const snowdesktop::widget::InstalledPackageCatalog& preparedCatalog,
            const snowdesktop::widget::SteamWorkshopSyncPlan& preparedPlan);
    bool InstallAndVerifyWidgetPackageFromSource(
        const std::string& providerId, const std::string& externalItemId,
        const std::string& version, std::wstring& error,
        bool allowSourceChange = false,
        bool allowPermissionExpansion = false,
        bool retryWorkshop = false);
    int ApplySafeWidgetPackageUpdates(const std::string& providerId,
        std::string& report);
    static std::vector<snowdesktop::widget::PackageDetails>
        QueryStaticWidgetCatalog(const std::filesystem::path& catalogPath,
            const snowdesktop::widget::PackageQuery& query,
            std::string& error);
    bool InstallAndVerifyStaticWidgetPackage(
        const std::filesystem::path& catalogPath,
        const std::string& externalItemId, const std::string& version,
        std::wstring& error, bool allowSourceChange = false,
        bool allowPermissionExpansion = false);
    static snowdesktop::widget::PackagePaths GetWidgetPackagePaths();
    // Owner-thread discovery for package UI; does not reload live Lua instances.
    static bool RefreshWidgetPackages(std::string& error);
    static void SetWidgetPackageCatalogChangeCallback(std::function<void(bool)> callback);
    static std::vector<snowdesktop::widget::InstalledPackage>
        ListWidgetPackages();
    static std::vector<snowdesktop::widget::InvalidPackage>
        ListInvalidWidgetPackages();
    static std::optional<snowdesktop::widget::InstalledPackage>
        GetWidgetPackage(const std::wstring& packageId);
    static bool SetWidgetPermissionDecision(
        const std::wstring& packageId,
        snowdesktop::widget::PermissionDecisionState state,
        const std::vector<std::string>& grantedPermissions,
        const std::vector<std::string>& grantedNetworkDomains,
        std::string& error, bool nativeAcknowledged = false,
        std::string_view reviewedNativeIdentity = {});
    bool ApplyWidgetPermissionDecision(
        const std::wstring& packageId,
        snowdesktop::widget::PermissionDecisionState state,
        const std::vector<std::string>& grantedPermissions,
        const std::vector<std::string>& grantedNetworkDomains,
        std::string& error, bool nativeAcknowledged = false,
        std::string_view reviewedNativeIdentity = {});
    static std::optional<snowdesktop::widget::PackageSourceRef>
        GetWidgetPackageSource(const std::wstring& packageId);
    static bool IsWidgetPackageAvailable(const std::wstring& packageId);
    static bool IsWidgetPackageInstalled(const std::wstring& packageId);
    static bool SetWidgetPackageEnabled(const std::string& packageId,
        bool enabled, std::string& error);
    static bool CreateWidgetDevelopmentProject(const std::string& packageId,
        std::filesystem::path& projectRoot, std::string& error);
    static bool SetWidgetDevelopmentOverride(const std::string& packageId,
        bool active, std::string& error);
    static bool RollbackWidgetPackage(const std::string& packageId,
        const std::string& version, std::string& error);
    bool UninstallWidgetPackage(const std::string& packageId,
        std::string& error, bool deferWorkshopRestore = false,
        std::string_view expectedWorkshopItem = {});

    /**
     * @brief 检查小部件是否拥有指定运行时权限
     * @param widgetId 小部件实例 ID
     * @param permission 权限名称
     * @return 拥有权限返回 true，否则返回 false
     */
    bool RuntimeHasPermission(const std::wstring& widgetId, const char* permission) const;
    void SetSettingsSurfaceProvider(std::function<std::string(const std::wstring&, std::string_view)> provider)
    {
        settingsSurfaceProvider_ = std::move(provider);
    }
    void SetMonitorRoleProvider(std::function<std::string(HMONITOR)> provider)
    {
        monitorRoleProvider_ = std::move(provider);
    }
    std::string MonitorRoleName(HMONITOR monitor) const
    {
        return monitor && monitorRoleProvider_ ? monitorRoleProvider_(monitor) : "first";
    }
    bool StoreWidgetPreferences(const std::wstring& widgetId,
        const std::vector<std::pair<std::string, std::string>>& values, bool onlyMissing);
    void SetBarChoiceProvider(std::function<std::string(const std::wstring&)> provider)
    {
        barChoiceProvider_ = std::move(provider);
    }
    std::string CurrentBarChoice(const std::wstring& id) const;
    std::span<const std::string> BarChoices(const std::wstring& id) const;
    std::wstring BarChoiceTitle(const std::wstring& id, const std::string& key) const;
    static void RememberBuiltinUse(const std::wstring& packageId);
    bool HasPositionSettings(const std::wstring& id, bool dock) const;
    std::wstring ModSettingsTarget(const std::wstring& placement) const;
    const LuaWidget* ActivePlacement(lua_State* state) const;
    static std::wstring SingleInstanceId(const std::string& packageId);
    void ActivateWidgetState(const std::wstring& widgetId);

    /**
     * @brief 记录运行时错误
     * @param widgetId 小部件实例 ID
     * @param message 错误消息
     */
    void RuntimeRecordError(const std::wstring& widgetId, const std::string& message);

    snowdesktop::widget_runtime::DataSubscriptionResult
        RuntimeSubscribeData(
            const std::wstring& widgetId, std::string topic,
            std::chrono::milliseconds maxAge,
            snowdesktop::widget_runtime::DataHiddenPolicy whenHidden,
            std::string rangeStart = {}, std::string rangeEnd = {},
            std::string scopeHandle = {},
            snowdesktop::widget_runtime::WidgetAudioAnalysisConfiguration
                audioAnalysis = {}, std::string eventId = {},
            std::optional<snowdesktop::widget_runtime::CalendarEventQueryOptions>
                calendarQuery = {});
    bool RuntimeUnsubscribeData(std::uint64_t subscriptionId);
    std::optional<LuaWidgetDataSnapshot> RuntimeGetDataSnapshot(
        std::uint64_t subscriptionId, bool includeGpuDetails = false) const;
    std::vector<snowdesktop::widget_runtime::WidgetResourcePoint> RuntimeGetDataHistory(
        std::uint64_t subscriptionId, std::string& error,
        const snowdesktop::widget_runtime::WidgetHistoryQuery& query, bool includeGpuDetails,
        snowdesktop::widget_runtime::WidgetHistoryWindow window) const;

    /**
     * @brief 添加一条运行时日志
     * @param widgetId 小部件实例 ID
     * @param level 日志级别
     * @param message 日志消息
     */
    void RuntimeAddLog(const std::wstring& widgetId, const std::string& level, const std::string& message);

    /**
     * @brief 获取当前桌面项目快照
     * @return 桌面项目信息列表
     */
    std::vector<LuaDesktopItemInfo> RuntimeDesktopItems() const;
    void SyncCollectionPresentation(const std::wstring& id, const std::wstring& ownerId,
        size_t count, std::uint64_t layoutRevision,
        const std::function<const std::wstring&(size_t)>& keyAt,
        const std::function<LuaDesktopItemInfo(size_t, const std::wstring&, LuaCollectionIconSource&)>& resolve);
    bool DrawNativeCollectionIcon(const std::wstring& id, std::uint64_t token, const std::string& reference,
        ID2D1DeviceContext* context, RECT bounds, RECT clip, float opacity,
        LuaCollectionIconPass pass, ID2D1Bitmap* fallback = nullptr) const;
    const snowdesktop::widget_runtime::LogicalSlotSnapshot* CollectionPresentation(
        const std::wstring& id, std::uint64_t token) const;
    bool OpenNativeCollection(const std::wstring& id, std::uint64_t token, std::string& error);
    std::vector<LuaCollectionSource> NativeCollectionSources(const std::wstring& id, std::uint64_t token) const;
    bool SelectNativeCollectionSource(const std::wstring& id, std::uint64_t token, std::string_view reference);

    /**
     * @brief 获取当前桌面选中项快照
     * @return 选中项信息列表
     */
    std::vector<LuaDesktopItemInfo> RuntimeDesktopSelection() const;
    std::vector<LuaDesktopItemInfo> RuntimeApplicationSearch(const std::string& query, int maxResults) const;
    std::vector<LuaDesktopItemInfo> RuntimeEverythingSearch(const std::string& query, int maxResults) const;
    void SetCalendarDisplayPreferences(snowdesktop::calendar::DisplayPreferences preferences);
    const snowdesktop::calendar::DisplayPreferences& CalendarDisplayPreferences() const { return calendarDisplay_; }
    const std::vector<snowdesktop::calendar::DayAnnotation>& RuntimeCalendarAnnotations(const std::string& from, const std::string& to);
    std::string RuntimeCalendarSelectedDate() const;
    bool RuntimeCalendarSetSelectedDate(
        const std::string& date);
    std::optional<snowdesktop::calendar::DateInfo>
        RuntimeCalendarDateInfo(
            const std::string& date) const;
    std::optional<std::string> RuntimeCalendarAddDays(
        const std::string& date, int offset) const;
    std::vector<snowdesktop::calendar::CalendarEvent>
        RuntimeCalendarEvents(
            const std::string& fromDate,
            const std::string& toDate, bool includeSubscriptions = false) const;
    std::optional<std::vector<snowdesktop::calendar::SubscriptionInfo>> RuntimeCalendarSubscriptions() const;
    std::optional<snowdesktop::calendar::FeishuSnapshot> RuntimeFeishuCalendar(std::uint64_t previous = 0) const;
    snowdesktop::calendar::FeishuResult RuntimeApplyFeishuCalendar(snowdesktop::calendar::FeishuCommand command);
    std::optional<snowdesktop::calendar::SubscriptionDetails> RuntimeCalendarSubscriptionDetails(const std::string& id) const;
    snowdesktop::calendar::SubscriptionResult RuntimeCalendarSubscription(
        snowdesktop::calendar::SubscriptionCommand command);
    std::vector<snowdesktop::calendar::CalendarEvent>
        RuntimeCalendarSingleEvents() const;
    std::optional<snowdesktop::calendar::CalendarEvent>
        RuntimeCalendarEventById(const std::string& id, bool includeSubscriptions = false) const;
    snowdesktop::calendar::MutationResult RuntimeLinkFeishuEvent(const std::string& id, int expectedRevision);
    std::optional<snowdesktop::calendar::MutationResult> RuntimeStartFeishuCalendarTask(
        std::uint64_t taskId, snowdesktop::calendar::FeishuAction action,
        const std::string& id, int revision, const snowdesktop::calendar::CalendarEvent& draft,
        const std::string& calendarId = {}, bool bindLocal = false, bool wholeSeries = false,
        std::optional<snowdesktop::calendar::CalendarSeriesRule> rule = {}, bool setReminder = false);
    std::optional<snowdesktop::calendar::CalendarSeries>
        RuntimeCalendarSeriesById(const std::string& id) const;
    std::vector<snowdesktop::calendar::CalendarSeries>
        RuntimeCalendarSeries() const;
    snowdesktop::calendar::MutationResult RuntimeCalendarSeriesCreate(
        snowdesktop::calendar::CalendarSeries series);
    snowdesktop::calendar::MutationResult RuntimeCalendarSeriesUpdate(
        const std::string& id, int expectedRevision,
        snowdesktop::calendar::CalendarSeries series);
    snowdesktop::calendar::MutationResult RuntimeCalendarSeriesRemove(
        const std::string& id, int expectedRevision);
    snowdesktop::calendar::MutationResult
        RuntimeCalendarCreate(
            snowdesktop::calendar::CalendarEvent event);
    snowdesktop::calendar::MutationResult
        RuntimeCalendarUpdate(
            const std::string& id,
            int expectedRevision,
            snowdesktop::calendar::CalendarEvent event);
    snowdesktop::calendar::MutationResult
        RuntimeCalendarRemove(const std::string& id, int expectedRevision = 0);

    /**
     * @brief 通过宿主打开指定路径
     * @param path 要打开的路径
     * @return 宿主接受打开请求时返回 true
     */
    bool RuntimeOpenDesktopPath(const std::wstring& path);

    /**
     * @brief 通过宿主在文件管理器中定位指定路径
     * @param path 要揭示的路径
     * @return 操作成功返回 true
     */
    bool RuntimeRevealDesktopPath(const std::wstring& path);
    std::optional<std::wstring> RuntimeResolveItemReference(
        const std::wstring& widgetId, std::uint64_t ownerToken,
        const std::string& reference) const;
    /** Resolve one opaque reference for host-owned declarative rendering. */
    std::optional<std::wstring> RuntimeResolveViewReference(
        const std::wstring& widgetId,
        const std::string& reference) const;
    std::optional<snowdesktop::widget_runtime::LogicalSlotSnapshot>
        RuntimeLogicalSlotSnapshot(const std::wstring& widgetId,
            std::uint64_t ownerToken, std::string_view slotId,
            snowdesktop::widget_runtime::LogicalSlotKind kind) const;
    std::optional<LogicalSlotHostSurface> RuntimeLogicalSlotSurface(
        const std::wstring& widgetId, std::string_view slotId) const;
    bool RuntimeBindHostLogicalSlot(const std::wstring& widgetId,
        std::string_view slotId,
        snowdesktop::widget_runtime::LogicalSlotItem candidate,
        std::size_t targetIndex,
        snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string& error,
        std::string_view source = "host.drop");
    bool RuntimeOpenHostLogicalSlotPicker(const std::wstring& widgetId,
        std::uint64_t ownerToken, std::string_view slotId,
        std::string& error, bool showCollection = false);
    bool ActivateHostCollectionItem(const std::wstring& widgetId,
        std::uint64_t ownerToken, const snowdesktop::widget_runtime::LogicalSlotItem& item);
    bool RuntimeRemoveHostLogicalSlotItem(const std::wstring& widgetId,
        std::string_view slotId, std::string_view itemId,
        snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string& error,
        std::string_view source = "host.menu");
    bool RuntimeMoveHostLogicalSlotItem(const std::wstring& widgetId,
        std::string_view slotId, std::string_view itemId,
        std::size_t targetIndex,
        snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string& error,
        std::string_view source = "host.menu");
    bool RuntimeTransferHostLogicalSlotItem(
        const std::wstring& widgetId, std::string_view sourceSlotId,
        std::string_view itemId, std::string_view targetSlotId,
        std::size_t targetIndex,
        snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string& error,
        std::string_view source = "host.pointer");
    bool RuntimeCanUndoHostLogicalSlot(const std::wstring& widgetId) const;
    bool RuntimeCanRedoHostLogicalSlot(const std::wstring& widgetId) const;
    bool RuntimeUndoHostLogicalSlot(const std::wstring& widgetId,
        snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string& error);
    bool RuntimeRedoHostLogicalSlot(const std::wstring& widgetId,
        snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string& error);
    bool RuntimeBindLogicalSlot(const std::wstring& widgetId,
        std::uint64_t ownerToken, std::string_view slotId,
        std::string_view reference,
        snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string& error);
    bool RuntimeClearLogicalSlot(const std::wstring& widgetId,
        std::uint64_t ownerToken, std::string_view slotId,
        snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string& error);
    bool RuntimeRemoveLogicalSlotItem(const std::wstring& widgetId,
        std::uint64_t ownerToken, std::string_view slotId,
        std::string_view itemId,
        snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string& error);
    bool RuntimeMoveLogicalSlotItem(const std::wstring& widgetId,
        std::uint64_t ownerToken, std::string_view slotId,
        std::string_view itemId, std::size_t targetIndex,
        snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string& error);
    bool RuntimeCanUndoLogicalSlot(const std::wstring& widgetId,
        std::uint64_t ownerToken) const;
    bool RuntimeCanRedoLogicalSlot(const std::wstring& widgetId,
        std::uint64_t ownerToken) const;
    bool RuntimeUndoLogicalSlot(const std::wstring& widgetId,
        std::uint64_t ownerToken,
        snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string& error);
    bool RuntimeRedoLogicalSlot(const std::wstring& widgetId,
        std::uint64_t ownerToken,
        snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string& error);
    std::optional<std::wstring> RuntimeResolvePackageAsset(
        const std::wstring& widgetId, const std::wstring& relativePath) const;
    std::optional<std::wstring> RuntimeResolvePackageResource(
        const std::wstring& widgetId, std::string_view name,
        std::string_view expectedType) const;
    std::optional<std::string> RuntimeResolvePackageImageContentKey(
        const std::wstring& widgetId, std::string_view name) const;
    const snowdesktop::widget_runtime::PackageImageSource*
        RuntimeFindPackageImageSource(const std::wstring& widgetId,
            std::string_view name) const noexcept;

    /**
     * @brief 请求宿主刷新桌面内容
     */
    void RuntimeRefreshDesktop();

    /**
     * @brief 设置小部件标题
     * @param widgetId 小部件实例 ID
     * @param title 新标题
     */
    void RuntimeSetWidgetTitle(const std::wstring& widgetId, const std::wstring& title);
    void RuntimeSharedSettingStored(const std::wstring& widgetId, const std::string& key);
    bool RuntimeSetSettingOptions(const std::wstring& widgetId, std::string_view key,
        std::vector<std::string> options, std::vector<std::string> labels,
        std::vector<std::string> defaults, std::string& error);

    /**
     * @brief 请求宿主重绘画布
     */
    void RuntimeInvalidateHost(const std::wstring& widgetId = {},
        std::optional<RECT> dirtyRect = std::nullopt,
        std::string_view surface = {});
    /** Notify a component that a host-owned setting has changed. */
    bool RuntimeNotifySettingsChanged(const std::wstring& widgetId,
        std::vector<std::string> keys, bool preview);
    bool RuntimeSubmitNativeMarquee(const std::wstring& widgetId,
        LuaWidget::NativeMarqueeText marquee, std::string& error);
    bool RuntimeSubmitInteractionRegion(const std::wstring& widgetId,
        snowdesktop::widget_runtime::InteractionRegion region,
        std::string& error);
    bool RuntimeInteractionHovered(const std::wstring& widgetId,
        std::string_view key) const;
    bool RuntimeInteractionPressed(const std::wstring& widgetId,
        std::string_view key) const;
    bool RuntimeInteractionFocused(const std::wstring& widgetId,
        std::string_view key) const;
    // Visual authoring only. Uses real hit regions, without dispatching clicks.
    bool ResolvePreviewSurface(const std::wstring& widgetId, std::string_view surface,
        std::string_view variant, RECT bounds, UINT dpi, bool merged, LuaWidgetPanelRequest& request,
        bool& transparent, std::string& error);
    bool SetPreviewPointer(const std::wstring& widgetId, std::string_view surface,
        int x, int y, bool pressed, std::string& target);
    void UpdateInteractionHover(const std::wstring& widgetId, int x, int y,
        std::string_view surface = "desktop");
    void ClearInteractionHover(std::string_view surface = {});
    bool GetBarInteractionTooltip(const std::wstring& widgetId, HMONITOR monitor, bool dock,
        LONG x, LONG y, std::string& key, std::wstring& title, std::wstring& text) const;
    void UpdateBarInteractionHover(HWND source, std::wstring_view widgetId = {},
        HMONITOR monitor = nullptr, int x = 0, int y = 0, bool dock = false);
    void SetDesktopTouchHover(const std::wstring& widgetId, int x, int y);
    bool ClearDesktopTouchHoverUnless(std::wstring_view widgetId = {});
    void EnableHostedInteractionTooltips() { hostedInteractionTooltips_ = true; }
    bool UsesHostedInteractionTooltips() const { return hostedInteractionTooltips_; }
    bool MeasureHoveredInteractionTooltip(const std::wstring& widgetId,
        std::string_view surface, RECT frame, snowdesktop::NativeTooltipTextLayout& measured,
        D2D1_RECT_F& bounds, std::wstring& name, std::optional<RECT> monitorWork) const;
    std::string InteractionCursorAt(const std::wstring& widgetId,
        int x, int y, std::string_view surface = "desktop") const;
    bool RuntimeCanWriteWidgetStorage(
        const std::wstring& widgetId) const;

    void ReloadStorage();
    // Host-only session switch. Retire all loaded instances before calling.
    void SetInitializationExperimentStoragePath(const std::wstring& path);

    /**
     * @brief 获取小部件的持久化存储值
     * @param widgetId 小部件实例 ID
     * @param key 存储键名
     * @return 存储的字符串值，键不存在返回空字符串
     */
    std::string RuntimeGetStorageValue(const std::wstring& widgetId, const std::string& key) const;
    /** Return a typed default for settings whose public storage type is not string. */
    bool RuntimeGetTypedSettingDefault(const std::wstring& widgetId,
        const std::string& key,
        snowdesktop::widget_runtime::InteractionValue& value) const;
    /** Return true when key is a host-managed password setting. */
    bool RuntimeGetSecretReference(const std::wstring& widgetId,
        const std::string& key, std::string& reference) const;
    /** Return true when key is a host-managed file or folder handle setting. */
    bool RuntimeGetFilesystemSettingHandle(const std::wstring& widgetId,
        const std::string& key, std::string& handle) const;
    bool RuntimeIsFilesystemSettingHandleValue(
        const std::wstring& widgetId, std::string_view handle) const;
    std::vector<std::string> RuntimeFilesystemSettingKeys(
        const std::wstring& widgetId) const;
    /** Return true when key is a host-managed entity reference setting. */
    bool RuntimeIsEntityReferenceSetting(const std::wstring& widgetId,
        const std::string& key) const;
    std::vector<std::string> RuntimeSecretStorageKeys(
        const std::wstring& widgetId) const;

    /**
     * @brief 设置小部件的持久化存储值
     * @param widgetId 小部件实例 ID
     * @param key 存储键名
     * @param value 要存储的值
     */
    void RuntimeSetStorageValue(const std::wstring& widgetId, const std::string& key, const std::string& value);

    /**
     * @brief 发起内联文本编辑请求
     * @param request 编辑请求参数
     */
    void RuntimeBeginInlineTextEdit(const LuaInlineTextEditRequest& request);

    /**
     * @brief 获取小部件的当前主题配置
     * @param widgetId 小部件实例 ID
     * @return 主题配置
     */
    LuaWidgetTheme RuntimeGetWidgetTheme(const std::wstring& widgetId) const;

    /**
     * @brief 设置小部件的自定义主题
     * @param widgetId 小部件实例 ID
     * @param theme 主题配置
     */
    void SetWidgetTheme(const std::wstring& widgetId, const LuaWidgetTheme& theme);
    void SetPanelTheme(const PersonalizationSettings& appearance, int cornerRadius, bool floating = false);

    /** Store host layout context for one widget without mutating an active
     * callback belonging to another widget. The context is also applied to a
     * pending package load so top-level code and setup() see the target span.
     */
    void SetWidgetLayoutMetrics(const std::wstring& widgetId,
        int columns, int rows, int cellWidth, int cellHeight,
        int gapY, int barHeight,
        DWRITE_FONT_WEIGHT fontWeight, float semanticCuScale,
        const snowdesktop::widget_runtime::SemanticUiMetricTokens&
            semanticUiMetrics);
    void SetWidgetSurfaceContext(const std::wstring& widgetId,
        const LuaWidgetSurfaceContext& context);
    void SetDesktopImageSpinOutput(snowdesktop::widget_runtime::WidgetImageSpin* output);
    void SetDesktopSurfacePaintOutput(snowdesktop::widget_runtime::WidgetSurfacePaint* output);
    LuaWidgetContextState RuntimeGetWidgetContextState(
        const std::wstring& widgetId) const;
    void RuntimeOpenWidgetSettings(const std::wstring& widgetId);
    int RuntimeFloatingLua(lua_State* state, std::string_view operation, int idIndex = 1);
    void SetFloatingWake(std::function<void()> wake) { floatingWake_ = std::move(wake); }
    bool BeginDesktopFloatingDrag(const std::wstring& widgetId, int x, int y);
    const LuaFloatingPanel* GetFloating(const std::wstring& id, std::string_view surface,
        std::uint64_t generation) const;
    void ReportFloating(const std::wstring& id, const std::string& surface,
        const snowdesktop::widget_runtime::FloatingWindow& actual,
        const char* action = nullptr, const char* reason = nullptr, std::string_view key = {},
        const snowdesktop::widget_runtime::FloatingDrop* drop = nullptr);
    bool FloatingHasInput(const std::wstring& id, std::string_view surface) const;
    void CancelFloatingPress(const std::wstring& id, std::string_view surface);
    bool RuntimeOpenWidgetSurface(lua_State* state, std::string_view surface,
        std::string_view variant, int payloadIndex, std::string& error);
    void RuntimeOpenWidgetPanel(LuaWidgetPanelRequest request);
    void RuntimeOpenWidgetDialog(LuaWidgetPanelRequest request);
    bool RuntimeOpenWidgetPopover(LuaWidgetPanelRequest request);
    void RuntimeCloseWidgetPanel(const std::wstring& widgetId);
    void PrepareWidgetPanelFocus(const std::wstring& widgetId, bool focusOnOpen = true);

    /**
     * @brief 发送系统通知
     * @param title 通知标题
     * @param message 通知内容
     */
    void RuntimeNotify(const std::wstring& widgetId,
        const std::wstring& title, const std::wstring& message);
    std::string RuntimePostNotification(const std::wstring& widgetId,
        const std::wstring& title, const std::wstring& message);
    std::string RuntimeAdmitNotification(const std::wstring& widgetId);
    CpuSnapshot RuntimeGetCpuSnapshot(const std::wstring& widgetId);
    MemorySnapshot RuntimeGetMemorySnapshot(const std::wstring& widgetId);
    BatterySnapshot RuntimeGetBatterySnapshot(const std::wstring& widgetId);
    NetworkSnapshot RuntimeGetNetworkSnapshot(const std::wstring& widgetId);
    GpuSnapshot RuntimeGetGpuSnapshot(const std::wstring& widgetId);
    MediaSnapshot RuntimeGetMediaSnapshot(const std::wstring& widgetId);
    bool RuntimeMediaPlayPause();
    bool RuntimeMediaNext();
    bool RuntimeMediaPrevious();
    snowdesktop::widget_runtime::TaskStartResult RuntimeStartTask(
        const std::wstring& widgetId, std::uint64_t ownerToken,
        std::string name,
        std::unordered_map<std::string, std::string> arguments = {});
    bool RuntimeCancelTask(
        const std::wstring& widgetId, std::uint64_t ownerToken,
        std::uint64_t taskId);
    bool RuntimeSetTimer(const std::wstring& widgetId,
        std::uint64_t ownerToken,
        const std::string& name, int intervalMs, bool repeat,
        snowdesktop::widget_runtime::ScheduleHiddenPolicy hiddenPolicy =
            snowdesktop::widget_runtime::ScheduleHiddenPolicy::Continue);
    bool RuntimeSetTimerAt(const std::wstring& widgetId,
        std::uint64_t ownerToken,
        const std::string& name, std::int64_t epochMilliseconds,
        snowdesktop::widget_runtime::ScheduleHiddenPolicy hiddenPolicy =
            snowdesktop::widget_runtime::ScheduleHiddenPolicy::Continue);
    bool RuntimeSetTimeline(const std::wstring& widgetId,
        std::uint64_t ownerToken,
        const std::string& name,
        std::vector<snowdesktop::widget_runtime::
            NamedTimerSchedule::TimelineEntry> entries,
        snowdesktop::widget_runtime::ScheduleHiddenPolicy hiddenPolicy,
        bool reloadAtEnd);
    bool RuntimeCancelTimer(const std::wstring& widgetId,
        std::uint64_t ownerToken, const std::string& name);
    std::string RuntimeRequestAnimationFrame(
        const std::wstring& widgetId, const std::string& name, int delayMs = 0);
    bool RuntimeCancelAnimationFrame(
        const std::wstring& widgetId, const std::string& name);
    int RuntimeHttpRequest(const std::wstring& widgetId, HttpRequestOptions options);
    bool RuntimeHttpCancel(const std::wstring& widgetId, int requestId);
    void RuntimeRegisterHostControl(const std::wstring& widgetId, LuaWidget::HostControl control);
    bool RuntimeRegisterV2HostControl(const std::wstring& widgetId,
        LuaWidget::HostControl control, std::string& error);
    bool RuntimeFocusHostInput(const std::wstring& widgetId,
        const std::string& id, const char* source = "pointer");
    bool RuntimeFocusViewTarget(const std::wstring& widgetId,
        const std::string& id, const char* source = "programmatic");
    void ResolveDeferredHostInputFocus(
        const std::wstring& widgetId, std::string_view surface);
    bool RuntimeFocusHostInputFromTrustedGesture(
        const std::wstring& widgetId, const std::string& id,
        std::string& error);
    bool RuntimeBlurHostInputFromTrustedGesture(
        const std::wstring& widgetId, const std::string& id,
        std::string& error);
    bool RuntimeGetFocusedHostInput(const std::wstring& widgetId, const std::string& id,
        std::wstring& text, size_t& cursor, size_t& selectionAnchor,
        std::wstring& compositionText, size_t& compositionCursor) const;
    bool RuntimeConsumeHostInputCaretVisibilityRequest(
        const std::wstring& widgetId, const std::string& id);
    bool RuntimeIsWidgetSelected(const std::wstring& widgetId) const;
    std::vector<LuaWidgetAccessibilitySnapshot>
        RuntimeAccessibilitySnapshots() const;
    bool RuntimeSetAccessibilityFocus(const std::wstring& widgetId,
        const std::string& nodeKey);
    bool RuntimePerformAccessibilityAction(
        const LuaWidgetAccessibilityActionRequest& request);
    std::wstring RuntimeSelectedWidgetPackageId() const;
    bool HandleHostInputKey(WPARAM key);
    bool DispatchHostViewKeyEvent(WPARAM key, bool pressed, bool repeated,
        bool ctrl, bool shift, bool alt);
    void ClearHostViewKeyState() noexcept;
    bool HasHostViewKeyboardFocus() const;
    bool HandleHostViewKey(const std::wstring& widgetId, WPARAM key,
        bool ctrl, bool shift, bool alt,
        std::string_view surface = "desktop", bool repeated = false);
    bool HandleHostInputChar(wchar_t ch);
    bool SetHostInputComposition(
        const std::wstring& text, size_t cursor);
    bool CommitHostInputComposition(const std::wstring& text);
    void ClearHostInputComposition();
    void BeginHostInputComposition();
    bool IsHostInputComposing() const { return focusedHostInput_.active && focusedHostInput_.composing; }
    bool HasFocusedHostInput() const;
    bool GetFocusedHostInputCaretRect(RECT& rect) const;
    bool IsHostInputAt(const std::wstring& widgetId, int x, int y,
        std::string_view surface = "desktop") const;
    // nullopt: outside an input; empty key: input that cannot accept text.
    std::optional<std::string> FindHostInputTextDropTarget(
        const std::wstring& widgetId, POINT point, std::string_view surface) const;
    std::optional<bool> UpdateHostInputTextDropPreview(
        const std::wstring& widgetId, POINT point, std::string_view surface,
        bool copyAllowed, const snowdesktop::text_input::DragSelection* move);
    bool ClearHostInputTextDropPreview();
    bool DropHostInputText(const std::wstring& widgetId, std::string_view target,
        POINT point, std::string_view surface, std::wstring_view text,
        const snowdesktop::text_input::DragSelection* move);
    std::optional<snowdesktop::text_input::DragSelection> TakeHostInputTextDrag(
        std::wstring& widgetId, std::string& controlId, std::string& surface);
    bool PrepareHostInputContextMenu(const std::wstring& widgetId,
        int x, int y, std::string_view surface,
        bool clipboardHasText,
        snowdesktop::widget_runtime::HostInputContextMenuState& state);
    bool ExecuteHostInputEditCommand(
        snowdesktop::widget_runtime::HostInputEditCommand command,
        const char* source = "contextMenu");
    bool IsFocusedHostInputAt(const std::wstring& widgetId, int x, int y,
        std::string_view surface = "desktop") const;
    bool HandleHostInputPointerMove(const std::wstring& widgetId, int x, int y,
        std::string_view surface = "desktop");
    bool HandleHostInputPointerUp(const std::wstring& widgetId, int x, int y,
        std::string_view surface = "desktop");
    void BlurHostInput(bool cancel = false, bool preserveViewFocus = false);
    int RuntimeGetScrollOffset(const std::wstring& widgetId,
        const std::string& id, std::string_view surface = {}) const;
    bool RuntimeHasScrollOffset(const std::wstring& widgetId,
        const std::string& id, std::string_view surface = {}) const;
    bool RuntimeComputeVariableVirtualRange(const std::wstring& widgetId,
        const std::string& id, std::size_t itemCount,
        float estimatedItemSize, float mainGap, float viewportExtent,
        bool horizontal,
        std::uint64_t layoutRevision, std::size_t overscan,
        std::size_t initialScrollIndex,
        snowdesktop::widget_runtime::ViewVirtualRange& range,
        std::string& error, std::string_view surface = {}) const;
    void RuntimeSetScrollOffset(const std::wstring& widgetId,
        const std::string& id, int offset, std::string_view surface = {});
    bool RuntimeScrollView(const std::wstring& widgetId,
        const std::string& id, int value, bool relative,
        int& offset, int& maximum, bool& changed, std::string& error,
        std::string_view surface = {});
    bool RuntimeScrollViewToIndex(const std::wstring& widgetId,
        const std::string& id, std::size_t itemIndex,
        std::string_view alignment, int& offset, int& maximum,
        bool& changed, std::string& error,
        std::string_view surface = {});
    bool OwnsSurfaceWheel(const std::wstring& widgetId, int x, int y, int delta,
        std::string_view surface = "desktop", std::optional<bool> horizontal = std::nullopt) const;
    bool OwnsSurfaceDrag(const std::wstring& widgetId, int x, int y, std::string_view surface) const;
    bool IsSurfaceSliderAt(const std::wstring& widgetId, int x, int y, std::string_view surface) const;
    bool HandleHostUiPointer(const std::wstring& widgetId, int x, int y,
        int delta, bool wheel, std::string_view surface = "desktop",
        std::optional<bool> horizontal = std::nullopt, bool thumbOnly = false);
    std::vector<LuaWidget::HostControl> GetScrollControls(
        const std::wstring& widgetId,
        std::string_view surface = "desktop") const;
    bool IsHostScrollbarDragging(
        const std::wstring& widgetId,
        std::string_view surface = "desktop") const;
    void CloseWidgetPanelSurface(const std::wstring& widgetId,
        std::string_view surface = {});

private:
    int MeasureWidgetBar(const std::wstring& widgetId, HMONITOR monitor, UINT dpi,
        int thicknessPx, bool vertical, bool dock, bool merged);
    bool RenderWidgetBar(const std::wstring& widgetId, ID2D1DeviceContext* context,
        RECT bounds, HMONITOR monitor, UINT dpi, bool vertical, int contentTheme, bool dock, bool merged);
    void ReconcileHostViewKeyboardFocus(LuaWidget& widget, std::string_view surface);
    void RevealHostViewKeyboardFocus(LuaWidget& widget, std::string_view surface);
    friend class snowdesktop::widget_runtime::WidgetEngineSettingsBackend;

    std::unordered_map<std::string, std::string>&
        WidgetSettingsPersistentStorageForBackend() noexcept;
    const std::unordered_map<std::string, std::string>&
        WidgetSettingsPersistentStorageForBackend() const noexcept;
    bool PersistWidgetSettingsStorageForBackend();
    const std::unordered_map<std::string, std::string>&
        WidgetSettingsReadStorageForBackend() const;
    bool StageWidgetSettingsPreviewForBackend(const void* owner,
        const std::string& prefix,
        const std::unordered_map<std::string, std::string>& previous,
        const std::unordered_map<std::string, std::string>& candidate);
    bool CommitWidgetSettingsPreviewForBackend(const void* owner);
    void RemoveWidgetSettingsPreviewForBackend(const void* owner) noexcept;

    void BeginHostLogicalSlotPointer(
        LuaWidget& widget, int x, int y);
    bool UpdateHostLogicalSlotPointer(
        LuaWidget& widget, int x, int y);
    bool EndHostLogicalSlotPointer(
        const std::wstring& widgetId);
    void DrawHostViewInteractionOverlays(
        const LuaWidget& widget,
        const snowdesktop::widget_runtime::WidgetInteractionRegions& regions,
        std::string_view focusedKey, bool drawLogicalSlotDrag);
    bool VerifyInstalledWidgetPackage(const std::string& packageId,
        const std::optional<std::string>& previousVersion,
        std::wstring& error, std::uint64_t diagnosticQueryId = 0,
        const snowdesktop::widget::InstalledPackage* workshopCandidate = nullptr,
        bool* deterministicFailure = nullptr);
    bool HasFocusedHostInputFor(const std::wstring& widgetId) const noexcept;
    void ResetFocusedHostInput();
    void ResetHostInputForWidget(const std::wstring& widgetId);
    void CancelHostInputPointerState(std::string_view surface);
    void CloseHostInputPanel(const std::wstring& widgetId);
    size_t HitTestHostInputPosition(const LuaWidget::HostControl& control,
        const std::wstring& widgetId, int x, int y) const;
    struct HostInputDropCaret
    {
        float left, top, right, bottom;
        RECT clip{};
        bool operator==(const HostInputDropCaret& other) const noexcept
        {
            return left == other.left && top == other.top &&
                right == other.right && bottom == other.bottom &&
                EqualRect(&clip, &other.clip) != FALSE;
        }
    };
    const LuaWidget::HostControl* HitTestHostInputTextDrop(
        const LuaWidget& widget, POINT point, std::string_view surface) const;
    std::optional<size_t> ResolveHostInputTextDropPosition(
        const LuaWidget& widget, const LuaWidget::HostControl& control,
        POINT point, const std::wstring& text, HostInputDropCaret* caret,
        std::optional<size_t>* hitCharacter = nullptr) const;
    bool HostInputAcceptsTextDrop(const LuaWidget::HostControl& control) const;
    std::wstring HostInputTextForDrop(const LuaWidget& widget,
        const LuaWidget::HostControl& control) const;
    void FinishHostInputEdit(const snowdesktop::text_input::Snapshot& before,
        const char* source);
    bool HandleHostScrollbarPointer(
        const std::wstring& widgetId, int x, int y,
        std::string_view surface, bool finish);

    /**
     * @brief 内部加载小部件脚本到沙箱
     * @param path Lua 脚本文件路径
     * @param widgetId 小部件实例 ID
     * @return 加载成功返回 true
     */
    bool LoadWidget(const std::wstring& path, const std::wstring& widgetId,
        bool preview = false,
        const std::unordered_map<std::string, std::string>*
            previewStorageOverrides = nullptr,
        const std::filesystem::path* packageRootOverride = nullptr,
        const LuaWidgetAuthorPreviewConfiguration*
            previewConfiguration = nullptr,
        bool* deterministicFailure = nullptr);
    bool IsPreviewWidget(const std::wstring& widgetId) const;

    /**
     * @brief 向 Lua 状态机注册绘制 API
     * @param L Lua 状态机指针
     */
    void RegisterDrawAPI(lua_State* L);

    /**
     * @brief 推入一个安全的沙箱环境表
     * @param L Lua 状态机指针
     * @param widget 小部件引用信息
     */
    void PushSafeEnvironment(lua_State* L, const LuaWidget& widget);

    /**
     * @brief 按 ID 查找小部件在内部数组中的索引
     * @param widgetId 小部件实例 ID
     * @return 找到返回索引，否则返回 -1
     */
    bool hostedInteractionTooltips_ = false;
    std::wstring desktopTouchHoverWidgetId_;
    struct BarInteractionHover
    {
        HWND source = nullptr;
        std::wstring widgetId;
        HMONITOR monitor = nullptr;
        bool dock = false;
    };
    BarInteractionHover barInteractionHover_;
    bool AttachPlacement(LuaWidget placement, const LuaWidget& owner);
    void RefreshInstanceVisibility(const std::wstring& ownerId);
    int FindWidget(const std::wstring& widgetId) const;
    static WidgetEngine* SharedWorkContext(lua_State* state, bool write,
        LuaWidget*& owner, const char*& error);
    static int LuaSharedSubscribe(lua_State* state);
    static int LuaSharedValue(lua_State* state);
    static int LuaSharedRequest(lua_State* state);
    static int LuaSharedPublish(lua_State* state);
    static int LuaSharedUnsubscribe(lua_State* state);
    void WakeSharedWork();
    void DrainSharedWork();
    void ReleaseSharedWork(const LuaWidget& widget);
    bool PackageImageQuotaIgnored(const std::wstring& widgetId) const;
    bool PersistPackageImageQuotaOverride(const std::wstring& widgetId);
    void RetireWidgetRuntime(const std::wstring& widgetId,
        bool removeSavedNotificationSchedules);
    void PauseWidgetForPackageImageQuota(const std::wstring& widgetId,
        snowdesktop::widget_runtime::PackageImageQuota reason);
    void RecordPackageImageQuotaPause(const std::wstring& widgetId,
        snowdesktop::widget_runtime::PackageImageQuota reason);
    void RecordWidgetHostFailure(const std::wstring& widgetId,
        const std::string& message, bool quotaExceeded = false,
        bool circuitOpen = false);
    void RuntimeRecordSuccess(const std::wstring& widgetId);
    void InvokeSimpleCallback(LuaWidget& widget, const char* callbackName);
    bool InitializeWidgetLifecycle(LuaWidget& widget);
    bool InvokeLifecycleEvent(LuaWidget& widget, const char* kind,
        const std::function<void(lua_State*)>& pushFields);
    void DispatchHostLogicalSlotChange(LuaWidget& widget,
        const snowdesktop::widget_runtime::LogicalSlotChange& change,
        std::string_view source);
    void RefreshLogicalSlotAvailability();
    void RestoreLogicalSlotReferences(LuaWidget& widget);
    void DispatchInteractionAction(LuaWidget& widget,
        const std::string& targetKey, const char* eventName,
        int x, int y, int button, int delta, int clickCount = 0,
        bool includeRetired = false, const char* source = "pointer",
        int keyboardStepDirection = 0,
        std::optional<float> requestedControlValue = std::nullopt,
        std::optional<std::vector<std::string>> requestedSelectedKeys =
            std::nullopt, std::string_view surface = "desktop");
    void DispatchHostInputChange(const std::wstring& widgetId,
        const std::string& targetKey,
        const snowdesktop::widget_runtime::InteractionAction& action,
        const std::wstring& previousText, const std::wstring& text,
        bool numeric, float minimum, float maximum,
        bool committed, bool cancelled, const char* source);
    void DispatchHostInputSelectionChange(const std::wstring& widgetId,
        const std::string& targetKey,
        const snowdesktop::widget_runtime::InteractionAction& action,
        const std::wstring& text,
        size_t previousAnchor, size_t previousCursor,
        size_t anchor, size_t cursor, const char* source);
    void DispatchHostInputAction(const std::wstring& widgetId,
        const std::string& targetKey,
        const snowdesktop::widget_runtime::InteractionAction& action,
        const char* eventName, const std::wstring& text,
        bool cancelled, const char* source);
    void DispatchInteractionTransition(LuaWidget& widget,
        const snowdesktop::widget_runtime::InteractionHoverTransition& transition,
        int x, int y, std::string_view surface = "desktop");
    void DisposeWidgetLifecycle(LuaWidget& widget, const char* reason);
    void InitializeWidgetStorage();
    void PurgeOpaqueWidgetSettings(const LuaWidget& widget);
    bool MigrateWidgetStorage(lua_State* state, const LuaWidget& pending,
        const LuaRuntimeQuota& quota);
    void InitializeWidgetDataBroker();
    void TickWidgetCalendar();
    void TickWidgetDataBroker();
    void ApplyWidgetDataBrokerActions();
    void DrainWidgetProviderChanges();
    void DrainWidgetSnapshotChanges();
    void DrainAudioAnalysisChanges();
    void DrainClipboardChanges();
    std::string RegisterClipboardObservationImage(const std::wstring& widgetId,
        const snowdesktop::widget_runtime::WidgetClipboardChange& change);
    void ReconcileFilesystemWatches();
    void DrainFilesystemWatchCompletions();
    void ReleaseWidgetDataSubscriptions(LuaWidget& widget);
    void InitializeWidgetTaskBroker();
    void DrainWidgetHttpResponses();
    void TickWidgetNotifications();
    void ApplyWidgetTaskBrokerActions();
    void PumpWidgetMultiplayer();
    void StartWidgetMultiplayerTask(const snowdesktop::widget_runtime::TaskBrokerAction& action,
        LuaWidget& widget);
    void StopWidgetMultiplayer(std::string_view error);
    void CancelWidgetMultiplayerSend(std::uint64_t request);
    void ForgetWidgetMultiplayer(std::uint64_t owner);
    std::string WidgetMultiplayerIdentity(const LuaWidget& widget);
    std::unique_ptr<snowdesktop::widget_runtime::WidgetMultiplayer> widgetMultiplayer_;
    void LoadNotificationSchedules();
    bool SaveNotificationSchedules();
    void RestoreNotificationSchedules(LuaWidget& widget);
    void RemoveNotificationSchedules(const std::wstring& widgetId);
    std::string RegisterTaskImage(const std::wstring& widgetId, std::string_view token,
        std::shared_ptr<const snowdesktop::widget_runtime::WidgetRuntimeImagePixels> pixels,
        std::string source);
    std::shared_ptr<const snowdesktop::widget_runtime::WidgetRuntimeImagePixels>
        ResolveTaskImage(const std::wstring& widgetId, const std::string& token) const;
    void CancelDispatchedWidgetTask(std::uint64_t taskId, bool completeLocation);
    void CancelWidgetTaskWork(std::uint64_t taskId, bool completeLocation);
    void ReleaseWidgetTasks(LuaWidget& widget,
        snowdesktop::widget_runtime::TaskBrokerCancelReason reason);
    void EnsureSystemSnapshotServiceStarted();
    void ApplyWidgetHostVisibility(LuaWidget& widget, bool visible);
    void RescheduleNamedTimer(LuaWidget& widget);
    bool ScheduleAnimationFrame(LuaWidget& widget);
    void StopAnimationFrames(LuaWidget& widget);
    bool SyncNativeMarqueeComposition(
        LuaWidget& widget, bool reducedMotion);
    void ClearNativeMarqueeComposition(LuaWidget& widget);
    bool hostAnimationPreferencesKnown_ = false;
    bool hostAnimationsEnabled_ = true;
    double hostAnimationDurationScale_ = 1.0;
    int hostAnimationFrameLimit_ = 0;

    std::optional<LuaWidgetTheme> panelTheme_, floatingTheme_;
    D2DState* d2dState_ = nullptr;                     ///< Direct2D 渲染状态管理对象指针
    ComPtr<ID2D1DeviceContext> d2dContext_;            ///< Direct2D 设备上下文
    ComPtr<IDWriteFactory> dwriteFactory_;             ///< DirectWrite 工厂接口
    std::vector<LuaWidget> widgets_;
    std::function<std::string(const std::wstring&, std::string_view)> settingsSurfaceProvider_;
    std::function<std::string(const std::wstring&)> barChoiceProvider_;
    std::function<std::string(HMONITOR)> monitorRoleProvider_;
    bool reloadingInstance_ = false;
                   ///< 已加载的小部件实例列表
    std::unique_ptr<snowdesktop::widget_menu::BarCatalogue> barMenuCatalogue_;
    std::unordered_map<std::wstring,
        snowdesktop::widget_runtime::WidgetHostState>
        widgetHostFailures_;
    DesktopSnapshotProvider desktopSnapshotProvider_;  ///< 桌面快照提供者回调
    DesktopSnapshotProvider selectionProvider_;        ///< 当前选中项提供者回调
    WidgetSelectedProvider widgetSelectedProvider_;    ///< 当前组件选中状态提供者回调
    SelectedWidgetPackageProvider
        selectedWidgetPackageProvider_; ///< 当前唯一选中组件包 UUID
    ApplicationSearchProvider applicationSearchProvider_; ///< Windows 应用搜索提供者回调
    ApplicationCatalogProvider applicationCatalogProvider_;
    ApplicationIndexStatusProvider applicationIndexStatusProvider_;
    EverythingSearchProvider everythingSearchProvider_; ///< Everything 搜索提供者回调
    WidgetTitleCallback setWidgetTitleCallback_;       ///< 设置小部件标题的回调
    std::function<void(const std::wstring&)> widgetSettingsRefreshCallback_;
    std::function<void(const std::wstring&)> widgetReloadedCallback_;
    WidgetTitleCallback openWidgetSettingsCallback_;   ///< 打开小部件设置面板的回调
    WidgetPanelOpenCallback openWidgetPanelCallback_;
    WidgetPanelCloseCallback closeWidgetPanelCallback_;
    InvalidateCallback invalidateCallback_;            ///< 请求宿主重绘的回调
    void RefreshChangedWidgetSources();
    ULONGLONG nextSourceCheck_ = 0;
    std::uint64_t barRevision_ = 0;
    snowdesktop::widget_runtime::WidgetInvalidationBatch invalidationBatch_;
    NativeMarqueeSyncCallback nativeMarqueeSyncCallback_;
    DesktopPathAction desktopOpenCallback_;            ///< 打开桌面路径的回调
    StorageMemberOpen storageMemberOpenCallback_;
    HostSettingsPageCallback hostSettingsPageCallback_;
    std::shared_ptr<const DesktopPagesSnapshot> desktopPages_;
    std::uint64_t desktopPagesRevision_ = 0;
    std::int64_t desktopPagesTimestampMs_ = 0;
    DesktopPageSwitch desktopPageSwitch_;
    DesktopPathAction applicationLaunchCallback_;      ///< 启动已解析应用引用的回调
    DesktopPathAction desktopRevealCallback_;          ///< 在资源管理器中定位路径的回调
    DesktopRefreshCallback desktopRefreshCallback_;    ///< 刷新桌面的回调
    InlineTextEditCallback inlineTextEditCallback_;    ///< 内联文本编辑请求的回调
    HostInputFocusCallback hostInputFocusCallback_;    ///< 让隐藏桌面输入窗口取得键盘焦点的回调
    NotifyCallback notifyCallback_;                     ///< 系统通知回调
    FilePickerCallback filePickerCallback_;             ///< 系统文件选择器回调
    LogicalSlotPickerCallback logicalSlotPickerCallback_;
    CollectionIconPaint collectionIconPaint_;
    GameArtworkStart gameArtworkStart_;
    GameArtworkCancel gameArtworkCancel_;
    CollectionSourcesCallback collectionSourcesCallback_;
    SelectCollectionSourceCallback selectCollectionSourceCallback_;
    WidgetTimerRequestCallback widgetTimerRequestCallback_; ///< 请求宿主为 widget 开独立 timer
    WidgetTimerRequestCallback widgetAnimationTimerRequestCallback_;
    WidgetTimerKillCallback widgetTimerKillCallback_;   ///< 请求宿主关闭 widget 独立 timer
    AudioAnalysisWakeCallback audioAnalysisWakeCallback_;
    TaskWakeCallback taskWakeCallback_;
    SystemControlPromptCallback systemControlPromptCallback_;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetSystemControlTasks> systemControlTasks_;
    bool applyingTaskBrokerActions_ = false;
    bool taskWakePending_ = false;
    std::unique_ptr<SystemSnapshotService> systemSnapshotService_;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetDataBroker>
        dataBroker_;
    snowdesktop::widget_runtime::WidgetClipboardObserver clipboardObserver_;
    std::unordered_map<std::uint64_t, std::uint64_t> clipboardSubscriptionRevisions_;
    std::unordered_map<std::wstring, std::vector<std::string>> clipboardObservationImages_;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetTaskBroker>
        taskBroker_;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetNotificationCenter>
        notificationCenter_;
    std::unique_ptr<
        snowdesktop::widget_runtime::WidgetNotificationScheduleStore>
        notificationScheduleStore_;
    std::filesystem::path notificationSchedulePath_;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetNativeTaskExecutor> nativeTaskExecutor_;
    snowdesktop::widget_runtime::WidgetNativeTaskDispatch nativeTaskDispatch_;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetLocationTaskExecutor> locationTaskExecutor_;
    std::unique_ptr<
        snowdesktop::widget_runtime::WidgetMediaTaskExecutor>
        mediaTaskExecutor_;
    std::unique_ptr<
        snowdesktop::widget_runtime::WidgetAudioOutputTaskExecutor>
        audioOutputTaskExecutor_;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetAudioPlayback> audioPlayback_;
    std::unique_ptr<
        snowdesktop::widget_runtime::WidgetClipboardTaskExecutor>
        clipboardTaskExecutor_;
    std::unique_ptr<
        snowdesktop::widget_runtime::WidgetFilesystemHandleStore>
        filesystemHandleStore_;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetSecretStore>
        secretStore_;
    std::unique_ptr<
        snowdesktop::widget_runtime::WidgetFilesystemTaskExecutor>
        filesystemTaskExecutor_;
    std::unique_ptr<
        snowdesktop::widget_runtime::WidgetFilesystemWatchService>
        filesystemWatchService_;
    std::unique_ptr<
        snowdesktop::widget_runtime::WidgetAppTaskExecutor>
        appTaskExecutor_;
    std::unique_ptr<
        snowdesktop::widget_runtime::WidgetAppTaskExecutor>
        desktopTaskExecutor_;
    std::unique_ptr<
        snowdesktop::widget_runtime::WidgetExternalSearchTaskExecutor>
        externalItemTaskExecutor_;
    snowdesktop::widget_runtime::WidgetTaskResultStore taskResults_;
    snowdesktop::widget_runtime::WidgetNetworkTaskDispatch networkTaskDispatch_;
    snowdesktop::widget_runtime::WidgetClipboardTaskDispatch clipboardTaskDispatch_;
    snowdesktop::widget_runtime::WidgetFilesystemTaskDispatch filesystemTaskDispatch_;
    struct FilesystemWatchBinding
    {
        snowdesktop::widget_runtime::WidgetFilesystemHandleOwner owner;
        std::filesystem::path directory;
        std::string sourceHandle;
        snowdesktop::widget_runtime::WidgetFilesystemHandleAccess access =
            snowdesktop::widget_runtime::WidgetFilesystemHandleAccess::Read;
        std::vector<LuaWidgetDataSnapshot::FilesystemWatchEvent> events;
        std::uint64_t revision = 0;
        std::int64_t timestampMs = 0;
        bool desiredActive = false;
        bool preview = false;
        bool available = false;
        bool warmingUp = true;
        bool overflow = false;
        std::string error;
    };
    std::unordered_map<std::uint64_t, FilesystemWatchBinding>
        filesystemWatchBindings_;
    snowdesktop::widget_runtime::WidgetTrustedGestureState
        trustedGestureState_;
    const snowdesktop::widget_runtime::HostInputSubmitFocusScope*
        hostInputSubmitFocus_ = nullptr;
    std::function<void()> floatingWake_;
    struct FloatingDragGesture
    {
        lua_State* source = nullptr;
        bool openedCompanion = false;
    } floatingDrag_;
    std::uint64_t nextFloatingGeneration_ = 0;
    std::uint64_t nextWidgetRuntimeToken_ = 0;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetSharedWork> sharedWork_;
    bool sharedWorkWakePending_ = false;
    bool dispatchingSharedWork_ = false;
    std::shared_ptr<snowdesktop::widget_runtime::WidgetSystemDataProvider>
        widgetSystemDataProvider_;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetAudioAnalysisProvider>
        widgetAudioAnalysisProvider_;
    std::uint64_t desktopDataRevision_ = 0;
    std::int64_t desktopDataTimestampMs_ = 0;
    std::string desktopDataChangeReason_ = "initial";
    std::uint64_t calendarEventsRevision_ = 0;
    std::uint64_t calendarSelectionRevision_ = 0;
    std::uint64_t appIndexRevision_ = 0;
    std::unique_ptr<
        snowdesktop::calendar::CalendarService>
        calendarService_;
    bool calendarServiceLoaded_ = false;
    snowdesktop::calendar::DisplayPreferences calendarDisplay_;
    std::string calendarAnnotationCacheKey_;
    std::vector<snowdesktop::calendar::DayAnnotation> calendarAnnotationCache_;
    bool pendingCalendarSelectionChange_ = false;
    bool pendingCalendarEventsChange_ = false;
    std::function<void()> calendarEventsChangedCallback_;
    struct FeishuCalendarTask { std::uint64_t id; std::string request; };
    std::optional<FeishuCalendarTask> feishuCalendarTask_;
    bool systemSnapshotServiceStarted_ = false;
    std::atomic<bool> systemSnapshotChanged_{ false };
    std::atomic<bool> mediaSnapshotChanged_{ false };
    std::unique_ptr<AsyncHttpService> httpService_;
    bool previewOnly_ = false;
    std::unique_ptr<snowdesktop::widget_runtime::WidgetResourceHistory> previewHistory_;
    using FocusedHostInput = snowdesktop::widget_runtime::WidgetFocusedHostInput;
    FocusedHostInput focusedHostInput_;
    std::wstring hostInputDropWidgetId_;
    std::string hostInputDropSurface_;
    std::optional<HostInputDropCaret> hostInputDropCaret_;
    using HostScrollbarDrag = snowdesktop::widget_runtime::WidgetHostScrollbarDrag;
    HostScrollbarDrag hostScrollbarDrag_;
    struct PressedViewKeyTarget
    {
        std::wstring widgetId;
        std::string nodeKey;
        std::string surface = "desktop";
    };
    std::unordered_map<WPARAM, PressedViewKeyTarget>
        pressedViewKeyTargets_;
};
