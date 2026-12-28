#pragma once

#include <windows.h>
#include <oleidl.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace snowdesktop
{
namespace external_drop_content { struct ShellFileSource; }
namespace desktop_content_duplicates { class Match; }
namespace file_history { class History; struct Result; struct Entry; struct Description; struct Identity; }

/** @brief Localized suffixes captured when submitting a desktop duplicate. */
struct ShellDuplicateCopySuffixes
{
    std::wstring first;
    std::wstring numbered;
    std::wstring last;
    std::vector<std::wstring> desktopDirectories;
};

/** @brief One path-based Shell operation executed by the worker. */
struct ShellFileOperationStep
{
    UINT function = 0;
    std::vector<std::wstring> sources;
    std::wstring destination;
    FILEOP_FLAGS flags = 0;
    // A single-source copy into destination. The worker resolves the name
    // after earlier queued requests have finished creating their files.
    std::shared_ptr<const ShellDuplicateCopySuffixes> duplicateCopySuffixes{};
    std::wstring destinationName{};
    // Indexed by source. A delayed move must never recycle a replacement file.
    std::shared_ptr<const std::vector<file_history::Identity>> dragIdentities{};
    // Desktop membership IDs captured before the layout checkpoint, in source order.
    std::vector<std::string> migrationIdentities{};
};

ShellFileOperationStep CaptureDragSourceRemoval(std::vector<std::wstring> paths);

/** @brief One Shell-link creation executed by the worker STA. */
struct ShellShortcutOperationStep
{
    std::wstring source;
    std::wstring destination;
    std::wstring workingDirectory;
    // Atomically claim a previously selected path before saving. A collision
    // fails instead of overwriting a shortcut created by an earlier request.
    bool failIfDestinationExists = false;
    // A Shell namespace target is carried as copied absolute PIDL bytes.
    std::vector<BYTE> targetId{};
};

/** @brief One exact-path file copy that must not rename or overwrite. */
struct ShellExactFileCopyOperationStep
{
    std::wstring source;
    std::wstring destination;
};

// Written only on the executing STA, read only after its completion. Each
// record represents an actual output, including successes in a failed batch.
struct ShellFileOperationOutput
{
    std::wstring source;
    std::wstring destination;
    bool referencesSource = false;
};

struct ShellFileOperationResult
{
    std::vector<ShellFileOperationOutput> outputs;
    bool migrationSourceChanged = false;
};

struct ShellFileOperationRequest
{
    std::vector<ShellFileOperationStep> steps;
    std::vector<ShellExactFileCopyOperationStep> exactFileCopies;
    std::vector<ShellShortcutOperationStep> shortcuts;
    std::shared_ptr<ShellFileOperationResult> result;
    // Runs on the file-operation STA when the Shell starts recycling a source.
    std::function<void(const std::wstring&)> recycleStarted{};
    bool backgroundMaintenance = false;
    // A verified pair is an exclusive maintenance operation, never a plain delete.
    std::shared_ptr<const desktop_content_duplicates::Match> desktopDuplicate{};
};

/** A rename owns only copied paths/PIDL bytes, never UI-thread COM objects. */
struct ShellRenameRequest
{
    std::wstring sourcePath;
    std::wstring newName;
    std::vector<BYTE> desktopChildId;
};

struct ShellRenameResult
{
    HRESULT status = E_ABORT;
    std::wstring sourcePath;
    std::wstring path;
    std::wstring displayName;
    std::wstring typeName;
    std::vector<BYTE> absoluteId;
    std::vector<BYTE> desktopChildId;
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    int sysIconIndex = -1;
    bool metadataComplete = false;
    ULONGLONG elapsedMs = 0;
};

/** Value-only metadata capture on the worker STA; must not access UI state. */
struct ShellReadRequest
{
    std::function<bool()> read;
};

/**
 * @brief Build a recoverable delete request for path-backed Recycle Bin drops.
 *
 * The permanent-delete warning remains enabled for paths that the Shell cannot
 * place in the Recycle Bin (for example, unsupported volumes).
 */
ShellFileOperationRequest CreateRecycleBinDeleteRequest(
    std::vector<std::wstring> sources);

// Paste has already selected one effect (COPY, MOVE or LINK). The synthetic
// Shell drag must also identify the left button; modifiers alone can open
// the drag-action menu instead of immediately performing the paste.
inline DWORD ClipboardShellDropKeyState(DWORD effect) noexcept
{
    const DWORD modifiers = effect == DROPEFFECT_MOVE ? MK_SHIFT :
        effect == DROPEFFECT_LINK ? MK_CONTROL | MK_SHIFT : MK_CONTROL;
    return MK_LBUTTON | modifiers;
}

/** @brief Path-backed Shell IDropTarget handoff executed on the worker STA. */
struct ShellDropRequest
{
    struct ClipboardTracking
    {
        std::shared_ptr<ShellFileOperationResult> result;
        std::function<HRESULT(IDataObject*)> copyVirtualFiles;
    };

    std::vector<std::wstring> sources;
    // External OLE sources that opt into asynchronous extraction are
    // marshaled instead of flattened to paths, preserving every Shell format
    // and the source's IDataObjectAsyncCapability feedback channel.
    Microsoft::WRL::ComPtr<IStream> marshaledDataObject;
    Microsoft::WRL::ComPtr<IStream> marshaledAsyncCapability;
    std::wstring targetParsingName;
    DWORD keyState = 0;
    POINTL screenPoint{};
    DWORD allowedEffects = DROPEFFECT_COPY | DROPEFFECT_MOVE |
        DROPEFFECT_LINK;
    // Clipboard path copies/moves must finish their tracked file operation
    // before publishing completion. Live drags keep their Shell handoff.
    bool clipboardPaste = false;
    ClipboardTracking clipboardTracking;
    // Optional bounded materialization performed on this worker after the
    // caller's StartOperation and before Shell/EndOperation. Returning true
    // means the preflight fully handled the data object and Shell is skipped.
    std::function<bool(IDataObject*)> dataObjectPreflight;
};

/**
 * @brief Serial STA worker for Shell drops and file/link operations.
 *
 * SHFileOperationW owns and pumps its progress UI on this worker thread. It is
 * deliberately called without a desktop-window owner so a modal progress or
 * confirmation window cannot disable SnowDesktop's full-screen input surface.
 */
class ShellFileOperationWorker
{
public:
    using Completion = std::function<void(bool)>;
    using RenameCompletion = std::function<void(ShellRenameResult)>;

    ShellFileOperationWorker();
    ~ShellFileOperationWorker();

    ShellFileOperationWorker(const ShellFileOperationWorker&) = delete;
    ShellFileOperationWorker& operator=(const ShellFileOperationWorker&) = delete;

    bool Enqueue(ShellFileOperationRequest request, Completion completion);
    bool Enqueue(ShellDropRequest request, Completion completion);
    bool Enqueue(ShellRenameRequest request, RenameCompletion completion);
    bool Enqueue(ShellReadRequest request, Completion completion);
    bool CanUndo() const;
    bool CanRedo() const;
    file_history::Description DescribeHistory(bool redo) const;
    bool EnqueueHistory(bool redo, std::shared_ptr<file_history::Result> result, Completion completion);
    void Stop();

    /** @brief Execute a request synchronously on the calling STA. */
    static bool Execute(const ShellFileOperationRequest& request,
        std::vector<file_history::Entry>* recycled = nullptr);
    /** @brief Execute a path-backed IDropTarget handoff on the calling STA. */
    static bool Execute(ShellDropRequest request);
    // Synchronous OLE Drop boundary: keep a non-async provider alive until the
    // native Shell operation and its progress/cancellation have completed.
    static HRESULT ExecuteNamespaceFiles(const external_drop_content::ShellFileSource& source,
        const std::wstring& destination, DWORD effect,
        const std::shared_ptr<ShellFileOperationResult>& result);
    static ShellRenameResult Execute(const ShellRenameRequest& request);

private:
    struct Task
    {
        std::variant<ShellFileOperationRequest, ShellDropRequest,
            ShellRenameRequest, ShellReadRequest> request;
        Completion completion;
        RenameCompletion renameCompletion;
    };

    void Run();

    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Task> tasks_;
    bool started_ = false;
    bool stopping_ = false;
    std::shared_ptr<file_history::History> history_;
};

} // namespace snowdesktop
