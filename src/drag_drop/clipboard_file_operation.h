#pragma once

#include "external_drop_content.h"
#include "layout/folder_self_drop_rules.h"
#include "shell/shell_file_operation_worker.h"

#include <optional>
#include <algorithm>
#include <filesystem>
#include <utility>

namespace snowdesktop
{
// A cut selection may contain files from several directories. Moving an item
// already in the destination is a no-op, not a reason to discard its peers.
inline void RemoveClipboardMoveNoOps(
    std::vector<std::wstring>& paths, const std::wstring& folder,
    std::vector<ShellFileOperationOutput>* retained = nullptr)
{
    const auto target = folder_self_drop_rules::NormalizeFolderPath(folder);
    paths.erase(std::remove_if(paths.begin(), paths.end(), [&](const auto& path) {
        const bool sameParent = folder_self_drop_rules::NormalizeFolderPath(
            std::filesystem::path(path).parent_path().wstring()) == target;
        if (retained && sameParent && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
            retained->push_back({path, path, true});
        return sameParent;
    }), paths.end());
}

// Called on the Shell worker after the clipboard object's async operation has
// started. Local paths use a tracked file operation whose return means the
// transfer finished, not an IDropTarget handoff that can outlive Drop().
// nullopt permits a namespace/link handoff; false is a terminal path failure
// and must never retry a partially completed batch through another mechanism.
template<class Execute>
std::optional<bool> TryExecuteClipboardFileOperation(
    IDataObject* dataObject, const std::wstring& folder, DWORD effect,
    Execute&& execute, const std::shared_ptr<ShellFileOperationResult>& outputs = {})
{
    if (!dataObject || (effect != DROPEFFECT_COPY && effect != DROPEFFECT_MOVE))
        return std::nullopt;
    FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    if (dataObject->QueryGetData(&format) != S_OK)
        return std::nullopt;

    auto paths = external_drop_content::ReadFilePaths(dataObject);
    if (paths.empty() || folder.empty() ||
        folder_self_drop_rules::IsSelfContainedFolderDrop(paths, folder))
        return false;
    std::vector<ShellFileOperationOutput> retained;
    if (effect == DROPEFFECT_MOVE)
    {
        RemoveClipboardMoveNoOps(paths, folder, outputs ? &retained : nullptr);
        if (paths.empty())
        {
            if (!outputs) return true;
            outputs->outputs = std::move(retained);
            return !outputs->outputs.empty();
        }
    }

    std::wstring destination = folder;
    if (destination.back() != L'\\' && destination.back() != L'/')
        destination += L'\\';
    ShellFileOperationRequest request;
    request.result = outputs ? outputs : std::make_shared<ShellFileOperationResult>();
    request.steps.push_back({
        static_cast<UINT>(effect == DROPEFFECT_MOVE ? FO_MOVE : FO_COPY),
        std::move(paths), std::move(destination),
        static_cast<FILEOP_FLAGS>(FOF_NOCONFIRMATION | FOF_NOERRORUI |
            FOF_RENAMEONCOLLISION)});
    const bool succeeded = std::forward<Execute>(execute)(request);
    if (outputs)
        for (auto& output : retained) outputs->outputs.push_back(std::move(output));
    return succeeded;
}

// A native move already removed the source. Match the optimized-move protocol
// used by the host's other async file operations so the source cannot delete
// it a second time when EndOperation is delivered.
inline void ReportClipboardFileOperationEffect(IDataObject* dataObject, DWORD effect)
{
    if (!dataObject) return;
    HGLOBAL storage = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (!storage) return;
    auto* value = static_cast<DWORD*>(GlobalLock(storage));
    if (!value) { GlobalFree(storage); return; }
    *value = effect;
    GlobalUnlock(storage);
    FORMATETC format{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(
        L"Performed DropEffect")), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = storage;
    if (FAILED(dataObject->SetData(&format, &medium, TRUE)))
        ReleaseStgMedium(&medium);
}
}
