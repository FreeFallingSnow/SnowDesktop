#include "app/app.h"
#include "desktop/desktop_icon_settings.h"
#include "dock/dock_appbar.h"
#include "dock/dock_settings.h"
#include "diagnostics/diagnostic_log.h"
#include "app/shell/icon_load_task.h"
#include "common/utils.h"
#include "shell/shell_item_visibility.h"
#include "desktop/desktop_source.h"
#include "shell_icon_request.h"
#include "app/lifecycle/startup_diagnostics.h"
#include "shell/shell_call_diagnostics.h"
#include "diagnostics/performance_trace.h"
#include "platform/explorer_shell_launch.h"

#include "desktop/desktop_namespace_registry.h"

namespace shellCalls = snowdesktop::shell_call_diagnostics;

// Shell desktop enumeration and display-topology refresh.

static bool ReadDesktopSource(
    const std::unordered_map<std::wstring, bool>& visibility,
    bool showHiddenItems, std::vector<DesktopItem>& items,
    snowdesktop::shell_refresh::MetadataCache* cache, bool simulated,
    const std::function<void(const DesktopItem&)>& publish = {},
    const std::wstring& directory = {})
{
    using namespace snowdesktop::shell_refresh;
    shellCalls::Context trace(directory.empty() ? L"desktop.full" : L"desktop.local", directory);
    ComPtr<IShellFolder> desktopFolder;
    HRESULT hr = shellCalls::Call(L"Setup.SHGetDesktopFolder", [&] {
        return SHGetDesktopFolder(&desktopFolder);
    });
    if (FAILED(hr) || !desktopFolder) return false;
    LPITEMIDLIST raw = nullptr;
    hr = shellCalls::Call(L"Setup.SHGetSpecialFolderLocation", [&] {
        return SHGetSpecialFolderLocation(nullptr, CSIDL_DESKTOP, &raw);
    });
    if (FAILED(hr) || !raw) return false;
    Pidl desktopPidl(raw);
    const bool fileSystemSource = simulated || !directory.empty();
    const bool basicMetadata = !directory.empty();
    if (fileSystemSource)
    {
        PIDLIST_ABSOLUTE folderId = nullptr;
        const auto source = simulated ? snowdesktop::desktop_source::Directory() : directory;
        hr = shellCalls::Call(
            L"Setup.SHParseDisplayName",
            [&] {
                return SHParseDisplayName(source.c_str(), nullptr, &folderId, 0, nullptr);
            },
            source);
        if (FAILED(hr)) return false;
        desktopPidl.reset(folderId);
        ComPtr<IShellFolder> folder;
        hr = shellCalls::Call(L"Setup.BindToObject", [&] {
            return desktopFolder->BindToObject(folderId, nullptr, IID_PPV_ARGS(&folder));
        });
        if (FAILED(hr)) return false;
        desktopFolder = std::move(folder);
    }

    wchar_t userDesktopPath[MAX_PATH]{};
    wchar_t commonDesktopPath[MAX_PATH]{};
    wchar_t userProfilePath[MAX_PATH]{};
    shellCalls::Call(L"Setup.SpecialFolderPath.UserDesktop", [&] {
        return SHGetSpecialFolderPathW(nullptr, userDesktopPath, CSIDL_DESKTOPDIRECTORY, FALSE);
    });
    shellCalls::Call(L"Setup.SpecialFolderPath.CommonDesktop", [&] {
        return SHGetSpecialFolderPathW(nullptr, commonDesktopPath, CSIDL_COMMON_DESKTOPDIRECTORY,
                                       FALSE);
    });
    shellCalls::Call(L"Setup.SpecialFolderPath.Profile", [&] {
        return SHGetSpecialFolderPathW(nullptr, userProfilePath, CSIDL_PROFILE, FALSE);
    });
    size_t userDesktopLen = wcslen(userDesktopPath);
    size_t commonDesktopLen = wcslen(commonDesktopPath);
    const auto namespaceRegistrations =
        fileSystemSource ? std::vector<snowdesktop::DesktopNamespaceRegistration>{}
                         : shellCalls::Call(L"Setup.LoadNamespaceRegistrations", [&] {
                               return snowdesktop::LoadDesktopNamespaceRegistrations();
                           });

    SHCONTF enumFlags = SHCONTF_FOLDERS | SHCONTF_NONFOLDERS;
    if (showHiddenItems)
        enumFlags = static_cast<SHCONTF>(enumFlags | SHCONTF_INCLUDEHIDDEN);

    ComPtr<IEnumIDList> enumerator;
    hr = snowdesktop::startup_diagnostics::Call(L"Shell.EnumObjects", [&] {
        return shellCalls::Call(L"Enum.EnumObjects", [&] {
            return desktopFolder->EnumObjects(nullptr, enumFlags, &enumerator);
        });
    });
    if (FAILED(hr)) return false;
    if (!enumerator) return true;

    PITEMID_CHILD child = nullptr;
    ULONG fetched = 0;
    std::unordered_set<std::wstring> seenKeys;
    std::unordered_set<std::wstring> seenMetadata;
    HRESULT next = S_OK;
    for (size_t ordinal = 1;; ++ordinal)
    {
        trace.SetItem(ordinal);
        next = shellCalls::Call(L"Enum.Next", [&] {
            return enumerator->Next(1, &child, &fetched);
        });
        if (next != S_OK)
            break;
        PIDLIST_ABSOLUTE absolute = ILCombine(desktopPidl.get(), child);
        if (!absolute) { ILFree(child); continue; }

        // Get parsing name (used for CLSID detection)
        std::wstring parsingName = shellCalls::Call(L"Item.GetDisplayName.Parsing", [&] {
            return StrRetToString(desktopFolder.Get(), reinterpret_cast<PCUITEMID_CHILD>(child),
                                  SHGDN_FORPARSING);
        });

        // Get file system path
        wchar_t itemPath[MAX_PATH]{};
        std::wstring itemPathStr;
        if (shellCalls::Call(
                L"Item.SHGetPathFromIDList",
                [&] {
                    return SHGetPathFromIDListW(absolute, itemPath);
                },
                parsingName) &&
            itemPath[0])
            itemPathStr = itemPath;

        if (snowdesktop::shell_item_visibility::
                IsAlwaysHidden(
                    itemPathStr.empty()
                        ? parsingName
                        : itemPathStr) ||
            snowdesktop::shell_item_visibility::FileNameOf(itemPathStr).starts_with(L".SnowDesktopDock-{"))
        {
            ILFree(absolute);
            ILFree(child);
            continue;
        }

        bool registeredNamespaceVisibleByDefault = false;
        std::wstring clsid = shellCalls::Call(
            L"Item.ResolveClsid",
            [&] {
                return ResolveDesktopIconClsid(parsingName, itemPathStr, userProfilePath);
            },
            parsingName);
        if (clsid.empty())
        {
            clsid = shellCalls::Call(
                L"Item.ResolveRegisteredClsid",
                [&] {
                    return snowdesktop::ResolveRegisteredDesktopNamespaceClsid(
                        absolute, itemPathStr, namespaceRegistrations,
                        &registeredNamespaceVisibleByDefault);
                },
                parsingName);
        }
        if (simulated) clsid.clear();
        bool isDesktopIcon = !clsid.empty();
        if (snowdesktop::debug_profile::Enabled() && !fileSystemSource && !isDesktopIcon)
        { ILFree(absolute); ILFree(child); continue; }

        // Standard desktop icons use the Explorer visibility registry. Other
        // entries, including third-party namespace aliases, still obey their
        // Shell hidden/non-enumerated attributes.
        WIN32_FILE_ATTRIBUTE_DATA fileAttributes{};
        const bool hasAttributes =
            !parsingName.empty() &&
            shellCalls::Call(
                L"Item.GetFileAttributesEx",
                [&] {
                    return GetFileAttributesExW(parsingName.c_str(), GetFileExInfoStandard,
                                                &fileAttributes);
                },
                parsingName);
        if (basicMetadata && hasAttributes && !showHiddenItems &&
            (fileAttributes.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN))
        { ILFree(absolute); ILFree(child); continue; }
        if (!basicMetadata && !snowdesktop::IsStandardDesktopIconClsid(clsid))
        {
            SFGAOF attrs = SFGAO_HIDDEN | SFGAO_NONENUMERATED;
            LPCITEMIDLIST childConst = child;
            if (SUCCEEDED(shellCalls::Call(
                    L"Item.GetAttributesOf",
                    [&] {
                        return desktopFolder->GetAttributesOf(1, &childConst, &attrs);
                    },
                    parsingName)))
            {
                if ((attrs & SFGAO_NONENUMERATED) ||
                    (!showHiddenItems && (attrs & SFGAO_HIDDEN)))
                { ILFree(absolute); ILFree(child); continue; }
            }
        }

        // Check visibility (applies to all items)
        if (!IsVisibleByDesktopIconSettings(
                clsid, visibility,
                registeredNamespaceVisibleByDefault))
        { ILFree(absolute); ILFree(child); continue; }

        // Only the aggregate Shell namespace needs this filter. An explicit
        // desktop source already enumerates the children of its own folder.
        if (!fileSystemSource && !isDesktopIcon && !itemPathStr.empty())
        {
            bool underUser = itemPathStr.size() > userDesktopLen &&
                _wcsnicmp(itemPathStr.c_str(), userDesktopPath, userDesktopLen) == 0 &&
                itemPathStr[userDesktopLen] == L'\\';
            bool underCommon = itemPathStr.size() > commonDesktopLen &&
                _wcsnicmp(itemPathStr.c_str(), commonDesktopPath, commonDesktopLen) == 0 &&
                itemPathStr[commonDesktopLen] == L'\\';
            if (!underUser && !underCommon)
            { ILFree(absolute); ILFree(child); continue; }
        }

        // Enumerate membership every time, but do not repeatedly ask Shell
        // extensions to resolve unchanged shortcut icons and display metadata.
        const auto stamp = FileStamp::From(fileAttributes);
        const auto metadataKey = ToUpperInvariant(parsingName);
        const auto info = ReadDesktopMetadata(basicMetadata, parsingName,
            metadataKey, stamp, hasAttributes, cache, seenMetadata,
            [absolute, &parsingName](SHFILEINFOW& value) {
                const auto started = GetTickCount64();
                const bool success =
                    shellCalls::Call(
                        L"Item.SHGetFileInfo.Metadata",
                        [&] {
                            return SHGetFileInfoW(reinterpret_cast<LPCWSTR>(absolute), 0, &value,
                                                  sizeof(value),
                                                  SHGFI_PIDL | SHGFI_SYSICONINDEX |
                                                      SHGFI_DISPLAYNAME | SHGFI_TYPENAME);
                        },
                        parsingName) != 0;
                const auto elapsed = GetTickCount64() - started;
                if (elapsed >= 250 && snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Shell))
                {
                    const auto message = L"Shell desktop metadata slow: elapsed_ms=" +
                        std::to_wstring(elapsed) + L" path=" + parsingName;
                    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell, message.c_str());
                }
                return success;
            });

        DesktopItem item;
        item.absolutePidl.reset(absolute);
        item.childPidl.reset(reinterpret_cast<PIDLIST_ABSOLUTE>(child));
        item.parsingName = std::move(parsingName);
        item.desktopIconClsid = std::move(clsid);
        item.name = basicMetadata ? LocalDesktopDisplayName(item.parsingName,
                        hasAttributes && (fileAttributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    : info.szDisplayName[0]
                        ? info.szDisplayName
                        : shellCalls::Call(
                              L"Item.GetDisplayName.Normal",
                              [&] {
                                  return StrRetToString(
                                      desktopFolder.Get(),
                                      reinterpret_cast<PCUITEMID_CHILD>(item.childPidl.get()),
                                      SHGDN_NORMAL);
                              },
                              item.parsingName);
        if (item.desktopIconClsid.empty())
            item.name = snowdesktop::shell_item_display_name::ForPath(
                item.parsingName, item.name,
                hasAttributes && (fileAttributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY));
        item.typeName = info.szTypeName;
        if (hasAttributes)
        {
            item.modifiedTime = fileAttributes.ftLastWriteTime;
            if ((fileAttributes.dwFileAttributes &
                    FILE_ATTRIBUTE_DIRECTORY) == 0)
            {
                item.fileSize =
                    (static_cast<std::uint64_t>(
                        fileAttributes.nFileSizeHigh) << 32) |
                    static_cast<std::uint64_t>(
                        fileAttributes.nFileSizeLow);
            }
        }
        item.sysIconIndex = info.iIcon;
        item.layoutKey = ToUpperInvariant(!item.desktopIconClsid.empty()
            ? item.desktopIconClsid : !itemPathStr.empty()
                ? itemPathStr : item.parsingName);

        if (fileSystemSource)
            item.childPidl.reset(ILCloneFull(item.absolutePidl.get()));

        if (!seenKeys.insert(item.layoutKey).second)
            continue; // The local item owns both PIDLs, including duplicates.
        if (publish)
            shellCalls::Call(
                L"Item.Publish",
                [&] {
                    publish(item);
                },
                item.parsingName);
        items.push_back(std::move(item));
    }
    if (cache && SUCCEEDED(next))
        std::erase_if(cache->desktop, [&](const auto& entry) {
            return !seenMetadata.contains(entry.first);
        });
    return SUCCEEDED(next);
}

bool snowdesktop::shell_refresh::ReadDesktop(
    const std::unordered_map<std::wstring, bool>& visibility,
    bool showHiddenItems, std::vector<DesktopItem>& items, MetadataCache* cache,
    const std::function<void(const DesktopItem&)>& publish)
{
    snowdesktop::startup_diagnostics::Scope startup(
        L"Shell.Desktop.Read", static_cast<bool>(publish));
    if (!ReadDesktopSource(visibility, showHiddenItems, items, cache, false, publish)) return false;
    const bool complete = !snowdesktop::debug_profile::Enabled() ||
        ReadDesktopSource(visibility, showHiddenItems, items, nullptr, true, publish);
    startup.SetItems(items.size());
    return complete;
}

void snowdesktop::shell_refresh::ReadReferencedFiles(const Request& request, Snapshot& snapshot)
{
    if (!request.extraDesktopDirectory.empty())
    {
        const DWORD attributes = GetFileAttributesW(request.extraDesktopDirectory.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) &&
            !(attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            ReadDesktopSource(request.iconVisibility, AreExplorerHiddenItemsVisible(), snapshot.desktopItems,
                nullptr, false, {}, request.extraDesktopDirectory);
    }

    std::unordered_map<std::wstring, size_t> known;
    for (size_t index = 0; index < snapshot.desktopItems.size(); ++index)
        known.try_emplace(snapshot.desktopItems[index].layoutKey, index);
    for (const auto& path : request.referencedFiles)
    {
        const auto key = ToUpperInvariant(path);
        if (known.contains(key)) continue;
        if (IsStandardDesktopIconClsid(key))
        {
            // Explorer can omit objects hidden by independent storage.
            // The request includes only the system objects it owns.
            DesktopItem item;
            item.parsingName = L"::" + key;
            PIDLIST_ABSOLUTE absolute = nullptr;
            if (FAILED(SHParseDisplayName(item.parsingName.c_str(), nullptr, &absolute, 0, nullptr)) || !absolute)
                continue;
            item.absolutePidl.reset(absolute);
            item.childPidl.reset(ILCloneFull(absolute));
            SHFILEINFOW info{};
            if (!item.childPidl.get() || !SHGetFileInfoW(reinterpret_cast<LPCWSTR>(absolute), 0, &info,
                    sizeof(info), SHGFI_PIDL | SHGFI_SYSICONINDEX | SHGFI_DISPLAYNAME | SHGFI_TYPENAME)) continue;
            item.sysIconIndex = info.iIcon;
            item.name = info.szDisplayName;
            item.typeName = info.szTypeName;
            item.desktopIconClsid = item.layoutKey = key;
            known.emplace(key, snapshot.desktopItems.size());
            snapshot.desktopItems.push_back(std::move(item));
            continue;
        }
        WIN32_FIND_DATAW attributes{};
        const HANDLE search = FindFirstFileW(path.c_str(), &attributes);
        if (search == INVALID_HANDLE_VALUE) continue;
        FindClose(search);
        const auto actualPath = (std::filesystem::path(path).parent_path() / attributes.cFileName).wstring();
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(SHParseDisplayName(actualPath.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl) continue;
        const bool directory = (attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        DesktopItem item;
        item.absolutePidl.reset(pidl);
        item.childPidl.reset(ILCloneFull(pidl));
        item.parsingName = actualPath;
        item.layoutKey = key;
        item.name = snowdesktop::shell_item_display_name::ForPath(actualPath, LocalDesktopDisplayName(actualPath, directory), directory);
        item.modifiedTime = attributes.ftLastWriteTime;
        if (!directory)
            item.fileSize = (static_cast<std::uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;
        if (request.publishDesktopItem) request.publishDesktopItem(item);
        known.try_emplace(key, snapshot.desktopItems.size());
        snapshot.desktopItems.push_back(std::move(item));
    }
}

bool snowdesktop::shell_refresh::ReadLocalDesktop(
    const Request& request, Snapshot& snapshot, bool common)
{
    snowdesktop::startup_diagnostics::Scope startup(
        common ? L"Shell.LocalCommon.Read" : L"Shell.LocalUser.Read", true);
    shellCalls::Context trace(common ? L"desktop.local-common" : L"desktop.local-user", {});
    // Bypass the root Desktop enumerator: it can stall in NetUseEnum while
    // obtaining the next virtual/network item. Physical desktop folders are
    // independent sources, and publish each completed item immediately.
    const bool showHidden = shellCalls::Call(L"Setup.HiddenItemsVisible", [&] {
        return AreExplorerHiddenItemsVisible();
    });
    if (snowdesktop::debug_profile::Enabled())
    {
        return common || ReadDesktopSource(request.iconVisibility, showHidden,
            snapshot.desktopItems, nullptr, true, request.publishDesktopItem,
            snowdesktop::desktop_source::Directory());
    }
    wchar_t directory[MAX_PATH]{};
    if (!shellCalls::Call(L"Setup.LocalDesktopPath", [&] {
            return SHGetSpecialFolderPathW(
                nullptr, directory, common ? CSIDL_COMMON_DESKTOPDIRECTORY : CSIDL_DESKTOPDIRECTORY,
                FALSE);
        }))
        return false;
    const bool complete = ReadDesktopSource(request.iconVisibility, showHidden,
        snapshot.desktopItems, nullptr, false, request.publishDesktopItem, directory);
    startup.SetItems(snapshot.desktopItems.size());
    return complete;
}

bool DesktopApp::LoadDesktopItems(snowdesktop::shell_refresh::Snapshot* snapshot,
    bool reloadLayoutFromDisk, bool tryRetainItems)
{
    if (snapshot && !snapshot->desktopComplete && !snapshot->desktopIncremental)
        return false; // Partial/failed reads must never become an authoritative empty model.
    extern inline int SlotFromCell(const std::vector<GridPage>& pages, const GridCell& cell);
    // Menu COM interfaces belong to the UI STA and are never shared with reads.
    if (!desktopFolder_ && FAILED(SHGetDesktopFolder(&desktopFolder_)))
        return false;
    if (!desktopPidl_.get())
    {
        LPITEMIDLIST raw = nullptr;
        if (FAILED(SHGetSpecialFolderLocation(nullptr, CSIDL_DESKTOP, &raw)))
            return false;
        desktopPidl_.reset(raw);
    }
    if (!snapshot) { RequestShellRefresh(); return false; }
    if (snapshot->desktopComplete && !snapshot->desktopIncremental)
    {
        std::unordered_set<std::wstring> observed;
        for (const auto& item : snapshot->desktopItems) observed.insert(ToUpperInvariant(item.layoutKey));
        // Explorer or the original desktop entrance can delete a mapped
        // source without using our file-operation queue. Capture its artwork
        // before replacing the old item model. Only confirmed pin pruning
        // commits the exit; an enumeration gap alone never starts animation.
        for (size_t i = 0; i < dockEntries_.size(); ++i)
        {
            const auto& entry = dockEntries_[i];
            if (entry.type != DockEntryType::DesktopItem ||
                snowdesktop::IsStandardDesktopIconClsid(entry.reference)) continue;
            for (const auto& container : containers_)
                if (auto* dock = dynamic_cast<DockContainer*>(container.get()))
                {
                    if (observed.contains(ToUpperInvariant(entry.reference))) dock->CancelEntryRemoval(entry);
                    else if (FindItemIndexByKey(entry.reference) < items_.size()) dock->PrepareEntryRemoval(i);
                }
        }
    }
    const auto queueIcon = [this](const DesktopItem& item) {
        IconLoadTask task;
        task.sourceStamp = snowdesktop::shell_icon_request::Stamp(item);
        task.serial = iconLoadSerial_;
        task.layoutKey = item.layoutKey;
        task.absolutePidl.reset(ILCloneFull(item.absolutePidl.get()));
        task.sysIconIndex = item.sysIconIndex;
        task.parsingName = item.parsingName;
        task.isDesktopItem = true;
        task.phase = item.iconState == IconState::IconReady
            ? IconLoadPhase::Phase2 : IconLoadPhase::Phase1;
        EnqueueIconLoad(std::move(task));
    };
    bool displayNamesChanged = false;
    if (tryRetainItems && snowdesktop::shell_refresh::ApplyDesktopContentRefresh(
            items_, *snapshot, queueIcon, &displayNamesChanged))
    {
        desktopItemsReady_ = true;
        if (displayNamesChanged)
        {
            itemTitleRenderer_.InvalidateTitles();
            InvalidateQuickNavigationWindow(false);
            InvalidateFloatingPopupWindow(false);
        }
        return true;
    }
    auto fresh = std::move(snapshot->desktopItems);
    auto previous = std::exchange(items_, std::move(fresh));
    std::unordered_map<std::wstring, size_t> previousByKey;
    for (size_t i = 0; i < previous.size(); ++i)
        previousByKey.emplace(ToUpperInvariant(previous[i].layoutKey), i);
    itemIndexByKeyCache_.clear();
    itemTitleRenderer_.InvalidateTitles();
    for (auto& item : items_)
    {
        const auto found = previousByKey.find(ToUpperInvariant(item.layoutKey));
        if (found != previousByKey.end())
            snowdesktop::shell_refresh::PreserveRuntime(item, previous[found->second]);
        if (reloadLayoutFromDisk || found == previousByKey.end())
        {
            const auto known = layoutRecords_.find(item.layoutKey);
            snowdesktop::shell_refresh::ApplyLoadedLayout(item,
                known != layoutRecords_.end() ? &known->second : nullptr);
            if (known != layoutRecords_.end() && known->second.hasGrid)
                item.slot = SlotFromCell(gridPages_, item.gridCell);
        }
        // Explicit refresh/settings changes must still rebuild icons even if
        // Shell reuses an image-list index and the file timestamps are equal.
        if (!snapshot)
            item.iconState = IconState::Loading;
        if (!item.iconBitmap || item.iconState != IconState::FullQuality)
            queueIcon(item);
    }
    if (snapshot && snapshot->desktopIncremental)
        snowdesktop::shell_refresh::AppendUnobservedItems(items_, previous);
    for (const auto& oldItem : previous)
        if (oldItem.iconBitmap)
            EraseD2DIconCacheForBitmap(oldItem.iconBitmap);
    RefreshDesktopItemIndexCache();
    desktopItemsReady_ = !snapshot || snapshot->desktopComplete;
    return false;
}

/**
 * @brief 捕获当前活动显示器拓扑的稳定签名。
 *
 * 签名包含虚拟桌面范围、Dock 预留修订，以及每台活动显示器的设备名、
 * 句柄、屏幕范围、工作区、主屏标记和有效 DPI。按显示器排序后再拼接。
 */
std::wstring DesktopApp::CaptureDisplayTopologySignature(std::wstring* monitorLayout) const
{
    struct DisplayRecord
    {
        std::wstring deviceName;
        HMONITOR handle = nullptr;
        RECT monitor{};
        RECT work{};
        DWORD flags = 0;
        UINT dpiX = 0;
        UINT dpiY = 0;
    };

    std::vector<DisplayRecord> records;
    auto callback = [](HMONITOR monitor, HDC, LPRECT, LPARAM param) -> BOOL {
        auto* output = reinterpret_cast<std::vector<DisplayRecord>*>(param);
        if (!output)
            return FALSE;

        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info))
            return FALSE;

        DisplayRecord record;
        record.deviceName = info.szDevice;
        record.handle = monitor;
        record.monitor = info.rcMonitor;
        record.work = info.rcWork;
        record.flags = info.dwFlags;
        GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &record.dpiX, &record.dpiY);
        output->push_back(std::move(record));
        return TRUE;
    };
    if (!EnumDisplayMonitors(nullptr, nullptr, callback, reinterpret_cast<LPARAM>(&records)) || records.empty())
        return {};

    std::sort(records.begin(), records.end(), [](const DisplayRecord& a, const DisplayRecord& b) {
        const int nameOrder = _wcsicmp(a.deviceName.c_str(), b.deviceName.c_str());
        if (nameOrder != 0) return nameOrder < 0;
        if (a.monitor.left != b.monitor.left) return a.monitor.left < b.monitor.left;
        if (a.monitor.top != b.monitor.top) return a.monitor.top < b.monitor.top;
        if (a.monitor.right != b.monitor.right) return a.monitor.right < b.monitor.right;
        return a.monitor.bottom < b.monitor.bottom;
    });

    std::wstring signature =
        std::to_wstring(GetSystemMetrics(SM_XVIRTUALSCREEN)) + L"," +
        std::to_wstring(GetSystemMetrics(SM_YVIRTUALSCREEN)) + L"," +
        std::to_wstring(GetSystemMetrics(SM_CXVIRTUALSCREEN)) + L"," +
        std::to_wstring(GetSystemMetrics(SM_CYVIRTUALSCREEN));
    for (const auto& record : records)
    {
        signature += L"|";
        signature += record.deviceName;
        signature += L":" + std::to_wstring(reinterpret_cast<UINT_PTR>(record.handle));
        signature += L":" + std::to_wstring(record.monitor.left);
        signature += L"," + std::to_wstring(record.monitor.top);
        signature += L"," + std::to_wstring(record.monitor.right);
        signature += L"," + std::to_wstring(record.monitor.bottom);
        signature += L":" + std::to_wstring(record.flags);
        signature += L":" + std::to_wstring(record.dpiX);
        signature += L"," + std::to_wstring(record.dpiY);
    }
    // Auto-hide and our own AppBars change work areas. They require layout
    // work, but must never grant another batch of auto-hide writes.
    if (monitorLayout) *monitorLayout = signature;
    signature += L"/" + std::to_wstring(dockAppBars_ ? dockAppBars_->LayoutRevision() : 0);
    for (const auto& record : records)
    {
        // Match the grid's status-bar edge even while a maximized app uses it.
        RECT work = statusBar_ ? statusBar_->AvailableWorkArea(record.handle, record.work) : record.work;
        if (dockAppBars_) work = dockAppBars_->LayoutWorkArea(record.handle, work);
        signature += L":" + std::to_wstring(work.left);
        signature += L"," + std::to_wstring(work.top);
        signature += L"," + std::to_wstring(work.right);
        signature += L"," + std::to_wstring(work.bottom);
    }
    return signature;
}

/**
 * @brief 防抖调度显示器拓扑复查。
 *
 * 重复设备通知只会重置同一个一次性定时器，不会重复枚举或重建布局。
 */
void DesktopApp::ScheduleDisplayTopologyRefresh()
{
    HWND timerWindow = controlHwnd_ && IsWindow(controlHwnd_)
        ? controlHwnd_
        : (hwnd_ && IsWindow(hwnd_) ? hwnd_ : nullptr);
    if (!timerWindow) return;
    const auto delay = displayTopologyDebounce_.Delay(GetTickCount64(), kDisplayTopologyRefreshDebounceMs);
    if (delay && !SetTimer(timerWindow, kDisplayTopologyRefreshTimerId, delay, nullptr))
        displayTopologyDebounce_ = {};
}

/**
 * @brief 判断当前桌面窗口是否仍完整覆盖虚拟屏幕。
 *
 * 某些显卡/扩展坞路径不会向隐藏控制窗口投递显示变化通知。即使显示器
 * 枚举结果已经稳定，Explorer 下的子窗口也可能仍保持旧屏幕尺寸。
 */
bool DesktopApp::DesktopWindowNeedsDisplaySynchronization() const
{
    if (!customDesktopVisible_ || !hwnd_ || !IsWindow(hwnd_))
        return false;

    RECT windowRect{};
    if (!GetWindowRect(hwnd_, &windowRect))
        return true;

    const int virtualLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int virtualTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int virtualWidth = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int virtualHeight = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (virtualWidth <= 0 || virtualHeight <= 0)
        return false;

    return windowRect.left != virtualLeft ||
        windowRect.top != virtualTop ||
        windowRect.right != virtualLeft + virtualWidth ||
        windowRect.bottom != virtualTop + virtualHeight;
}

/**
 * @brief 低成本轮询显示器拓扑和桌面窗口覆盖范围。
 */
void DesktopApp::PollDisplayTopology()
{
    snowdesktop::performance::Scope trace("shared.maintenance", "display.poll");
    if (exitRequested_ || updatingDisplayTopology_)
        return;

    // The widget and host watchdogs can poll out of phase. Do not let
    // them keep resetting a pending one-shot before it can fire.
    static thread_local ULONGLONG nextPollRequest = 0;
    const auto now = GetTickCount64();
    if (now < nextPollRequest) return;
    if (gridPages_.empty() || displayTopologyWindowSyncPending_ || displayTopologySignature_.empty() ||
        CaptureDisplayTopologySignature() != displayTopologySignature_ ||
        DesktopWindowNeedsDisplaySynchronization())
    {
        nextPollRequest = now + 2 * kDisplayTopologyRefreshDebounceMs;
        ScheduleDisplayTopologyRefresh();
    }
}

/**
 * @brief 在显示器拓扑实际变化后调整桌面覆盖层并重建布局。
 */
void DesktopApp::RefreshDisplayTopologyIfChanged()
{
    displayTopologyDebounce_ = {};
    if (exitRequested_ || desktopStartupPresentationPending_)
        return;

    if (updatingDisplayTopology_ || desktopHostRecoveryInProgress_ || reloading_ || pageMutationActive_ ||
        compositionPaintInProgress_ || desktopWidgetCompositionDrawInProgress_ || graphicsDeviceRecovery_.Pending())
    {
        ScheduleDisplayTopologyRefresh();
        return;
    }

    std::wstring monitorLayout;
    const std::wstring currentSignature = CaptureDisplayTopologySignature(&monitorLayout);
    const bool topologyChanged = gridPages_.empty() || currentSignature.empty() ||
        currentSignature != displayTopologySignature_;
    const bool windowBoundsOutOfSync =
        DesktopWindowNeedsDisplaySynchronization();
    const auto refreshAction =
        snowdesktop::display_topology_refresh::ResolveAction(
            topologyChanged,
            displayTopologyWindowSyncPending_,
            windowBoundsOutOfSync);
    if (refreshAction == snowdesktop::display_topology_refresh::Action::None) return;

    // AppBar changes can alter the grid without changing the output surfaces.
    // Check both samples: a hot-plug can revert before its settling pass.
    const bool reuseDesktop = !windowBoundsOutOfSync && !gridPages_.empty() &&
        !monitorLayout.empty() && monitorLayout == settledMonitorLayout_ &&
        displayTopologySignature_.starts_with(monitorLayout + L"/");

    // Keep the last committed mapping while Explorer is being replaced.
    // The handoff and the host watch both schedule a fresh enumeration.
    // Never resize/recreate a surviving child against the departed host.
    const DWORD shellPid = snowdesktop::ShellDesktopProcessId();
    const bool custom = customDesktopVisible_;
    const auto hostCurrent = [&] {
        return !exitRequested_ && !ExplorerRecoveryActive() && !graphicsDeviceRecovery_.Pending() &&
            customDesktopVisible_ == custom && shellPid && snowdesktop::ShellDesktopProcessId() == shellPid &&
            (!custom || (!explorerDesktopRecreatePending_ &&
                (!desktopHostExplorerProcessId_ || desktopHostExplorerProcessId_ == shellPid)));
    };
    const bool defer = currentSignature.empty() || !hostCurrent() || (custom && !IsWindow(hwnd_));
    static thread_local std::wstring lastRetry;
    static thread_local ULONGLONG nextRetryLog = 0;
    if (topologyChanged)
    {
        // The signature contains monitor rectangles, work areas, primary
        // flags and effective DPI. Suppress identical uncommitted polls.
        static thread_local std::optional<std::wstring> lastDeferred;
        if (defer ? lastDeferred != currentSignature : GetTickCount64() >= nextRetryLog)
        {
            const auto message = std::wstring(L"DisplayTopology ") + (defer ? L"deferred" : L"refresh") +
                L" explorerPid=" + std::to_wstring(shellPid) + L" previous=" + displayTopologySignature_ +
                L" current=" + currentSignature;
            WriteDiagnosticLogEntry(message.c_str());
            if (defer) lastDeferred = currentSignature;
            else lastDeferred.reset();
        }
    }
    if (defer)
    {
        if (!exitRequested_) ScheduleDisplayTopologyRefresh();
        return;
    }

    // Shell calls, window creation and painting can all re-enter the message
    // loop. The watch will observe a new Explorer once this pass unwinds.
    updatingDisplayTopology_ = true;
    struct ResetFlag
    {
        bool& flag;
        ~ResetFlag() { flag = false; }
    } updating{updatingDisplayTopology_};
    const auto retry = [&](const wchar_t* stage, DWORD error = 0) {
        if (exitRequested_) return;
        displayTopologyWindowSyncPending_ = true;
        const auto now = GetTickCount64();
        if (lastRetry != stage || now >= nextRetryLog)
        {
            lastRetry = stage;
            nextRetryLog = now + 30000;
            const auto message = std::wstring(L"DisplayTopology retry stage=") + stage +
                L" explorerPid=" + std::to_wstring(shellPid) +
                L" currentPid=" + std::to_wstring(snowdesktop::ShellDesktopProcessId()) +
                L" recreate=" + std::to_wstring(explorerDesktopRecreatePending_) +
                L" tokens=" + std::to_wstring(widgetTimerIds_.size()) + L" error=" + std::to_wstring(error);
            WriteDiagnosticLogEntry(message.c_str(), DiagnosticLogLevel::Warning);
        }
        ScheduleDisplayTopologyRefresh();
    };

    // The escape edges belong to the previous monitor geometry. Leave the
    // temporary mode before rebuilding windows for a changed display layout.
    if (!reuseDesktop) EndDesktopPassthrough();
    if (!hostCurrent()) return retry(L"before-layout");
    bool recreateExpandedOverlay = false;
    if (topologyChanged)
    {
        snowdesktop::display_topology_refresh::PageIdSet
            previousMappedPageIds;
        for (const auto& page : gridPages_)
        {
            if (!page.id.empty())
                previousMappedPageIds.insert(page.id);
        }

        const int newVirtualLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int newVirtualTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int newVirtualWidth = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const int newVirtualHeight = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (newVirtualWidth <= 0 || newVirtualHeight <= 0)
        {
            ScheduleDisplayTopologyRefresh();
            return;
        }

        const snowdesktop::display_topology_refresh::Bounds previousBounds{
            virtualLeft_, virtualTop_,
            virtualLeft_ + virtualWidth_, virtualTop_ + virtualHeight_ };
        const snowdesktop::display_topology_refresh::Bounds currentBounds{
            newVirtualLeft, newVirtualTop,
            newVirtualLeft + newVirtualWidth,
            newVirtualTop + newVirtualHeight };
        recreateExpandedOverlay = customDesktopVisible_ &&
            hwnd_ && IsWindow(hwnd_) &&
            snowdesktop::display_topology_refresh::ExtendsBeyond(
                previousBounds, currentBounds);

        virtualLeft_ = newVirtualLeft;
        virtualTop_ = newVirtualTop;
        virtualWidth_ = newVirtualWidth;
        virtualHeight_ = newVirtualHeight;

        // Build the monitor pages before a replacement window performs its
        // first synchronous paint.
        displayTopologyWindowSyncPending_ = true;
        if (!UpdateLayoutWorkArea())
        {
            // Keep the old coordinate origin paired with the retained pages.
            // The signature is not committed, so the next poll retries.
            virtualLeft_ = previousBounds.left;
            virtualTop_ = previousBounds.top;
            virtualWidth_ = previousBounds.right - previousBounds.left;
            virtualHeight_ = previousBounds.bottom - previousBounds.top;
            return retry(L"monitor-sample");
        }
        // The published pages now describe the new geometry. Never let the
        // old signature suppress an A -> B (interrupted) -> A remap.
        displayTopologySignature_.clear();

        snowdesktop::display_topology_refresh::PageIdSet
            currentMappedPageIds;
        for (const auto& page : gridPages_)
        {
            if (!page.id.empty())
                currentMappedPageIds.insert(page.id);
        }
        displayTopologyHiddenPageIds_ =
            snowdesktop::display_topology_refresh::ReconcileHiddenPages(
                displayTopologyHiddenPageIds_,
                previousMappedPageIds, currentMappedPageIds);
        LayoutItems();
        if (!hostCurrent() || (custom && !IsWindow(hwnd_)))
        {
            if (recreateExpandedOverlay && customDesktopVisible_) explorerDesktopRecreatePending_ = true;
            return retry(L"after-layout");
        }
    }

    if (recreateExpandedOverlay)
    {
        // Resizing the cross-process layered child updates GetWindowRect but,
        // on monitor hot-add, Windows can retain the old DirectComposition
        // input allocation. Recreate the HWND and its DComp target exactly as
        // startup does so the added pixels participate in hit testing.
        // WM_DESTROY owns timer retirement. A failed destroy leaves the
        // current overlay and its existing widget schedules together.
        const HWND previousWindow = hwnd_;
        if (!DestroyWindow(previousWindow))
        {
            explorerDesktopRecreatePending_ = true;
            return retry(L"destroy-overlay", GetLastError());
        }
        if (!hostCurrent() || hwnd_) return retry(L"after-destroy");
        if (!CreateDesktopOverlayWindow())
        {
            explorerDesktopRecreatePending_ = true;
            return retry(L"create-overlay");
        }
        if (!hostCurrent() || !IsWindow(hwnd_)) return retry(L"after-create");
        HideExplorerIcons();
        UpdateHostInputImePosition();
        // WM_DESTROY retired persistent Dock hosts and their merged frame.
        // Bind the complete strip to the replacement HWND before the topology
        // signature is committed; an unchanged follow-up cannot repair it.
        LayoutItems();
        SyncStatusBarWhenDesktopReady();
    }
    else if (!reuseDesktop && hwnd_ && IsWindow(hwnd_))
    {
        HWND parent = GetParent(hwnd_);
        if (custom)
        {
            // Reuse the complete startup attachment path. Besides resizing,
            // it reapplies the child frame, z-order, backdrop sibling and
            // keyboard-input sibling. A bare SetWindowPos can leave the newly
            // added part of a layered child window visible but outside
            // Explorer's effective mouse hit-test surface.
            if (!AttachWindowToDesktopHost(parent)) return retry(L"attach");
            UpdateHostInputImePosition();
        }
        else
        {
            POINT origin{ virtualLeft_, virtualTop_ };
            if (parent && IsWindow(parent))
                ScreenToClient(parent, &origin);
            if (!SetWindowPos(hwnd_, HWND_TOP, origin.x, origin.y,
                virtualWidth_, virtualHeight_,
                SWP_NOACTIVATE | SWP_FRAMECHANGED)) return retry(L"resize", GetLastError());
        }

        if (topologyChanged)
        {
            ResetDesktopWidgetComposition();
            ResetDesktopOutputComposition();
        }
    }

    if (!hostCurrent() || (custom && !IsWindow(hwnd_))) return retry(L"before-commit");
    if (currentSignature != CaptureDisplayTopologySignature()) return retry(L"display-changed");
    if ((!topologyChanged || reuseDesktop) && DesktopWindowNeedsDisplaySynchronization()) return retry(L"window-bounds");
    lastRetry.clear();
    nextRetryLog = 0;
    if (topologyChanged)
    {
        if (!reuseDesktop) uiAnimationScheduler_.RefreshDisplayRate();
        displayTopologySignature_ = currentSignature;
        const auto message = L"DisplayTopology applied monitors=" + std::to_wstring(GetSystemMetrics(SM_CMONITORS)) +
            L" recreated=" + std::to_wstring(recreateExpandedOverlay) + L" explorerPid=" + std::to_wstring(shellPid) +
            L" reuseDesktop=" + std::to_wstring(reuseDesktop) + L" outputGeneration=" + std::to_wstring(desktopOutputGeneration_);
        WriteDiagnosticLogEntry(message.c_str());

        // Monitor APIs can settle before Explorer has finished resizing and
        // reordering Progman/WorkerW. Recheck the window and settle empty pages
        // after the debounce interval even though the signature is then equal.
        ScheduleDisplayTopologyRefresh();
    }
    else
    {
        const bool settling = displayTopologyWindowSyncPending_;
        displayTopologyWindowSyncPending_ = false;
        if (settling && savedPageIds_.size() > gridPages_.size())
        {
            // Only a second matching sample may reclaim disconnected empty
            // pages. Remap hidden widget ownership along with compacted IDs.
            ApplyPageMapping();
            for (const auto& page : gridPages_) displayTopologyHiddenPageIds_.erase(page.id);
            LayoutItems();
        }
        if (settling)
        {
            if (monitorLayout != settledMonitorLayout_)
            {
                settledMonitorLayout_ = std::move(monitorLayout);
                NotifySystemTaskbarLayoutChanged();
            }
            // Republish the Dock/monitor assignment even if Explorer kept its
            // PID and the foreground window did not change during hot-plug.
            if (dockSettings_.suppressSystemTaskbar && IsSystemTaskbarHookRequired(dockSettings_) && hostCurrent())
                RefreshSystemTaskbarAppearance(true);
            const auto message = L"DisplayTopology settled monitors=" + std::to_wstring(gridPages_.size()) +
                L" pages=" + std::to_wstring(savedPageIds_.size()) +
                L" hiddenPages=" + std::to_wstring(displayTopologyHiddenPageIds_.size()) +
                L" tokens=" + std::to_wstring(widgetTimerIds_.size());
            WriteDiagnosticLogEntry(message.c_str());
        }
    }

    if (hwnd_ && IsWindow(hwnd_))
        InvalidateRect(hwnd_, nullptr, TRUE);
}

/**
 * @brief 更新布局工作区，枚举显示器并创建对应 GridPage，然后应用页面映射。
 */
