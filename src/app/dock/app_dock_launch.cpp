#include "app/app.h"
#include "dock/dock_window_rules.h"
#include "dock/dock_window_transition.h"
#include "dock/dock_window_thumbnail.h"
#include "common/utils.h"
#include "dock/dock_launch_animation.h"
#include "dock/dock_settings.h"
#include "desktop/desktop_source.h"
#include "app/navigation/quick_navigation_state.h"
#include "app/shell/shell_icon_request.h"
#include "dock_platform_helpers.h"
#include "dock_running_app_pin_rules.h"
#include "persistent_dock_host.h"
#include "diagnostics/diagnostic_log.h"
#include "settings/animation_settings.h"
#include "shell/shell_launch_execution.h"
#include "dock/dock_installed_application.h"
#include "layout/category_collection_rules.h"
#include "shell/shortcut_application_rules.h"
#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"

// Dock launch animation, item activation and application identity resolution.

bool DesktopApp::StartDockLaunchBounce(size_t itemIndex)
{
    if (!hwnd_ || !IsWindow(hwnd_) ||
        itemIndex >= items_.size() ||
        !generalSettings_.dockEnabled ||
        !HasDockLaunchAnimation() ||
        !snowdesktop::animation::RuntimeAnimationsEnabled())
        return false;

    const std::wstring key =
        DockItemWindowKey(items_[itemIndex]);
    if (key.empty())
        return false;

    const bool fixed =
        std::any_of(dockEntries_.begin(), dockEntries_.end(),
            [&](const DockEntry& entry) {
                return entry.type ==
                        DockEntryType::DesktopItem &&
                    ToUpperInvariant(entry.reference) == key;
            });
    const bool frequent = !fixed && std::ranges::any_of(containers_, [&](const auto& container) {
        const auto* dock = dynamic_cast<const DockContainer*>(container.get());
        if (!dock) return false;
        const auto layout = dock->MonitorLayout();
        if (layout.launchEffect == 0) return false;
        const auto items = GetFrequentDockItemIndices(layout, dock->GetMonitor());
        return std::ranges::find(items, itemIndex) != items.end();
    });
    if (!fixed && !frequent)
        return false;

    dockLaunchBounces_[key] = {
        snowdesktop::dock_launch_animation::
            MonotonicTimeMilliseconds(),
        false,
        nullptr
    };
    EnsureUiAnimationFrame();
    UpdateFloatingDockWindowBounds(false);
    InvalidateDockLaunchBounceRects();
    return true;
}

float DesktopApp::GetDockLaunchBounceOffset(
    size_t itemIndex, int iconSize, HMONITOR monitor) const
{
    if (itemIndex >= items_.size() || DockLayoutForMonitor(monitor).launchEffect != 1 ||
        !snowdesktop::animation::RuntimeAnimationsEnabled())
        return 0.0f;
    const auto found = dockLaunchBounces_.find(
        DockItemWindowKey(items_[itemIndex]));
    if (found == dockLaunchBounces_.end())
        return 0.0f;
    return snowdesktop::dock_launch_animation::
        OffsetPixels(
            snowdesktop::dock_launch_animation::AdvanceElapsed(
                found->second.elapsedMs,
                snowdesktop::dock_launch_animation::
                    MonotonicTimeMilliseconds() - found->second.startTimeMs,
                snowdesktop::animation::RuntimeDurationScale()),
            iconSize);
}

float DesktopApp::GetDockLaunchPulseScale(size_t itemIndex, HMONITOR monitor) const
{
    if (itemIndex >= items_.size() || DockLayoutForMonitor(monitor).launchEffect != 2 ||
        !snowdesktop::animation::RuntimeAnimationsEnabled())
        return 1.0f;
    const auto found = dockLaunchBounces_.find(
        DockItemWindowKey(items_[itemIndex]));
    if (found == dockLaunchBounces_.end())
        return 1.0f;
    return snowdesktop::dock_launch_animation::PulseScale(
        snowdesktop::dock_launch_animation::AdvanceElapsed(
            found->second.elapsedMs,
            snowdesktop::dock_launch_animation::MonotonicTimeMilliseconds() -
                found->second.startTimeMs,
            snowdesktop::animation::RuntimeDurationScale()));
}

void DesktopApp::OnDockLaunchBounceTimer()
{
    if (dockLaunchBounces_.empty())
    {
        return;
    }

    const double now =
        snowdesktop::dock_launch_animation::
            MonotonicTimeMilliseconds();

    // Include the previous frame before removing completed bounces so their
    // last translated pixels are cleared by the same coalesced paint.
    InvalidateDockLaunchBounceRects();

    if (!generalSettings_.dockEnabled || !HasDockLaunchAnimation() ||
        !snowdesktop::animation::RuntimeAnimationsEnabled())
    {
        dockLaunchBounces_.clear();
        for (const auto& container : containers_)
            if (auto* dock = dynamic_cast<DockContainer*>(container.get()))
                RequestDockAnimationPresentation(*dock);
        return;
    }

    for (auto bounce = dockLaunchBounces_.begin();
        bounce != dockLaunchBounces_.end();)
    {
        const size_t itemIndex =
            FindItemIndexByKey(bounce->first);
        const double elapsed =
            snowdesktop::dock_launch_animation::AdvanceElapsed(
                bounce->second.elapsedMs, now - bounce->second.startTimeMs,
                snowdesktop::animation::RuntimeDurationScale());
        bounce->second.elapsedMs = elapsed;
        bounce->second.startTimeMs = now;
        if (itemIndex >= items_.size() ||
            elapsed >=
                static_cast<double>(
                    snowdesktop::dock_launch_animation::
                        kMaximumDurationMs))
        {
            bounce = dockLaunchBounces_.erase(bounce);
            continue;
        }

        if (elapsed >=
                static_cast<double>(
                    snowdesktop::dock_launch_animation::
                        kMinimumDurationMs))
        {
            const bool knownRunning =
                GetDockWindowVisualState(itemIndex) !=
                    DockWindowVisualState::Closed;
            HWND foreground = GetAncestor(
                GetForegroundWindow(), GA_ROOT);
            bool launchedWindowIsForeground = false;
            if (!knownRunning &&
                foreground &&
                foreground !=
                    bounce->second.observedForeground)
            {
                bounce->second.observedForeground =
                    foreground;
                launchedWindowIsForeground =
                    DockWindowMatchesAppIdentity(
                        foreground,
                        ResolveDockAppIdentity(
                            itemIndex));
            }
            if (knownRunning ||
                launchedWindowIsForeground)
            {
                bounce->second.stopRequested = true;
            }
        }
        if (bounce->second.stopRequested &&
            snowdesktop::dock_launch_animation::
                IsRestingPoint(elapsed))
        {
            bounce = dockLaunchBounces_.erase(bounce);
            continue;
        }
        ++bounce;
    }

    // Retire the visual envelope even when the last item disappeared. The
    // item-based invalidation below has no remaining item in that case.
    for (const auto& container : containers_)
        if (auto* dock = dynamic_cast<DockContainer*>(container.get()))
            RequestDockAnimationPresentation(*dock);
    InvalidateDockLaunchBounceRects();
}

void DesktopApp::InvalidateDockLaunchBounceRects()
{
    bool invalidateFloatingDock = false;
    for (const auto& [key, _] : dockLaunchBounces_)
    {
        const size_t itemIndex = FindItemIndexByKey(key);
        if (itemIndex >= items_.size())
            continue;
        for (const auto& container : containers_)
        {
            auto* dock = dynamic_cast<DockContainer*>(
                container.get());
            if (!dock)
                continue;
            RECT dirty = dock->GetDesktopItemVisualRect(
                itemIndex, lastMousePoint_);
            if (IsRectEmptyRect(dirty))
                continue;
            const int shortSide = std::max<LONG>(
                1,
                std::min(
                    dirty.right - dirty.left,
                    dirty.bottom - dirty.top));
            const int padding = std::max(
                4,
                static_cast<int>(std::ceil(
                    static_cast<double>(shortSide) * 0.42)));
            InflateRect(&dirty, padding, padding);
            if (IsDockHostedByPersistentHost(dock))
            {
                invalidateFloatingDock = true;
            }
            else if (hwnd_ && IsWindow(hwnd_))
            {
                InvalidateRect(hwnd_, &dirty, FALSE);
            }
        }
    }
    if (invalidateFloatingDock)
        InvalidateFloatingDockWindow(false);
}

HWND DesktopApp::ShellLaunchOwnerHwnd(HWND requested) const
{
    return snowdesktop::shell_launch_process::ResolveLaunchOwner(
        requested, hwnd_, inputHwnd_);
}

bool DesktopApp::LaunchPathWithShortcutPolicy(
    HWND owner, const std::wstring& path)
{
    return snowdesktop::ShellLaunchWorker::ExecuteInteractive(
        ShellLaunchOwnerHwnd(owner), path, nullptr);
}

namespace
{
using snowdesktop::dock_window_thumbnail::WindowIdentity;

const DockRunningAppInfo* DockRunningAppAtPoint(const DockContainer& dock, POINT point,
    const std::vector<DockRunningAppInfo>& apps)
{
    const auto* item = dock.RunningItemAtPoint(point);
    if (!item || item->GetRunningIndex() >= apps.size()) return nullptr;
    const auto& app = apps[item->GetRunningIndex()];
    return item->GetIdentityKey() == app.identityKey ? &app : nullptr;
}

WindowIdentity MinimizedDockThumbnailIdentity(const DockRunningAppInfo& app)
{
    if (!app.minimizedThumbnail || !IsIconic(app.window)) return {};
    const auto identity = WindowIdentity::Capture(app.window);
    return identity.IsCurrent() && identity.Key() == app.identityKey ? identity : WindowIdentity{};
}

std::wstring DockRunningApplicationLaunchPath(const DockRunningAppInfo& app)
{
    auto appId = app.appUserModelId;
    if (appId.empty() && app.window)
    {
        DWORD processId = 0;
        GetWindowThreadProcessId(app.window, &processId);
        appId = QueryDockProcessAppUserModelId(processId);
    }
    if (snowdesktop::dock_app_identity_rules::IsPackagedAppId(appId) ||
        (app.executablePath.empty() && !appId.empty()))
        return L"shell:AppsFolder\\" + appId;
    return app.executablePath;
}

bool IsDockApplicationLaunchItem(const DesktopItem& item)
{
    if (item.parsingName.empty() || !item.desktopIconClsid.empty()) return false;
    return snowdesktop::category_collection_rules::IsProgramItem(
        PathFindExtensionW(item.parsingName.c_str()), item.isApplicationShortcut, {}, item.shortcutTarget) ||
        snowdesktop::shortcut_application_rules::LooksLikeApplicationsParsingName(item.parsingName);
}
}

std::optional<DesktopApp::DockMiddleClickEntry> DesktopApp::DockMiddleClickEntryAtPoint(
    const DockContainer& dock, POINT point) const
{
    if (dock.IsSearchPoint(point)) return DockMiddleClickEntry{DockEntryType::QuickSearch, {}};
    if (const auto* hit = dock.EntryAtPoint(point); hit && hit->GetEntryIndex() < dockEntries_.size())
    {
        const auto& entry = dockEntries_[hit->GetEntryIndex()];
        if (IsWidgetDockEntryType(entry.type) || IsRecycleBinDockEntry(entry))
            return DockMiddleClickEntry{entry.type, entry.reference};
        if (entry.type == DockEntryType::DesktopItem)
        {
            const size_t index = FindItemIndexByKey(entry.reference);
            if ((index < items_.size() &&
                    (IsDockApplicationLaunchItem(items_[index]) || items_[index].shortcutTarget.directory)) ||
                IsFolderDockEntry(entry))
                return DockMiddleClickEntry{entry.type, entry.reference};
        }
        return std::nullopt;
    }
    if (const auto* frequent = dock.FrequentItemAtPoint(point))
    {
        const size_t index = frequent->GetItemIndex();
        if (index < items_.size() && IsDockApplicationLaunchItem(items_[index]))
            return DockMiddleClickEntry{DockEntryType::DesktopItem, items_[index].layoutKey};
    }
    return std::nullopt;
}

void DesktopApp::OpenDockMiddleClickEntry(const DockMiddleClickEntry& entry, POINT point)
{
    const auto& [type, reference] = entry;
    if (type == DockEntryType::QuickSearch)
    {
        OpenQuickNavigation(QuickNavigationInvocationSource::DockSearch,
            POINT{point.x + virtualLeft_, point.y + virtualTop_});
        return;
    }
    if (type == DockEntryType::DesktopItem)
    {
        if (IsRecycleBinDockEntry({type, reference}))
        {
            LaunchPathWithShortcutPolicy(nullptr, std::wstring(L"shell:::") + kDesktopIconClsidRecycleBin);
            return;
        }
        const size_t index = FindItemIndexByKey(reference);
        if (index < items_.size())
            LaunchDesktopItem(index, IsDockApplicationLaunchItem(items_[index]), false);
        else if (const auto folder = ResolveDockFolderTarget({type, reference}); folder)
            LaunchPathWithShortcutPolicy(nullptr, folder.path);
        return;
    }

    const size_t widgetIndex = FindWidgetIndexById(reference);
    if (widgetIndex >= widgets_.size()) return;
    if (type == DockEntryType::FolderMapping)
    {
        const auto& path = widgets_[widgetIndex].sourceFolderPath;
        if (!path.empty())
            LaunchPathWithShortcutPolicy(nullptr, path);
        else if (const auto hit = std::ranges::find_if(dockEntries_, [&](const DockEntry& candidate) {
            return candidate.type == type && candidate.reference == reference;
        }); hit != dockEntries_.end())
            OpenDockFolderPopupAt(static_cast<size_t>(hit - dockEntries_.begin()), point);
        return;
    }
    if (type == DockEntryType::DesktopFiles)
    {
        const auto path = snowdesktop::desktop_source::Directory();
        if (!path.empty() && LaunchPathWithShortcutPolicy(nullptr, path)) return;
    }
    if (IsLuaPanelHostedByFloatingWindow() && !luaWidgetPanelRequest_.modal &&
        luaWidgetPanelRequest_.dismissOnOutside)
    {
        pendingLuaWidgetPanelOpen_.reset();
        CloseLuaWidgetPanel({}, "dock-middle-collection");
    }
    OpenCollectionPopupAt(widgetIndex, point);
}

void DesktopApp::BeginDockMiddleClick(DockContainer& dock, POINT point, WPARAM buttons)
{
    if (HasActiveContextMenuSession() || dragSession_.HasContext() ||
        dragDropController_.IsTransportActive() || snowdesktop::touch_input::routingTouch ||
        (buttons & (MK_LBUTTON | MK_RBUTTON))) return;

    std::wstring runningKey;
    auto entry = DockMiddleClickEntryAtPoint(dock, point);
    HWND thumbnailWindow = nullptr;
    if (!entry)
    {
        const auto* running = DockRunningAppAtPoint(dock, point, dockUnpinnedRunningApps_);
        if (!running || running->identityKey.empty()) return;
        if (running->minimizedThumbnail)
        {
            if (dockSettings_.minimizeWindowsIntoApplicationIcon ||
                !MinimizedDockThumbnailIdentity(*running).window || IsDockWindowClosePending(running->window))
                return;
            thumbnailWindow = running->window;
        }
        runningKey = running->identityKey;
    }

    const auto* host = FindPersistentDockHost(&dock);
    const HWND capture = host && IsDockHostedByPersistentHost(&dock) ? host->hwnd : hwnd_;
    snowdesktop::private_pointer::SetPointerCapture(capture);
    if (snowdesktop::private_pointer::Capture() != capture) return;
    // Validate the pressed identity again on release after any Dock relayout.
    middleButtonWidgetMove_ = true;
    dockPressedContainer_ = &dock;
    dockPressedRunningAppKey_ = std::move(runningKey);
    dockPressedMiddleClickEntry_ = std::move(entry);
    dockPressedTargetWindow_ = thumbnailWindow;
}

void DesktopApp::FinishDockMiddleClick(POINT point, WPARAM buttons)
{
    const bool hasCapture = IsOwnedPointerCaptureWindow(snowdesktop::private_pointer::Capture());
    const auto* dock = hasCapture && !(buttons & (MK_LBUTTON | MK_RBUTTON))
        ? GetDockContainerAtPoint(point) : nullptr;
    WindowIdentity thumbnail;
    std::optional<DockMiddleClickEntry> entry;
    std::wstring runningLaunchPath;
    if (dock && dock == dockPressedContainer_)
    {
        if (dockPressedMiddleClickEntry_)
        {
            if (DockMiddleClickEntryAtPoint(*dock, point) == dockPressedMiddleClickEntry_)
                entry = std::move(dockPressedMiddleClickEntry_);
        }
        else if (const auto* running = DockRunningAppAtPoint(*dock, point, dockUnpinnedRunningApps_);
            running && running->identityKey == dockPressedRunningAppKey_)
        {
            if (dockPressedTargetWindow_)
            {
                if (running->window == dockPressedTargetWindow_ && !dockSettings_.minimizeWindowsIntoApplicationIcon)
                    thumbnail = MinimizedDockThumbnailIdentity(*running);
            }
            else if (!running->minimizedThumbnail)
                runningLaunchPath = DockRunningApplicationLaunchPath(*running);
        }
    }
    middleButtonWidgetMove_ = false;
    ClearDockPressedState();
    if (hasCapture) ReleaseCapturePreservingPointerState();

    const bool opensDockTarget = !runningLaunchPath.empty() ||
        (entry && entry->first != DockEntryType::QuickSearch);
    if (opensDockTarget && quickNavigation_->open) CloseQuickNavigation(false);

    if (entry)
        OpenDockMiddleClickEntry(*entry, point);
    else if (!runningLaunchPath.empty())
    {
        DismissDockWindowPreviewUntilLeave();
        LaunchPathWithShortcutPolicy(nullptr, runningLaunchPath);
    }
    else if (thumbnail.IsCurrent() && IsIconic(thumbnail.window) && !IsDockWindowClosePending(thumbnail.window))
        CloseDockWindowFromPreview(thumbnail.window);
}

bool DesktopApp::LaunchDesktopItem(
    size_t itemIndex, bool animateDockLaunch, bool allowDockTray)
{
    if (itemIndex >= items_.size() || items_[itemIndex].parsingName.empty())
        return false;
    if (animateDockLaunch && allowDockTray &&
        TryActivateDockTray(ResolveDockAppIdentity(itemIndex), itemIndex)) return true;
    if (animateDockLaunch)
    {
        const DockAppIdentity identity =
            ResolveDockAppIdentity(itemIndex);
        if (snowdesktop::dock_window_rules::
                ShouldSuppressDockWindowCommand(
                    IsDockAppClosePending(identity)))
            return false;
    }
    if (dockWindowTransition_ &&
        dockWindowTransition_->IsActive())
    {
        dockWindowTransition_->Cancel();
    }
    if (animateDockLaunch)
        DismissDockWindowPreviewUntilLeave();
    const bool wasClosed =
        GetDockWindowVisualState(itemIndex) ==
            DockWindowVisualState::Closed;
    const DesktopItem& item = items_[itemIndex];
    // Resolve shortcuts and invoke Shell handlers in a separate process.
    // Even a worker-thread loader-lock deadlock can poison the whole host;
    // one helper per launch also keeps later opens out of a blocked queue.
    const bool launchAccepted =
        snowdesktop::ShellLaunchWorker::ExecuteInteractive(
            ShellLaunchOwnerHwnd(), item.parsingName,
            item.absolutePidl.get());
    if (!launchAccepted)
        return false;
    RecordDockItemUsage(itemIndex);
    if (animateDockLaunch && wasClosed)
        StartDockLaunchBounce(itemIndex);
    return true;
}

DockAppIdentity DesktopApp::ResolveDockAppIdentity(size_t itemIndex, bool* pending)
{
    if (pending) *pending = false;
    if (itemIndex >= items_.size()) return {};
    const DesktopItem& item = items_[itemIndex];
    const std::wstring key = DockItemWindowKey(item);
    if (key.empty() || item.parsingName.empty() || !item.desktopIconClsid.empty())
        return {};

    const auto path = item.parsingName;
    const auto cacheKey = snowdesktop::dock_refresh_cache::SourceKey(key, path);
    const auto stamp = snowdesktop::shell_icon_request::Stamp(item);
    const auto cached = dockAppIdentityCache_.Read(cacheKey, stamp);
    if (pending) *pending = !cached.fresh && !cached.sameSourceVersion;
    if (cached.fresh) return cached.value.value_or(DockAppIdentity{});

    const ULONGLONG queuedAt = GetTickCount64();
    dockIdentityWork_.Submit(L"dock-identity:" + cacheKey + L"\n" + std::to_wstring(cached.ticket),
        [path] { return ReadDockAppIdentity(path); },
        [this, key, cacheKey, path, stamp, queuedAt, ticket = cached.ticket](DockAppIdentity identity) {
            const auto current = std::find_if(items_.begin(), items_.end(), [&](const auto& item) {
                return DockItemWindowKey(item) == key && item.parsingName == path;
            });
            if (current == items_.end() || snowdesktop::shell_icon_request::Stamp(*current) != stamp) return;
            if (!dockAppIdentityCache_.Publish(cacheKey, ticket, std::move(identity))) return;
            wchar_t diagnostic[512]{};
            swprintf_s(diagnostic, L"Dock identity ready: item=%ls elapsed=%llu ms",
                PathFindFileNameW(path.c_str()), GetTickCount64() - queuedAt);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, diagnostic, DiagnosticLogLevel::Debug);
            dockRunningWindowsRefreshTick_ = 0;
        }, hwnd_, kBackgroundShellReadyMessage);
    return cached.value.value_or(DockAppIdentity{});
}

DockAppIdentity DesktopApp::ReadDockAppIdentity(const std::wstring& path)
{
    DockAppIdentity identity;
    identity.sourceParsingName = path;
    const wchar_t* extension = PathFindExtensionW(path.c_str());
    if (extension && _wcsicmp(extension, L".exe") == 0)
    {
        identity.kind = DockAppIdentityKind::Executable;
        identity.executablePath = NormalizeDockExecutablePath(path);
    }
    else if (extension && _wcsicmp(extension, L".url") == 0)
    {
        identity.steamAppId = ParseDockSteamAppId(path);
        if (!identity.steamAppId.empty())
        {
            identity.kind = DockAppIdentityKind::Steam;
            identity.appUserModelId = L"STEAM://RUNGAMEID/" + identity.steamAppId;
            identity.steamInstallDirectory =
                FindDockSteamAppInstallDirectory(identity.steamAppId);
        }
    }
    else if (extension && _wcsicmp(extension, L".lnk") == 0)
    {
        ComPtr<IShellLinkW> shellLink;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&shellLink))) && shellLink)
        {
            ComPtr<IPersistFile> persistFile;
            if (SUCCEEDED(shellLink.As(&persistFile)) &&
                SUCCEEDED(persistFile->Load(path.c_str(), STGM_READ)))
            {
                wchar_t target[32768]{};
                if (SUCCEEDED(shellLink->GetPath(target,
                        static_cast<int>(std::size(target)), nullptr, 0)) && target[0])
                {
                    const wchar_t* targetExtension = PathFindExtensionW(target);
                    if (targetExtension && _wcsicmp(targetExtension, L".exe") == 0)
                    {
                        wchar_t arguments[32768]{};
                        if (snowdesktop::shortcut_application_rules::IsExplorerExecutable(target) &&
                            (FAILED(shellLink->GetArguments(arguments,
                                static_cast<int>(std::size(arguments)))) ||
                             !snowdesktop::shortcut_application_rules::Trim(arguments).empty()))
                            return identity;
                        identity.kind = DockAppIdentityKind::Executable;
                        identity.executablePath = NormalizeDockExecutablePath(target);
                    }
                }

                // Squirrel EXE shortcuts identify a stable launcher whose
                // short-lived process may be gone before window discovery.
                ComPtr<IPropertyStore> propertyStore;
                if (SUCCEEDED(shellLink.As(&propertyStore)))
                    identity.appUserModelId = ReadDockAppUserModelId(propertyStore.Get());
                if (identity.appUserModelId.empty())
                    identity.appUserModelId = ToUpperInvariant(ReadDockShellItemStringProperty(
                        path, PKEY_AppUserModel_ID));

                if (identity.kind != DockAppIdentityKind::Executable)
                {
                    std::wstring targetParsingPath;
                    if (propertyStore)
                        targetParsingPath = ReadDockStringProperty(
                            propertyStore.Get(), PKEY_Link_TargetParsingPath);
                    if (targetParsingPath.empty())
                        targetParsingPath = ReadDockShellItemStringProperty(
                            path, PKEY_Link_TargetParsingPath);

                    const bool looksLikeAppUserModelId = !targetParsingPath.empty() &&
                        targetParsingPath.find(L'\\') == std::wstring::npos &&
                        targetParsingPath.find(L'/') == std::wstring::npos &&
                        targetParsingPath.find(L':') == std::wstring::npos;
                    if (looksLikeAppUserModelId && (!target[0] ||
                        snowdesktop::dock_app_identity_rules::IsPackagedAppId(targetParsingPath)))
                    {
                        identity.kind = DockAppIdentityKind::Applications;
                        identity.appUserModelId = ToUpperInvariant(targetParsingPath);
                        // A packaged link already names the exact application.
                        // Querying its AppsFolder argument/executable providers
                        // before publishing adds no matching information.
                        if (snowdesktop::dock_app_identity_rules::IsPackagedAppId(identity.appUserModelId))
                            return identity;
                    }
                }

                if (identity.kind != DockAppIdentityKind::Executable)
                {
                    PIDLIST_ABSOLUTE targetPidl = nullptr;
                    if (SUCCEEDED(shellLink->GetIDList(&targetPidl)) && targetPidl)
                    {
                        // AppsFolder links for desktop applications may expose
                        // only an application ID through IShellLink::GetPath.
                        // Resolve their registered executable on this Shell
                        // worker so the pin still tracks windows without IDs.
                        const auto application = snowdesktop::dock_running_app_pin::
                            ReadApplicationIdentity(targetPidl);
                        if (!application.executablePath.empty() &&
                            !(snowdesktop::shortcut_application_rules::IsExplorerExecutable(
                                application.executablePath) &&
                              !snowdesktop::shortcut_application_rules::Trim(application.arguments).empty()))
                        {
                            identity.kind = DockAppIdentityKind::Executable;
                            identity.executablePath = NormalizeDockExecutablePath(
                                application.executablePath);
                        }
                        if (identity.appUserModelId.empty())
                            identity.appUserModelId = ToUpperInvariant(
                                application.appUserModelId);
                        PWSTR parsingName = nullptr;
                        if (identity.kind != DockAppIdentityKind::Executable &&
                            SUCCEEDED(SHGetNameFromIDList(targetPidl,
                                SIGDN_DESKTOPABSOLUTEPARSING, &parsingName)) && parsingName)
                        {
                            const std::wstring targetName(parsingName);
                            const std::wstring upper = ToUpperInvariant(targetName);
                            const size_t appsFolder = upper.find(L"APPSFOLDER\\");
                            if (appsFolder != std::wstring::npos)
                            {
                                identity.kind = DockAppIdentityKind::Applications;
                                identity.appUserModelId = ToUpperInvariant(targetName.substr(
                                    appsFolder + std::wstring(L"APPSFOLDER\\").size()));
                            }
                            else if (IsApplicationsShellLinkTarget(
                                    shellLink.Get(), path))
                            {
                                identity.kind = DockAppIdentityKind::Applications;
                                if (identity.appUserModelId.empty())
                                    identity.appUserModelId = upper;
                            }
                        }
                        if (parsingName) CoTaskMemFree(parsingName);
                        CoTaskMemFree(targetPidl);
                    }
                }
            }
        }
    }

    if (identity.kind == DockAppIdentityKind::Executable)
        identity.validatedPayloadPaths = snowdesktop::dock_app_identity_rules::ResolveInstalledExecutables(identity.executablePath);
    return identity;
}
