#include "shell_file_operation_worker.h"
#include "platform/operation_feedback.h"
#include "shell_file_operation_progress.h"
#include "shell_file_history.h"
#include "desktop/desktop_content_duplicates.h"
#include "drag_drop/clipboard_file_operation.h"

#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shldisp.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <filesystem>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

namespace snowdesktop
{
namespace
{

using Microsoft::WRL::ComPtr;

std::wstring ResolveDuplicateCopyName(const ShellFileOperationStep& step, DWORD attributes)
{
    const auto& source = step.sources.front();
    const auto& suffixes = *step.duplicateCopySuffixes;
    const auto* filename = PathFindFileNameW(source.c_str());
    const bool directory = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
    const auto* extension = directory ? filename + wcslen(filename) : PathFindExtensionW(filename);
    const std::wstring stem(filename, extension);
    const auto folder = std::filesystem::path(step.destination);
    const auto nameAvailable = [&](const std::wstring& name) {
        return GetFileAttributesW((folder / name).c_str()) == INVALID_FILE_ATTRIBUTES &&
            std::ranges::none_of(suffixes.desktopDirectories, [&](const auto& directory) {
                return GetFileAttributesW((std::filesystem::path(directory) / name).c_str()) != INVALID_FILE_ATTRIBUTES;
            });
    };
    const auto numberPosition = suffixes.numbered.find(L"{0}");
    for (int index = 1; index <= 1000; ++index)
    {
        auto suffix = index == 1 ? suffixes.first : index == 1000 ? suffixes.last : suffixes.numbered;
        if (index > 1 && index < 1000 && numberPosition != std::wstring::npos)
            suffix.replace(numberPosition, 3, std::to_wstring(index));
        auto name = stem + suffix + extension;
        if (nameAvailable(name))
            return name;
    }
    return {};
}

DWORD CopyExactFile(const std::wstring& source, const std::wstring& destination,
    const std::shared_ptr<ShellFileOperationResult>& result)
{
    // The caller owns name selection. Commit only to a free destination.
    if (!CopyFileW(source.c_str(), destination.c_str(), TRUE))
        return GetLastError();
    if (result)
        result->outputs.push_back({source, destination, false});
    return ERROR_SUCCESS;
}

class FileDropDataObject final : public IDataObject
{
public:
    explicit FileDropDataObject(std::vector<std::wstring> paths)
        : paths_(std::move(paths)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(
        REFIID iid, void** object) override
    {
        if (!object)
            return E_POINTER;
        *object = nullptr;
        if (iid == IID_IUnknown || iid == IID_IDataObject)
        {
            *object = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(
            InterlockedIncrement(&referenceCount_));
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG remaining = InterlockedDecrement(&referenceCount_);
        if (remaining == 0)
            delete this;
        return static_cast<ULONG>(remaining);
    }

    HRESULT STDMETHODCALLTYPE GetData(
        FORMATETC* format, STGMEDIUM* medium) override
    {
        if (!format || !medium)
            return E_POINTER;
        const HRESULT supported = QueryGetData(format);
        if (FAILED(supported))
            return supported;

        size_t characterCount = 1;
        for (const auto& path : paths_)
            characterCount += path.size() + 1;
        const SIZE_T byteCount = sizeof(DROPFILES) +
            characterCount * sizeof(wchar_t);
        HGLOBAL storage = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT,
            byteCount);
        if (!storage)
            return STG_E_MEDIUMFULL;

        auto* drop = static_cast<DROPFILES*>(GlobalLock(storage));
        if (!drop)
        {
            GlobalFree(storage);
            return STG_E_MEDIUMFULL;
        }
        drop->pFiles = sizeof(DROPFILES);
        drop->fWide = TRUE;
        auto* destination = reinterpret_cast<wchar_t*>(
            reinterpret_cast<BYTE*>(drop) + drop->pFiles);
        for (const auto& path : paths_)
        {
            std::copy(path.begin(), path.end(), destination);
            destination += path.size();
            *destination++ = L'\0';
        }
        *destination = L'\0';
        GlobalUnlock(storage);

        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = storage;
        medium->pUnkForRelease = nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(
        FORMATETC*, STGMEDIUM*) override
    {
        return DATA_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override
    {
        if (!format)
            return E_POINTER;
        if (format->cfFormat != CF_HDROP ||
            format->dwAspect != DVASPECT_CONTENT ||
            format->lindex != -1 ||
            (format->tymed & TYMED_HGLOBAL) == 0)
            return DV_E_FORMATETC;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(
        FORMATETC*, FORMATETC* output) override
    {
        if (!output)
            return E_POINTER;
        output->ptd = nullptr;
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetData(
        FORMATETC*, STGMEDIUM*, BOOL) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumFormatEtc(
        DWORD direction, IEnumFORMATETC** enumerator) override
    {
        if (!enumerator)
            return E_POINTER;
        *enumerator = nullptr;
        if (direction != DATADIR_GET)
            return E_NOTIMPL;
        FORMATETC format{
            CF_HDROP, nullptr, DVASPECT_CONTENT, -1,
            TYMED_HGLOBAL };
        return SHCreateStdEnumFmtEtc(1, &format, enumerator);
    }

    HRESULT STDMETHODCALLTYPE DAdvise(
        FORMATETC*, DWORD, IAdviseSink*, DWORD*) override
    {
        return OLE_E_ADVISENOTSUPPORTED;
    }

    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override
    {
        return OLE_E_ADVISENOTSUPPORTED;
    }

    HRESULT STDMETHODCALLTYPE EnumDAdvise(
        IEnumSTATDATA**) override
    {
        return OLE_E_ADVISENOTSUPPORTED;
    }

private:
    ~FileDropDataObject() = default;

    LONG referenceCount_ = 1;
    std::vector<std::wstring> paths_;
};

// The outer SnowDesktop drop target owns the asynchronous OLE operation.  A
// Shell target invoked on the worker must therefore see an ordinary
// IDataObject; otherwise it can start a second asynchronous operation against
// the same source and race our EndOperation call.
class SynchronousDataObjectView final : public IDataObject
{
public:
    explicit SynchronousDataObjectView(ComPtr<IDataObject> inner)
        : inner_(std::move(inner)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(
        REFIID iid, void** object) override
    {
        if (!object)
            return E_POINTER;
        *object = nullptr;
        if (iid == IID_IUnknown || iid == IID_IDataObject)
        {
            *object = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        if (iid == IID_IDataObjectAsyncCapability)
            return E_NOINTERFACE;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(
            InterlockedIncrement(&referenceCount_));
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG remaining = InterlockedDecrement(&referenceCount_);
        if (remaining == 0)
            delete this;
        return static_cast<ULONG>(remaining);
    }

    HRESULT STDMETHODCALLTYPE GetData(
        FORMATETC* format, STGMEDIUM* medium) override
    {
        return inner_ ? inner_->GetData(format, medium) : E_UNEXPECTED;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(
        FORMATETC* format, STGMEDIUM* medium) override
    {
        return inner_ ? inner_->GetDataHere(format, medium) : E_UNEXPECTED;
    }

    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override
    {
        return inner_ ? inner_->QueryGetData(format) : E_UNEXPECTED;
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(
        FORMATETC* input, FORMATETC* output) override
    {
        return inner_ ? inner_->GetCanonicalFormatEtc(input, output)
                      : E_UNEXPECTED;
    }

    HRESULT STDMETHODCALLTYPE SetData(
        FORMATETC* format, STGMEDIUM* medium, BOOL release) override
    {
        const CLIPFORMAT performedFormat = static_cast<CLIPFORMAT>(
            RegisterClipboardFormatW(CFSTR_PERFORMEDDROPEFFECT));
        if (format && medium && performedFormat &&
            format->cfFormat == performedFormat &&
            medium->tymed == TYMED_HGLOBAL && medium->hGlobal &&
            GlobalSize(medium->hGlobal) >= sizeof(DWORD))
        {
            const auto* value = static_cast<const DWORD*>(
                GlobalLock(medium->hGlobal));
            if (value)
            {
                performedEffect_ = *value &
                    (DROPEFFECT_COPY | DROPEFFECT_MOVE |
                     DROPEFFECT_LINK);
                hasPerformedEffect_ = true;
                GlobalUnlock(medium->hGlobal);
            }
        }
        return inner_ ? inner_->SetData(format, medium, release)
                      : E_UNEXPECTED;
    }

    HRESULT STDMETHODCALLTYPE EnumFormatEtc(
        DWORD direction, IEnumFORMATETC** enumerator) override
    {
        return inner_ ? inner_->EnumFormatEtc(direction, enumerator)
                      : E_UNEXPECTED;
    }

    HRESULT STDMETHODCALLTYPE DAdvise(
        FORMATETC* format, DWORD flags, IAdviseSink* sink,
        DWORD* connection) override
    {
        return inner_ ? inner_->DAdvise(
            format, flags, sink, connection) : E_UNEXPECTED;
    }

    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD connection) override
    {
        return inner_ ? inner_->DUnadvise(connection) : E_UNEXPECTED;
    }

    HRESULT STDMETHODCALLTYPE EnumDAdvise(
        IEnumSTATDATA** enumerator) override
    {
        return inner_ ? inner_->EnumDAdvise(enumerator) : E_UNEXPECTED;
    }

    bool TryGetPerformedEffect(DWORD& effect) const
    {
        if (!hasPerformedEffect_)
            return false;
        effect = performedEffect_;
        return true;
    }

private:
    ~SynchronousDataObjectView() = default;

    LONG referenceCount_ = 1;
    ComPtr<IDataObject> inner_;
    DWORD performedEffect_ = DROPEFFECT_NONE;
    bool hasPerformedEffect_ = false;
};

ComPtr<IDataObject> CreateHDropDataObject(
    const std::vector<std::wstring>& paths)
{
    ComPtr<IDataObject> dataObject;
    dataObject.Attach(new (std::nothrow) FileDropDataObject(paths));
    return dataObject;
}

std::wstring BuildPathList(const std::vector<std::wstring>& paths)
{
    std::wstring result;
    for (const auto& path : paths)
    {
        if (path.empty())
            continue;
        result.append(path);
        result.push_back(L'\0');
    }
    result.push_back(L'\0');
    return result;
}

std::wstring BuildDestination(const std::wstring& destination)
{
    if (destination.empty())
        return {};
    std::wstring result = destination;
    result.push_back(L'\0');
    result.push_back(L'\0');
    return result;
}

ComPtr<IDataObject> CreateFileDataObject(
    const std::vector<std::wstring>& paths)
{
    std::vector<PIDLIST_ABSOLUTE> pidls;
    pidls.reserve(paths.size());
    for (const auto& path : paths)
    {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (path.empty() || FAILED(SHParseDisplayName(
                path.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl)
        {
            if (pidl)
                CoTaskMemFree(pidl);
            for (PIDLIST_ABSOLUTE parsed : pidls)
                CoTaskMemFree(parsed);
            return nullptr;
        }
        pidls.push_back(pidl);
    }

    const auto releasePidls = [&pidls]() {
        for (PIDLIST_ABSOLUTE pidl : pidls)
            CoTaskMemFree(pidl);
    };
    if (pidls.empty())
        return nullptr;

    PIDLIST_ABSOLUTE parent = ILCloneFull(pidls.front());
    if (!parent || !ILRemoveLastID(parent))
    {
        if (parent)
            CoTaskMemFree(parent);
        releasePidls();
        return nullptr;
    }
    std::vector<PCUITEMID_CHILD> childItems;
    childItems.reserve(pidls.size());
    for (PIDLIST_ABSOLUTE pidl : pidls)
    {
        PIDLIST_ABSOLUTE candidateParent = ILCloneFull(pidl);
        if (!candidateParent || !ILRemoveLastID(candidateParent) ||
            !ILIsEqual(parent, candidateParent))
        {
            if (candidateParent)
                CoTaskMemFree(candidateParent);
            CoTaskMemFree(parent);
            releasePidls();
            return CreateHDropDataObject(paths);
        }
        CoTaskMemFree(candidateParent);
        childItems.push_back(ILFindLastID(pidl));
    }
    ComPtr<IDataObject> dataObject;
    const HRESULT dataResult = SHCreateDataObject(
        parent,
        static_cast<UINT>(childItems.size()),
        childItems.data(),
        nullptr,
        IID_PPV_ARGS(&dataObject));
    CoTaskMemFree(parent);
    releasePidls();
    if (FAILED(dataResult))
        return CreateHDropDataObject(paths);
    return dataObject;
}

template<typename Interface>
ComPtr<Interface> ConsumeMarshaledInterface(ComPtr<IStream>& stream)
{
    ComPtr<Interface> result;
    if (!stream)
        return result;
    IStream* rawStream = stream.Detach();
    if (FAILED(CoGetInterfaceAndReleaseStream(
            rawStream, IID_PPV_ARGS(&result))))
        result.Reset();
    return result;
}

void CancelShellDropRequest(ShellDropRequest request)
{
    ComPtr<IDataObjectAsyncCapability> asyncCapability =
        ConsumeMarshaledInterface<IDataObjectAsyncCapability>(
            request.marshaledAsyncCapability);
    // Consume the data-object marshal packet even though the cancelled task
    // will not use it. Releasing IStream alone does not release marshal data.
    (void)ConsumeMarshaledInterface<IDataObject>(
        request.marshaledDataObject);
    if (asyncCapability)
        asyncCapability->EndOperation(E_ABORT, nullptr, DROPEFFECT_NONE);
}

bool TryGetDropEffectData(IDataObject* dataObject, DWORD& effect)
{
    effect = DROPEFFECT_NONE;
    if (!dataObject)
        return false;
    const CLIPFORMAT format = static_cast<CLIPFORMAT>(
        RegisterClipboardFormatW(CFSTR_PERFORMEDDROPEFFECT));
    if (!format)
        return false;

    FORMATETC formatEtc{
        format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM medium{};
    if (FAILED(dataObject->GetData(&formatEtc, &medium)) ||
        medium.tymed != TYMED_HGLOBAL || !medium.hGlobal)
        return false;

    const auto* value = static_cast<const DWORD*>(
        GlobalLock(medium.hGlobal));
    if (!value || GlobalSize(medium.hGlobal) < sizeof(DWORD))
    {
        if (value)
            GlobalUnlock(medium.hGlobal);
        ReleaseStgMedium(&medium);
        return false;
    }
    effect = *value &
        (DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK);
    GlobalUnlock(medium.hGlobal);
    ReleaseStgMedium(&medium);
    return true;
}

} // namespace

ShellFileOperationStep CaptureDragSourceRemoval(std::vector<std::wstring> paths)
{
    if (paths.empty()) return {};
    ShellFileOperationStep step{FO_DELETE, std::move(paths), {},
        static_cast<FILEOP_FLAGS>(FOF_ALLOWUNDO | FOF_NOCONFIRMATION)};
    auto identities = std::make_shared<std::vector<file_history::Identity>>();
    identities->reserve(step.sources.size());
    for (const auto& path : step.sources) identities->push_back(file_history::Identify(path));
    step.dragIdentities = std::move(identities);
    return step;
}

ShellFileOperationRequest CreateRecycleBinDeleteRequest(
    std::vector<std::wstring> sources)
{
    ShellFileOperationRequest request;
    if (sources.empty())
        return request;

    request.steps.push_back({
        FO_DELETE,
        std::move(sources),
        {},
        static_cast<FILEOP_FLAGS>(
            FOF_ALLOWUNDO |
            FOF_NOCONFIRMATION |
            FOF_WANTNUKEWARNING) });
    return request;
}

ShellFileOperationWorker::ShellFileOperationWorker()
    : history_(std::make_shared<file_history::History>()) {}

bool ShellFileOperationWorker::CanUndo() const { return history_->CanUndo(); }
bool ShellFileOperationWorker::CanRedo() const { return history_->CanRedo(); }
file_history::Description ShellFileOperationWorker::DescribeHistory(bool redo) const { return history_->Describe(redo); }

bool ShellFileOperationWorker::EnqueueHistory(bool redo,
    std::shared_ptr<file_history::Result> result, Completion completion)
{
    if (!result) return false;
    return Enqueue(ShellReadRequest{[this, redo, result]() {
        *result = history_->Apply(redo);
        if (!result->failedPath.empty())
            operation_feedback::Report({"app.operation.fileFailed", result->failedPath,
                static_cast<DWORD>(result->status)});
        return result->succeeded;
    }}, std::move(completion));
}

ShellFileOperationWorker::~ShellFileOperationWorker()
{
    Stop();
}

bool ShellFileOperationWorker::Enqueue(
    ShellFileOperationRequest request, Completion completion)
{
    if (request.steps.empty() && request.exactFileCopies.empty() &&
        request.shortcuts.empty() && !request.desktopDuplicate)
        return false;

    Task pending{ std::move(request), std::move(completion) };
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_)
            return false;
        try
        {
            tasks_.push_back(std::move(pending));
        }
        catch (...)
        {
            return false;
        }
        if (!started_)
        {
            try
            {
                thread_ = std::thread(&ShellFileOperationWorker::Run, this);
                started_ = true;
            }
            catch (...)
            {
                tasks_.pop_back();
                return false;
            }
        }
    }
    cv_.notify_one();
    return true;
}

bool ShellFileOperationWorker::Enqueue(
    ShellDropRequest request, Completion completion)
{
    if ((request.sources.empty() && !request.marshaledDataObject) ||
        request.targetParsingName.empty())
    {
        CancelShellDropRequest(std::move(request));
        return false;
    }

    Task pending{ std::move(request), std::move(completion) };
    Task cancelledTask;
    bool cancelled = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_)
        {
            cancelledTask = std::move(pending);
            cancelled = true;
        }
        else
        {
            try
            {
                tasks_.push_back(std::move(pending));
            }
            catch (...)
            {
                cancelledTask = std::move(pending);
                cancelled = true;
            }
            if (!cancelled && !started_)
            {
                try
                {
                    thread_ = std::thread(
                        &ShellFileOperationWorker::Run, this);
                    started_ = true;
                }
                catch (...)
                {
                    cancelledTask = std::move(tasks_.back());
                    tasks_.pop_back();
                    cancelled = true;
                }
            }
        }
    }
    if (cancelled)
    {
        if (auto* drop = std::get_if<ShellDropRequest>(
                &cancelledTask.request))
            CancelShellDropRequest(std::move(*drop));
        return false;
    }
    cv_.notify_one();
    return true;
}

void ShellFileOperationWorker::Stop()
{
    std::deque<Task> cancelled;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_)
            return;
        stopping_ = true;
        cancelled.swap(tasks_);
    }

    for (auto& task : cancelled)
    {
        if (auto* drop = std::get_if<ShellDropRequest>(&task.request))
            CancelShellDropRequest(std::move(*drop));
        if (task.completion)
            task.completion(false);
        if (task.renameCompletion)
        {
            ShellRenameResult result;
            result.sourcePath =
                std::get<ShellRenameRequest>(task.request).sourcePath;
            task.renameCompletion(std::move(result));
        }
    }

    cv_.notify_all();
    if (thread_.joinable())
    {
        // An unread marshaled source can be released as the last task leaves
        // Run(). Its proxy may call back into this STA during unmarshal/release.
        // A plain join would prevent that COM call from completing shutdown.
        HANDLE finished = thread_.native_handle();
        DWORD index = 0;
        CoWaitForMultipleHandles(COWAIT_DEFAULT, INFINITE, 1, &finished, &index);
        thread_.join();
    }
}

bool ShellFileOperationWorker::Enqueue(
    ShellRenameRequest request, RenameCompletion completion)
{
    if (request.sourcePath.empty() || request.newName.empty())
        return false;
    Task pending{ std::move(request), {}, std::move(completion) };
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_)
            return false;
        try
        {
            tasks_.push_back(std::move(pending));
        }
        catch (...)
        {
            return false;
        }
        if (!started_)
        {
            try
            {
                thread_ = std::thread(&ShellFileOperationWorker::Run, this);
                started_ = true;
            }
            catch (...)
            {
                tasks_.pop_back();
                return false;
            }
        }
    }
    cv_.notify_one();
    return true;
}

bool ShellFileOperationWorker::Enqueue(ShellReadRequest request, Completion completion)
{
    if (!request.read)
        return false;
    Task pending{ std::move(request), std::move(completion), {} };
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_)
            return false;
        try
        {
            tasks_.push_back(std::move(pending));
            if (!started_)
            {
                thread_ = std::thread(&ShellFileOperationWorker::Run, this);
                started_ = true;
            }
        }
        catch (...)
        {
            if (!started_ && !tasks_.empty())
                tasks_.pop_back();
            return false;
        }
    }
    cv_.notify_one();
    return true;
}

ShellRenameResult ShellFileOperationWorker::Execute(
    const ShellRenameRequest& request)
{
    ShellRenameResult result;
    result.sourcePath = request.sourcePath;
    const ULONGLONG started = GetTickCount64();
    const auto finish = [&]() {
        result.elapsedMs = GetTickCount64() - started;
        return std::move(result);
    };
    if (request.newName.empty() || request.newName == L"." ||
        request.newName == L".." ||
        request.newName.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos)
    {
        result.status = E_INVALIDARG;
        return finish();
    }

    const std::filesystem::path source(request.sourcePath);
    const auto directory = source.parent_path();
    if (!source.is_absolute() || !source.has_filename())
    {
        result.status = E_INVALIDARG;
        return finish();
    }
    const auto samePath = [](const std::wstring& left, const std::wstring& right) {
        return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
    };
    std::wstring uniqueName = request.newName;
    // Preserve the existing collision suffix convention, but use the actual
    // source directory (including the public desktop) and allow case changes.
    const DWORD sourceAttributes = GetFileAttributesW(source.c_str());
    const bool isDirectory = sourceAttributes != INVALID_FILE_ATTRIBUTES &&
        (sourceAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const std::filesystem::path desired(request.newName);
    const std::wstring stem = isDirectory ? request.newName : desired.stem().wstring();
    const std::wstring extension = isDirectory ? L"" : desired.extension().wstring();
    for (int suffix = 2; suffix <= 1000; ++suffix)
    {
        const auto candidate = directory / uniqueName;
        if (CompareStringOrdinal(candidate.c_str(), -1, source.c_str(), -1,
                TRUE) == CSTR_EQUAL ||
            GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES)
            break;
        uniqueName = stem + L" (" + std::to_wstring(suffix) + L")" + extension;
    }

    ComPtr<IShellFolder> parent;
    PIDLIST_ABSOLUTE sourceId = nullptr;
    PIDLIST_ABSOLUTE parentId = nullptr;
    PCUITEMID_CHILD child = nullptr;
    bool desktopChild = false;
    if (!request.desktopChildId.empty())
    {
        // Items supplied by an additional filesystem directory can carry an
        // absolute PIDL in the desktop model. Only a verified direct child
        // may be passed to the desktop folder's SetNameOf.
        const auto* id = reinterpret_cast<PCIDLIST_ABSOLUTE>(request.desktopChildId.data());
        PWSTR path = nullptr;
        if (!ILIsEmpty(id) && ILIsChild(id) &&
            SUCCEEDED(SHGetNameFromIDList(id, SIGDN_FILESYSPATH, &path)))
            desktopChild = path && samePath(source.wstring(), path);
        CoTaskMemFree(path);
    }
    if (desktopChild)
    {
        result.status = SHGetDesktopFolder(&parent);
        if (SUCCEEDED(result.status))
            result.status = SHGetSpecialFolderLocation(
                nullptr, CSIDL_DESKTOP, &parentId);
        child = reinterpret_cast<PCUITEMID_CHILD>(request.desktopChildId.data());
    }
    else
    {
        result.status = SHParseDisplayName(
            source.c_str(), nullptr, &sourceId, 0, nullptr);
        if (SUCCEEDED(result.status))
            result.status = SHBindToParent(sourceId, IID_PPV_ARGS(&parent), &child);
        if (SUCCEEDED(result.status))
        {
            parentId = ILCloneFull(sourceId);
            if (parentId)
                ILRemoveLastID(parentId);
        }
    }
    if (FAILED(result.status) || !parent || !parentId)
    {
        if (SUCCEEDED(result.status))
            result.status = E_OUTOFMEMORY;
        ILFree(sourceId);
        ILFree(parentId);
        return finish();
    }

    PITEMID_CHILD renamedChild = nullptr;
    result.status = parent->SetNameOf(
        nullptr, child, uniqueName.c_str(), SHGDN_NORMAL, &renamedChild);
    if (SUCCEEDED(result.status) && renamedChild)
    {
        PIDLIST_ABSOLUTE absolute = ILCombine(parentId, renamedChild);
        if (absolute)
        {
            const auto* bytes = reinterpret_cast<const BYTE*>(absolute);
            result.absoluteId.assign(bytes, bytes + ILGetSize(absolute));
            if (desktopChild)
            {
                bytes = reinterpret_cast<const BYTE*>(renamedChild);
                result.desktopChildId.assign(bytes, bytes + ILGetSize(renamedChild));
            }
            PWSTR path = nullptr;
            if (SUCCEEDED(SHGetNameFromIDList(absolute, SIGDN_FILESYSPATH, &path)))
            {
                if (path && samePath(directory.wstring(), std::filesystem::path(path).parent_path().wstring()))
                    result.path = path;
                CoTaskMemFree(path);
            }
            SHFILEINFOW info{};
            const bool hasInfo = SHGetFileInfoW(
                reinterpret_cast<LPCWSTR>(absolute), 0, &info, sizeof(info),
                SHGFI_PIDL | SHGFI_SYSICONINDEX | SHGFI_DISPLAYNAME | SHGFI_TYPENAME) != 0;
            result.displayName = info.szDisplayName;
            result.typeName = info.szTypeName;
            result.sysIconIndex = info.iIcon;
            result.metadataComplete = hasInfo && !result.path.empty() &&
                GetFileAttributesExW(result.path.c_str(), GetFileExInfoStandard,
                    &result.attributes) != FALSE;
            ILFree(absolute);
        }
    }
    ILFree(renamedChild);
    ILFree(sourceId);
    ILFree(parentId);
    return finish();
}

bool ShellFileOperationWorker::Execute(
    const ShellFileOperationRequest& request, std::vector<file_history::Entry>* recycled)
{
    if (request.desktopDuplicate)
        return request.backgroundMaintenance && request.desktopDuplicate->Recycle();
    bool attempted = false;
    std::optional<operation_feedback::Failure> failure;
    const auto isCancellation = [](DWORD code) {
        return code == ERROR_CANCELLED || code == static_cast<DWORD>(E_ABORT) ||
            code == static_cast<DWORD>(COPYENGINE_E_USER_CANCELLED) ||
            code == static_cast<DWORD>(HRESULT_FROM_WIN32(ERROR_CANCELLED));
    };
    const auto record = [&](const std::wstring& path, DWORD code) {
        if (!failure)
        {
            // Cancellation is a batch outcome, not a new system error. The
            // existing partial-operation message still has to identify work
            // left incomplete; raw cancellation errors are globally silent.
            const bool cancelled = isCancellation(code);
            failure = operation_feedback::Failure{"app.operation.fileFailed", path,
                cancelled ? ERROR_SUCCESS : code, cancelled};
        }
    };
    const auto incompleteStep = [&](const ShellFileOperationStep& step) {
        std::wstring detail;
        for (const auto& source : step.sources)
        {
            const bool completed = request.result && std::any_of(
                request.result->outputs.begin(), request.result->outputs.end(),
                [&](const auto& output) { return _wcsicmp(output.source.c_str(), source.c_str()) == 0; });
            if (!completed)
            {
                if (!detail.empty()) detail += L"\n";
                detail += source;
            }
        }
        if (!step.destination.empty()) detail += L"\n" + step.destination;
        return detail;
    };
    bool allSucceeded = true;
    std::vector<std::wstring> unstarted;
    if (request.result) request.result->outputs.clear();
    for (const auto& step : request.steps)
    {
        if (!allSucceeded)
        {
            unstarted.insert(unstarted.end(), step.sources.begin(), step.sources.end());
            continue;
        }
        if (step.function == 0 || step.sources.empty())
            continue;
        attempted = true;

        const bool recycle = (step.flags & FOF_ALLOWUNDO) != 0;
        if (step.function == FO_DELETE && (step.dragIdentities || (recycled && recycle) || step.sources.size() > 1))
        {
            file_history::Group discarded;
            std::vector<file_history::DeleteFailure> errors;
            const HRESULT status = file_history::DeleteItems(step.sources, step.flags,
                recycle ? (recycled ? recycled : &discarded) : nullptr, errors, request.recycleStarted,
                false, nullptr, step.dragIdentities.get());
            if (FAILED(status))
            {
                allSucceeded = false;
                const auto code = static_cast<DWORD>(status);
                if (!errors.empty())
                {
                    std::wstring detail;
                    for (const auto& error : errors)
                    {
                        if (!detail.empty()) detail += L"\n";
                        detail += error.path;
                        const DWORD reason = error.status == COPYENGINE_E_SHARING_VIOLATION_SRC
                            ? ERROR_SHARING_VIOLATION : static_cast<DWORD>(error.status);
                        wchar_t message[512]{};
                        if (FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                            nullptr, reason, 0, message, static_cast<DWORD>(std::size(message)), nullptr))
                        {
                            detail += L" — ";
                            detail += message;
                            detail.erase(detail.find_last_not_of(L"\r\n") + 1);
                        }
                    }
                    record(detail, ERROR_SUCCESS);
                }
                else if (!isCancellation(code) && status != COPYENGINE_E_CANCELLED &&
                    status != HRESULT_FROM_WIN32(ERROR_TIMEOUT) &&
                    status != HRESULT_FROM_WIN32(WAIT_TIMEOUT))
                    record({}, code);
            }
            continue;
        }

        const bool namedCopy = step.function == FO_COPY && step.duplicateCopySuffixes;
        if (namedCopy || (request.result && (step.function == FO_COPY || step.function == FO_MOVE)))
        {
            const auto result = request.result ? request.result : std::make_shared<ShellFileOperationResult>();
            const auto& source = step.sources.front();
            const DWORD attributes = namedCopy ? GetFileAttributesW(source.c_str()) : INVALID_FILE_ATTRIBUTES;
            auto name = namedCopy ? ResolveDuplicateCopyName(step, attributes) : step.destinationName;
            if (namedCopy && name.empty())
            {
                allSucceeded = false;
                record(source, ERROR_FILE_EXISTS);
                continue;
            }
            constexpr DWORD shellCopyAttributes = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
                FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_DEVICE;
            if (namedCopy && step.sources.size() == 1 && !name.empty() &&
                attributes != INVALID_FILE_ATTRIBUTES && !(attributes & shellCopyAttributes))
            {
                // Copy ordinary duplicates on the worker without opening a
                // separate Shell operation for each requested filename.
                const auto folder = std::filesystem::path(step.destination);
                auto destination = (folder / name).wstring();
                DWORD error = CopyExactFile(source, destination, result);
                for (unsigned retry = 0; retry < 3 && (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS); ++retry)
                {
                    name = ResolveDuplicateCopyName(step, attributes);
                    if (name.empty()) break;
                    destination = (folder / name).wstring();
                    error = CopyExactFile(source, destination, result);
                }
                if (error == ERROR_SUCCESS) continue;
                allSucceeded = false;
                record(source + L"\n" + destination, error);
                continue;
            }
            HRESULT status = S_OK;
            bool shellHandledErrors = false;
            if (!ExecuteTrackedDropStep(step, result, status, shellHandledErrors, name,
                    request.backgroundMaintenance && step.function == FO_MOVE && step.sources.size() > 1))
            {
                allSucceeded = false;
                if (!shellHandledErrors || isCancellation(static_cast<DWORD>(status)))
                    record(incompleteStep(step), static_cast<DWORD>(status));
            }
            continue;
        }

        const std::wstring sources = BuildPathList(step.sources);
        const std::wstring destination =
            BuildDestination(step.destination);
        SHFILEOPSTRUCTW operation{};
        operation.hwnd = nullptr;
        operation.wFunc = step.function;
        operation.pFrom = sources.c_str();
        operation.pTo = destination.empty()
            ? nullptr : destination.c_str();
        operation.fFlags = step.flags;

        const int result = SHFileOperationW(&operation);
        if (result != 0 || operation.fAnyOperationsAborted)
        {
            allSucceeded = false;
            // SHFileOperation has its own legacy error values. Keep their raw
            // number instead of incorrectly translating them as Win32 codes.
            if (operation.fAnyOperationsAborted || result == 0x75 || result == ERROR_CANCELLED)
            {
                if (step.function != FO_DELETE) record(incompleteStep(step), ERROR_CANCELLED);
            }
            else if (result != 0 &&
                (step.flags & FOF_NOERRORUI))
                record(step.sources.front() + L"\n" + step.destination +
                    L"\nSHFileOperation: " + std::to_wstring(result), 0);
        }
    }
    for (const auto& copy : request.exactFileCopies)
    {
        if (!allSucceeded)
        {
            if (!copy.source.empty()) unstarted.push_back(copy.source);
            continue;
        }
        if (copy.source.empty() || copy.destination.empty())
            continue;
        attempted = true;
        const DWORD error = CopyExactFile(copy.source, copy.destination, request.result);
        if (error != ERROR_SUCCESS)
        {
            record(copy.source + L"\n" + copy.destination, error);
            allSucceeded = false;
        }
    }
    for (const auto& shortcut : request.shortcuts)
    {
        if (!allSucceeded)
        {
            if (!shortcut.source.empty()) unstarted.push_back(shortcut.source);
            continue;
        }
        if (shortcut.source.empty() || shortcut.destination.empty())
            continue;
        attempted = true;

        ComPtr<IShellLinkW> shellLink;
        HRESULT status = CoCreateInstance(
                CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&shellLink));
        if (FAILED(status) || !shellLink)
        {
            record(shortcut.destination, static_cast<DWORD>(status));
            allSucceeded = false;
            continue;
        }
        status = shortcut.targetId.empty()
            ? shellLink->SetPath(shortcut.source.c_str())
            : shellLink->SetIDList(reinterpret_cast<PCIDLIST_ABSOLUTE>(shortcut.targetId.data()));
        if (FAILED(status))
        {
            record(shortcut.destination, static_cast<DWORD>(status));
            allSucceeded = false;
            continue;
        }
        if (!shortcut.workingDirectory.empty() &&
            FAILED(status = shellLink->SetWorkingDirectory(
                shortcut.workingDirectory.c_str())))
        {
            record(shortcut.destination, static_cast<DWORD>(status));
            allSucceeded = false;
            continue;
        }

        ComPtr<IPersistFile> persistFile;
        if (FAILED(status = shellLink.As(&persistFile)) || !persistFile)
        {
            record(shortcut.destination, static_cast<DWORD>(status));
            allSucceeded = false;
            continue;
        }

        bool destinationClaimed = false;
        if (shortcut.failIfDestinationExists)
        {
            HANDLE destination = CreateFileW(
                shortcut.destination.c_str(), GENERIC_WRITE, 0, nullptr,
                CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (destination == INVALID_HANDLE_VALUE)
            {
                record(shortcut.destination, GetLastError());
                allSucceeded = false;
                continue;
            }
            CloseHandle(destination);
            destinationClaimed = true;
        }

        if (FAILED(status = persistFile->Save(
                shortcut.destination.c_str(), TRUE)))
        {
            record(shortcut.destination, static_cast<DWORD>(status));
            if (destinationClaimed)
                DeleteFileW(shortcut.destination.c_str());
            allSucceeded = false;
        }
        else if (request.result)
            request.result->outputs.push_back({shortcut.source, shortcut.destination,
                shortcut.targetId.empty()});
    }
    if (failure && !request.backgroundMaintenance)
    {
        for (const auto& path : unstarted)
            failure->detail += L"\n" + path;
        operation_feedback::Report(std::move(*failure));
    }
    return attempted && allSucceeded;
}

HRESULT ShellFileOperationWorker::ExecuteNamespaceFiles(
    const external_drop_content::ShellFileSource& source, const std::wstring& destinationPath,
    DWORD effect, const std::shared_ptr<ShellFileOperationResult>& result)
{
    if (!result || source.items.empty() || source.items.size() != source.identities.size() ||
        destinationPath.empty() || (effect != DROPEFFECT_COPY && effect != DROPEFFECT_MOVE) ||
        (effect == DROPEFFECT_MOVE && !source.canMove)) return E_INVALIDARG;
    result->outputs.clear();
    ComPtr<IShellItem> destination;
    HRESULT status = SHCreateItemFromParsingName(destinationPath.c_str(), nullptr, IID_PPV_ARGS(&destination));
    if (FAILED(status)) return status;
    ComPtr<IFileOperation> operation;
    status = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&operation));
    if (FAILED(status)) return status;
    status = operation->SetOperationFlags(FOF_NOCONFIRMATION | FOF_NOCONFIRMMKDIR |
        FOF_RENAMEONCOLLISION | FOF_NOERRORUI | FOFX_EARLYFAILURE);
    if (FAILED(status)) return status;
    std::vector<ComPtr<DropFileProgress>> sinks;
    for (size_t index = 0; index < source.items.size(); ++index)
    {
        auto sink = Microsoft::WRL::Make<DropFileProgress>();
        if (!sink) return E_OUTOFMEMORY;
        sink->source = source.identities[index];
        sink->sourceItem = source.items[index];
        sink->result = result;
        status = effect == DROPEFFECT_MOVE
            ? operation->MoveItem(source.items[index].Get(), destination.Get(), nullptr, sink.Get())
            : operation->CopyItem(source.items[index].Get(), destination.Get(), nullptr, sink.Get());
        if (FAILED(status)) return status;
        sinks.push_back(std::move(sink));
    }
    const HRESULT performed = operation->PerformOperations();
    BOOL aborted = TRUE;
    const HRESULT queried = operation->GetAnyOperationsAborted(&aborted);
    if (FAILED(performed)) return performed;
    if (FAILED(queried)) return queried;
    if (aborted) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    for (const auto& sink : sinks)
    {
        if (FAILED(sink->failure)) return sink->failure;
        if (!sink->completed) return E_FAIL;
    }
    return S_OK;
}

bool ShellFileOperationWorker::Execute(
    ShellDropRequest request)
{
    ComPtr<IDataObjectAsyncCapability> asyncCapability =
        ConsumeMarshaledInterface<IDataObjectAsyncCapability>(
            request.marshaledAsyncCapability);
    ComPtr<IDataObject> dataObject =
        ConsumeMarshaledInterface<IDataObject>(
            request.marshaledDataObject);
    const auto finish = [&asyncCapability](
            HRESULT result, DWORD effect) {
        const bool succeeded = SUCCEEDED(result);
        if (asyncCapability)
        {
            asyncCapability->EndOperation(
                succeeded ? S_OK : result,
                nullptr,
                succeeded ? effect : DROPEFFECT_NONE);
        }
        return succeeded;
    };

    if ((request.sources.empty() && !dataObject) ||
        request.targetParsingName.empty())
        return finish(E_INVALIDARG, DROPEFFECT_NONE);

    const DWORD allowedEffects = request.allowedEffects &
        (DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK);
    if (allowedEffects == DROPEFFECT_NONE)
        return finish(E_INVALIDARG, DROPEFFECT_NONE);

    if (!dataObject)
        dataObject = CreateFileDataObject(request.sources);
    if (!dataObject)
        return finish(E_FAIL, DROPEFFECT_NONE);

    if (request.clipboardPaste)
    {
        const auto copied = TryExecuteClipboardFileOperation(
            dataObject.Get(), request.targetParsingName, allowedEffects,
            [](const ShellFileOperationRequest& operation) {
                return ShellFileOperationWorker::Execute(operation);
            }, request.clipboardTracking.result);
        if (copied.has_value())
        {
            const DWORD performed = allowedEffects == DROPEFFECT_MOVE
                ? DROPEFFECT_NONE : allowedEffects;
            if (*copied)
                ReportClipboardFileOperationEffect(dataObject.Get(), performed);
            return finish(*copied ? S_OK : E_FAIL, performed);
        }
        if (request.clipboardTracking.result)
        {
            // A component paste needs exact destinations before it can assign
            // membership. Use the tracked namespace operation for Shell items.
            HRESULT status = DV_E_FORMATETC;
            try
            {
                if (const auto source = external_drop_content::ReadShellFileSource(dataObject.Get(), true))
                    status = ExecuteNamespaceFiles(*source, request.targetParsingName,
                        allowedEffects, request.clipboardTracking.result);
                else if (allowedEffects == DROPEFFECT_COPY && request.clipboardTracking.copyVirtualFiles)
                    status = request.clipboardTracking.copyVirtualFiles(dataObject.Get());
            }
            catch (const std::bad_alloc&) { status = E_OUTOFMEMORY; }
            catch (...) { status = E_FAIL; }
            const DWORD performed = allowedEffects == DROPEFFECT_MOVE ? DROPEFFECT_NONE : allowedEffects;
            if (SUCCEEDED(status)) ReportClipboardFileOperationEffect(dataObject.Get(), performed);
            else operation_feedback::Report({"app.operation.fileFailed", request.targetParsingName,
                static_cast<DWORD>(status)});
            return finish(status, performed);
        }
    }

    if ((allowedEffects & DROPEFFECT_COPY) != 0 &&
        request.dataObjectPreflight)
    {
        try
        {
            if (request.dataObjectPreflight(dataObject.Get()))
                return finish(S_OK, DROPEFFECT_COPY);
        }
        catch (...)
        {
            // A failed optional preflight must not suppress the normal Shell
            // handoff. Its implementation owns cleanup of partial output.
        }
    }

    ComPtr<IDataObject> dropDataObject = dataObject;
    SynchronousDataObjectView* synchronousView = nullptr;
    if (asyncCapability)
    {
        synchronousView = new (std::nothrow)
            SynchronousDataObjectView(dataObject);
        dropDataObject.Attach(synchronousView);
        if (!dropDataObject)
            return finish(E_OUTOFMEMORY, DROPEFFECT_NONE);
    }

    ComPtr<IShellItem> targetItem;
    HRESULT result = SHCreateItemFromParsingName(
        request.targetParsingName.c_str(), nullptr,
        IID_PPV_ARGS(&targetItem));
    if (FAILED(result) || !targetItem)
    {
        operation_feedback::Report({"app.operation.fileFailed", request.targetParsingName, static_cast<DWORD>(result)});
        return finish(result, DROPEFFECT_NONE);
    }

    ComPtr<IDropTarget> dropTarget;
    result = targetItem->BindToHandler(
        nullptr, BHID_SFUIObject,
        IID_PPV_ARGS(&dropTarget));
    if (FAILED(result) || !dropTarget)
        return finish(result, DROPEFFECT_NONE);

    DWORD effect = allowedEffects;
    result = dropTarget->DragEnter(
        dropDataObject.Get(), request.keyState,
        request.screenPoint, &effect);
    effect &= allowedEffects;
    if (FAILED(result) || effect == DROPEFFECT_NONE)
    {
        dropTarget->DragLeave();
        return finish(
            FAILED(result) ? result : E_FAIL,
            DROPEFFECT_NONE);
    }

    effect = allowedEffects;
    result = dropTarget->DragOver(
        request.keyState, request.screenPoint, &effect);
    effect &= allowedEffects;
    if (FAILED(result) || effect == DROPEFFECT_NONE)
    {
        dropTarget->DragLeave();
        return finish(
            FAILED(result) ? result : E_FAIL,
            DROPEFFECT_NONE);
    }

    effect = allowedEffects;
    result = dropTarget->Drop(
        dropDataObject.Get(), request.keyState,
        request.screenPoint, &effect);
    effect &= allowedEffects;
    DWORD performedEffect = DROPEFFECT_NONE;
    const bool hasPerformedEffect = SUCCEEDED(result) &&
        ((synchronousView && synchronousView->TryGetPerformedEffect(
            performedEffect)) ||
         TryGetDropEffectData(dataObject.Get(), performedEffect));
    if (hasPerformedEffect)
        return finish(result, performedEffect);
    if (SUCCEEDED(result) && effect == DROPEFFECT_NONE && asyncCapability)
        return finish(E_FAIL, DROPEFFECT_NONE);
    return finish(result, effect);
}

void ShellFileOperationWorker::Run()
{
    const HRESULT comResult = CoInitializeEx(
        nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    for (;;)
    {
        Task task;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] {
                return stopping_ || !tasks_.empty();
            });
            if (stopping_ && tasks_.empty())
                break;
            task = std::move(tasks_.front());
            tasks_.pop_front();
        }

        if (auto* rename = std::get_if<ShellRenameRequest>(&task.request))
        {
            const auto identity = file_history::Identify(rename->sourcePath);
            ShellRenameResult result;
            if (SUCCEEDED(comResult))
                result = Execute(*rename);
            else
            {
                result.sourcePath = rename->sourcePath;
                result.status = comResult;
            }
            if (SUCCEEDED(result.status) && !result.path.empty() &&
                result.path != result.sourcePath && identity == file_history::Identify(result.path))
                history_->Record({{file_history::Entry::Kind::Rename,
                    result.sourcePath, result.path, identity, {}}});
            else if (SUCCEEDED(result.status) && result.path != result.sourcePath)
                history_->Clear();
            if (task.renameCompletion)
                task.renameCompletion(std::move(result));
            continue;
        }
        if (auto* operation = std::get_if<ShellFileOperationRequest>(&task.request))
        {
            file_history::Group recycled;
            // A non-recorded mutation is a history barrier; Undo must never
            // skip a newer copy/move/permanent delete and select an older file.
            const bool onlyRecycling = operation->shortcuts.empty() && operation->exactFileCopies.empty() &&
                !operation->steps.empty() && std::all_of(operation->steps.begin(), operation->steps.end(),
                    [](const auto& step) { return step.function == FO_DELETE && (step.flags & FOF_ALLOWUNDO); });
            if (!onlyRecycling && !operation->backgroundMaintenance) history_->Clear();
            const bool succeeded = SUCCEEDED(comResult) && Execute(*operation, &recycled);
            if (onlyRecycling && !recycled.empty()) history_->Record(std::move(recycled));
            else if (succeeded || (operation->backgroundMaintenance && operation->result &&
                !operation->result->outputs.empty())) history_->Clear();
            if (task.completion) task.completion(succeeded);
            continue;
        }
        if (std::holds_alternative<ShellDropRequest>(task.request)) history_->Clear();
        const bool succeeded = std::visit(
            [comResult](auto& request) {
                using Request = std::decay_t<decltype(request)>;
                if constexpr (std::is_same_v<Request, ShellDropRequest>)
                    return ShellFileOperationWorker::Execute(
                        std::move(request));
                else if constexpr (std::is_same_v<Request, ShellFileOperationRequest>)
                    return ShellFileOperationWorker::Execute(request);
                else if constexpr (std::is_same_v<Request, ShellReadRequest>)
                {
                    if (FAILED(comResult))
                        return false;
                    try { return request.read(); }
                    catch (...) { return false; }
                }
                else
                    return false;
            },
            task.request);
        if (task.completion)
            task.completion(succeeded);
    }

    if (SUCCEEDED(comResult))
        CoUninitialize();
}

} // namespace snowdesktop
