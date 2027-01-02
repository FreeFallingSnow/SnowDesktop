#include "game_mode_guard.h"
#include "platform/process_image.h"

#include "common/constants.h"
#include "platform/single_instance.h"
#include "ui/render/game_mode_guard_overlay.h"

#include <shellapi.h>
#include <wrl/wrappers/corewrappers.h>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <limits>
#include <vector>

namespace snowdesktop::game_mode_guard
{
namespace
{
using Handle = Microsoft::WRL::Wrappers::HandleT<
    Microsoft::WRL::Wrappers::HandleTraits::HANDLENullTraits>;
constexpr std::wstring_view kGuardArgument = L"--extreme-game-mode-guard";
constexpr std::wstring_view kRestoreArgument = L"--restore-extreme-game-mode";
constexpr wchar_t kResumeRequest[] = L"Local\\FreeFallingSnow.SnowDesktop.ExtremeGame.Resume.v1";
constexpr wchar_t kGuardReleased[] = L"Local\\FreeFallingSnow.SnowDesktop.ExtremeGame.Released.v1";
constexpr wchar_t kControllerClass[] = L"SnowDesktopExtremeGameControl";
constexpr DWORD kPrepareTimeoutMs = 4500;
constexpr DWORD kResumeTimeoutMs = 30000;
constexpr DWORD kLegacyLaunchIntervalMs = 250;
constexpr UINT kRestoreMessage = WM_APP + 1;
constexpr int kRestoreHotkey = 1;

std::wstring ModulePath()
{
    std::wstring value(32768, L'\0');
    const DWORD size = GetModuleFileNameW(nullptr, value.data(), static_cast<DWORD>(value.size()));
    if (!size || size >= value.size()) return {};
    value.resize(size);
    return value;
}

void AppendArgument(std::wstring& command, std::wstring_view value)
{
    if (!command.empty()) command += L' ';
    command += L'"';
    std::size_t slashes = 0;
    for (const wchar_t ch : value)
    {
        if (ch == L'\\')
        {
            ++slashes;
            continue;
        }
        command.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        command += ch;
    }
    command.append(slashes * 2, L'\\');
    command += L'"';
}

std::uintptr_t ReadNumber(const wchar_t* value)
{
    if (*value < L'0' || *value > L'9') return 0;
    errno = 0;
    wchar_t* end = nullptr;
    const auto number = std::wcstoull(value, &end, 10);
    if (errno == ERANGE || *end || number > (std::numeric_limits<std::uintptr_t>::max)())
        return 0;
    return static_cast<std::uintptr_t>(number);
}

bool IsSameExecutable(HANDLE parent, const std::wstring& executable)
{
    std::wstring value(32768, L'\0');
    DWORD size = static_cast<DWORD>(value.size());
    if (!QueryFullProcessImageNameW(parent, 0, value.data(), &size)) return false;
    value.resize(size);
    return CompareStringOrdinal(value.c_str(), -1, executable.c_str(), -1, TRUE) == CSTR_EQUAL;
}

HANDLE CreateNewEvent(const wchar_t* name, SECURITY_ATTRIBUTES* attributes = nullptr)
{
    HANDLE event = CreateEventW(attributes, TRUE, FALSE, name);
    if (event && name && GetLastError() == ERROR_ALREADY_EXISTS)
    {
        CloseHandle(event);
        SetLastError(ERROR_ALREADY_EXISTS);
        return nullptr;
    }
    return event;
}

DWORD StartRestoreProcess(const std::wstring& executable)
{
    std::wstring command;
    AppendArgument(command, executable);
    command += L' ';
    command += kRestoreArgument;
    const auto directory = std::filesystem::path(executable).parent_path();
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
            0, nullptr, directory.c_str(), &startup, &child))
        return GetLastError();
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    return ERROR_SUCCESS;
}

struct Signals
{
    Handle released;
    Handle request;

    // Unblock any launcher even when startup fails after publishing the events.
    ~Signals()
    {
        if (released.IsValid()) SetEvent(released.Get());
    }
};

class Controller
{
public:
    explicit Controller(const Presentation& presentation) : presentation_(presentation) {}
    ~Controller()
    {
        overlay_.reset();
        if (!window_) return;
        UnregisterHotKey(window_, kRestoreHotkey);
        DestroyWindow(window_);
    }

    DWORD Initialize(HINSTANCE instance)
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = WindowProc;
        wc.hInstance = instance;
        wc.lpszClassName = kControllerClass;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return GetLastError();
        window_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kControllerClass,
            L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, this);
        if (!window_) return GetLastError();
        if (!RegisterHotKey(window_, kRestoreHotkey, presentation_.modifiers | MOD_NOREPEAT,
                presentation_.virtualKey))
            return GetLastError();
        taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
        overlay_.emplace(instance, window_, kRestoreMessage, presentation_);
        SetLastError(ERROR_SUCCESS);
        if (overlay_->Prepare()) return ERROR_SUCCESS;
        const DWORD error = GetLastError();
        return error ? error : ERROR_NOT_READY;
    }

    DWORD WaitForRestore(HANDLE request, const std::wstring& executable)
    {
        active_ = true;
        overlay_->Show();
        HWND foreground = GetForegroundWindow();
        while (!closed_)
        {
            const DWORD wait = MsgWaitForMultipleObjectsEx(
                1, &request, kLegacyLaunchIntervalMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (wait == WAIT_OBJECT_0)
                return ERROR_SUCCESS; // The new launcher will own desktop startup.
            if (wait == WAIT_FAILED) return GetLastError();
            // Older releases do not know the guard's event. They take the
            // shared host mutex or publish the stable desktop control window.
            // Retire the mask and shortcut as soon as that startup is visible.
            if (wait == WAIT_TIMEOUT)
            {
                const Handle legacyHost(OpenMutexW(SYNCHRONIZE, FALSE, single_instance::kMutexName));
                if (legacyHost.IsValid() ||
                    (FindWindowW(kControlWindowClassName, L"SnowDesktopControl") &&
                        single_instance::FindExistingInstance(0).has_value()))
                    return ERROR_SUCCESS;
                const HWND current = GetForegroundWindow();
                if (current != foreground)
                {
                    foreground = current;
                    if (active_) overlay_->Show();
                }
                continue;
            }
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            {
                if (message.message == WM_QUIT) return ERROR_SUCCESS;
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            if (closed_) break;
            if (restoreRequested_)
            {
                restoreRequested_ = false;
                if (WaitForSingleObject(request, 0) == WAIT_OBJECT_0)
                    return ERROR_SUCCESS;
                if (StartRestoreProcess(executable) != ERROR_SUCCESS)
                {
                    active_ = false;
                    overlay_->Clear();
                    MessageBoxW(window_, presentation_.error.c_str(), presentation_.title.c_str(),
                        MB_OK | MB_ICONERROR);
                }
                else
                    return ERROR_SUCCESS;
            }
        }
        return ERROR_SUCCESS;
    }

private:
    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
    {
        if (message == WM_NCCREATE)
        {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        const auto self = reinterpret_cast<Controller*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!self) return DefWindowProcW(window, message, wp, lp);
        if ((message == WM_HOTKEY && wp == kRestoreHotkey) || message == kRestoreMessage)
        {
            self->restoreRequested_ = true;
            return 0;
        }
        if (message == WM_CLOSE || (message == WM_ENDSESSION && wp))
        {
            self->closed_ = true;
            return 0;
        }
        if (self->active_ && (message == WM_DISPLAYCHANGE ||
                (self->taskbarCreated_ && message == self->taskbarCreated_)))
        {
            if (self->overlay_->Prepare()) self->overlay_->Show();
            return 0;
        }
        return DefWindowProcW(window, message, wp, lp);
    }

    const Presentation& presentation_;
    HWND window_ = nullptr;
    UINT taskbarCreated_ = 0;
    std::optional<Overlay> overlay_;
    bool active_ = false;
    bool restoreRequested_ = false;
    bool closed_ = false;
};
}

DWORD Start(const Presentation& presentation)
{
    const auto executable = process_image::ForRole(ModulePath(), process_image::GameGuard).wstring();
    if (executable.empty()) return ERROR_FILE_NOT_FOUND;
    Handle parent;
    HANDLE inheritedParent = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(),
            &inheritedParent, SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, 0))
        return GetLastError();
    parent.Attach(inheritedParent);
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const Handle ready(CreateNewEvent(nullptr, &inherit));
    if (!ready.IsValid()) return GetLastError();
    const Handle committed(CreateNewEvent(nullptr, &inherit));
    if (!committed.IsValid()) return GetLastError();

    SIZE_T attributeSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
    if (!attributeSize) return GetLastError();
    std::vector<std::byte> storage(attributeSize);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attributeSize))
        return GetLastError();
    const struct AttributeScope
    {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~AttributeScope() { DeleteProcThreadAttributeList(list); }
    } attributeScope{attributes};

    std::array handles{parent.Get(), ready.Get(), committed.Get()};
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            handles.data(), sizeof(handles), nullptr, nullptr))
        return GetLastError();

    std::wstring command;
    AppendArgument(command, executable);
    AppendArgument(command, kGuardArgument);
    for (HANDLE handle : handles)
        AppendArgument(command, std::to_wstring(reinterpret_cast<std::uintptr_t>(handle)));
    AppendArgument(command, std::to_wstring(presentation.modifiers));
    AppendArgument(command, std::to_wstring(presentation.virtualKey));
    AppendArgument(command, presentation.light ? L"1" : L"0");
    for (const auto& text : {presentation.title, presentation.reason, presentation.shortcut,
            presentation.dismiss, presentation.launchHint, presentation.error})
        AppendArgument(command, text);

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION child{};
    const auto directory = std::filesystem::path(executable).parent_path();
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
            EXTENDED_STARTUPINFO_PRESENT, nullptr, directory.c_str(), &startup.StartupInfo, &child))
        return GetLastError();
    const Handle process(child.hProcess);
    CloseHandle(child.hThread);
    const std::array waitHandles{ready.Get(), process.Get()};
    const DWORD wait = WaitForMultipleObjects(static_cast<DWORD>(waitHandles.size()),
        waitHandles.data(), FALSE, kPrepareTimeoutMs);
    if (wait == WAIT_OBJECT_0 && WaitForSingleObject(process.Get(), 0) == WAIT_TIMEOUT &&
        SetEvent(committed.Get()))
        return ERROR_SUCCESS;

    DWORD error = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_NOT_READY;
    if (wait == WAIT_OBJECT_0 + 1)
        GetExitCodeProcess(process.Get(), &error);
    else
    {
        // This is only the new helper, which has not been given permission to
        // take over the desktop. Release its shortcut before handing it back.
        TerminateProcess(process.Get(), error);
        WaitForSingleObject(process.Get(), 1000);
    }
    return error ? error : ERROR_NOT_READY;
}

std::optional<int> TryRun(HINSTANCE instance, std::wstring_view arguments)
{
    if (!arguments.starts_with(kGuardArgument) &&
        !arguments.starts_with(L"\"--extreme-game-mode-guard\""))
        return std::nullopt;
    int count = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &count);
    const struct ArgsScope
    {
        wchar_t** argv;
        ~ArgsScope() { if (argv) LocalFree(argv); }
    } argsScope{argv};
    if (!argv || count != 14 || std::wstring_view(argv[1]) != kGuardArgument)
        return ERROR_INVALID_PARAMETER;

    const Handle parent(reinterpret_cast<HANDLE>(ReadNumber(argv[2])));
    const Handle ready(reinterpret_cast<HANDLE>(ReadNumber(argv[3])));
    const Handle committed(reinterpret_cast<HANDLE>(ReadNumber(argv[4])));
    const auto modifiers = ReadNumber(argv[5]);
    const auto key = ReadNumber(argv[6]);
    const auto light = std::wstring_view(argv[7]);
    constexpr UINT validModifiers = MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN;
    const auto executable = process_image::ForRole(ModulePath(), process_image::Desktop).wstring();
    if (!parent.IsValid() || !ready.IsValid() || !committed.IsValid() ||
        executable.empty() || !IsSameExecutable(parent.Get(), executable) ||
        (modifiers & ~static_cast<std::uintptr_t>(validModifiers)) ||
        !key || key > 254 || (light != L"0" && light != L"1"))
        return ERROR_INVALID_PARAMETER;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const Presentation presentation{static_cast<UINT>(modifiers), static_cast<UINT>(key),
        light == L"1", argv[8], argv[9], argv[10], argv[11], argv[12], argv[13]};
    Signals signals;
    signals.released.Attach(CreateNewEvent(kGuardReleased));
    if (!signals.released.IsValid()) return static_cast<int>(GetLastError());
    signals.request.Attach(CreateNewEvent(kResumeRequest));
    if (!signals.request.IsValid()) return static_cast<int>(GetLastError());

    Controller controller(presentation);
    if (const DWORD error = controller.Initialize(instance)) return static_cast<int>(error);
    if (!SetEvent(ready.Get())) return static_cast<int>(GetLastError());
    if (WaitForSingleObject(parent.Get(), INFINITE) != WAIT_OBJECT_0 ||
        WaitForSingleObject(committed.Get(), 0) != WAIT_OBJECT_0)
        return ERROR_CANCELLED;
    return static_cast<int>(controller.WaitForRestore(signals.request.Get(), executable));
}

LaunchHandoff PrepareHostLaunch(std::wstring_view arguments)
{
    const bool guardLaunch = (arguments == kRestoreArgument);
    const Handle released(OpenEventW(SYNCHRONIZE, FALSE, kGuardReleased));
    if (!released.IsValid()) return {guardLaunch, ERROR_SUCCESS};
    const Handle request(OpenEventW(EVENT_MODIFY_STATE, FALSE, kResumeRequest));
    if (!guardLaunch && !request.IsValid()) return {false, ERROR_SUCCESS};
    if (!guardLaunch && !SetEvent(request.Get())) return {false, GetLastError()};
    switch (WaitForSingleObject(released.Get(), kResumeTimeoutMs))
    {
    case WAIT_OBJECT_0: return {true, ERROR_SUCCESS};
    case WAIT_TIMEOUT: return {true, ERROR_TIMEOUT};
    default: return {true, GetLastError()};
    }
}
}
