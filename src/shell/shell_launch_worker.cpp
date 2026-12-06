#include "navigation/quick_navigation_query.h"
#include "shell_launch_worker.h"
#include "platform/operation_feedback.h"
#include "shell_context_menu_invoke.h"
#include "shell_launch_process.h"
#include "shell_launch_execution.h"
#include "shell_open_command.h"
#include "shell_launch_policy.h"

#include <optional>

#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <cstring>
#include <filesystem>
#include <iterator>
#include <utility>

namespace snowdesktop
{
namespace
{

using Microsoft::WRL::ComPtr;

constexpr CLSID kShellLinkClsid{
    0x00021401, 0x0000, 0x0000,
    { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 }
};

bool ExecutableManifestRequestsAdministrator(
    const std::wstring& executablePath)
{
    if (executablePath.empty())
        return false;
    const wchar_t* extension = PathFindExtensionW(executablePath.c_str());
    if (!extension ||
        (_wcsicmp(extension, L".exe") != 0 &&
         _wcsicmp(extension, L".com") != 0 &&
         _wcsicmp(extension, L".scr") != 0 &&
         _wcsicmp(extension, L".cpl") != 0))
        return false;

    ACTCTXW context{};
    context.cbSize = sizeof(context);
    context.dwFlags = ACTCTX_FLAG_RESOURCE_NAME_VALID;
    context.lpSource = executablePath.c_str();
    context.lpResourceName = CREATEPROCESS_MANIFEST_RESOURCE_ID;
    const HANDLE activationContext = CreateActCtxW(&context);
    if (activationContext == INVALID_HANDLE_VALUE)
        return false;

    ACTIVATION_CONTEXT_RUN_LEVEL_INFORMATION runLevel{};
    SIZE_T writtenOrRequired = 0;
    const bool queried = QueryActCtxW(
        0,
        activationContext,
        nullptr,
        RunlevelInformationInActivationContext,
        &runLevel,
        sizeof(runLevel),
        &writtenOrRequired) != FALSE;
    ReleaseActCtx(activationContext);
    return queried &&
        (runLevel.RunLevel == ACTCTX_RUN_LEVEL_REQUIRE_ADMIN ||
         runLevel.RunLevel == ACTCTX_RUN_LEVEL_HIGHEST_AVAILABLE);
}

std::wstring AbsoluteLaunchPath(const std::wstring& path)
{
    wchar_t expanded[32768]{};
    const DWORD expandedLength = ExpandEnvironmentStringsW(
        path.c_str(), expanded, static_cast<DWORD>(std::size(expanded)));
    const wchar_t* source = expandedLength > 0 && expandedLength <= std::size(expanded)
        ? expanded : path.c_str();
    wchar_t absolute[32768]{};
    const DWORD absoluteLength = GetFullPathNameW(
        source, static_cast<DWORD>(std::size(absolute)), absolute, nullptr);
    std::wstring normalized = absoluteLength > 0 && absoluteLength < std::size(absolute)
        ? absolute : source;
    // Compatibility properties use ordinary full paths, even when the launch
    // request carries an extended-length path.
    if (normalized.starts_with(L"\\\\?\\UNC\\"))
        normalized = L"\\\\" + normalized.substr(8);
    else if (normalized.starts_with(L"\\\\?\\"))
        normalized.erase(0, 4);
    return normalized;
}

void ExpandLongLaunchPath(std::wstring& path)
{
    // Shell links may expand 8.3 aliases while callers still carry them.
    // Compatibility properties are keyed by the full executable path.
    wchar_t longPath[32768]{};
    const DWORD longLength = GetLongPathNameW(path.c_str(), longPath,
        static_cast<DWORD>(std::size(longPath)));
    if (longLength > 0 && longLength < std::size(longPath))
        path.assign(longPath, longLength);
}

bool CompatibilityRequestsAdministrator(const std::wstring& path)
{
    constexpr wchar_t layersKey[] =
        L"Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers";
    for (const HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE})
    {
        for (const DWORD view : {RRF_SUBKEY_WOW6464KEY, RRF_SUBKEY_WOW6432KEY})
        {
            const DWORD flags = RRF_RT_REG_SZ | view;
            DWORD bytes = 0;
            if (RegGetValueW(root, layersKey, path.c_str(), flags, nullptr,
                    nullptr, &bytes) != ERROR_SUCCESS ||
                bytes < sizeof(wchar_t) || bytes > 65536)
                continue;
            std::vector<wchar_t> value(bytes / sizeof(wchar_t) + 1, L'\0');
            if (RegGetValueW(root, layersKey, path.c_str(), flags, nullptr,
                    value.data(), &bytes) != ERROR_SUCCESS)
                continue;
            const std::wstring_view layers(value.data());
            size_t position = 0;
            while ((position = layers.find_first_not_of(L" \t\r\n", position)) !=
                std::wstring_view::npos)
            {
                const size_t end = layers.find_first_of(L" \t\r\n", position);
                const size_t length = (end == std::wstring_view::npos ? layers.size() : end) - position;
                if (length == 10 && _wcsnicmp(layers.data() + position, L"RUNASADMIN", 10) == 0)
                    return true;
                if (end == std::wstring_view::npos)
                    break;
                position = end;
            }
        }
    }
    return false;
}

bool HasAdministratorRunnableExtension(const std::wstring& path)
{
    std::wstring extension(PathFindExtensionW(path.c_str()));
    CharLowerBuffW(extension.data(), static_cast<DWORD>(extension.size()));
    return shell_launch_policy::IsAdministratorRunnableExtension(extension);
}

bool CanInspectLaunchPathInMenu(const std::wstring& path)
{
    if (!HasAdministratorRunnableExtension(path) ||
        path.size() < 3 || path[1] != L':' || path[2] != L'\\')
        return false;

    // The DOS device mapping can be read without opening the volume. An
    // offline mapped drive can stall even a drive-type or long-path query.
    const wchar_t drive[]{path[0], L':', L'\0'};
    wchar_t device[2048]{};
    if (!QueryDosDeviceW(drive, device, static_cast<DWORD>(std::size(device))))
        return false;
    return std::wstring_view(device).starts_with(L"\\Device\\HarddiskVolume");
}

bool RunnablePathRequestsAdministrator(const std::wstring& normalized)
{
    if (!HasAdministratorRunnableExtension(normalized))
        return false;
    const DWORD attributes = GetFileAttributesW(normalized.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        return false;
    return CompatibilityRequestsAdministrator(normalized) ||
        ExecutableManifestRequestsAdministrator(normalized);
}

struct LaunchPolicy
{
    bool runAs = false;
    bool openShortcutByPath = false;
};

enum class LaunchInspection { ShortcutDispatch, InteractiveOpen, ContextMenu };

LaunchPolicy InspectLaunchPolicy(const std::wstring& path, LaunchInspection inspection);

bool AcknowledgeOpen(bool accepted, HANDLE acceptedEvent)
{
    if (accepted && acceptedEvent) SetEvent(acceptedEvent);
    return accepted;
}

bool SafeInvokeContextMenu(
    IContextMenu* contextMenu,
    LPCMINVOKECOMMANDINFO invoke)
{
    __try
    {
        const HRESULT result = contextMenu ? contextMenu->InvokeCommand(invoke) : E_POINTER;
        if (FAILED(result)) SetLastError(static_cast<DWORD>(result));
        return SUCCEEDED(result);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        SetLastError(ERROR_UNHANDLED_EXCEPTION);
        return false;
    }
}

std::wstring FileOpenWorkingDirectory(const std::wstring& path)
{
    const std::filesystem::path file(path);
    if (!file.is_absolute()) return {};

    const auto extension = file.extension().wstring();
    if (_wcsicmp(extension.c_str(), L".lnk") == 0 ||
        _wcsicmp(extension.c_str(), L".url") == 0)
        return {};

    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY))
        return {};
    return file.parent_path().wstring();
}

std::optional<bool> InvokeShellItemOpen(
    HWND owner,
    PCIDLIST_ABSOLUTE absolutePidl,
    int showCommand,
    const std::wstring& directory,
    HANDLE acceptedEvent)
{
    if (!absolutePidl)
        return std::nullopt;

    ComPtr<IShellFolder> parentFolder;
    PCUITEMID_CHILD child = nullptr;
    if (FAILED(SHBindToParent(
            absolutePidl,
            IID_PPV_ARGS(parentFolder.GetAddressOf()),
            &child)) ||
        !parentFolder || !child)
    {
        return std::nullopt;
    }

    const HWND validOwner = owner && IsWindow(owner) ? owner : nullptr;
    ComPtr<IContextMenu> contextMenu;
    if (FAILED(parentFolder->GetUIObjectOf(
            validOwner,
            1,
            &child,
            IID_IContextMenu,
            nullptr,
            reinterpret_cast<void**>(
                contextMenu.GetAddressOf()))) ||
        !contextMenu)
    {
        return std::nullopt;
    }

    // A supported handler owns the attempt, including failure. Falling back
    // after a rejected invocation could load a full menu or execute twice.
    const std::wstring invocationDirectory =
        directory.empty() ? DesktopShellInvocationDirectory() : directory;
    const bool opened = shell_open_command::Invoke(
        contextMenu.Get(), validOwner, showCommand, invocationDirectory, acceptedEvent);
    const DWORD error = GetLastError();
    contextMenu.Reset();
    parentFolder.Reset();
    SetLastError(error);
    return opened;
}

bool ExecuteOpenVerb(
    HWND owner,
    const std::wstring& path,
    PCIDLIST_ABSOLUTE absolutePidl,
    int showCommand,
    ULONG launchMask,
    decltype(&ShellExecuteExW) execute,
    HANDLE acceptedEvent,
    const std::wstring& directory,
    PCWSTR verb = L"open")
{
    SHELLEXECUTEINFOW executeInfo{};
    executeInfo.cbSize = sizeof(executeInfo);
    executeInfo.fMask = launchMask | SEE_MASK_FLAG_NO_UI;
    executeInfo.hwnd = owner && IsWindow(owner) ? owner : nullptr;
    executeInfo.lpVerb = verb;
    executeInfo.lpFile = path.empty() ? nullptr : path.c_str();
    executeInfo.lpDirectory = directory.empty() ? nullptr : directory.c_str();
    if (absolutePidl)
    {
        executeInfo.fMask |= SEE_MASK_IDLIST;
        executeInfo.lpIDList = const_cast<PIDLIST_ABSOLUTE>(absolutePidl);
    }
    executeInfo.nShow = showCommand;
    return AcknowledgeOpen(execute(&executeInfo) != FALSE, acceptedEvent);
}

bool UsesSystemShortcutDefaultVerb()
{
    HKEY association = nullptr;
    if (FAILED(AssocQueryKeyW(ASSOCF_NONE, ASSOCKEY_CLASS, L".lnk", nullptr, &association)) ||
        !association)
        return false;

    wchar_t classId[39]{};
    DWORD classIdBytes = sizeof(classId);
    const LSTATUS classStatus = RegGetValueW(association, L"CLSID", nullptr,
        RRF_RT_REG_SZ, nullptr, classId, &classIdBytes);

    HKEY verbs = nullptr;
    const LSTATUS verbStatus = RegOpenKeyExW(association, L"shell", 0, KEY_QUERY_VALUE, &verbs);
    if (verbs) RegCloseKey(verbs);
    RegCloseKey(association);

    CLSID shellClass{};
    return verbStatus == ERROR_FILE_NOT_FOUND && classStatus == ERROR_SUCCESS &&
        SUCCEEDED(CLSIDFromString(classId, &shellClass)) && IsEqualCLSID(shellClass, kShellLinkClsid);
}

bool ExecuteShellOpen(
    HWND owner,
    const std::wstring& path,
    PCIDLIST_ABSOLUTE absolutePidl,
    int showCommand,
    ULONG launchMask,
    const std::wstring& directory,
    HANDLE acceptedEvent)
{
    if (path.empty() && !absolutePidl)
        return false;

    // Paths from mapped folders, widget actions and navigation do not always
    // carry a PIDL. Resolve them here in the helper so they receive the same
    // restricted Open query as desktop and Dock items. In particular, neither
    // a directory nor a .lnk should implicitly prepare a full context menu.
    PIDLIST_ABSOLUTE parsedPidl = nullptr;
    if (!absolutePidl)
    {
        SHParseDisplayName(path.c_str(), nullptr, &parsedPidl, 0, nullptr);
        absolutePidl = parsedPidl;
    }
    const auto opened = InvokeShellItemOpen(owner, absolutePidl, showCommand, directory, acceptedEvent);
    if (opened.has_value())
    {
        const DWORD error = GetLastError();
        CoTaskMemFree(parsedPidl);
        SetLastError(error);
        return *opened;
    }

    // Protocols or Shell objects without IContextMenu still use their
    // registered Open handler. No fallback follows a supported failed command.
    const bool executed = ExecuteOpenVerb(
        owner, path, absolutePidl, showCommand, launchMask, &ShellExecuteExW, acceptedEvent, directory);
    const DWORD error = GetLastError();
    CoTaskMemFree(parsedPidl);
    SetLastError(error);
    return executed;
}

} // namespace

bool shell_open_command::Invoke(IContextMenu* contextMenu, HWND owner, int showCommand,
    const std::wstring& directory, HANDLE acceptedEvent)
{
    if (!contextMenu)
        return false;
    // CMF_NORMAL initializes unrelated extensions (including ones that can
    // deadlock in DllMain). Default activation must request only its verbs.
    HMENU menu = CreatePopupMenu();
    if (!menu)
        return false;

    constexpr UINT firstCommand = 1;
    constexpr UINT lastCommand = 0x7FFF;
    const HRESULT queryResult = contextMenu->QueryContextMenu(
        menu,
        0,
        firstCommand,
        lastCommand,
        CMF_DEFAULTONLY | CMF_OPTIMIZEFORINVOKE);

    if (FAILED(queryResult))
    {
        DestroyMenu(menu);
        SetLastError(static_cast<DWORD>(queryResult));
        return false;
    }

    UINT_PTR openOffset = static_cast<UINT_PTR>(-1);
    if (SUCCEEDED(queryResult))
    {
        const UINT commandCount = HRESULT_CODE(queryResult);
        for (UINT offset = 0; offset < commandCount; ++offset)
        {
            wchar_t verb[64]{};
            if (SUCCEEDED(contextMenu->GetCommandString(
                    offset,
                    GCS_VERBW,
                    nullptr,
                    reinterpret_cast<LPSTR>(verb),
                    static_cast<UINT>(std::size(verb)))) &&
                _wcsicmp(verb, L"open") == 0)
            {
                openOffset = offset;
                break;
            }
        }

        if (openOffset == static_cast<UINT_PTR>(-1))
        {
            const UINT defaultCommand = GetMenuDefaultItem(
                menu, FALSE, 0);
            if (defaultCommand >= firstCommand &&
                defaultCommand <= lastCommand)
            {
                openOffset = defaultCommand - firstCommand;
            }
        }
    }

    CMINVOKECOMMANDINFOEX invoke{};
    invoke.cbSize = sizeof(invoke);
    // This STA belongs to a short-lived helper. Finish Shell/DDE handoff
    // before it exits; the desktop does not wait for this call.
    invoke.fMask = CMIC_MASK_UNICODE | CMIC_MASK_FLAG_LOG_USAGE | CMIC_MASK_NOASYNC | CMIC_MASK_FLAG_NO_UI;
    invoke.hwnd = owner && IsWindow(owner) ? owner : nullptr;
    if (openOffset != static_cast<UINT_PTR>(-1))
    {
        invoke.lpVerb = MAKEINTRESOURCEA(openOffset);
        invoke.lpVerbW = MAKEINTRESOURCEW(openOffset);
    }
    else
    {
        invoke.lpVerb = "open";
        invoke.lpVerbW = L"open";
    }
    std::string invocationDirectoryA;
    SetShellInvocationDirectory(invoke, directory, invocationDirectoryA);
    invoke.nShow = showCommand;

    const bool opened = SafeInvokeContextMenu(
        contextMenu,
        reinterpret_cast<LPCMINVOKECOMMANDINFO>(&invoke));
    const DWORD error = GetLastError();
    AcknowledgeOpen(opened, acceptedEvent);
    DestroyMenu(menu);
    SetLastError(error);
    return opened;
}

namespace
{
bool DispatchShellOpen(HWND owner, const std::wstring& path,
    PCIDLIST_ABSOLUTE absolutePidl, int showCommand,
    shell_launch_process::Action action, bool reportDispatchFailure = true)
{
    try
    {
        shell_launch_process::Request request;
        request.owner = owner;
        request.path = path;
        request.showCommand = showCommand;
        request.action = action;
        if (absolutePidl)
        {
            const UINT size = ILGetSize(absolutePidl);
            if (!size || size > 65536)
            {
                if (reportDispatchFailure)
                    operation_feedback::Report({"app.operation.openFailed", path, ERROR_INVALID_DATA});
                return false;
            }
            const auto* data = reinterpret_cast<const unsigned char*>(absolutePidl);
            request.absolutePidl.assign(data, data + size);
        }
        return static_cast<bool>(shell_launch_process::Start(request, 120000, reportDispatchFailure));
    }
    catch (...)
    {
        if (reportDispatchFailure)
            operation_feedback::Report({"app.operation.openFailed", path, ERROR_UNHANDLED_EXCEPTION});
        return false;
    }
}
} // namespace

ShellLaunchWorker::ShellLaunchWorker()
    : ShellLaunchWorker([](HWND owner, const std::wstring& path,
          PCIDLIST_ABSOLUTE pidl, int showCommand) {
          return ExecuteInteractive(owner, path, pidl, showCommand);
      })
{
}

ShellLaunchWorker::ShellLaunchWorker(Executor executor)
    : state_(std::make_shared<State>(std::move(executor)))
{
}

ShellLaunchWorker::~ShellLaunchWorker()
{
    Stop();
}

bool ShellLaunchWorker::Enqueue(
    HWND owner,
    std::wstring path,
    int showCommand)
{
    if (path.empty())
        return false;

    Task task;
    task.owner = owner;
    task.path = std::move(path);
    task.showCommand = showCommand;
    return EnqueueTask(std::move(task));
}

bool ShellLaunchWorker::EnqueueShellItem(
    HWND owner,
    std::wstring path,
    PCIDLIST_ABSOLUTE absolutePidl,
    int showCommand)
{
    if (path.empty() || !absolutePidl)
        return false;

    const UINT pidlSize = ILGetSize(absolutePidl);
    if (pidlSize == 0)
        return false;

    Task task;
    task.owner = owner;
    task.path = std::move(path);
    task.showCommand = showCommand;
    try
    {
        task.absolutePidl.resize(pidlSize);
    }
    catch (...)
    {
        return false;
    }
    std::memcpy(
        task.absolutePidl.data(), absolutePidl, pidlSize);
    return EnqueueTask(std::move(task));
}

bool ShellLaunchWorker::EnqueueTask(Task task)
{
    if (!state_ || !state_->executor)
        return false;

    auto state = state_;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stopping)
            return false;
        try
        {
            state->tasks.push_back(std::move(task));
            if (!thread_.joinable())
                thread_ = std::thread(&ShellLaunchWorker::Run, state);
        }
        catch (...)
        {
            if (!state->tasks.empty())
                state->tasks.pop_back();
            return false;
        }
    }
    state->cv.notify_one();
    return true;
}

void ShellLaunchWorker::Stop()
{
    if (!state_)
        return;

    auto state = state_;
    bool joinWorker = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (!state->stopping)
        {
            state->stopping = true;
            state->tasks.clear();
        }
        joinWorker = !state->executing;
    }
    state->cv.notify_all();

    if (!thread_.joinable())
        return;
    if (joinWorker)
        thread_.join();
    else
        thread_.detach();
}

bool ShellLaunchWorker::Execute(
    HWND owner,
    const std::wstring& path,
    PCIDLIST_ABSOLUTE absolutePidl,
    int showCommand)
{
    return DispatchShellOpen(owner, path, absolutePidl, showCommand,
        shell_launch_process::Action::Open);
}

bool ShellLaunchWorker::ExecuteInteractive(
    HWND owner,
    const std::wstring& path,
    PCIDLIST_ABSOLUTE absolutePidl,
    int showCommand, bool reportDispatchFailure)
{
    return DispatchShellOpen(owner, path, absolutePidl, showCommand,
        shell_launch_process::Action::OpenWithShortcutPolicy, reportDispatchFailure);
}

bool ShellLaunchWorker::ExecuteRunAsAdministrator(
    HWND owner,
    const std::wstring& path,
    PCIDLIST_ABSOLUTE,
    int showCommand)
{
    return DispatchShellOpen(owner, path, nullptr, showCommand,
        shell_launch_process::Action::RunAs);
}

bool shell_launch_process::ExecuteRequest(const Request& request, HANDLE acceptedEvent)
{
    return ExecuteRequestWithApi(request, ExecutionApi{}, acceptedEvent);
}

bool shell_launch_process::ExecuteRequestWithApi(
    const Request& request, const ExecutionApi& api, HANDLE acceptedEvent)
{
    const auto& path = request.path;
    if (path.empty() && request.absolutePidl.empty())
        return false;
    const HWND validOwner = IsLaunchOwner(request.owner)
        ? request.owner : nullptr;
    if (request.action == Action::RunCommand)
    {
        const auto command = quick_navigation_query::ParseCommand(path);
        if (!command) return false;
        SHELLEXECUTEINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
        info.hwnd = validOwner;
        info.lpFile = command->target.c_str();
        info.lpParameters = command->parameters.empty() ? nullptr : command->parameters.c_str();
        info.nShow = request.showCommand;
        api.allow(ASFW_ANY);
        return AcknowledgeOpen(api.execute(&info) != FALSE, acceptedEvent);
    }
    const bool applyShortcutPolicy = request.action == Action::OpenWithShortcutPolicy;
    const auto policy = request.action == Action::RunAs
        ? LaunchPolicy{true, false}
        : InspectLaunchPolicy(path, applyShortcutPolicy
            ? LaunchInspection::InteractiveOpen : LaunchInspection::ShortcutDispatch);
    if (!policy.runAs)
    {
        constexpr ULONG openMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_LOG_USAGE;
        if (policy.openShortcutByPath)
        {
            // Shell resolves the original link, including its arguments and
            // working directory, without our context-menu query. An extension
            // can fail even after its Open command starts the application.
            const auto directory = DesktopShellInvocationDirectory();
            // Let the built-in shortcut handler take its default activation
            // path. Keep an explicit Open for associations that register verbs.
            PCWSTR verb = applyShortcutPolicy && UsesSystemShortcutDefaultVerb()
                ? nullptr : L"open";
            api.allow(ASFW_ANY);
            return ExecuteOpenVerb(validOwner, path, nullptr, request.showCommand,
                openMask, api.execute, acceptedEvent, directory, verb);
        }

        const auto pidl = request.absolutePidl.empty() ? nullptr :
            reinterpret_cast<PCIDLIST_ABSOLUTE>(request.absolutePidl.data());
        api.allow(ASFW_ANY);
        if (api.open)
            return AcknowledgeOpen(
                api.open(validOwner, path, pidl, request.showCommand, openMask), acceptedEvent);

        // Mapped and preview entries pass a filesystem path. Desktop items
        // already carry their Shell identity and keep the desktop context.
        const std::wstring directory = applyShortcutPolicy && !pidl
            ? FileOpenWorkingDirectory(path) : std::wstring{};
        return ExecuteShellOpen(
            validOwner, path, pidl, request.showCommand, openMask, directory, acceptedEvent);
    }
    std::wstring executable = path;
    std::wstring parameters;
    if (_wcsicmp(PathFindExtensionW(path.c_str()), L".msi") == 0)
    {
        // MSI packages need the Installer executable's runas verb; the package
        // association normally provides Open, not Run as administrator.
        wchar_t systemDirectory[MAX_PATH]{};
        const UINT length = GetSystemDirectoryW(systemDirectory,
            static_cast<UINT>(std::size(systemDirectory)));
        if (!length)
            return false;
        if (length >= std::size(systemDirectory))
        {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return false;
        }
        executable.assign(systemDirectory, length);
        executable += L"\\msiexec.exe";
        parameters = L"/i \"" + path + L"\"";
    }
    SHELLEXECUTEINFOW executeInfo{};
    executeInfo.cbSize = sizeof(executeInfo);
    executeInfo.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    executeInfo.hwnd = validOwner;
    executeInfo.lpVerb = L"runas";
    executeInfo.lpFile = executable.c_str();
    executeInfo.lpParameters = parameters.empty() ? nullptr : parameters.c_str();
    executeInfo.nShow = request.showCommand;
    // Shortcut/manifest inspection can take time. Refresh the handoff only
    // after it finishes, immediately before entering the consent broker.
    // Do not reactivate the desktop if the user has switched to another app.
    const HWND foreground = api.foreground();
    DWORD foregroundProcess = 0, ownerProcess = 0;
    if (foreground) GetWindowThreadProcessId(foreground, &foregroundProcess);
    if (validOwner) GetWindowThreadProcessId(validOwner, &ownerProcess);
    const BOOL activated = validOwner && ownerProcess == foregroundProcess
        ? api.activate(validOwner) : FALSE;
    const BOOL granted = api.allow(ASFW_ANY);
    wchar_t diagnostic[256]{};
    swprintf_s(diagnostic,
        L"SnowDesktop: elevation owner=%p foreground=%p activated=%d granted=%d.\n",
        validOwner, foreground, activated, granted);
    OutputDebugStringW(diagnostic);
    return AcknowledgeOpen(api.execute(&executeInfo) != FALSE, acceptedEvent);
}

namespace
{
LaunchPolicy InspectLaunchPolicy(const std::wstring& path, LaunchInspection inspection)
{
    const bool checkAdministrator = inspection != LaunchInspection::ShortcutDispatch;
    const bool menuOnly = inspection == LaunchInspection::ContextMenu;
    if (path.empty() || (!checkAdministrator &&
            _wcsicmp(PathFindExtensionW(path.c_str()), L".lnk") != 0))
        return {};

    auto normalized = AbsoluteLaunchPath(path);
    if (menuOnly && !CanInspectLaunchPathInMenu(normalized))
        return {};
    ExpandLongLaunchPath(normalized);
    if (checkAdministrator && RunnablePathRequestsAdministrator(normalized))
        return {true, false};
    const wchar_t* extension = PathFindExtensionW(normalized.c_str());
    if (!extension || _wcsicmp(extension, L".lnk") != 0)
        return {};

    ComPtr<IShellLinkW> shellLink;
    if (FAILED(CoCreateInstance(
            kShellLinkClsid, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(shellLink.GetAddressOf()))) ||
        !shellLink)
    {
        return {};
    }

    ComPtr<IPersistFile> persistFile;
    if (FAILED(shellLink.As(&persistFile)) || !persistFile ||
        FAILED(persistFile->Load(normalized.c_str(), STGM_READ)))
    {
        return {};
    }

    ComPtr<IShellLinkDataList> dataList;
    DWORD flags = 0;
    const bool hasFlags = SUCCEEDED(shellLink.As(&dataList)) && dataList &&
        SUCCEEDED(dataList->GetFlags(&flags));
    if (hasFlags && (flags & SLDF_RUNAS_USER) != 0)
        return {checkAdministrator, false};

    wchar_t targetPath[32768]{};
    if (FAILED(shellLink->GetPath(
            targetPath,
            static_cast<int>(std::size(targetPath)),
            nullptr,
            SLGP_RAWPATH)) ||
        targetPath[0] == L'\0')
    {
        return {};
    }

    auto target = AbsoluteLaunchPath(targetPath);
    if (menuOnly && !CanInspectLaunchPathInMenu(target))
        return {};
    ExpandLongLaunchPath(target);
    if (checkAdministrator && RunnablePathRequestsAdministrator(target))
        return {true, false};
    if (menuOnly || !hasFlags || (flags & SLDF_HAS_DARWINID) ||
        PathIsRelativeW(path.c_str()) || PathIsRelativeW(targetPath) ||
        _wcsicmp(PathFindExtensionW(target.c_str()), L".exe") != 0)
        return {};

    const DWORD attributes = GetFileAttributesW(target.c_str());
    return {false, attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0};
}
}

bool ShellLaunchWorker::PathRequestsAdministrator(const std::wstring& path)
{
    return InspectLaunchPolicy(path, LaunchInspection::ContextMenu).runAs;
}

void ShellLaunchWorker::Run(const std::shared_ptr<State>& state)
{
    const HRESULT comResult = CoInitializeEx(
        nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(comResult))
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->tasks.clear();
        state->stopping = true;
        return;
    }

    for (;;)
    {
        Task task;
        {
            std::unique_lock<std::mutex> lock(state->mutex);
            state->cv.wait(lock, [&] {
                return state->stopping || !state->tasks.empty();
            });
            if (state->stopping && state->tasks.empty())
                break;
            task = std::move(state->tasks.front());
            state->tasks.pop_front();
            state->executing = true;
        }

        try
        {
            const auto absolutePidl = task.absolutePidl.empty()
                ? nullptr
                : reinterpret_cast<PCIDLIST_ABSOLUTE>(
                    task.absolutePidl.data());
            state->executor(
                task.owner,
                task.path,
                absolutePidl,
                task.showCommand);
        }
        catch (...)
        {
            // A failing injected/custom executor must not terminate the
            // worker or discard subsequent user launch requests.
        }

        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->executing = false;
        }
    }

    CoUninitialize();
}

} // namespace snowdesktop
