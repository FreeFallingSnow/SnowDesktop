#pragma once

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <sherrors.h>
#include <wrl/implements.h>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace snowdesktop::file_history
{
// Session-local history of operations performed by this worker. Never inspect
// Explorer's global undo stack or search the Recycle Bin by display name.
struct Identity
{
    DWORD volume = 0;
    DWORD high = 0;
    DWORD low = 0;
    FILETIME created{};
    bool valid = false;
    bool operator==(const Identity& other) const noexcept
    {
        return valid && other.valid && volume == other.volume && high == other.high &&
            low == other.low && CompareFileTime(&created, &other.created) == 0;
    }
};

inline Identity Identify(const std::wstring& path)
{
    Identity result;
    HANDLE file = CreateFileW(path.c_str(), 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return result;
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileInformationByHandle(file, &info))
        result = {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
            info.ftCreationTime, info.nFileIndexHigh != 0 || info.nFileIndexLow != 0};
    CloseHandle(file);
    return result;
}

inline std::wstring Path(IShellItem* item)
{
    PWSTR text = nullptr;
    std::wstring result;
    if (item && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &text)) && text)
        result = text;
    CoTaskMemFree(text);
    return result;
}

struct Entry
{
    enum class Kind { Rename, Delete } kind = Kind::Rename;
    std::wstring original;
    std::wstring current;
    Identity identity;
    std::vector<BYTE> recycledId;
};
using Group = std::vector<Entry>;
struct Description
{
    Entry::Kind kind = Entry::Kind::Rename;
    size_t count = 0;
    // Up to three actual paths, in the order the next command will apply.
    std::vector<std::pair<std::wstring, std::wstring>> items;
};
struct Result
{
    bool succeeded = false;
    std::vector<std::pair<std::wstring, std::wstring>> renames;
    std::vector<std::wstring> removed;
    std::vector<std::wstring> restored;
    std::wstring failedPath;
    HRESULT status = S_OK;
};

class Progress final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IFileOperationProgressSink>
{
public:
    Entry entry;
    Microsoft::WRL::ComPtr<IShellItem> requested;
    bool strictRecycle = false;
    bool started = false;
    bool rejected = false;
    bool reported = false;
    bool completed = false;
    HRESULT status = E_ABORT;
    std::function<void(const std::wstring&)> recycleStarted;

    bool Matches(IShellItem* item) const
    {
        int order = 1;
        return item && requested && SUCCEEDED(requested->Compare(item, SICHINT_CANONICAL, &order)) && order == 0;
    }
    IFACEMETHODIMP StartOperations() override { return S_OK; }
    IFACEMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
    IFACEMETHODIMP PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreMoveItem(DWORD flags, IShellItem* item, IShellItem*, LPCWSTR) override
    {
        if (!Matches(item)) return S_OK;
        // No replacement/merge, even if the destination appeared after preflight.
        if ((flags & TSF_OVERWRITE_EXIST) ||
            GetFileAttributesW(entry.original.c_str()) != INVALID_FILE_ATTRIBUTES)
            return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        return Identify(Path(item)) == entry.identity ? S_OK : HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    IFACEMETHODIMP PostMoveItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr, IShellItem* created) override
    {
        if (!Matches(item) || completed) return S_OK;
        status = hr;
        if (SUCCEEDED(hr) && hr != COPYENGINE_S_USER_IGNORED && created)
        {
            entry.original = Path(created);
            completed = !entry.original.empty();
        }
        return S_OK;
    }
    IFACEMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreDeleteItem(DWORD flags, IShellItem* item) override
    {
        if (!Matches(item)) return strictRecycle ? E_ABORT : S_OK;
        started = true;
        if (strictRecycle && !(flags & TSF_DELETE_RECYCLE_IF_POSSIBLE)) return E_ABORT;
        if ((strictRecycle || entry.identity.valid) && !(Identify(entry.original) == entry.identity))
        {
            rejected = true;
            status = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
            return status;
        }
        if (recycleStarted && (flags & TSF_DELETE_RECYCLE_IF_POSSIBLE))
        {
            // The Shell has accepted the recycle operation. Presentation
            // feedback must never change the outcome of a file operation.
            try { recycleStarted(entry.original); }
            catch (...) {}
        }
        return S_OK;
    }
    IFACEMETHODIMP PostDeleteItem(DWORD, IShellItem* item, HRESULT hr, IShellItem* recycled) override
    {
        if (!Matches(item) || completed || rejected) return S_OK;
        reported = true;
        status = hr;
        completed = SUCCEEDED(hr) && hr != COPYENGINE_S_USER_IGNORED;
        if (completed && recycled)
        {
            entry.current = Path(recycled);
            PIDLIST_ABSOLUTE id = nullptr;
            if (Identify(entry.current) == entry.identity && SUCCEEDED(SHGetIDListFromObject(recycled, &id)) && id)
            {
                const auto* bytes = reinterpret_cast<const BYTE*>(id);
                entry.recycledId.assign(bytes, bytes + ILGetSize(id));
            }
            CoTaskMemFree(id);
        }
        return S_OK;
    }
    IFACEMETHODIMP PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP UpdateProgress(UINT, UINT) override { return S_OK; }
    IFACEMETHODIMP ResetTimer() override { return S_OK; }
    IFACEMETHODIMP PauseTimer() override { return S_OK; }
    IFACEMETHODIMP ResumeTimer() override { return S_OK; }
};

struct DeleteFailure
{
    std::wstring path;
    HRESULT status;
};

inline HRESULT DeleteItems(const std::vector<std::wstring>& paths, DWORD flags, Group* recorded,
    std::vector<DeleteFailure>& failures, const std::function<void(const std::wstring&)>& recycleStarted,
    bool strict = false, const Identity* expected = nullptr,
    const std::vector<Identity>* dragIdentities = nullptr)
{
    using namespace Microsoft::WRL;
    if (paths.empty() || (dragIdentities && dragIdentities->size() != paths.size())) return E_INVALIDARG;
    const bool batch = paths.size() > 1 && !strict;
    DWORD options = (flags & ~static_cast<DWORD>(FOF_ALLOWUNDO)) | FOF_WANTNUKEWARNING;
    if (recorded) options |= FOFX_RECYCLEONDELETE;
    // NOERRORUI alone makes Shell skip errors. Keep confirmations and progress UI.
    if (batch) options |= FOF_NOERRORUI;
    else if (flags & FOF_NOERRORUI) options |= FOFX_EARLYFAILURE;

    std::vector<ComPtr<Progress>> pending;
    for (size_t i = 0; i < paths.size(); ++i)
    {
        const auto& path = paths[i];
        auto sink = Make<Progress>();
        if (!sink) return E_OUTOFMEMORY;
        sink->entry = {Entry::Kind::Delete, path, {}, Identify(path), {}};
        // Missing, unreadable or replaced while the target was copying. The
        // remaining sources still belong to this move. PreDeleteItem checks again.
        if (dragIdentities && !(sink->entry.identity == (*dragIdentities)[i])) continue;
        if (expected && !(sink->entry.identity == *expected)) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        if (strict && !sink->entry.identity.valid) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        sink->strictRecycle = strict;
        if (recorded) sink->recycleStarted = recycleStarted;
        const HRESULT parsed = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&sink->requested));
        if (FAILED(parsed)) failures.push_back({path, parsed});
        else pending.push_back(std::move(sink));
    }

    HRESULT result = S_OK;
    while (!pending.empty())
    {
        ComPtr<IFileOperation> operation;
        HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&operation));
        if (FAILED(hr)) return hr;
        hr = operation->SetOperationFlags(options);
        if (FAILED(hr)) return hr;
        std::vector<ComPtr<Progress>> queued;
        for (auto& sink : pending)
        {
            hr = operation->DeleteItem(sink->requested.Get(), sink.Get());
            if (FAILED(hr)) failures.push_back({sink->entry.original, hr});
            else queued.push_back(std::move(sink));
        }
        pending.clear();
        if (queued.empty()) break;
        const HRESULT performed = operation->PerformOperations();
        BOOL aborted = TRUE;
        const HRESULT queried = operation->GetAnyOperationsAborted(&aborted);
        result = FAILED(performed) ? performed : FAILED(queried) ? queried : aborted ? E_ABORT : S_OK;

        // A failing PreDeleteItem stops Shell's entire queue. Only our own
        // identity veto permits resuming untouched items with their original IDs.
        const bool resume = batch && std::any_of(queued.begin(), queued.end(),
            [](const auto& sink) { return sink->rejected; });
        for (auto& sink : queued)
        {
            if (sink->completed)
            {
                if (recorded && !sink->entry.recycledId.empty()) recorded->push_back(sink->entry);
                continue;
            }
            if (resume && !sink->started && !sink->reported)
            {
                pending.push_back(std::move(sink));
                continue;
            }
            if (sink->reported || sink->rejected)
            {
                const HRESULT status = sink->status;
                if (status != E_ABORT && status != COPYENGINE_E_CANCELLED &&
                    status != COPYENGINE_E_USER_CANCELLED && status != HRESULT_FROM_WIN32(ERROR_CANCELLED))
                    failures.push_back({sink->entry.original, FAILED(status) ? status : E_FAIL});
            }
            if (SUCCEEDED(result)) result = E_ABORT;
        }
    }
    return failures.empty() ? result : failures.front().status;
}

inline HRESULT Recycle(const std::vector<std::wstring>& paths, DWORD flags, Group& recorded,
    bool strict = false, const std::function<void(const std::wstring&)>& recycleStarted = {},
    const Identity* expected = nullptr)
{
    std::vector<DeleteFailure> failures;
    return DeleteItems(paths, flags, &recorded, failures, recycleStarted, strict, expected);
}

inline HRESULT Restore(Entry& entry)
{
    using namespace Microsoft::WRL;
    if (entry.recycledId.empty() || !(Identify(entry.current) == entry.identity))
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    if (GetFileAttributesW(entry.original.c_str()) != INVALID_FILE_ATTRIBUTES)
        return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
    const std::filesystem::path original(entry.original);
    ComPtr<IShellItem> folder;
    HRESULT hr = SHCreateItemFromParsingName(original.parent_path().c_str(), nullptr, IID_PPV_ARGS(&folder));
    if (FAILED(hr)) return hr; // Never recreate a removed parent directory.
    auto sink = Make<Progress>();
    if (!sink) return E_OUTOFMEMORY;
    sink->entry = entry;
    hr = SHCreateItemFromIDList(reinterpret_cast<PCIDLIST_ABSOLUTE>(entry.recycledId.data()),
        IID_PPV_ARGS(&sink->requested));
    if (FAILED(hr)) return hr;
    ComPtr<IFileOperation> operation;
    hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&operation));
    if (FAILED(hr)) return hr;
    hr = operation->SetOperationFlags(FOF_SILENT | FOF_NOERRORUI | FOFX_EARLYFAILURE |
        FOF_RENAMEONCOLLISION | FOF_NO_CONNECTED_ELEMENTS);
    if (SUCCEEDED(hr)) hr = operation->MoveItem(sink->requested.Get(), folder.Get(), original.filename().c_str(), sink.Get());
    if (FAILED(hr)) return hr;
    hr = operation->PerformOperations();
    // A committed item remains committed even if a later Shell callback fails.
    if (sink->completed)
    {
        entry.original = sink->entry.original;
        entry.recycledId.clear();
        return S_OK;
    }
    return FAILED(hr) ? hr : FAILED(sink->status) ? sink->status : E_ABORT;
}

inline HRESULT Rename(const std::wstring& from, const std::wstring& to, const Identity& expected)
{
    // Rename the verified handle, so a path replacement between validation and
    // commit cannot select a different file. ReplaceIfExists stays FALSE.
    HANDLE file = CreateFileW(from.c_str(), DELETE | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
    BY_HANDLE_FILE_INFORMATION info{};
    HRESULT hr = E_FAIL;
    if (GetFileInformationByHandle(file, &info))
    {
        const Identity actual{info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow, info.ftCreationTime, true};
        if (actual == expected)
        {
            // The Win32 API consumes a NUL-terminated path even though the
            // counted name excludes that terminator. Reserve and zero it.
            const size_t bytes = offsetof(FILE_RENAME_INFO, FileName) + (to.size() + 1) * sizeof(wchar_t);
            if (bytes <= MAXDWORD)
            {
                std::vector<BYTE> storage(bytes);
                auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
                rename->ReplaceIfExists = FALSE;
                rename->FileNameLength = static_cast<DWORD>(to.size() * sizeof(wchar_t));
                std::copy(to.begin(), to.end(), rename->FileName);
                hr = SetFileInformationByHandle(file, FileRenameInfo, rename, static_cast<DWORD>(bytes))
                    ? S_OK : HRESULT_FROM_WIN32(GetLastError());
            }
        }
        else hr = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    CloseHandle(file);
    if (SUCCEEDED(hr)) SHChangeNotify((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ?
        SHCNE_RENAMEFOLDER : SHCNE_RENAMEITEM, SHCNF_PATHW, from.c_str(), to.c_str());
    return hr;
}

class History
{
public:
    bool CanUndo() const noexcept { return canUndo_.load(); }
    bool CanRedo() const noexcept { return canRedo_.load(); }
    Description Describe(bool redo) const
    {
        std::lock_guard guard(descriptionMutex_);
        return redo ? redoDescription_ : undoDescription_;
    }
    void Clear() { undo_.clear(); redo_.clear(); Publish(); }
    void Record(Group group)
    {
        if (group.empty()) return;
        redo_.clear();
        if (undo_.size() == 32) undo_.erase(undo_.begin());
        undo_.push_back(std::move(group));
        Publish();
    }
    Result Apply(bool redo)
    {
        Result result;
        auto& source = redo ? redo_ : undo_;
        auto& destination = redo ? undo_ : redo_;
        if (source.empty()) { result.status = S_FALSE; return result; }
        Group pending = std::move(source.back());
        source.pop_back();
        Group failed, completed;
        // Undo a multi-file operation in reverse order; redo follows the
        // opposite order. Successful members are never retried after failure.
        for (auto it = pending.rbegin(); it != pending.rend(); ++it)
        {
            auto entry = *it;
            HRESULT hr;
            if (entry.kind == Entry::Kind::Rename)
            {
                const auto& from = redo ? entry.original : entry.current;
                const auto& to = redo ? entry.current : entry.original;
                hr = Rename(from, to, entry.identity);
                if (SUCCEEDED(hr)) result.renames.emplace_back(from, to);
            }
            else if (!redo)
            {
                hr = Restore(entry);
                if (SUCCEEDED(hr)) result.restored.push_back(entry.original);
            }
            else
            {
                Group recycled;
                hr = Identify(entry.original) == entry.identity ? Recycle({entry.original},
                    FOF_SILENT | FOF_NOERRORUI | FOF_NOCONFIRMATION, recycled, true)
                    : HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
                if (!recycled.empty()) { entry = std::move(recycled.front()); hr = S_OK; result.removed.push_back(entry.original); }
                else if (SUCCEEDED(hr)) hr = E_ABORT;
            }
            if (SUCCEEDED(hr)) completed.push_back(std::move(entry));
            else
            {
                if (result.failedPath.empty()) { result.failedPath = entry.original; result.status = hr; }
                failed.push_back(std::move(entry));
            }
        }
        result.succeeded = failed.empty();
        if (!failed.empty()) { std::reverse(failed.begin(), failed.end()); source.push_back(std::move(failed)); }
        if (!completed.empty()) destination.push_back(std::move(completed));
        Publish();
        return result;
    }
private:
    static Description Describe(const std::vector<Group>& groups, bool redo)
    {
        Description result;
        if (groups.empty() || groups.back().empty()) return result;
        const auto& group = groups.back();
        result.kind = group.front().kind;
        result.count = group.size();
        for (auto item = group.rbegin(); item != group.rend() && result.items.size() < 3; ++item)
            if (result.kind == Entry::Kind::Rename)
                result.items.emplace_back(redo ? item->original : item->current, redo ? item->current : item->original);
            else result.items.emplace_back(item->original, L"");
        return result;
    }
    void Publish()
    {
        std::lock_guard guard(descriptionMutex_);
        undoDescription_ = Describe(undo_, false);
        redoDescription_ = Describe(redo_, true);
        canUndo_ = !undo_.empty(); canRedo_ = !redo_.empty();
    }
    std::vector<Group> undo_, redo_; // Used only by the serial STA.
    std::atomic<bool> canUndo_{false}, canRedo_{false};
    mutable std::mutex descriptionMutex_;
    Description undoDescription_, redoDescription_;
};
}
