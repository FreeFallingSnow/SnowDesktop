#include "app/app.h"
#include "app/menus/clipboard_menu_actions.h"
#include "common/l10n.h"
#include "diagnostics/diagnostic_log.h"
#include "common/utils.h"
#include "diagnostics/crashlog.h"
#include "desktop/desktop_source.h"
#include "desktop/desktop_content_directory.h"
#include "widgets/widget_folder_search.h"
#include "drag_drop/external_drop_content.h"
#include "drag_drop/external_drop_resources.h"
#include "drag_drop/clipboard_file_operation.h"
#include "drag_drop/file_backed_drop_request.h"
#include "drag_drop/pending_drop_completion.h"
#include "platform/image_ocr.h"

#include <atomic>
#include <chrono>
#include <cwchar>

// Desktop and folder-entry clipboard, delete and paste operations.

bool DesktopApp::HasPasteableFileClipboardData(
    snowdesktop::external_drop_content::ClipboardContentFormats* contentFormats) const
{
    namespace content = snowdesktop::external_drop_content;
    if (contentFormats) *contentFormats = {};
    ComPtr<IDataObject> clipboard;
    if (FAILED(OleGetClipboard(&clipboard)) || !clipboard)
        return false;
    const bool hasFiles = content::ProbeClipboardFileSource(clipboard.Get()) != content::ClipboardFileSource::None;
    if (contentFormats)
        *contentFormats = content::ProbeClipboardContentFormats(clipboard.Get());
    return hasFiles;
}

bool DesktopApp::SuppressDesktopWidgetDragTargets() const
{
    if (!dragSession_.IsActive()) return false;
    return std::any_of(dragSession_.Items().begin(), dragSession_.Items().end(),
        [this](Item* item) {
            if (dynamic_cast<DockFrequentItem*>(item)) return true;
            const auto* dockItem = dynamic_cast<DockEntryItem*>(item);
            const size_t index = dockItem
                ? dockItem->GetEntryIndex() : static_cast<size_t>(-1);
            return index < dockEntries_.size() && dockEntries_[index].keepOnDesktop;
        });
}

std::wstring DesktopApp::GetDockDragOutRemovalHint(POINT point) const
{
    const auto* sourceDock = dynamic_cast<DockContainer*>(dragSession_.Source());
    if (!sourceDock) return L"";
    // A replicated Dock on another monitor is still a valid Dock target, not
    // a drag-out removal area.
    if (GetDockContainerAtPoint(point)) return L"";
    RECT sourceBounds = sourceDock->GetBounds();
    if (PtInRect(&sourceBounds, point)) return L"";

    for (Item* item : dragSession_.Items())
    {
        if (dynamic_cast<DockFrequentItem*>(item))
            return _LW("core.drag.remove_frequent");
        const auto* dockItem = dynamic_cast<DockEntryItem*>(item);
        const size_t index = dockItem
            ? dockItem->GetEntryIndex() : static_cast<size_t>(-1);
        if (index < dockEntries_.size() && dockEntries_[index].keepOnDesktop)
            return _LW("core.drag.remove_dock_map");
    }
    return L"";
}

/**
 * @brief 获取所有选中的文件夹条目路径
 * @param firstWidgetIndex [out] 第一个包含选中条目的部件索引
 * @return 选中的文件路径列表
 */
std::vector<std::wstring> DesktopApp::GetSelectedFolderEntryPaths(size_t* firstWidgetIndex) const
{
    if (firstWidgetIndex)
        *firstWidgetIndex = static_cast<size_t>(-1);

    if (IsCollectionPopupKeyboardTarget() &&
        dockFolderPopupOpen_)
    {
        std::vector<std::wstring> paths;
        if (snowdesktop::IsLibraryFolderSearch(dockFolderPopupContainer_.get()))
        {
            const auto& search = *dockFolderPopupContainer_->folderSearch_;
            for (const auto& row : search.rows)
                if (row.recursive && row.recursive->selected)
                    paths.push_back(row.recursive->fullPath);
            return paths;
        }
        for (const auto& entry :
             dockFolderPopupWidget_.
                folderEntries)
        {
            if (entry.selected &&
                !entry.fullPath.empty())
                paths.push_back(
                    entry.fullPath);
        }
        return paths;
    }

    for (const auto& container : containers_)
        if (const auto* view = dynamic_cast<const ScrollingItemWidget*>(container.get()); view && view->UsesFolderSearch())
        {
            std::vector<std::wstring> paths;
            for (const auto& row : view->folderSearch_->rows)
                if (row.recursive && row.recursive->selected) paths.push_back(row.recursive->fullPath);
            if (paths.empty()) continue;
            // Mixed selection is one file operation, including direct desktop
            // files and mapped entries alongside runtime-only descendants.
            for (size_t index : view->FolderSearchSelectedIndices())
                if (const auto& row = view->folderSearch_->rows[index]; !row.recursive)
                {
                    if (!row.desktopKey.empty())
                    {
                        const size_t item = FindItemIndexByKey(row.desktopKey);
                        if (item < items_.size() && items_[item].desktopIconClsid.empty() && !items_[item].parsingName.empty())
                            paths.push_back(items_[item].parsingName);
                    }
                    else
                    {
                        const size_t source = FindWidgetIndexById(row.sourceId);
                        if (source < widgets_.size() && row.folderIndex < widgets_[source].folderEntries.size())
                            paths.push_back(widgets_[source].folderEntries[row.folderIndex].fullPath);
                    }
                }
            std::unordered_set<std::wstring> seen;
            std::erase_if(paths, [&](const auto& path) { return !seen.insert(ToUpperInvariant(path)).second; });
            if (firstWidgetIndex && view->GetWidgetData()) *firstWidgetIndex = FindWidgetIndexById(view->GetWidgetData()->id);
            return paths;
        }
    for (size_t i = 0; i < widgets_.size(); ++i)
    {
        const auto& widget = widgets_[i];
        if (widget.type != DesktopWidgetType::FolderMapping)
            continue;

        std::vector<std::wstring> paths;
        for (const auto& entry : widget.folderEntries)
            if (entry.selected && !entry.fullPath.empty())
                paths.push_back(entry.fullPath);

        if (!paths.empty())
        {
            if (firstWidgetIndex)
                *firstWidgetIndex = i;
            return paths;
        }
    }

    return {};
}

// New commands target the visible file source, including a FileGroup tab or
// the Desktop Files popup in Dock, before considering other selected sources.
size_t DesktopApp::FindNewItemShortcutTarget() const
{
    constexpr size_t missing = static_cast<size_t>(-1);
    auto resolve = [&](const DesktopWidget& widget) -> size_t {
        size_t index = FindWidgetIndexById(widget.type == DesktopWidgetType::FileGroup
            ? widget.activeCategoryId : widget.id);
        if (index >= widgets_.size()) return missing;
        const auto& source = widgets_[index];
        return source.type == DesktopWidgetType::FileCategories ||
            (source.type == DesktopWidgetType::FolderMapping && !source.sourceFolderPath.empty())
            ? index : missing;
    };
    if (const auto* popup = GetOpenPopupWidget())
        if (const auto index = resolve(*popup); index < widgets_.size()) return index;
    if (keyboardNavInsideWidget_ && keyboardNavWidgetIndex_ < widgets_.size())
        if (const auto index = resolve(widgets_[keyboardNavWidgetIndex_]); index < widgets_.size()) return index;
    for (size_t i = widgets_.size(); i-- > 0;)
        if (!IsGroupedWidget(widgets_[i]) && widgets_[i].gridCell.pageId != kDockPageId &&
            PtInRect(&widgets_[i].bounds, lastMousePoint_))
            return resolve(widgets_[i]);
    for (const auto& widget : widgets_)
        if (widget.selected)
            if (const auto index = resolve(widget); index < widgets_.size()) return index;
    return FindFolderMappingShortcutTarget();
}

/**
 * @brief 查找文件夹映射的快捷操作目标部件
 * @return 部件索引，未找到返回 (size_t)-1
 */
size_t DesktopApp::FindFolderMappingShortcutTarget() const
{
    size_t selectedEntryWidget = static_cast<size_t>(-1);
    (void)GetSelectedFolderEntryPaths(&selectedEntryWidget);
    if (selectedEntryWidget < widgets_.size())
        return selectedEntryWidget;

    auto activeFileGroupMapping =
        [&](const DesktopWidget& group)
            -> size_t {
        if (group.type !=
            DesktopWidgetType::FileGroup)
            return static_cast<size_t>(-1);
        const size_t childIndex =
            FindWidgetIndexById(
                group.activeCategoryId);
        return childIndex < widgets_.size() &&
            widgets_[childIndex].type ==
                DesktopWidgetType::FolderMapping &&
            !widgets_[childIndex].
                sourceFolderPath.empty()
            ? childIndex
            : static_cast<size_t>(-1);
    };
    if (keyboardNavInsideWidget_ &&
        keyboardNavWidgetIndex_ < widgets_.size())
    {
        const size_t childIndex =
            activeFileGroupMapping(
                widgets_[keyboardNavWidgetIndex_]);
        if (childIndex < widgets_.size())
            return childIndex;
    }
    for (size_t i = 0; i < widgets_.size(); ++i)
    {
        const auto& widget = widgets_[i];
        if (widget.type ==
                DesktopWidgetType::FileGroup &&
            PtInRect(&widget.bounds,
                lastMousePoint_))
        {
            const size_t childIndex =
                activeFileGroupMapping(widget);
            if (childIndex < widgets_.size())
                return childIndex;
        }
        if (widget.type != DesktopWidgetType::FolderMapping || widget.sourceFolderPath.empty())
            continue;
        if (PtInRect(&widget.bounds, lastMousePoint_))
            return i;
    }

    for (size_t i = 0; i < widgets_.size(); ++i)
    {
        const auto& widget = widgets_[i];
        if (widget.type ==
                DesktopWidgetType::FileGroup &&
            widget.selected)
        {
            const size_t childIndex =
                activeFileGroupMapping(widget);
            if (childIndex < widgets_.size())
                return childIndex;
        }
        if (widget.type == DesktopWidgetType::FolderMapping &&
            widget.selected && !widget.sourceFolderPath.empty())
            return i;
    }

    return static_cast<size_t>(-1);
}

namespace
{
bool WriteClipboardUnicodeText(HWND owner, const std::wstring& text,
    std::optional<DWORD> expectedSequence = std::nullopt)
{
    if (text.empty()) return false;

    const SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL storage = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!storage) return false;

    void* target = GlobalLock(storage);
    if (!target)
    {
        GlobalFree(storage);
        return false;
    }
    CopyMemory(target, text.c_str(), bytes);
    GlobalUnlock(storage);

    bool written = false;
    if (OpenClipboard(owner))
    {
        if (!expectedSequence || GetClipboardSequenceNumber() == *expectedSequence)
            written = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, storage) != nullptr;
        CloseClipboard();
    }
    if (!written) GlobalFree(storage);
    return written;
}
}

bool DesktopApp::WriteClipboardText(HWND owner, const std::wstring& text)
{
    return WriteClipboardUnicodeText(owner, text);
}

void DesktopApp::CopyPathsToClipboard(const std::vector<std::wstring>& paths)
{
    std::wstring text;
    for (const auto& path : paths)
    {
        if (path.empty()) continue;
        if (!text.empty()) text += L"\r\n";
        text += path;
    }
    WriteClipboardText(ShellDialogOwnerHwnd(), text);
}

std::vector<std::wstring> DesktopApp::GetSelectedDesktopFilePaths() const
{
    std::vector<std::wstring> paths;
    for (const auto& item : items_)
    {
        if (!item.selected || !item.desktopIconClsid.empty()) continue;
        wchar_t path[MAX_PATH]{};
        if (SHGetPathFromIDListW(item.absolutePidl.get(), path))
            paths.emplace_back(path);
    }
    return paths;
}

namespace
{
void SetClipboardMoveEffect(IDataObject* data)
{
    const auto formatId = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
    if (!formatId) return;

    HGLOBAL storage = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (!storage) return;
    auto* effect = static_cast<DWORD*>(GlobalLock(storage));
    if (!effect)
    {
        GlobalFree(storage);
        return;
    }
    *effect = DROPEFFECT_MOVE;
    GlobalUnlock(storage);

    FORMATETC format{formatId, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = storage;
    if (FAILED(data->SetData(&format, &medium, TRUE)))
        ReleaseStgMedium(&medium);
}
}

std::uint64_t DesktopApp::PublishFileClipboard(IDataObject* data, bool cut, const wchar_t* copySource)
{
    if (cut) SetClipboardMoveEffect(data);

    if (!copySource || !snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Shell))
    {
        OleSetClipboard(data);
        OleFlushClipboard();
        return 0;
    }

    using Clock = std::chrono::steady_clock;
    using Milliseconds = std::chrono::duration<double, std::milli>;
    static std::atomic<std::uint64_t> nextCopyId{0};
    const auto copyId = nextCopyId.fetch_add(1, std::memory_order_relaxed) + 1;
    const auto setStarted = Clock::now();
    const HRESULT setResult = OleSetClipboard(data);
    const auto flushStarted = Clock::now();
    const HRESULT flushResult = OleFlushClipboard();
    const auto flushFinished = Clock::now();
    const DWORD sequence = GetClipboardSequenceNumber();
    wchar_t message[320]{};
    swprintf_s(message,
        L"File clipboard copy pid=%lu copy_id=%llu source=%ls sequence=%lu "
        L"OleSetClipboard_hr=0x%08lX OleSetClipboard_ms=%.3f "
        L"OleFlushClipboard_hr=0x%08lX OleFlushClipboard_ms=%.3f",
        GetCurrentProcessId(), static_cast<unsigned long long>(copyId), copySource, sequence,
        static_cast<unsigned long>(setResult), Milliseconds(flushStarted - setStarted).count(),
        static_cast<unsigned long>(flushResult), Milliseconds(flushFinished - flushStarted).count());
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell, message);
    return copyId;
}

void DesktopApp::CopyCutSelectedDesktopFiles(bool cut, const wchar_t* copySource)
{
    std::vector<PCUITEMID_CHILD> pidls;
    for (const auto& item : items_)
    {
        if (item.selected && item.childPidl.get() && item.desktopIconClsid.empty())
            pidls.push_back(reinterpret_cast<PCUITEMID_CHILD>(item.childPidl.get()));
    }
    if (pidls.empty() && !cut) return;

    std::uint64_t clipboardCopyId = 0;
    ComPtr<IDataObject> dataObj;
    if (!pidls.empty() &&
        SUCCEEDED(desktopFolder_->GetUIObjectOf(hwnd_, static_cast<UINT>(pidls.size()),
            pidls.data(), IID_IDataObject, nullptr,
            reinterpret_cast<void**>(dataObj.GetAddressOf()))) && dataObj)
    {
        clipboardCopyId = PublishFileClipboard(dataObj.Get(), cut, copySource);
    }

    UpdateCutState(clipboardCopyId);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

/**
 * @brief 复制或剪切选中的文件夹条目到剪贴板
 * @param cut true 为剪切，false 为复制
 * @param copySource 需要记录诊断的右键复制来源，其他入口传 nullptr
 * @return 是否成功
 */
bool DesktopApp::CopyCutSelectedFolderEntries(bool cut, const wchar_t* copySource)
{
    std::vector<std::wstring> paths = GetSelectedFolderEntryPaths();
    if (paths.empty()) return false;

    ComPtr<IDataObject> dataObj = CreateFileDropDataObject(paths);
    if (!dataObj) return false;

    const auto clipboardCopyId = PublishFileClipboard(dataObj.Get(), cut, copySource);
    UpdateCutState(clipboardCopyId);
    InvalidateRect(hwnd_, nullptr, FALSE);
    InvalidateFloatingDockWindow();
    return true;
}

/**
 * @brief 删除选中的文件夹条目
 * @param permanentDelete true 时永久删除并显示 Shell 确认对话框
 * @return 是否执行了删除操作
 */
bool DesktopApp::DeleteSelectedFolderEntries(bool permanentDelete)
{
    std::vector<std::wstring> paths = GetSelectedFolderEntryPaths();
    if (paths.empty()) return false;

    std::wstring popupDirectory;
    if (dockFolderPopupOpen_ && IsCollectionPopupKeyboardTarget() && desktopItemsReady_ &&
        std::none_of(paths.begin(), paths.end(), [this](const auto& path) {
            return FindItemIndexByKey(path) < items_.size() ||
                std::any_of(dockEntries_.begin(), dockEntries_.end(), [&](const auto& entry) {
                    return entry.type == DockEntryType::DesktopItem &&
                        _wcsicmp(entry.reference.c_str(), path.c_str()) == 0;
                });
        }))
        popupDirectory = dockFolderPopupWidget_.sourceFolderPath;

    return QueueFileDeletion(
        std::move(paths), permanentDelete, FOF_NOERRORUI, std::move(popupDirectory));
}

/**
 * @brief 将剪贴板内容粘贴到指定文件夹映射部件中
 * @param widgetIndex 目标部件索引
 * @return 是否成功粘贴
 */
bool DesktopApp::PasteClipboardToFolderMapping(size_t widgetIndex)
{
    if (widgetIndex >= widgets_.size()) return false;
    DesktopWidget& widget = widgets_[widgetIndex];
    if (widget.type != DesktopWidgetType::FolderMapping || widget.sourceFolderPath.empty())
        return false;
    return PasteClipboardToFolderPath(
        widget.sourceFolderPath);
}

bool DesktopApp::PasteClipboardToFolderPath(
    const std::wstring& targetFolderPath, bool pasteToDesktop, std::wstring keyedWidgetId)
{
    if (keyedWidgetId.empty() && targetFolderPath.empty()) return false;

    // Clipboard providers may enter their own COM/Shell loop while rendering
    // data. Keep native hover animation live until negotiation has returned.
    // The caller may pass a widget-owned path; callbacks can rebuild widgets.
    const std::wstring destinationPath = targetFolderPath;
    snowdesktop::UiAnimationScheduler::MessagePumpScope pump(
        uiAnimationScheduler_, [this] {
            FlushPendingCompositionCommit();
            FlushPendingQuickNavigationCompositionCommit();
        });
    ComPtr<IDataObject> clipObj;
    if (FAILED(OleGetClipboard(&clipObj)) || !clipObj)
        return false;
    const DWORD clipboardSequence = GetClipboardSequenceNumber();
    const auto source = snowdesktop::external_drop_content::
        ProbeClipboardFileSource(clipObj.Get());
    if (source == snowdesktop::external_drop_content::ClipboardFileSource::None)
        return false;

    DropAction action = DropAction::Copy;
    CLIPFORMAT cfPreferred = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
    FORMATETC fmtPref{ cfPreferred, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM medPref{};
    if (SUCCEEDED(clipObj->GetData(&fmtPref, &medPref)))
    {
        if (medPref.tymed == TYMED_HGLOBAL && medPref.hGlobal &&
            GlobalSize(medPref.hGlobal) >= sizeof(DWORD))
        {
            const auto* effect = static_cast<const DWORD*>(GlobalLock(medPref.hGlobal));
            if (effect)
            {
                action = DropActionFromClipboardEffect(*effect);
                GlobalUnlock(medPref.hGlobal);
            }
        }
        ReleaseStgMedium(&medPref);
    }

    const bool asynchronous = snowdesktop::virtual_file_drop::UsesAsyncMode(clipObj.Get());
    std::shared_ptr<snowdesktop::ShellFileOperationResult> keyedOutputs;
    size_t insertIndex = 0;
    auto keyedType = DesktopWidgetType::Collection;
    if (!keyedWidgetId.empty())
    {
        const size_t index = FindWidgetIndexById(keyedWidgetId);
        if (index >= widgets_.size() ||
            (widgets_[index].type != DesktopWidgetType::Collection &&
             widgets_[index].type != DesktopWidgetType::FileCategories)) return false;
        keyedOutputs = std::make_shared<snowdesktop::ShellFileOperationResult>();
        insertIndex = widgets_[index].itemKeys.size();
        keyedType = widgets_[index].type;
    }
    const ULONGLONG pasteStarted = GetTickCount64();
    wchar_t pasteMessage[224]{};
    swprintf_s(pasteMessage, L"Clipboard paste begin: sequence=%lu source=%d async=%d action=%d",
        clipboardSequence, static_cast<int>(source), asynchronous, static_cast<int>(action));
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input, pasteMessage);
    auto operationCompletion = [this, action, clipboardSequence, pasteStarted, keyedOutputs,
        widgetId = keyedWidgetId, keyedType, insertIndex](bool succeeded) mutable {
        wchar_t completionMessage[224]{};
        swprintf_s(completionMessage, L"Clipboard paste completed: sequence=%lu success=%d elapsed_ms=%llu",
            clipboardSequence, succeeded, GetTickCount64() - pasteStarted);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input, completionMessage, succeeded ? DiagnosticLogLevel::Info : DiagnosticLogLevel::Warning);
        if (keyedOutputs && !keyedOutputs->outputs.empty())
        {
            if (action == DropAction::Move) FollowDesktopFileMoves(*keyedOutputs);
            // Bind the actual filenames, including Shell collision renames and
            // cut files already on the desktop. Never infer new paths from a directory diff.
            const size_t target = FindWidgetIndexById(widgetId);
            if (target < widgets_.size() && widgets_[target].type == keyedType)
            {
                PendingLandingCache cache;
                cache.tick = GetTickCount();
                for (const auto& output : keyedOutputs->outputs)
                {
                    if (output.destination.empty()) continue;
                    PendingLandingEntry landing;
                    landing.kind = DropLandingKind::WidgetIndex;
                    landing.widgetId = widgetId;
                    landing.createdPath = output.destination;
                    landing.insertIndex = insertIndex++;
                    landing.action = action;
                    cache.entries.push_back(std::move(landing));
                }
                snowdesktop::pending_drop::Publish(pendingLandingCaches_, std::move(cache));
            }
            if (!succeeded) RequestShellRefresh();
        }
        if (!succeeded)
            return;
        if (action == DropAction::Move &&
            GetClipboardSequenceNumber() == clipboardSequence &&
            OpenClipboard(hwnd_))
        {
            // A later copy must survive completion of an earlier paste.
            if (GetClipboardSequenceNumber() == clipboardSequence)
            {
                EmptyClipboard();
                UpdateCutState();
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            CloseClipboard();
        }
        RequestShellRefresh();
    };

    const bool createLocalLinks = keyedOutputs && action == DropAction::Link &&
        source == snowdesktop::external_drop_content::ClipboardFileSource::FilePaths;
    std::vector<std::wstring> localPaths;
    std::vector<std::wstring> desktopMoves;
    bool copyDesktopFiles = false;
    if ((pasteToDesktop || keyedOutputs) && (action == DropAction::Copy || action == DropAction::Move) &&
        source == snowdesktop::external_drop_content::ClipboardFileSource::FilePaths)
    {
        namespace desktopContent = snowdesktop::desktop_content_directory;
        const auto roots = desktopContent::DesktopRoots(ActiveDesktopContentDirectory());
        localPaths = snowdesktop::external_drop_content::ReadFilePaths(clipObj.Get());
        for (const auto& path : localPaths)
        {
            if (!desktopContent::IsDesktopFile(roots, path)) continue;
            if (action == DropAction::Move) desktopMoves.push_back(path);
            else copyDesktopFiles = true;
        }
        if (!desktopMoves.empty() && keyedOutputs)
        {
            const auto index = FindWidgetIndexById(keyedWidgetId);
            if (index >= widgets_.size() || widgets_[index].type != keyedType) return false;
            auto target = CaptureWidgetPasteDestination(widgets_[index]);
            if (!target) return false;
            target->preview.action = DropAction::Move;
            target->preview.storeInDockDirectory = UsesWidgetContentStorage(widgets_[index]);
            return CommitExternalSlotPaths(*target, localPaths, false, false,
                std::move(operationCompletion), false, {});
        }
    }
    const DWORD attributes = GetFileAttributesW(destinationPath.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    if (!createLocalLinks && !copyDesktopFiles && desktopMoves.empty() && (keyedOutputs ||
            source == snowdesktop::external_drop_content::ClipboardFileSource::ShellObjects || asynchronous))
    {
        // Keep namespace IDs and FileContents intact; a phone item cannot be
        // reduced to a local path. Shell also owns virtual folder recursion.
        const bool move = action == DropAction::Move;
        const bool link = action == DropAction::Link;
        const DWORD effect = move ? DROPEFFECT_MOVE :
            link ? DROPEFFECT_LINK : DROPEFFECT_COPY;
        snowdesktop::ShellDropRequest::ClipboardTracking tracking;
        if (keyedOutputs)
        {
            tracking.result = keyedOutputs;
            if (action == DropAction::Copy && source == snowdesktop::external_drop_content::ClipboardFileSource::ShellObjects)
            {
                tracking.copyVirtualFiles = [destinationPath, keyedOutputs](IDataObject* clipboard) -> HRESULT {
                    namespace content = snowdesktop::external_drop_content;
                    const auto staged = content::MakeContent(keyedOutputs);
                    staged->owned = true;
                    bool complete = false;
                    staged->paths = TryMaterializeVirtualFilesFromDataObject(clipboard,
                        snowdesktop::virtual_file_drop::ReadDescriptors(clipboard), &complete);
                    if (!complete) return DV_E_FORMATETC;
                    const auto request = snowdesktop::file_backed_drop::BuildRequest(
                        staged->paths, destinationPath, DROPEFFECT_COPY, keyedOutputs);
                    return request && snowdesktop::ShellFileOperationWorker::Execute(*request) ? S_OK : E_FAIL;
                };
            }
        }
        return QueueAsyncShellDrop(clipObj.Get(), destinationPath,
            snowdesktop::ClipboardShellDropKeyState(effect), {}, effect,
            std::move(operationCompletion), {}, true, std::move(tracking));
    }
    auto paths = localPaths.empty() ? snowdesktop::external_drop_content::ReadFilePaths(clipObj.Get())
                                   : std::move(localPaths);
    if (paths.empty()) return false;
    if (action == DropAction::Move && desktopMoves.empty())
    {
        snowdesktop::RemoveClipboardMoveNoOps(paths, destinationPath);
        if (paths.empty())
        {
            operationCompletion(true);
            return true;
        }
    }

    DragSourceList sourceList;
    sourceList.hasExternalFiles = true;
    sourceList.entries.reserve(paths.size());
    for (const auto& path : paths)
    {
        DragSourceEntry entry;
        entry.kind = DropSourceKind::ExternalFile;
        entry.sourceIndex = sourceList.entries.size();
        entry.filePath = path;
        entry.displayName = FileNameFromPath(path);
        sourceList.entries.push_back(std::move(entry));
    }

    if (!desktopMoves.empty())
    {
        // Materialization returns the original path for desktop members and
        // moves only the other files. Revoke ownership only for actual results.
        auto result = std::make_shared<snowdesktop::ShellFileOperationResult>();
        auto completed = [this, result, desktopMoves = std::move(desktopMoves),
            done = std::move(operationCompletion)](bool succeeded) mutable {
            std::erase_if(desktopMoves, [&](const auto& path) {
                return std::ranges::none_of(result->outputs, [&](const auto& output) {
                    return PathsEqualInsensitive(path, output.source);
                });
            });
            if (!desktopMoves.empty())
            {
                CompleteDockFileMove(DesktopFileSources(desktopMoves), desktopMoves);
                ApplyAutoCollectFileCategoryWidgets();
                LayoutItems();
            }
            done(succeeded);
        };
        return MaterializeFilesToDesktop(sourceList, action, false, nullptr,
            std::move(completed), false, result, destinationPath);
    }
    if (createLocalLinks)
        return MaterializeFilesToDesktop(sourceList, action, false, nullptr,
            std::move(operationCompletion), false, std::move(keyedOutputs), destinationPath);

    if (pasteToDesktop && action == DropAction::Copy)
    {
        PendingLandingCache cache;
        CaptureDesktopLargeIconCopies(cache, sourceList);
        if (!cache.entries.empty())
        {
            cache.existingDesktopKeys = SnapshotDesktopKeys();
            const auto result = std::make_shared<snowdesktop::ShellFileOperationResult>();
            auto completed = [this, cache = std::move(cache), result,
                done = std::move(operationCompletion)](bool succeeded) mutable {
                if (!result->outputs.empty())
                {
                    snowdesktop::pending_drop::Complete(pendingLandingCaches_, std::move(cache), *result);
                    if (!succeeded) RequestShellRefresh();
                }
                done(succeeded);
            };
            if (copyDesktopFiles)
                return MaterializeFilesToDesktop(sourceList, action, true, nullptr,
                    std::move(completed), false, result, destinationPath);
            return MaterializeFilesToFolder(sourceList, destinationPath, action,
                std::move(completed), false, result);
        }
    }
    if (copyDesktopFiles)
        return MaterializeFilesToDesktop(sourceList, action, true, nullptr,
            std::move(operationCompletion), false, std::move(keyedOutputs), destinationPath);
    return MaterializeFilesToFolder(
        sourceList, destinationPath,
        action, std::move(operationCompletion));
}

bool DesktopApp::PasteClipboardToDesktop()
{
    wchar_t desktopPath[MAX_PATH]{};
    if (snowdesktop::desktop_source::CopyDirectory(desktopPath) &&
        PasteClipboardToFolderPath(desktopPath, true))
    {
        return true;
    }

    ComPtr<IContextMenu> bgMenu;
    if (SUCCEEDED(desktopFolder_->CreateViewObject(
            hwnd_, IID_IContextMenu,
            reinterpret_cast<void**>(
                bgMenu.GetAddressOf()))) &&
        bgMenu)
    {
        CMINVOKECOMMANDINFO info{};
        info.cbSize = sizeof(info);
        info.hwnd = ShellDialogOwnerHwnd();
        info.lpVerb = "paste";
        info.nShow = SW_SHOWNORMAL;
        // Namespace/clipboard fallbacks can keep a copy progress dialog in
        // this STA until the Shell verb returns, just like a native menu verb.
        snowdesktop::UiAnimationScheduler::MessagePumpScope pump(
            uiAnimationScheduler_, [this] {
                FlushPendingCompositionCommit();
                FlushPendingQuickNavigationCompositionCommit();
            });
        SafeInvokeCommand(bgMenu.Get(), &info);
        RequestShellRefresh();
    }
    return true;
}

std::optional<DesktopApp::ExternalSlotDestination>
DesktopApp::CaptureWidgetPasteDestination(const DesktopWidget& owner, bool folderPopup) const
{
    const auto* source = ResolveWidgetContentViewData(&owner);
    if (!source) return std::nullopt;
    // Cross-source search keeps the group's display settings, but a paste
    // still belongs to the active source, regardless of which result has focus.
    if (source->type == DesktopWidgetType::FileGroup)
    {
        for (const auto& container : containers_)
        {
            const auto* group = dynamic_cast<const FileGroup*>(container.get());
            if (!group || group->GetWidgetData() != source) continue;
            const auto index = FindWidgetIndexById(group->GetActiveSourceId());
            if (index >= widgets_.size()) return std::nullopt;
            source = &widgets_[index];
            break;
        }
    }
    const auto& widget = *source;
    ExternalSlotDestination destination;
    destination.widgetId = widget.id;
    destination.widgetType = widget.type;
    destination.folderPath = widget.sourceFolderPath;
    destination.preview.action = DropAction::Copy;
    if (widget.type == DesktopWidgetType::Collection || widget.type == DesktopWidgetType::FileCategories)
    {
        destination.preview.targetKind = DropTargetKind::KeyedWidget;
        destination.preview.insertIndex = widget.itemKeys.size();
    }
    else if (widget.type == DesktopWidgetType::FolderMapping && !widget.sourceFolderPath.empty())
    {
        if (folderPopup && !dockFolderPopupAvailable_) return std::nullopt;
        destination.preview.targetKind = DropTargetKind::FolderMapping;
        destination.preview.insertIndex = widget.folderEntries.size();
        destination.dockFolderPopup = folderPopup;
        if (folderPopup && folderPreview_)
            destination.folderPreviewSort = PendingFolderPlacement::PreviewSort{
                widget.folderSortMode, widget.folderSortAscending};
    }
    else return std::nullopt;
    return destination;
}

bool DesktopApp::HandleClipboardMenuCommand(UINT command, const ExternalSlotDestination& destination)
{
    if (const auto* action = snowdesktop::clipboard_menu_actions::Find(command))
    {
        RunClipboardContentAction(destination, *action);
        return true;
    }
    if (command != kContextPasteCommand) return false;

    bool accepted = false;
    if (destination.preview.targetKind == DropTargetKind::FolderMapping)
    {
        const size_t index = FindWidgetIndexById(destination.widgetId);
        const auto* widget = destination.dockFolderPopup
            ? dockFolderPopupOpen_ && dockFolderPopupAvailable_ ? &dockFolderPopupWidget_ : nullptr
            : index < widgets_.size() ? &widgets_[index] : nullptr;
        if (widget && widget->type == destination.widgetType &&
            PathsEqualInsensitive(widget->sourceFolderPath, destination.folderPath))
            accepted = destination.dockFolderPopup
                ? PasteClipboardToFolderPath(destination.folderPath)
                : PasteClipboardToFolderMapping(index);
    }
    else if (destination.preview.targetKind == DropTargetKind::KeyedWidget)
    {
        const auto index = FindWidgetIndexById(destination.widgetId);
        if (index < widgets_.size())
            accepted = PasteClipboardToFolderPath(NewDesktopFileDirectory(&widgets_[index]), false,
                destination.widgetId);
    }
    if (!accepted) MessageBeep(MB_ICONWARNING);
    return true;
}

winrt::fire_and_forget DesktopApp::RunClipboardContentAction(ExternalSlotDestination destination,
    snowdesktop::clipboard_menu_actions::Action action)
{
    const std::weak_ptr<int> lifetime = clipboardOcrLifetime_;
    try
    {
        namespace content = snowdesktop::external_drop_content;
        const auto result = std::make_shared<snowdesktop::ShellFileOperationResult>();
        auto staged = content::MakeContent(result);
        staged->owned = true;
        {
            snowdesktop::UiAnimationScheduler::MessagePumpScope pump(
                uiAnimationScheduler_, [this] {
                    FlushPendingCompositionCommit();
                    FlushPendingQuickNavigationCompositionCommit();
                });
            ComPtr<IDataObject> clipboard;
            if (SUCCEEDED(OleGetClipboard(&clipboard)) && clipboard)
            {
                const auto available = content::ProbeClipboardContentFormats(clipboard.Get());
                if (snowdesktop::clipboard_menu_actions::AcceptsContent(action, available))
                {
                    if (action.UsesOcr() || !action.textFormat)
                        staged->paths = TryExtractImageFromDataObject(clipboard.Get(), true);
                    else
                    {
                        const auto text = available.text ? ReadDroppedUnicodeText(clipboard.Get()) : std::wstring{};
                        const auto html = available.html && snowdesktop::clipboard_text_file::SupportsRichText(*action.textFormat)
                            ? content::ReadClipboardHtmlFragment(clipboard.Get()) : std::string{};
                        staged->paths = StageClipboardTextFile(text, html, *action.textFormat);
                    }
                }
            }
        }

        if (action.UsesOcr() && !staged->paths.empty())
        {
            // Decode the staged image off the UI thread. A copy made while OCR
            // is running must survive the completion of this older request.
            const DWORD clipboardSequence = GetClipboardSequenceNumber();
            const auto text = co_await snowdesktop::image_ocr::RecognizeFileAsync(
                winrt::hstring{staged->paths.front()});
            if (lifetime.expired() || exitRequested_) co_return;
            if (action.ocrOutput == snowdesktop::clipboard_menu_actions::OcrOutput::Clipboard)
            {
                if (!WriteClipboardUnicodeText(ShellDialogOwnerHwnd(),
                    std::wstring(text.c_str(), text.size()), clipboardSequence))
                    MessageBeep(MB_ICONWARNING);
                co_return;
            }
            staged = content::MakeContent(result);
            staged->owned = true;
            staged->paths = StageClipboardTextFile(text, {}, *action.textFormat);
        }

        // Keep the staged file until the asynchronous destination copy completes.
        if (staged->paths.empty() || !CommitExternalSlotPaths(destination, staged->paths, staged->owned, true,
            [staged](bool) {}, false, result))
            MessageBeep(MB_ICONWARNING);
    }
    catch (...)
    {
        if (!lifetime.expired()) MessageBeep(MB_ICONWARNING);
    }
}

/**
 * @brief 处理键盘按键按下事件
 * @param key 虚拟键码
 */
