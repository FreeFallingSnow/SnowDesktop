#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/l10n.h"
#include "widget/runtime/widget_engine.h"
#include "widgets/widget_folder_search.h"
#include "platform/single_instance.h"
#include "platform/user_environment.h"
#include "steam/steam_room_status.h"
#include "app/shell/icon_load_task.h"
#include "display_change_dispatch.h"
#include "common/utils.h"
#include "dock/dock_settings.h"
#include "desktop/desktop_source.h"
#include "desktop/desktop_content_directory.h"
#include "settings/settings_window.h"
#include "app/features/recycle_bin_poll_state.h"
#include "app/dock/persistent_dock_host.h"
#include "app/input/software_desktop_hotkey.h"
#include "shell_icon_request.h"
#include "app/lifecycle/startup_diagnostics.h"
#include "diagnostics/performance_capture.h"
#include "diagnostics/performance_trace.h"
#include "app/render/app_resource_statistics.h"
#include "diagnostics/input_diagnostics.h"
#include "shell/win_key_start_tap.h"
#include "drag_drop/drag_input_rules.h"
#include "layout/popup_icon_load_rules.h"
#include "layout/grid_occupancy.h"
#include "dock/dock_minimize_protocol.h"
#include "taskbar_hook/show_desktop_hook_protocol.h"
#include "platform/window_support/window_support_pointer_metadata.h"
#include "platform/window_support/window_support_runtime.h"
#include "ui/input/touch_simulator.h"
#include "ui/input/touchscreen_observer.h"
#include "ui/input/private_pointer.h"
#include "desktop/desktop_membership_recovery.h"
#include "desktop/folder_mapping_visibility_rules.h"
#include "icons/icon_render_rules.h"
#include "icons/large_icon_shape_geometry.h"
#include "icons/large_icon_transform.h"
#include "shell/directory_change_watch.h"

#include <tuple>
#include <wtsapi32.h>

// SID 字符串格式化（S-1-5-21-...），直接按 SID 内存布局解析，
// 不依赖 sddl.h/ntsecapi，避免 PCH 环境下安全 API 声明不可用的问题。
static std::wstring FormatSidString(PSID sid)
{
    if (!sid) return {};
    const auto* raw = static_cast<const BYTE*>(sid);
    const BYTE revision = raw[0];
    const BYTE count = raw[1];
    std::wstring text = L"S-";
    text += std::to_wstring(revision);
    text += L"-";
    ULONGLONG authority = 0;
    for (int i = 0; i < 6; ++i)
        authority = (authority << 8) | raw[2 + i];
    text += std::to_wstring(authority);
    const BYTE* subAuthority = raw + 8;
    for (BYTE i = 0; i < count; ++i)
    {
        const DWORD value =
            (static_cast<DWORD>(subAuthority[i * 4])) |
            (static_cast<DWORD>(subAuthority[i * 4 + 1]) << 8) |
            (static_cast<DWORD>(subAuthority[i * 4 + 2]) << 16) |
            (static_cast<DWORD>(subAuthority[i * 4 + 3]) << 24);
        text += L"-";
        text += std::to_wstring(value);
    }
    return text;
}

// 当前用户 SID 字符串（空表示获取失败）。
static std::wstring CurrentUserSidString()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return {};
    std::wstring sidString;
    DWORD size = 0;
    // 第一次调用用于查询所需缓冲区大小，仅接受缓冲区不足错误。
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0)
    {
        CloseHandle(token);
        return {};
    }
    std::vector<BYTE> buffer(size);
    if (GetTokenInformation(token, TokenUser,
            buffer.data(), size, &size))
    {
        const auto* user =
            reinterpret_cast<TOKEN_USER*>(buffer.data());
        sidString = FormatSidString(user->User.Sid);
    }
    CloseHandle(token);
    return sidString;
}

// 当前用户在各固定盘上的回收站目录列表。
static std::vector<std::wstring> EnumerateRecycleBinDirectories()
{
    std::vector<std::wstring> directories;
    const std::wstring sidString = CurrentUserSidString();
    if (sidString.empty())
        return directories;
    wchar_t root[] = L"A:\\";
    for (wchar_t drive = L'A'; drive <= L'Z'; ++drive)
    {
        root[0] = drive;
        if (GetDriveTypeW(root) != DRIVE_FIXED)
            continue;
        const std::wstring dir =
            std::wstring(root) + L"$Recycle.Bin\\" + sidString;
        const DWORD attrs = GetFileAttributesW(dir.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES &&
            (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0)
            directories.push_back(dir);
    }
    return directories;
}

static bool RecycleBinDirectoryContainsItems(const std::wstring& directory)
{
    const auto prefix = directory + L'\\';
    WIN32_FIND_DATAW entry{};
    const HANDLE find = FindFirstFileW((prefix + L"$R*").c_str(), &entry);
    if (find == INVALID_HANDLE_VALUE)
        return false;

    // Either half can be left behind. Stop at the first data entry with
    // its matching metadata file; the count and sizes are unnecessary.
    bool hasItems = false;
    do
    {
        const std::wstring_view name(entry.cFileName);
        if (name.size() <= 2 || (!name.starts_with(L"$R") && !name.starts_with(L"$r")))
            continue;
        const auto metadata = prefix + L"$I" + (entry.cFileName + 2);
        const DWORD attrs = GetFileAttributesW(metadata.c_str());
        hasItems = attrs != INVALID_FILE_ATTRIBUTES &&
            (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
    } while (!hasItems && FindNextFileW(find, &entry));

    FindClose(find);
    return hasItems;
}

static bool RecycleBinContainsItems()
{
    for (const auto& dir : EnumerateRecycleBinDirectories())
        if (RecycleBinDirectoryContainsItems(dir))
            return true;
    return false;
}

// Explorer change tracking, desktop reload and asynchronous icon completion.

void DesktopApp::RegisterShellChangeNotifications()
{
    if (shellChangeRegId_ != 0)
    {
        SHChangeNotifyDeregister(shellChangeRegId_);
        shellChangeRegId_ = 0;
    }
    if (!recycleBinPidl_.get())
    {
        PIDLIST_ABSOLUTE rbPidl = nullptr;
        if (SUCCEEDED(SHGetSpecialFolderLocation(nullptr, CSIDL_BITBUCKET, &rbPidl)))
            recycleBinPidl_.reset(rbPidl);
    }
    shellChangeRegId_ = RegisterDesktopShellNotifications(hwnd_,
        kShellChangeMessage, desktopPidl_.get(), recycleBinPidl_.get());
    folderNotifications_.Clear();
    SyncFolderChangeNotifications();
    if (shellReloadPending_)
        SetTimer(hwnd_, kShellChangeTimerId, kShellChangeDebounceMs, nullptr);
}

void DesktopApp::SyncFolderChangeNotifications()
{
    if (exitRequested_) return;
    std::vector<std::wstring> paths;
    if (snowdesktop::debug_profile::Enabled())
        paths.push_back(snowdesktop::desktop_source::Directory());
    const auto storage = ActiveDesktopContentDirectory();
    if (!storage.empty()) paths.push_back(storage);
    const auto addFolder = [&](const DesktopWidget& widget) {
        paths.push_back(widget.sourceFolderPath);
        const auto& address = widget.FolderSourceAddress();
        if (address != widget.sourceFolderPath) paths.push_back(address);
        if (widget.libraryLocations) folderNotifications_.SetLibraryLocations(address, widget.libraryLocations, false);
    };
    for (const auto& widget : widgets_)
        if (widget.type == DesktopWidgetType::FolderMapping) addFolder(widget);
    if (dockFolderPopupOpen_) addFolder(dockFolderPopupWidget_);
    for (const auto& [host, preview] : inactiveInlineFolderPreviews_)
        addFolder(preview.model.data);
    const auto added = folderNotifications_.Sync(hwnd_, kFolderChangeMessage,
        kFolderSubscriptionReadyMessage, paths, storage);
    // Close the gap between the preceding enumeration and registration.
    if (!added.empty()) RequestFolderRefresh(added);
}

/**
 * @brief 异步检测回收站空/满状态，状态切换时触发桌面刷新。
 * @details 检测在后台线程执行；queryInFlight 防止并发查询堆叠，
 *          并记录单次耗时供轮询间隔自适应调整。
 */
void DesktopApp::CheckRecycleBinStatus()
{
    const auto pollState = recycleBinPollState_;
    if (pollState->queryInFlight.exchange(true))
    {
        snowdesktop::performance::Value("shared.maintenance", "recycle.query.in_flight", {}, 1);
        return;
    }
    const HWND target = hwnd_;
    std::thread([target, pollState] {
        snowdesktop::performance::Scope trace("shared.maintenance", "recycle.query");
        const DWORD64 started = GetTickCount64();
        const bool hasItems = RecycleBinContainsItems();
        pollState->lastQueryDurationMs.store(
            static_cast<DWORD>(GetTickCount64() - started));
        const int64_t previous =
            pollState->hasItems.exchange(hasItems ? 1 : 0);
        if (previous >= 0 &&
            previous != (hasItems ? 1 : 0) &&
            IsWindow(target))
            PostMessageW(target, kShellChangeMessage, 0, 0);
        pollState->queryInFlight = false;
    }).detach();
}

void DesktopApp::StartRecycleBinWatcher()
{
    if (recycleBinWatcherActive_.load())
        return;
    StopRecycleBinWatcher();
    if (!recycleBinWatcherStopEvent_)
        recycleBinWatcherStopEvent_ =
            CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!recycleBinWatcherStopEvent_)
        return;
    recycleBinWatcherActive_ = true;
    recycleBinWatcherThread_ = CreateThread(nullptr, 0,
        &DesktopApp::RecycleBinWatcherThreadProc, this, 0, nullptr);
    if (!recycleBinWatcherThread_)
    {
        CloseHandle(recycleBinWatcherStopEvent_);
        recycleBinWatcherStopEvent_ = nullptr;
        recycleBinWatcherActive_ = false;
    }
}

void DesktopApp::StopRecycleBinWatcher()
{
    if (recycleBinWatcherStopEvent_)
    {
        SetEvent(recycleBinWatcherStopEvent_);
        if (recycleBinWatcherThread_)
        {
            // The worker still owns this object and the stop event while it
            // cancels and drains I/O. A timeout cannot make destruction safe.
            WaitForSingleObject(recycleBinWatcherThread_, INFINITE);
            CloseHandle(recycleBinWatcherThread_);
            recycleBinWatcherThread_ = nullptr;
        }
        CloseHandle(recycleBinWatcherStopEvent_);
        recycleBinWatcherStopEvent_ = nullptr;
    }
    recycleBinWatcherActive_ = false;
}

DWORD WINAPI DesktopApp::RecycleBinWatcherThreadProc(LPVOID param)
{
    auto* self = static_cast<DesktopApp*>(param);

    // 当前用户 SID 下的回收站目录（所有固定盘）。
    std::vector<std::wstring> directories =
        EnumerateRecycleBinDirectories();
    if (directories.empty() ||
        !self->recycleBinWatcherStopEvent_)
        return 0; // 无目录可监视，仅靠轮询兜底

    std::vector<std::unique_ptr<snowdesktop::shell::DirectoryChangeWatch>> watches;
    for (const auto& dir : directories)
    {
        if (auto watch = snowdesktop::shell::DirectoryChangeWatch::Create(dir))
            watches.push_back(std::move(watch));
    }
    if (watches.empty())
        return 0;

    std::vector<HANDLE> waitHandles;
    waitHandles.reserve(watches.size() + 1);
    DWORD64 lastTriggerTick = 0;
    for (;;)
    {
        waitHandles.clear();
        waitHandles.push_back(self->recycleBinWatcherStopEvent_);
        for (const auto& watch : watches)
            waitHandles.push_back(watch->Event());
        const DWORD waitResult = WaitForMultipleObjects(
            static_cast<DWORD>(waitHandles.size()),
            waitHandles.data(), FALSE, INFINITE);
        if (waitResult == WAIT_FAILED ||
            waitResult == WAIT_TIMEOUT)
            break;
        const DWORD index = waitResult - WAIT_OBJECT_0;
        if (index == 0)
            break; // 停止事件
        const size_t watchIndex = index - 1;
        if (watchIndex >= watches.size())
            break;
        DWORD bytesReturned = 0;
        if (watches[watchIndex]->Complete(bytesReturned))
        {
            // 合并 500ms 内的连续事件，避免批量删除时查询风暴。
            const DWORD64 now = GetTickCount64();
            if (now - lastTriggerTick >= 500)
            {
                lastTriggerTick = now;
                self->CheckRecycleBinStatus();
            }
        }
        if (!watches[watchIndex]->Arm())
            break; // 监听失败：退出，轮询兜底
    }
    // Each watch cancels and drains before releasing its buffers and event.
    return 0;
}

// ── 过滤与键值 ───────────────────────────────────────────────

/**
 * @brief 获取稳定的布局键值，优先级：桌面图标 CLSID > 文件路径 > 解析名称。
 * @param pidl 绝对 PIDL。
 * @param parsingName 解析名称。
 * @param desktopIconClsid 桌面图标 CLSID。
 * @return 规范化为大写的布局键。
 */
std::wstring DesktopApp::GetStableLayoutKey(
    PCIDLIST_ABSOLUTE pidl,
    const std::wstring& parsingName,
    const std::wstring& desktopIconClsid)
{
    if (!desktopIconClsid.empty())
        return ToUpperInvariant(desktopIconClsid);

    wchar_t path[MAX_PATH]{};
    if (SHGetPathFromIDListW(pidl, path) && path[0] != L'\0')
        return ToUpperInvariant(path);

    return ToUpperInvariant(parsingName);
}

/**
 * @brief 给快捷方式的位图左下角绘制小箭头图标。
 * @param bitmap 目标位图。
 * @param bitmapSize 位图尺寸。
 */
void DesktopApp::ApplyShortcutArrowToBitmap(HBITMAP bitmap, SIZE bitmapSize)
{
    if (!bitmap) return;
    SHSTOCKICONINFO sii{};
    sii.cbSize = sizeof(sii);
    if (FAILED(SHGetStockIconInfo(SIID_LINK, SHGSI_ICON, &sii)) || !sii.hIcon)
        return;
    HDC hdc = CreateCompatibleDC(nullptr);
    HBITMAP oldBmp = static_cast<HBITMAP>(SelectObject(hdc, bitmap));
    int arrowSz = static_cast<int>(bitmapSize.cy * 30.0 / 64.0 + 0.5);
    if (arrowSz < 10) arrowSz = 10;
    int arrowX = static_cast<int>(bitmapSize.cx * 5.0 / 64.0 + 0.5);
    int arrowY = bitmapSize.cy - arrowSz;
    DrawIconEx(hdc, arrowX, arrowY, sii.hIcon, arrowSz, arrowSz, 0, nullptr, DI_NORMAL);
    SelectObject(hdc, oldBmp);
    DeleteDC(hdc);
    DestroyIcon(sii.hIcon);
}


// ── 控件窗口 ──────────────────────────────────────────

/**
 * @brief 控件窗口的消息处理函数（静态回调），将消息转发到 HandleControlMessage。
 * @param hwnd 窗口句柄。
 * @param msg 消息 ID。
 * @param wp wParam。
 * @param lp lParam。
 * @return 消息处理结果。
 */
LRESULT CALLBACK DesktopApp::ControlWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    DesktopApp* app = nullptr;
    if (msg == WM_NCCREATE)
    {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        app = static_cast<DesktopApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    else
    {
        app = reinterpret_cast<DesktopApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (app) return app->HandleControlMessage(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void snowdesktop::display_change::Queue(HWND control, LONG work) noexcept
{
    if (!control) return;
    const LONG pending = GetWindowLongW(control, 0);
    // The owning UI thread is the only writer. A full posted-message queue
    // can still accept a timer. Never leave a pending bit without a wakeup.
    if (!pending && !PostMessageW(control, ApplyMessage, 0, 0) &&
        !SetTimer(control, ApplyMessage, USER_TIMER_MINIMUM, nullptr))
    {
        WriteDiagnosticLogEntry(L"Display change dispatch unavailable", DiagnosticLogLevel::Warning);
        return;
    }
    SetWindowLongW(control, 0, pending | work);
}

/**
 * @brief 处理控件窗口的消息：任务栏重启、托盘回调、定时器、命令、关闭、销毁等。
 * @param hwnd 窗口句柄。
 * @param msg 消息 ID。
 * @param wp wParam。
 * @param lp lParam。
 * @return 消息处理结果。
 */
LRESULT DesktopApp::HandleControlMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    namespace change = snowdesktop::display_change;
    if (snowdesktop::InputDiagnostics::Acknowledge(hwnd, msg, wp, lp)) return 0;
    // These broadcasts can be delivered inside another Shell call. Return
    // before entering any presentation scope or querying the taskbar.
    if (msg == WM_DISPLAYCHANGE)
    {
        snowdesktop::InputDiagnostics::DisplayChange(lp);
        NotifySystemTaskbarRecovery();
        ScheduleDisplayTopologyRefresh();
        change::Queue(hwnd, change::Display);
        return 0;
    }
    if (msg == WM_DEVICECHANGE)
    {
        snowdesktop::InputDiagnostics::DeviceChange(wp);
        if (wp == DBT_DEVNODES_CHANGED || wp == DBT_CONFIGCHANGED ||
            wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE)
            ScheduleDisplayTopologyRefresh();
        return TRUE;
    }
    if (msg == WM_SETTINGCHANGE)
    {
        const auto* area = reinterpret_cast<const wchar_t*>(lp);
        if (area && !_wcsicmp(area, L"Environment"))
        {
            snowdesktop::RefreshUserEnvironment();
            return 0;
        }
        const LONG work = change::Settings(area);
        if (wp == SPI_SETWORKAREA || (work & change::TraySettings))
            ScheduleDisplayTopologyRefresh();
        if (wp != SPI_SETWORKAREA && work == change::Animation)
        {
            // Explorer view options can change names without a timestamp change.
            shellMetadataCache_ = {};
            RequestShellRefresh();
        }
        change::Queue(hwnd, work);
        return 0;
    }
    if (msg == WM_THEMECHANGED)
    {
        change::Queue(hwnd, change::Theme);
        return 0;
    }
    if (msg == WM_TIMER && wp == change::ApplyMessage)
    {
        KillTimer(hwnd, change::ApplyMessage);
        msg = change::ApplyMessage;
    }
    // The stable control HWND receives cross-process minimize preparation even
    // while Explorer reparents/recreates the desktop surface.
    if (dockShellHookMessage_ && msg == dockShellHookMessage_)
        return HandleMessage(hwnd, msg, wp, lp);
    if (msg >= 0xC000 &&
        (msg == snowdesktop::dock_minimize::RequestMessage() ||
         msg == snowdesktop::dock_minimize::RestoreRequestMessage() ||
         msg == snowdesktop::dock_minimize::CancelMessage() ||
         msg == snowdesktop::taskbar_hook::show_desktop::PrepareMessage() ||
         msg == snowdesktop::window_support::BeforeNativeMinimizeMessage()))
        return HandleMessage(hwnd, msg, wp, lp);
    static const UINT winKeyStart = RegisterWindowMessageW(snowdesktop::kWinKeyStartTapMessage);
    if (winKeyStart && msg == winKeyStart)
    {
        UpdateDockStartMenu();
        return 0;
    }
    static const UINT menuUnavailable = RegisterWindowMessageW(L"SnowDesktop.MenuUnavailable");
    if (menuUnavailable && msg == menuUnavailable)
    {
        ShowBalloonNotification(_LW("settings.contextMenu.page"), _LW("settings.contextMenu.commandUnavailable"));
        return 0;
    }
    if (snowdesktop::performance::IsStateChangeMessage(msg)) return 0;
    if (snowdesktop::performance::IsControlMessage(msg, wp, lp))
    {
        static const UINT performanceControl = RegisterWindowMessageW(
            snowdesktop::performance::ControlMessageName);
        if (performanceControl && msg == performanceControl)
        {
            snowdesktop::performance::ConfigureControl(hwnd, {});
            const auto provider = systemDataProvider_;
            snowdesktop::performance::ConfigureGpuDemand([provider](bool active) {
                if (!provider) return;
                if (active) (void)provider->StartTopic("performance-capture", "system.gpu", std::chrono::milliseconds(1000));
                else provider->RemoveConsumer("performance-capture");
            });
        }
        return snowdesktop::performance::HandleControlMessage(
            hwnd, msg, wp, lp, +[](void* context) {
                auto* app = static_cast<DesktopApp*>(context);
                snowdesktop::performance::Scope sample("profiler", "sample.widgets");
                using snowdesktop::performance::Value;
                app->RecordIconTextResources();
                snowdesktop::app_resource_statistics::Record(app->items_, app->widgets_,
                    app->dockFolderPopupWidget_, app->gridPages_, app->dockEntries_,
                    app->quickNavigation_->appEntries, app->quickNavigation_->everythingResults,
                    app->quickNavigation_->appResultIndices, app->layoutRecords_, app->itemIndexByKeyCache_);
                Value("host.model.memory", "desktop_app_inline_bytes", {}, static_cast<double>(sizeof(DesktopApp)));
                if (app->widgetEngine_)
                {
                    app->widgetEngine_->RecordPerformanceResources();
                }
                double hiddenBytes = 0;
                std::size_t hiddenResident = 0;
                for (const auto& [id, item] : app->desktopWidgetCompositionItems_)
                {
                    const double mainBytes = item.surface
                        ? static_cast<double>(item.width) * item.height * 4 : 0;
                    const double totalBytes = static_cast<double>(
                        app->GetDesktopWidgetSurfaceBytes(id));
                    Value("widget.memory", "surface_bgra_bytes_estimate", id, mainBytes);
                    Value("widget.memory", "marquee_surface_bgra_bytes_estimate", id,
                        totalBytes - mainBytes);
                    Value("widget.composition", "surface_visible", id, item.visible ? 1 : 0);
                    Value("widget.composition", "surface_resident", id, item.surface ? 1 : 0);
                    Value("widget.memory", "hidden_surface_bgra_bytes_estimate", id,
                        item.visible ? 0 : totalBytes);
                    if (!item.visible)
                    {
                        hiddenBytes += totalBytes;
                        if (totalBytes != 0) ++hiddenResident;
                    }
                }
                Value("composition.memory", "hidden_surface_bgra_bytes_estimate", {}, hiddenBytes);
                Value("composition.memory", "hidden_surface_instance_count", {},
                    static_cast<double>(hiddenResident));
                Value("composition.memory", "surface_reclaim_count", {},
                    static_cast<double>(app->widgetSurfaceReclaimCount_));
                Value("composition.memory", "surface_reclaimed_bytes", {},
                    static_cast<double>(app->widgetSurfaceReclaimedBytes_));
                const auto recordBackdrop = [](const DesktopBackdropCompositor& backdrop,
                    const std::wstring& owner) {
                    Value("backdrop.state", "available", owner, backdrop.IsAvailable() ? 1 : 0);
                    Value("backdrop.state", "panels", owner,
                        static_cast<double>(backdrop.PanelCount()));
                    Value("backdrop.state", "blur_factories", owner,
                        static_cast<double>(backdrop.BlurFactoryCount()));
                };
                recordBackdrop(app->desktopBackdropCompositor_, L"desktop");
                recordBackdrop(app->collectionPopupBackdropCompositor_, L"collection_popup");
                recordBackdrop(app->quickNavigation_->backdropCompositor, L"quick_navigation");
                for (const auto& host : app->persistentDockHosts_)
                    if (host)
                        recordBackdrop(host->backdrop, L"dock:" + std::to_wstring(
                            reinterpret_cast<std::uintptr_t>(host.get())));
            }, this);
    }
    if (msg == WM_DESTROY)
        snowdesktop::performance::Shutdown();
    struct NativeMenuPresentationScope final
    {
        DesktopApp& app;
        ~NativeMenuPresentationScope()
        {
            app.FlushNativeMenuPresentation();
        }
    } nativeMenuPresentationScope{ *this };

    LRESULT shellMenuResult = 0;
    if (HandleShellContextMenuMessage(
            msg, wp, lp, shellMenuResult))
        return shellMenuResult;

    if (systemTaskbarTaskViewStateMsg_ &&
        msg == systemTaskbarTaskViewStateMsg_)
    {
        const bool visible = wp != 0;
        statusBarTaskViewTransition_.Observe(visible,
            snowdesktop::UiAnimationScheduler::MonotonicMilliseconds());
        if (systemTaskbarTaskViewActive_ != visible)
        {
            systemTaskbarTaskViewActive_ = visible;
            windowObservationRevision_.fetch_add(1,
                std::memory_order_relaxed);
        }
        return 0;
    }
    if (taskbarRestartMsg_ && msg == taskbarRestartMsg_)
    {
        trayIconController_.RequestRestore();
        NotifySystemTaskbarCreated();
        NotifySystemTaskbarRecovery();
        statusBarTaskViewTransition_.Reset();
        systemTaskbarBackdropRefreshTick_ = 0;
        systemTaskbarTaskViewActive_ = false;
        systemTaskbarWindows_.clear();
        RestartSystemTaskbarShellVisibilityDetectors();
        windowObservationRevision_.fetch_add(1,
            std::memory_order_relaxed);
        // Tray proxies and the native taskbar can both broadcast TaskbarCreated.
        // The registered shell desktop determines whether we need to reattach.
        ObserveExplorerRecovery();
        if (explorerDesktopRecreatePending_ || ExplorerRecoveryActive())
            RecoverDesktopHostAfterExplorerRestart();
        else if (!exitRequested_ && !desktopStartupPresentationPending_)
            SyncSystemTaskbarSettingsFromWindows();
        TryFinishExplorerRecovery();
        ScheduleReservedLayerSettleCheck();
        ScheduleReservedLayerCheck();
        return 0;
    }
    switch (msg)
    {
    case WM_CREATE:
        snowdesktop::RefreshUserEnvironment();
        return 0;
    case WM_INPUT:
        if (!exitRequested_ && !snowdesktop::private_pointer::Active())
        {
            if (const auto point = snowdesktop::touch_input::ReadTouchscreenPress(reinterpret_cast<HRAWINPUT>(lp)))
                snowdesktop::window_support::WindowSupport().QueueHardwareTouchPress(*point, static_cast<DWORD>(GetMessageTime()));
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_INPUT_DEVICE_CHANGE:
        if (wp == GIDC_REMOVAL) snowdesktop::touch_input::ForgetTouchscreenDevice(reinterpret_cast<HANDLE>(lp));
        return 0;
    case WM_POWERBROADCAST:
        HandleScreenTimePower(wp, lp);
        if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND)
        {
            NotifySystemTaskbarRecovery();
            systemTaskbarBackdropRefreshTick_ = 0;
            if (statusBar_) statusBar_->NotifyWindowObservations();
            ScheduleReservedLayerSettleCheck();
        }
        return TRUE;
    case WM_WTSSESSION_CHANGE:
        HandleScreenTimeSession(wp);
        if (wp == WTS_SESSION_UNLOCK || wp == WTS_REMOTE_CONNECT || wp == WTS_REMOTE_DISCONNECT ||
            wp == WTS_CONSOLE_CONNECT || wp == WTS_CONSOLE_DISCONNECT)
        {
            NotifySystemTaskbarRecovery();
            systemTaskbarBackdropRefreshTick_ = 0;
        }
        if (wp == WTS_SESSION_UNLOCK) ScheduleReservedLayerSettleCheck();
        return 0;
    case WM_QUERYENDSESSION:
    case WM_ENDSESSION:
        return HandleMessage(hwnd, msg, wp, lp);
    case kBackgroundShellReadyMessage:
        PollInitialShellRead();
        DrainBackgroundShellWork();
        if (generalSettings_.dockEnabled && !reloading_ && dockRunningWindowsRefreshTick_ == 0)
            RefreshDockRunningWindows();
        return 0;
    case kLargeIconAssetsReadyMessage:
        ProcessLargeIconAssets();
        return 0;
    case kForegroundInteractionChangedMessage:
        HandleDockForegroundInteractionChanged(
            reinterpret_cast<HWND>(wp), static_cast<DWORD>(lp));
        return 0;
    case kDesktopBackdropMovementMessage:
        DispatchDesktopBackdropMovement();
        return 0;
    case snowdesktop::touch_simulation::TouchPressMessage:
        snowdesktop::window_support::WindowSupport().QueueSimulatedTouchPress(
            {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, static_cast<DWORD>(wp));
        return 0;
    case kDockWindowListChangedMessage:
        ObserveWindowEdgeRevealEvent(reinterpret_cast<HWND>(lp), static_cast<DWORD>(wp));
        if (generalSettings_.dockEnabled && !reloading_)
            HandleDockWindowListChanged(reinterpret_cast<HWND>(lp), static_cast<DWORD>(wp));
        return 0;
    case kShellFileOperationCompletedMessage:
        OnShellFileOperationCompleted(lp);
        return 0;
    case kWebsiteIconReadyMessage:
        OnWebsiteIconReady();
        return 0;
    case kUrlDropDownloadCompletedMessage:
        OnUrlDropDownloadCompleted(lp);
        return 0;
    case kSteamEntitlementChangedMessage:
        UpdateLargeIconHover();
        InvalidateRect(hwnd_, nullptr, FALSE);
        if (settingsWindow_)
            settingsWindow_->RefreshGeneralRuntimeState();
        return 0;
    case kWidgetAudioAnalysisWakeMessage:
        if (widgetEngine_)
            widgetEngine_->OnAudioAnalysisWake();
        return 0;
    case kWidgetTaskWakeMessage:
        if (widgetEngine_)
            widgetEngine_->OnTaskWake();
        return 0;
    case snowdesktop::single_instance::kSteamWidgetLobbyRequestMessage:
    {
        using Handoff = snowdesktop::single_instance::SteamWidgetLobbyHandoff;
        if (!wp || exitRequested_ || !widgetEngine_)
            return static_cast<LRESULT>(Handoff::Unavailable);
        const auto room = widgetEngine_->SteamRoomStatus();
        if ((room.inRoom && !(room.host && room.phase == snowdesktop::steam_room::Phase::Waiting)) || room.busy)
            return static_cast<LRESULT>(Handoff::Busy);
        if (room.phase == snowdesktop::steam_room::Phase::Unavailable ||
            room.phase == snowdesktop::steam_room::Phase::Locked)
            return static_cast<LRESULT>(Handoff::Unavailable);
        widgetEngine_->OpenSteamWidgetInvitation(static_cast<std::uint64_t>(wp));
        return static_cast<LRESULT>(Handoff::Accepted);
    }
    case kActivateExistingInstanceMessage:
        if (lp == snowdesktop::single_instance::kSteamWidgetLobbyActivation)
        {
            if (widgetEngine_) widgetEngine_->OpenSteamWidgetInvitation(static_cast<std::uint64_t>(wp));
            else pendingSteamWidgetLobby_ = static_cast<std::uint64_t>(wp);
            return 0;
        }
        ShowSettingsWindow();
        return 0;
    case change::ApplyMessage:
        change::Drain(hwnd, [this](LONG work) {
            if (exitRequested_) return;
            if (work & change::Display)
            {
                ResetWindowEdgeReveal();
                if (floatingPopupHwnd_ && IsWindow(floatingPopupHwnd_))
                {
                    CloseCollectionPopup(false);
                    CloseLuaWidgetPanel(L"", "display-change");
                }
                if (!persistentDockHosts_.empty()) CloseAllFloatingDocks();
            }
            if (work & change::Animation) ApplyAnimationPreferences(true);
            if (work & change::ReloadDesktop) ReloadItems(false);
            if (work & (change::TraySettings | change::ImmersiveColor)) SyncSystemTaskbarSettingsFromWindows();
            if (work & (change::ImmersiveColor | change::DockAppearance)) ApplyPersistentDockHostAppearance();
            if (work & (change::TraySettings | change::ImmersiveColor | change::Theme))
            {
                RefreshSystemTaskbarAppearance(false);
                if ((work & change::Theme) && !(work & (change::ImmersiveColor | change::DockAppearance)))
                    ApplyPersistentDockHostAppearance();
                if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
            }
        });
        return 0;
    case kTrayCallbackMessage:
        OnTrayCallback(lp);
        return 0;
    case WM_TIMER:
        OnTimer(wp);
        return 0;
    case kDesktopPassthroughExitMessage:
        if (desktopPassthroughIndicator_.OwnsWindow(reinterpret_cast<HWND>(wp)))
            EndDesktopPassthrough();
        return 0;
    case WM_HOTKEY:
        if (settingsWindow_ &&
            settingsWindow_->IsHotkeyCaptureActive())
        {
            settingsWindow_->CaptureRegisteredHotkey(
                LOWORD(lp), HIWORD(lp));
            return 0;
        }
        if (static_cast<int>(wp) == kQuickNavigationHotkeyId)
        {
            ToggleQuickNavigation();
            return 0;
        }
        if (static_cast<int>(wp) == kGameModeHotkeyId)
        {
            ToggleGameModeHotkey(LOWORD(lp), HIWORD(lp));
            return 0;
        }
        if (static_cast<int>(wp) == kSoftwareDesktopHotkeyId)
        {
            // Ignore stale queued shortcuts and preserve active pointer/drag
            // ownership before the ordinary toggle reloads desktop containers.
            if (generalSettings_.softwareDesktopHotkeyEnabled &&
                snowdesktop::SoftwareDesktopHotkey().Matches(LOWORD(lp), HIWORD(lp)) &&
                !mouseDown_ && !marqueeActive_ && !dragSession_.IsActive() &&
                !dragDropController_.IsTransportActive() && GetCapture() == nullptr &&
                !IsDesktopPassthroughPointerDown())
                SetSoftwareDesktopEnabled(!generalSettings_.softwareDesktopEnabled, true);
            return 0;
        }
        if (static_cast<int>(wp) ==
            kFloatingDockHotkeyId)
        {
            ToggleFloatingDock();
            return 0;
        }
        if (static_cast<int>(wp) ==
            kDesktopPassthroughHotkeyId)
        {
            ToggleDesktopPassthrough();
            return 0;
        }
        break;
    case WM_COMMAND:
        return 0;
    case WM_CLOSE:
        RequestExit();
        return 0;
    case WM_DESTROY:
        FlushScreenTime();
        UnregisterScreenTimeNotifications();
        if (gameMode_.hotkeyRegistered)
        {
            UnregisterHotKey(hwnd, kGameModeHotkeyId);
            gameMode_.hotkeyRegistered = false;
        }
        KillTimer(hwnd, kDisplayTopologyRefreshTimerId);
        snowdesktop::SoftwareDesktopHotkey().Unregister();
        if (floatingDockHotkeyHwnd_ == hwnd)
        {
            floatingDockHotkeyHwnd_ = nullptr;
            floatingDockHotkeyRegistered_ = false;
        }
        if (desktopPassthroughHotkeyHwnd_ == hwnd)
        {
            EndDesktopPassthrough(false);
            desktopPassthroughHotkeyHwnd_ = nullptr;
            desktopPassthroughHotkeyRegistered_ = false;
        }
        if (floatingDockEdgeSwipeHwnd_ == hwnd)
        {
            floatingDockEdgeSwipeHwnd_ = nullptr;
            floatingDockEdgeSwipeDetector_.Reset();
        }
        controlHwnd_ = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

namespace
{
// The full startup snapshot still runs placement, page and Dock reconciliation.
// Reuse the runtime objects only when those operations kept their model intact.
struct StartupDesktopLayout
{
    using Slot = std::tuple<std::wstring, int, int, int, int>;
    using DockPlacement = std::tuple<DockEntryType, std::wstring, bool,
        std::optional<size_t>, std::optional<DockEntrySection>>;

    template<class Entry>
    static auto SlotPlacement(const Entry& entry)
    {
        return std::tie(entry.gridCell.pageId, entry.gridCell.column, entry.gridCell.row,
            entry.gridSpan.columns, entry.gridSpan.rows);
    }

    template<class Range>
    static std::vector<Slot> Slots(const Range& entries)
    {
        std::vector<Slot> slots;
        slots.reserve(entries.size());
        for (const auto& entry : entries) slots.emplace_back(SlotPlacement(entry));
        return slots;
    }

    template<class Range>
    static bool SameSlots(const std::vector<Slot>& slots, const Range& entries)
    {
        return std::ranges::equal(slots, entries, [](const Slot& slot, const auto& entry) {
            return slot == SlotPlacement(entry);
        });
    }

    static auto DockPosition(const DockEntry& entry)
    {
        return std::tie(entry.type, entry.reference, entry.keepOnDesktop,
            entry.userOrder, entry.freeOrderSection);
    }

    static std::vector<DockPlacement> DockPlacements(const std::vector<DockEntry>& entries)
    {
        std::vector<DockPlacement> placements;
        placements.reserve(entries.size());
        for (const auto& entry : entries) placements.emplace_back(DockPosition(entry));
        return placements;
    }

    static bool SameGridPage(const GridPage& a, const GridPage& b)
    {
        const auto metrics = [](const GridPage& page) {
            return std::tie(page.id, page.monitorId, page.isPrimary, page.dpiX, page.dpiY,
                page.columns, page.rows, page.cellWidth, page.cellHeight,
                page.itemPitchWidth, page.itemPitchHeight, page.gapX, page.gapY,
                page.marginX, page.marginY, page.defaultDimensions.columns, page.defaultDimensions.rows);
        };
        return metrics(a) == metrics(b) && EqualRect(&a.bounds, &b.bounds) &&
            EqualRect(&a.workArea, &b.workArea) && EqualRect(&a.visualWorkArea, &b.visualWorkArea) &&
            EqualRect(&a.systemWorkArea, &b.systemWorkArea);
    }

    bool Matches(const std::vector<DesktopItem>& items, const std::vector<DesktopWidget>& widgets,
        const std::vector<DockEntry>& dock, const std::vector<GridPage>& pages,
        const std::vector<RECT>& areas, const std::vector<std::wstring>& pageIds) const
    {
        return itemStorage == items.data() && widgetStorage == widgets.data() &&
            savedPageIds == pageIds && std::ranges::equal(gridPages, pages, SameGridPage) &&
            std::ranges::equal(dockAreas, areas, [](const RECT& a, const RECT& b) {
                return EqualRect(&a, &b) != FALSE;
            }) && SameSlots(itemSlots, items) && SameSlots(widgetSlots, widgets) &&
            std::ranges::equal(dockPlacements, dock, [](const DockPlacement& position, const DockEntry& entry) {
                return position == DockPosition(entry);
            });
    }

    const DesktopItem* itemStorage;
    const DesktopWidget* widgetStorage;
    std::vector<Slot> itemSlots;
    std::vector<Slot> widgetSlots;
    std::vector<DockPlacement> dockPlacements;
    std::vector<GridPage> gridPages;
    std::vector<RECT> dockAreas;
    std::vector<std::wstring> savedPageIds;
};
}

/**
 * @brief 重新加载桌面项，可选择是否重新从磁盘读取布局。
 * @param reloadLayoutFromDisk 是否重新加载布局文件。
 */
void DesktopApp::ReloadItems(bool reloadLayoutFromDisk,
    snowdesktop::shell_refresh::Snapshot* snapshot)
{
    layoutReload_.Request(reloadLayoutFromDisk);
    if (!snapshot)
    {
        nextDesktopContentCheck_ = 0;
        if (!initialShellReadPending_)
        {
            BeginIconLoadGeneration();
            shellMetadataCache_ = {};
            InvalidateDockShellMetadata();
            for (auto& item : items_) item.iconState = IconState::Loading;
            for (auto& widget : widgets_)
                for (auto& entry : widget.folderEntries) entry.iconState = IconState::Loading;
        }
        RequestShellRefresh();
        if (initialShellReadPending_) StartInitialShellRead();
        return;
    }
    extern inline int SlotFromCell(const std::vector<GridPage>& pages, const GridCell& cell);
    const bool deferForDrag =
        snowdesktop::drag_input_rules::ShouldDeferModelReload(
            dragSession_.HasContext(),
            dragDropController_.IsTransportActive());
    if (shellFileOperationInFlight_ > 0 || deferForDrag || !pendingRenames_.empty())
    {
        shellReloadPending_ = true;
        shellRefreshScope_.Full();
        // OLE clears mouseDown_ before entering its nested loop, so the Shell
        // debounce timer can no longer use that field as a drag-lifetime
        // proxy. Keep one pending reload alive until both native and OLE drag
        // ownership have ended.
        if ((deferForDrag || !pendingRenames_.empty()) && hwnd_ && IsWindow(hwnd_))
        {
            SetTimer(hwnd_, kShellChangeTimerId,
                kShellChangeDebounceMs, nullptr);
        }
        return;
    }
    if (reloading_) return;
    const bool incremental = snapshot && snapshot->desktopIncremental;
    const bool desktopWasReady = desktopItemsReady_ && !initialShellReadPending_;
    snowdesktop::startup_diagnostics::Scope startup(
        incremental ? L"ReloadItems.partial" : L"ReloadItems.complete",
        initialShellReadPending_, snapshot ? snapshot->desktopItems.size() : items_.size());
    snowdesktop::startup_diagnostics::Scope model(L"ReloadItems.model");
    if (!incremental) shellRefreshRevision_.Invalidate();
    readyShellRefresh_.reset();
    ClearPopupDragTarget();
    if (hwnd_ && IsWindow(hwnd_))
        KillTimer(hwnd_, kShellChangeTimerId);
    shellReloadPending_ = false;
    shellRefreshScope_.Full();
    reloading_ = true;
    ++iconCustomizationRevision_;
    shellModelWork_.Cancel(L"icon-customization-cleanup");
    nextIconCustomizationProbe_ = 0;
    dataCleanupWorker_.Cancel();
    ULONGLONG stageStarted = GetTickCount64();
    extern inline const GridPage* FindGridPage(const std::vector<GridPage>& pages, const std::wstring& pageId);
    // A partial startup snapshot can arrive while a disk reload is queued.
    // It must consume that request by loading, never just clear its flag.
    reloadLayoutFromDisk = layoutReload_.ApplyPendingRead(
        [this] { ReloadLayoutStateFromDisk(); });
    if (!reloadLayoutFromDisk)
    {
        for (auto& widget : widgets_)
        {
            if (widget.type == DesktopWidgetType::FolderMapping)
            {
                if (!snapshot)
                    EnumerateFolderMappingEntries(widget);
                else
                {
                    if (widget.FolderSourceAddress() != widget.sourceFolderPath)
                    {
                        const auto library = snapshot->folders.find(
                            snowdesktop::shell_refresh::FolderKey(widget.FolderSourceAddress()));
                        if (library != snapshot->folders.end())
                            EnumerateFolderMappingEntries(widget, true, &library->second);
                    }
                    const auto folder = snapshot->folders.find(
                        snowdesktop::shell_refresh::FolderKey(widget.sourceFolderPath));
                    if (folder != snapshot->folders.end())
                    {
                        EnumerateFolderMappingEntries(widget, true, &folder->second);
                        if (folder->second.complete && ApplyPendingFolderPlacements(widget, widget.id, {}))
                            SaveLibraryFolderOrder(widget);
                    }
                    else if (!incremental)
                        QueueFolderRead(widget.sourceFolderPath);
                }
            }
        }
    }
    const bool tryRetainStartupItems = initialShellReadPending_ &&
        !desktopStartupPresentationPending_ && !desktopItemsReady_ && snapshot->desktopComplete &&
        !incremental && !reloadLayoutFromDisk && !layoutReload_.Pending() &&
        !initializeGridFromWindows_ && !containers_.empty() && !items_.empty() &&
        !HasPendingDesktopNewItems() && pendingLandingCaches_.empty();
    const bool retainedItems = snowdesktop::startup_diagnostics::Call(L"LoadDesktopItems", [&] {
        return LoadDesktopItems(snapshot, reloadLayoutFromDisk, tryRetainStartupItems);
    });
    if (!desktopItemsReady_ && !incremental)
    {
        // A failed initial read is not an empty desktop. Preserve the loaded
        // placement records and let the existing Shell refresh path retry.
        reloading_ = false;
        CompleteLayoutRestore(snowdesktop::SettingsActionResult::Failure(
            _LW("settings.backup.restoreLayout.commitFailed")));
        RequestShellRefresh();
        return;
    }
    const bool storageOwnershipChanged = RecoverDesktopContentReferences(!incremental);
    std::optional<StartupDesktopLayout> startupLayout;
    if (retainedItems && !storageOwnershipChanged)
        startupLayout.emplace(StartupDesktopLayout{
            items_.data(), widgets_.data(), StartupDesktopLayout::Slots(items_), StartupDesktopLayout::Slots(widgets_),
            StartupDesktopLayout::DockPlacements(dockEntries_), gridPages_, dockAreas_, savedPageIds_});
    const auto startingLayoutRevision = layoutPassRevision_;
    bool ownershipChanged = snowdesktop::desktop_membership_recovery::Reconcile(widgets_, items_, dockEntries_,
        snowdesktop::desktop_membership_recovery::NowSeconds(), !incremental);
    ownershipChanged |= storageOwnershipChanged;
    snowdesktop::startup_diagnostics::Call(L"InitializeGridFromWindows", [&] { InitializeGridFromWindows(); });
    // Revalidate against the new snapshot without losing the last confirmed
    // section/pinned identity while asynchronous Shell queries are pending.
    if (!incremental) InvalidateDockShellMetadata();
    // Enumeration alone is not deletion evidence. PruneDockShellMetadata queues
    // a separate local-file confirmation, fenced by this refresh revision.
    // The virtual Recycle Bin follows desktop enumeration directly.
    std::erase_if(dockEntries_, [this, snapshot](const DockEntry& entry) {
        if (snapshot && snapshot->desktopIncremental) return false;
        if (entry.type != DockEntryType::DesktopItem)
            return false;
        if (IsRecycleBinDockEntry(entry))
            return FindItemIndexByKey(entry.reference) == static_cast<size_t>(-1);

        return false;
    });
    PruneDockShellMetadata();
    if (!incremental) NormalizeDockRecycleBinPosition();
    RefreshCollectedKeysCache();
    if (!incremental && !generalSettings_.dockEnabled && !dockEntries_.empty())
        RestoreDockEntriesToDesktop();
    if (!incremental) ownershipChanged |= ApplyAutoCollectFileCategoryWidgets();
    if (snapshot) snapshot->modelMs = GetTickCount64() - stageStarted;
    model.Finish();
    stageStarted = GetTickCount64();
    snowdesktop::startup_diagnostics::Scope placement(L"ReloadItems.assignSlots");

    // Mark widgets as used
    const std::unordered_set<std::wstring> savedPageIds(savedPageIds_.begin(), savedPageIds_.end());
    std::unordered_set<std::wstring> usedSlots;
    if (incremental)
        for (const auto& [key, record] : layoutRecords_)
            if (record.hasGrid && FindItemIndexByKey(key) == static_cast<size_t>(-1))
                MarkGridArea(usedSlots, record.cell, record.span);
    for (const auto& w : widgets_)
        if (!IsGroupedWidget(w))
            snowdesktop::grid_occupancy::MarkWidget(usedSlots, w);

    // Mark items with valid existing positions as used; flag unslotted items
    const auto pendingNewPaths = PendingDesktopNewItemPaths();
    std::unordered_set<std::wstring> placedKeys;
    for (auto& item : items_)
    {
        if (item.name.empty()) continue;
        if (!pendingNewPaths.empty() && pendingNewPaths.contains(ToUpperInvariant(item.parsingName)))
        {
            item.gridCell = {};
            continue;
        }
        if (IsItemInAnyWidget(item)) continue;

        auto* page = item.gridCell.pageId.empty()
            ? nullptr
            : FindGridPage(gridPages_, item.gridCell.pageId);
        if (page == nullptr)
        {
            // Item belongs to a page not currently visible — mark its slots as used
            const std::wstring& pid = item.gridCell.pageId;
            if (savedPageIds.contains(pid))
            {
                const auto [columns, rows] = SavedOrDefaultPageGridDimensions(pid);
                if (item.gridCell.column >= 0 && item.gridCell.row >= 0 &&
                    item.gridCell.column + item.gridSpan.columns <= columns &&
                    item.gridCell.row + item.gridSpan.rows <= rows &&
                    !AreGridSlotsMarked(usedSlots, item.gridCell, item.gridSpan) &&
                    !placedKeys.contains(item.layoutKey))
                {
                    MarkGridArea(usedSlots, item.gridCell, item.gridSpan);
                    placedKeys.insert(item.layoutKey);
                }
            }
            continue;
        }

        if (item.largeIcon)
        {
            item.gridSpan = {std::clamp(item.largeIcon->columns, 1, page->columns), std::clamp(item.largeIcon->rows, 1, page->rows)};
            item.gridCell.column = std::clamp(item.gridCell.column, 0, page->columns - item.gridSpan.columns);
            item.gridCell.row = std::clamp(item.gridCell.row, 0, page->rows - item.gridSpan.rows);
        }
        bool validSlot = page != nullptr &&
            item.gridCell.column + item.gridSpan.columns <= page->columns &&
            item.gridCell.row + item.gridSpan.rows <= page->rows &&
            !AreGridSlotsMarked(usedSlots, item.gridCell, item.gridSpan) &&
            !placedKeys.contains(item.layoutKey);

        if (validSlot)
        {
            MarkGridArea(usedSlots, item.gridCell, item.gridSpan);
            placedKeys.insert(item.layoutKey);
        }
        else
        {
            item.gridCell = {};
            if (!item.largeIcon) item.gridSpan = {1, 1};
        }
    }

    // A transfer can coexist with a directory refresh or a newly created
    // file. Reserve its cell before allocating unrelated unslotted items.
    // Bind an actual output only by the Shell-confirmed destination.
    for (const auto& request : pendingLandingCaches_)
    {
        if (!request.active || !request.visualId || request.dockMonitor) continue;
        for (const auto& entry : request.entries)
        {
            if (entry.kind != DropLandingKind::DesktopCell || entry.cell.pageId.empty() ||
                !savedPageIds.contains(entry.cell.pageId) ||
                AreGridSlotsMarked(usedSlots, entry.cell, entry.span)) continue;
            if (!request.waitingForFiles && !entry.createdPath.empty())
            {
                const auto index = FindItemIndexByKey(entry.createdPath);
                if (index < items_.size() && items_[index].gridCell.pageId.empty() &&
                    PathsEqualInsensitive(items_[index].parsingName, entry.createdPath) &&
                    !request.existingDesktopKeys.contains(ToUpperInvariant(items_[index].layoutKey)) &&
                    !IsItemInAnyWidget(items_[index]))
                    items_[index].gridCell = entry.cell;
            }
            MarkGridArea(usedSlots, entry.cell, entry.span);
        }
    }
    const auto newItemRename = ApplyPendingNewItems(&usedSlots, &pendingNewPaths);

    // Assign free cells to unslotted items
    std::vector<DesktopItem*> unslotted;
    for (auto& item : items_)
    {
        if (!item.name.empty() && !IsItemInAnyWidget(item) && item.gridCell.pageId.empty())
            unslotted.push_back(&item);
    }

    std::sort(unslotted.begin(), unslotted.end(), [](const DesktopItem* a, const DesktopItem* b) {
        bool aDesk = !a->desktopIconClsid.empty();
        bool bDesk = !b->desktopIconClsid.empty();
        if (aDesk != bDesk) return aDesk;
        return ToUpperInvariant(a->name) < ToUpperInvariant(b->name);
    });

    // Track newly created virtual pages for overflow items
    std::unordered_map<std::wstring, int> overflowSlots;
    // Build quick-lookup of page IDs currently visible in gridPages_
    std::unordered_set<std::wstring> visiblePageIds2;
    for (const auto& gp : gridPages_)
        visiblePageIds2.insert(gp.id);

    for (auto* item : unslotted)
    {
        GridCell freeCell;
        if (TryFindFreeCell(item->gridSpan, usedSlots, freeCell))
        {
            item->gridCell = freeCell;
            MarkGridArea(usedSlots, freeCell, item->gridSpan);
            continue;
        }

        // Search all saved pages that aren't currently visible
        bool placedInSavedPage = false;
        for (const auto& pageId : savedPageIds_)
        {
            if (visiblePageIds2.count(pageId)) continue;
            const auto [columns, rows] = SavedOrDefaultPageGridDimensions(pageId);
            const int capacity = std::max(1, columns * rows);
            for (int slot = 0; slot < capacity; ++slot)
            {
                GridCell candidate;
                candidate.pageId = pageId;
                candidate.column = slot / std::max(1, rows);
                candidate.row    = slot % std::max(1, rows);
                if (candidate.column + item->gridSpan.columns <= columns &&
                    candidate.row + item->gridSpan.rows <= rows &&
                    !AreGridSlotsMarked(usedSlots, candidate, item->gridSpan))
                {
                    item->gridCell = candidate;
                    MarkGridArea(usedSlots, candidate, item->gridSpan);
                    placedInSavedPage = true;
                    break;
                }
            }
            if (placedInSavedPage) break;
        }
        if (placedInSavedPage) continue;

        // Try previously-created overflow pages
        bool placedInNewPage = false;
        for (auto& [pageId, nextSlot] : overflowSlots)
        {
            int cols = savedPageColumns_.count(pageId) ? savedPageColumns_[pageId] : 1;
            int rows = savedPageRows_.count(pageId) ? savedPageRows_[pageId] : 1;
            int capacity = std::max(1, cols * rows);
            for (int slot = nextSlot; slot < capacity; ++slot)
            {
                GridCell candidate;
                candidate.pageId = pageId;
                candidate.column = slot / std::max(1, rows);
                candidate.row    = slot % std::max(1, rows);
                if (candidate.column + item->gridSpan.columns <= cols &&
                    candidate.row + item->gridSpan.rows <= rows &&
                    !AreGridSlotsMarked(usedSlots, candidate, item->gridSpan))
                {
                    item->gridCell = candidate;
                    MarkGridArea(usedSlots, candidate, item->gridSpan);
                    nextSlot = slot + 1;
                    placedInNewPage = true;
                    break;
                }
            }
            if (placedInNewPage) break;
        }
        if (placedInNewPage) continue;

        // No space anywhere — create a new virtual page on the last monitor
        if (!gridPages_.empty())
        {
            std::vector<size_t> monitorOrder = BuildMonitorRenderOrder();
            GridPage& lastPage = gridPages_[monitorOrder.back()];

            std::wstring newPageId = GeneratePageId();
            RememberSavedPageId(newPageId);
            savedPageColumns_[newPageId] = lastPage.columns;
            savedPageRows_[newPageId]    = lastPage.rows;

            item->gridCell.pageId = newPageId;
            item->gridCell.column = 0;
            item->gridCell.row    = 0;
            if (item->largeIcon)
                item->gridSpan = {std::clamp(item->largeIcon->columns, 1, lastPage.columns), std::clamp(item->largeIcon->rows, 1, lastPage.rows)};
            MarkGridArea(usedSlots, item->gridCell, item->gridSpan);
            overflowSlots[newPageId] = 1;
        }
    }

    // Loading new files may add virtual overflow pages, while deleting files
    // may remove the last usable offset. Refresh the runtime page mapping in
    // this same reload pass instead of waiting for the next manual refresh.
    placement.Finish();
    snowdesktop::startup_diagnostics::Call(L"ApplyPageMapping", [&] { ApplyPageMapping(); });
    std::vector<std::wstring> largeIconCopies;
    const auto applyPlacements = [&](bool desktopOnly) {
        return snowdesktop::startup_diagnostics::Call(L"ApplyPendingPlacement", [&] {
            return ApplyPendingPlacement(desktopOnly, largeIconCopies);
        });
    };
    // Desktop cells can be reconciled before building the runtime tree.
    // A member placement needs the refreshed widget containers for acceptance.
    const bool placedDesktopOutputs = desktopWasReady && !reloadLayoutFromDisk &&
        !layoutReload_.Pending() && !pendingLandingCaches_.empty() && applyPlacements(true);
    const auto sameStartupLayout = [&] {
        return startupLayout && !ownershipChanged && !layoutReload_.Pending() &&
            startingLayoutRevision == layoutPassRevision_ &&
            startupLayout->Matches(items_, widgets_, dockEntries_, gridPages_, dockAreas_, savedPageIds_);
    };
    bool retainedStartupContainers = !placedDesktopOutputs && sameStartupLayout() &&
        !ApplyDesktopAutoArrange();
    if (!retainedStartupContainers)
        LayoutItems();
    if (!placedDesktopOutputs && applyPlacements(false))
    {
        retainedStartupContainers = false;
        LayoutItems();
        RequestLayoutSave();
    }
    for (const auto& key : largeIconCopies)
        RequestLargeIconAsset(FindItemIndexByKey(key));
    UpdateCutState();

    if (snapshot) snapshot->layoutMs = GetTickCount64() - stageStarted;
    stageStarted = GetTickCount64();
    if (placedDesktopOutputs)
        RequestLayoutSave(); // Persist from the settled model using the existing background save.
    else if (!layoutReload_.Pending())
        snowdesktop::startup_diagnostics::Call(L"SaveLayoutSlots", [&] { SaveLayoutSlots(); });
    if (snapshot) snapshot->saveMs = GetTickCount64() - stageStarted;
    stageStarted = GetTickCount64();
    // LayoutItems already rebuilt this partial desktop. Before handoff an
    // incomplete snapshot cannot save or prune layout data, so there is no
    // post-save model change to rebuild for this startup refresh.
    const bool preparedPartialDesktop = incremental && desktopStartupPresentationPending_ &&
        !desktopItemsReady_ && !reloadLayoutFromDisk && !layoutReload_.Pending() && largeIconCopies.empty();
    if (retainedStartupContainers)
    {
        if (sameStartupLayout())
            snowdesktop::startup_diagnostics::Call(L"ReloadItems.ReuseStartupContainers", [&] {
                // Metadata changes can affect the cached sort and active search of a retained view.
                for (auto& container : containers_)
                {
                    container->InvalidateSlots();
                    if (auto* search = dynamic_cast<ScrollingItemWidget*>(container.get()))
                        search->RefreshFolderSearch();
                }
                InvalidateDragStaticScene();
            });
        else
            LayoutItems();
    }
    else if (!placedDesktopOutputs && !preparedPartialDesktop)
        RebuildContainersAndItems();
    if (snapshot) snapshot->rebuildMs = GetTickCount64() - stageStarted;
    reloading_ = false;
    if (snapshot) ApplyFileRemovalRefresh(*snapshot);
    if (!snapshot)
        RefreshDockRunningWindows(false);
    stageStarted = GetTickCount64();
    if (widgetEngine_)
        snowdesktop::startup_diagnostics::Call(L"NotifyDesktopChanged", [&] {
            widgetEngine_->NotifyDesktopChanged("reload");
        });
    if (snapshot) snapshot->notifyMs = GetTickCount64() - stageStarted;
    InvalidateRect(hwnd_, nullptr, TRUE);
    // Also drains a disk reload performed by StartInitialShellRead. Ordinary
    // Shell refreshes must not reset an active floating Dock input session.
    if (!incremental && snapshot && snapshot->desktopComplete)
        layoutReload_.MarkCompleteModel();
    const auto synchronized = layoutReload_.ApplyAfterRebuild(
        [this] { return SynchronizeReloadedLayoutSettings(); });
    if (synchronized == snowdesktop::layout_reload::SynchronizeResult::Succeeded)
    {
        const ULONGLONG saveStarted = GetTickCount64();
        const bool saved = SaveLayoutSlots();
        if (snapshot) snapshot->saveMs += GetTickCount64() - saveStarted;
        CompleteLayoutRestore(saved
            ? snowdesktop::SettingsActionResult::Success()
            : snowdesktop::SettingsActionResult::Failure(
                  _LW("settings.backup.restoreLayout.commitFailed")));
    }
    else if (synchronized == snowdesktop::layout_reload::SynchronizeResult::Failed)
    {
        CompleteLayoutRestore(snowdesktop::SettingsActionResult::Failure(
            _LW("settings.backup.restoreLayout.commitFailed")));
    }
    if (!incremental && desktopItemsReady_ && (!snapshot || snapshot->desktopComplete) &&
        !layoutReload_.Pending() && synchronized != snowdesktop::layout_reload::SynchronizeResult::Failed)
    {
        dataCleanupHasCompleteModel_ = true;
        SynchronizeLargeIconAssets();
        ScheduleDataCleanup();
        ScheduleIconCustomizationCleanup();
    }
    if (!incremental && desktopItemsReady_ && (!snapshot || snapshot->desktopComplete))
        RefreshQuickNavigationDesktopFavoriteAddresses();
    BeginNewItemRename(newItemRename);
    if (!incremental || !ActiveDesktopContentDirectory().empty()) ContinueDockContentMigration();
}

void DesktopApp::EnqueueIconLoad(IconLoadTask task)
{
    const bool dockFolderPopupTask =
        !task.isDesktopItem &&
        task.widgetId == kDockFolderPopupWidgetId;
    if (dockFolderPopupTask && task.inlinePreviewHostId.empty() &&
        folderPreview_ && folderPreview_->inlineBounds)
    {
        task.inlinePreviewHostId = folderPreview_->hostWidgetId;
        task.popupGeneration = folderPreview_->inlineIconGeneration;
    }
    if (task.requestedSize <= 0)
    {
        if (task.isDesktopItem)
        {
            task.requestedSize = GetMaximumShellIconBitmapSize();
        }
        else
        {
            std::wstring pageId;
            if (!task.inlinePreviewHostId.empty())
            {
                const auto index = FindWidgetIndexById(task.inlinePreviewHostId);
                if (index < widgets_.size()) pageId = widgets_[index].gridCell.pageId;
            }
            else if (dockFolderPopupTask &&
                dockFolderPopupOpen_)
            {
                pageId = popupPageId_;
            }
            else
            {
                for (const auto& widget : widgets_)
                {
                    if (widget.id == task.widgetId)
                    {
                        pageId = widget.gridCell.pageId;
                        break;
                    }
                }
            }
            task.requestedSize = GetShellIconBitmapSizeForPage(pageId);
        }
    }
    {
        std::lock_guard<std::mutex> lock(iconLoaderMutex_);
        if (dockFolderPopupTask && task.inlinePreviewHostId.empty())
            task.popupGeneration =
                dockFolderPopupIconGeneration_;
        if (task.requestKey.empty())
        {
            const std::wstring& identity = task.isDesktopItem
                ? task.layoutKey : task.folderPath;
            const auto prefix = task.inlinePreviewHostId.empty()
                ? std::to_wstring(task.serial) + L"\n" +
                    (task.isDesktopItem ? L"D\n" : L"F\n") + task.widgetId + L"\n"
                : InlineFolderPreviewIconRequestPrefix(task.serial, task.inlinePreviewHostId);
            task.requestKey = prefix +
                ToUpperInvariant(identity) + L"\n" +
                (task.phase == IconLoadPhase::Phase1
                    ? L"1" : L"2") + L"\n" +
                std::to_wstring(task.requestedSize) + L"\n" +
                std::to_wstring(task.popupGeneration);
        }
        // Bulk enumeration supplies stamps directly. Rare producers such as
        // rename completion can resolve against the already-updated UI model.
        if (task.sourceStamp.empty())
        {
            if (task.isDesktopItem)
            {
                for (const auto& item : items_)
                    if (item.layoutKey == task.layoutKey)
                        { task.sourceStamp = snowdesktop::shell_icon_request::Stamp(item); break; }
            }
            else
            {
                const auto stamp = [&](const DesktopWidget& widget) {
                    if (widget.id != task.widgetId) return;
                    for (const auto& entry : widget.folderEntries)
                        if (entry.fullPath == task.folderPath)
                            { task.sourceStamp = snowdesktop::shell_icon_request::Stamp(entry); break; }
                };
                if (dockFolderPopupTask) stamp(dockFolderPopupWidget_);
                else for (const auto& widget : widgets_) stamp(widget);
            }
        }
        task.requestKey += task.sourceStamp;
        if (!iconLoaderPendingKeys_.insert(task.requestKey).second)
            return;

    }
    QueueIconTask(std::move(task));
}

namespace
{
void InvalidateIconBounds(HWND window, RECT bounds)
{
    if (!window || IsRectEmpty(&bounds)) return;
    InflateRect(&bounds, 8, 8);
    InvalidateRect(window, &bounds, FALSE);
}
}

void DesktopApp::InvalidateDesktopIconPixels(const DesktopItem& item, bool systemIconChanged)
{
    // Large cards consume a separately loaded asset. Only their Shell
    // placeholder uses this delivery, and the 3D card can project beyond its cell.
    if (!IsRectEmpty(&item.bounds) && !IsItemInAnyWidget(item))
    {
        if (!item.largeIcon && !desktopIconsHidden_)
        {
            const RECT icon = GetItemIconRect(item.bounds);
            desktopBackdropCompositor_.QueueIconPanelRecollection(icon,
                reinterpret_cast<std::uintptr_t>(&item) | 1u);
            RECT bounds = item.bounds;
            if (item.selected)
            {
                const RECT title = GetItemTextRect(item.bounds, true);
                UnionRect(&bounds, &bounds, &title);
            }
            InvalidateIconBounds(hwnd_, bounds);
        }
        else if (item.largeIcon && systemIconChanged && IsLargeIconVisible(item, lastMousePoint_, desktopIconsHidden_))
        {
            const auto runtime = largeIconRuntime_.find(item.layoutKey);
            if (runtime == largeIconRuntime_.end() || !runtime->second.asset)
            {
                RECT bounds = GetLargeIconFrameRect(item);
                const auto& config = EffectiveLargeIconConfig(item);
                if (config.effect == 1 && runtime != largeIconRuntime_.end())
                {
                    const RECT card = snowdesktop::large_icon_shape::Frame(config, bounds);
                    const auto& motion = runtime->second.motion;
                    const auto transform = snowdesktop::large_icon_transform::Resolve(
                        static_cast<float>(card.right - card.left), static_cast<float>(card.bottom - card.top),
                        motion.tiltX, motion.tiltY, static_cast<float>(config.amplitude));
                    if (transform.active)
                    {
                        const RECT projection = snowdesktop::large_icon_transform::Bounds(card, transform.matrix);
                        UnionRect(&bounds, &bounds, &projection);
                    }
                }
                InvalidateIconBounds(hwnd_, bounds);
            }
        }
    }
}

void DesktopApp::InvalidateDesktopItemIconConsumers(const DesktopItem& item, bool iconChanged, bool systemIconChanged)
{
    using snowdesktop::folder_mapping_visibility::EqualInsensitive;
    const std::wstring itemKey = item.layoutKey;
    if (iconChanged) InvalidateDesktopIconPixels(item, systemIconChanged);
    // Folder mappings own FolderEntry bitmaps. Their itemKeys are persisted
    // ordering, even when a path happens to equal this desktop item's key.
    std::unordered_set<std::wstring> affected;
    if (IsItemInAnyWidget(item)) for (const auto& source : widgets_)
    {
        if ((source.type != DesktopWidgetType::Collection && source.type != DesktopWidgetType::FileCategories) ||
            std::none_of(source.itemKeys.begin(), source.itemKeys.end(),
                [&](const auto& key) { return EqualInsensitive(key, itemKey); }))
            continue;
        affected.insert(source.id);
        const auto parent = source.type == DesktopWidgetType::Collection
            ? FindCollectionGroupIndexForChild(source.id) : FindFileGroupIndexForChild(source.id);
        if (parent < widgets_.size()) affected.insert(widgets_[parent].id);
    }
    for (const auto& id : affected)
    {
        const auto index = FindWidgetIndexById(id);
        if (index >= widgets_.size()) continue;
        const auto& owner = widgets_[index];
        // The derived entrance signature only tracks HBITMAPs. Metadata can
        // change a shortcut arrow or system placeholder with the same bitmap.
        if (iconChanged && !dockAppearanceImages_.empty())
        {
            const auto cached = dockAppearanceImages_.find(L"widget:" + id + L":" +
                std::to_wstring(snowdesktop::icon_render_rules::kMaximumSourcePixels));
            if (cached != dockAppearanceImages_.end()) cached->second.sources.clear();
        }
        const RECT frame = GetStandaloneWidgetFrameRect(owner);
        if (!IsRectEmpty(&frame))
        {
            if (HasDesktopWidgetComposition(id)) (void)QueueDesktopWidgetComposition(id);
            else InvalidateIconBounds(hwnd_, frame);
        }
    }
    if (iconChanged && std::any_of(dockEntries_.begin(), dockEntries_.end(), [&](const DockEntry& entry) {
            return entry.type == DockEntryType::DesktopItem ? EqualInsensitive(entry.reference, itemKey)
                : IsLogicalDockEntryType(entry.type) && affected.contains(entry.reference);
        }))
    {
        for (const auto& container : containers_)
            if (auto* dock = dynamic_cast<DockContainer*>(container.get()))
            {
                auto* host = FindPersistentDockHost(dock);
                if (host && host->active) InvalidateFloatingDockWindow(*host, false);
                else InvalidateIconBounds(hwnd_, dock->GetAnimationVisualBounds(true));
            }
    }
    if (const auto* popup = GetOpenPopupWidget(); popup && affected.contains(popup->id))
    {
        InvalidateCollectionPopupContent();
        InvalidateFloatingPopupWindow(false);
    }
    if (dragSession_.HasContext()) InvalidateDragStaticScene(false);
    if (quickNavigation_->open) InvalidateQuickNavigationWindow();
}

bool DesktopApp::OnIconLoaded(WPARAM /*wParam*/, LPARAM lParam)
{
    auto* result = reinterpret_cast<IconLoadResult*>(lParam);
    if (!result) return false;

    std::unique_ptr<IconLoadResult> resultGuard(result);
    std::uint64_t currentPopupGeneration = 0;
    {
        std::lock_guard<std::mutex> lock(iconLoaderMutex_);
        iconLoaderPendingKeys_.erase(result->requestKey);
        currentPopupGeneration =
            dockFolderPopupIconGeneration_;
    }
    const bool inlinePreviewResult = !result->inlinePreviewHostId.empty();
    const bool dockFolderPopupResult = !inlinePreviewResult &&
        !result->isDesktopItem &&
        result->widgetId == kDockFolderPopupWidgetId;
    if (result->serial != iconLoadSerial_ ||
        snowdesktop::popup_icon_load_rules::ShouldRejectResult(
            dockFolderPopupResult,
            result->popupGeneration,
            currentPopupGeneration))
    {
        if (result->bitmap) DeleteObject(result->bitmap);
        result->bitmap = nullptr;
        return false;
    }
    bool matched = false;
    bool folderIconPresented = true;
    DesktopItem* changedDesktopItem = nullptr;
    bool iconChanged = false;
    bool systemIconChanged = false;

    if (result->isDesktopItem)
    {
        for (auto& item : items_)
        {
            if (snowdesktop::folder_mapping_visibility::EqualInsensitive(item.layoutKey, result->layoutKey) &&
                snowdesktop::shell_icon_request::Matches(result->requestKey, item))
            {
                systemIconChanged = result->sysIconIndex >= 0 && result->sysIconIndex != item.sysIconIndex;
                const bool typeChanged = !result->typeName.empty() && result->typeName != item.typeName;
                const bool previousArrow = ShouldDrawShortcutArrow(item.isShortcut, item.isApplicationShortcut);
                const bool drewArrow = previousArrow && (item.iconBitmap || item.iconState != IconState::Loading);
                const auto& target = result->shortcutTarget;
                const bool classificationChanged = result->phase == IconLoadPhase::Shortcut &&
                    (item.isShortcut != result->isShortcut || item.isApplicationShortcut != result->isApplicationShortcut ||
                        item.shortcutTarget != target);
                const auto incomingBitmap = result->bitmap;
                snowdesktop::shell_icon_request::ApplyBitmap(item, result->phase,
                    result->bitmap, result->bitmapSize, result->iconIsMediaThumbnail, result->refinement,
                    [this](HBITMAP bitmap) { EraseD2DIconCacheForBitmap(bitmap); });
                if (incomingBitmap && item.iconBitmap == incomingBitmap)
                    WarmStyledIconBitmap(incomingBitmap, result->preparedPixels,
                        ResolveIconAppearance(item.layoutKey, item.iconIsMediaThumbnail));
                matched = true;
                if (result->sysIconIndex >= 0) item.sysIconIndex = result->sysIconIndex;
                if (!result->typeName.empty()) item.typeName = result->typeName;
                snowdesktop::shell_icon_request::ApplyPresentation(item, result->phase,
                    result->isShortcut, result->isApplicationShortcut);
                if (result->phase == IconLoadPhase::Shortcut) item.shortcutTarget = result->shortcutTarget;
                const bool arrow = ShouldDrawShortcutArrow(item.isShortcut, item.isApplicationShortcut);
                const bool drawsArrow = arrow && (item.iconBitmap || item.iconState != IconState::Loading);
                iconChanged = (incomingBitmap && item.iconBitmap == incomingBitmap) || systemIconChanged ||
                    previousArrow != arrow || drewArrow != drawsArrow;
                if (iconChanged || typeChanged || classificationChanged)
                    changedDesktopItem = &item;
                if (result->phase == IconLoadPhase::Phase1)
                {
                    IconLoadTask phase2;
                    phase2.sourceStamp = snowdesktop::shell_icon_request::Stamp(item);
                    phase2.serial = result->serial;
                    phase2.layoutKey = item.layoutKey;
                    phase2.absolutePidl.reset(ILClone(item.absolutePidl.get()));
                    phase2.sysIconIndex = item.sysIconIndex;
                    phase2.parsingName = item.parsingName;
                    phase2.isDesktopItem = true;
                    phase2.phase = IconLoadPhase::Phase2;
                    EnqueueIconLoad(std::move(phase2));
                }
                break;
            }
        }
    }
    else
    {
        auto applyFolderResult =
            [&](DesktopWidget& widget,
                bool dockFolderPopup) -> bool
        {
            if (widget.id != result->widgetId ||
                widget.sourceFolderPath.empty())
                return false;
            auto* entries = &widget.folderEntries;
            if (widget.libraryLocations)
            {
                const auto parent = std::filesystem::path(result->folderPath).parent_path().wstring();
                const auto cached = widget.inactiveLibraryFolders.find(snowdesktop::shell_refresh::FolderKey(parent));
                if (cached != widget.inactiveLibraryFolders.end()) entries = &cached->second.entries;
            }
            for (auto& entry : *entries)
            {
                if (ToUpperInvariant(entry.fullPath) == ToUpperInvariant(result->folderPath) &&
                    snowdesktop::shell_icon_request::Matches(result->requestKey, entry))
                {
                    const auto incomingBitmap = result->bitmap;
                    snowdesktop::shell_icon_request::ApplyBitmap(entry, result->phase,
                        result->bitmap, result->bitmapSize, result->iconIsMediaThumbnail, result->refinement,
                        [this](HBITMAP bitmap) { EraseD2DIconCacheForBitmap(bitmap); });
                    if (incomingBitmap && entry.iconBitmap == incomingBitmap)
                        WarmStyledIconBitmap(incomingBitmap, result->preparedPixels,
                            ResolveIconAppearance(entry.fullPath, entry.iconIsMediaThumbnail));
                    matched = true;
                    if (result->sysIconIndex >= 0) entry.sysIconIndex = result->sysIconIndex;
                    if (!result->typeName.empty()) entry.typeName = result->typeName;
                    snowdesktop::shell_icon_request::ApplyPresentation(entry, result->phase,
                        result->isShortcut, result->isApplicationShortcut);
                    if (result->phase == IconLoadPhase::Shortcut) entry.shortcutTarget = result->shortcutTarget;
                    if (result->phase == IconLoadPhase::Phase1)
                    {
                        IconLoadTask phase2;
                        phase2.sourceStamp = snowdesktop::shell_icon_request::Stamp(entry);
                        phase2.serial = result->serial;
                        phase2.widgetId = widget.id;
                        phase2.inlinePreviewHostId = result->inlinePreviewHostId;
                        phase2.popupGeneration = result->popupGeneration;
                        phase2.folderPath = entry.fullPath;
                        phase2.sysIconIndex = entry.sysIconIndex;
                        phase2.isDesktopItem = false;
                        phase2.phase = IconLoadPhase::Phase2;
                        EnqueueIconLoad(std::move(phase2));
                    }
                    if (entries != &widget.folderEntries)
                    {
                        // Hidden members still need their cache filled. Only a
                        // search that presents this result needs repainting.
                        const auto searchShowsIcon = [&](const ScrollingItemWidget* view) {
                            return view && view->IsSearchActive() && view->folderSearch_ &&
                                std::ranges::any_of(view->folderSearch_->rows, [&](const auto& row) {
                                    return row.sourceId == widget.id && row.recursive &&
                                        PathsEqualInsensitive(row.recursive->fullPath, entry.fullPath);
                                });
                        };
                        if (dockFolderPopup)
                        {
                            if (&widget == &dockFolderPopupWidget_)
                                folderIconPresented = searchShowsIcon(dockFolderPopupContainer_.get());
                            else if (const auto preview = inactiveInlineFolderPreviews_.find(result->inlinePreviewHostId);
                                preview != inactiveInlineFolderPreviews_.end())
                                folderIconPresented = searchShowsIcon(preview->second.model.view.get());
                            else
                                folderIconPresented = false;
                        }
                        else
                            folderIconPresented = std::ranges::any_of(containers_, [&](const auto& container) {
                                return searchShowsIcon(dynamic_cast<const ScrollingItemWidget*>(container.get()));
                            });
                        if (!folderIconPresented) return true;
                    }
                    if (inlinePreviewResult)
                    {
                        InvalidateDragStaticScene(false);
                        (void)QueueDesktopWidgetComposition(result->inlinePreviewHostId);
                        const auto index = FindWidgetIndexById(result->inlinePreviewHostId);
                        if (index < widgets_.size())
                        {
                            RECT dirty = GetStandaloneWidgetFrameRect(widgets_[index]);
                            if (hwnd_ && !IsRectEmpty(&dirty)) InvalidateRect(hwnd_, &dirty, FALSE);
                        }
                    }
                    else if (dockFolderPopup)
                    {
                        snowdesktop::performance::Scope trace("popup", "folder.icon.delivery");
                        // This transient entry belongs to the popup projection.
                        // A bitmap replacement does not change desktop geometry.
                        InvalidateCollectionPopupContent();
                        InvalidateDragStaticScene(false);
                        InvalidateFloatingPopupWindow(false);
                    }
                    else
                    {
                        const size_t groupIndex = FindFileGroupIndexForChild(widget.id);
                        const auto& owner = groupIndex < widgets_.size() ? widgets_[groupIndex] : widget;
                        if (&owner == GetOpenPopupWidget())
                        {
                            InvalidateCollectionPopupContent();
                            InvalidateFloatingPopupWindow(false);
                        }
                        if (widget.libraryLocations && HasDesktopWidgetComposition(owner.id))
                            (void)QueueDesktopWidgetComposition(owner.id);
                        else
                        {
                            RECT dirty = GetStandaloneWidgetFrameRect(owner);
                            if (hwnd_ && !IsRectEmpty(&dirty))
                            {
                                InflateRect(&dirty, 4, 4);
                                InvalidateRect(hwnd_, &dirty, FALSE);
                            }
                        }
                    }
                    if (quickNavigation_->open)
                        InvalidateQuickNavigationWindow();
                    return true;
                }
            }
            return false;
        };

        if (inlinePreviewResult)
        {
            const auto& host = result->inlinePreviewHostId;
            if (folderPreview_ && folderPreview_->inlineBounds &&
                folderPreview_->hostWidgetId == host &&
                folderPreview_->inlineIconGeneration == result->popupGeneration)
                applyFolderResult(dockFolderPopupWidget_, true);
            else if (auto found = inactiveInlineFolderPreviews_.find(host);
                found != inactiveInlineFolderPreviews_.end() && found->second.session &&
                found->second.session->inlineIconGeneration == result->popupGeneration)
                applyFolderResult(found->second.model.data, true);
        }
        else if (dockFolderPopupResult && dockFolderPopupOpen_)
            applyFolderResult(dockFolderPopupWidget_, true);
        else
        {
            for (auto& widget : widgets_)
            {
                if (applyFolderResult(
                        widget, false))
                    break;
            }
        }
    }

    bool membershipChanged = false;
    if (matched && folderIconPresented && !inlinePreviewResult && result->phase == IconLoadPhase::Shortcut)
    {
        if (result->isDesktopItem)
        {
            membershipChanged = ApplyAutoCollectFileCategoryWidgets();
        }
        if (membershipChanged)
        {
            LayoutItems();
            RequestLayoutSave();
            InvalidateDragStaticScene();
            InvalidateRect(hwnd_, nullptr, FALSE);
            InvalidateDockRects();
            if (quickNavigation_->open) InvalidateQuickNavigationWindow();
        }
        for (auto& container : containers_)
        {
            ScrollingItemWidget* view = dynamic_cast<ScrollingItemWidget*>(container.get());
            if (auto* group = dynamic_cast<FileGroup*>(container.get())) view = group->GetActiveSourceContainer();
            if (auto* categories = dynamic_cast<FileCategories*>(view)) categories->InvalidateCategoryCache();
            if (auto* mapping = dynamic_cast<FolderMapping*>(view)) mapping->InvalidateFilterCache();
        }
        if (auto* mapping = dynamic_cast<FolderMapping*>(dockFolderPopupContainer_.get())) mapping->InvalidateFilterCache();
        if (!result->isDesktopItem || membershipChanged)
        {
            InvalidateCollectionPopupContent();
            InvalidateFloatingPopupWindow(false);
        }
    }
    if (changedDesktopItem && !membershipChanged)
        InvalidateDesktopItemIconConsumers(*changedDesktopItem, iconChanged, systemIconChanged);
    if (!matched && result->bitmap)
        DeleteObject(result->bitmap);
    return matched;
}

/**
 * @brief 枚举桌面文件夹中的所有项，构建 DesktopItem 列表，包含图标、布局键和网格位置。
 *
 * 会依据 Windows“隐藏的项目”设置过滤隐藏项，同时过滤非桌面路径项，
 * 并为 .lnk 文件检测快捷方式箭头。
 */
