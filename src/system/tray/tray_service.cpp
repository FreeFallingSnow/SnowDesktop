#include "tray_service.h"
#include "tray_geometry_table.h"
#include "tray_hover_popup.h"
#include "platform/runtime_module_policy.h"
#include "platform/deployment_context.h"
#include "platform/hook_entry_deployment.h"
#include "diagnostics/diagnostic_log.h"
#include "tray_menu_placement.h"
#include "tray_modern_bootstrap.h"
#include "tray_native_tooltip.h"
#include "tray_reregistration.h"
#include "taskbar_hook/taskbar_symbol_resolver.h"
#include "taskbar_hook/tray_connection.h"
#include "taskbar_hook/tray_menu_first_show.h"
#include "platform/hook_registration_retry.h"
#include "data/data_paths.h"
#include <winternl.h>
#include <atomic>
#include <bit>
#include <chrono>
#include <cwchar>
#include <future>
#include <string_view>
#include <thread>
#include <unordered_map>

namespace snowdesktop::tray
{
namespace
{
std::string Utf8(const std::wstring& text)
{
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr);
    return result;
}
std::wstring QueryProcessImageById(DWORD processId)
{
    // Some tray owners expose their executable through the PID query even
    // when Windows declines to grant a process handle. This optional native
    // information class returns a device path and may be unavailable.
    constexpr auto processIdInformation = static_cast<SYSTEM_INFORMATION_CLASS>(88);
    struct ProcessIdInformation { HANDLE processId; UNICODE_STRING imageName; };
    using Query = NTSTATUS(NTAPI*)(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PULONG);
    static const auto query = std::bit_cast<Query>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
    if (!query) return {};

    std::wstring buffer(32767, L'\0');
    ProcessIdInformation request{ULongToHandle(processId),
        {0, static_cast<USHORT>(buffer.size() * sizeof(wchar_t)), buffer.data()}};
    if (query(processIdInformation, &request, sizeof(request), nullptr) < 0 ||
        request.imageName.Buffer != buffer.data() ||
        request.imageName.Length > buffer.size() * sizeof(wchar_t) ||
        request.imageName.Length % sizeof(wchar_t) != 0)
        return {};

    const std::wstring_view devicePath(buffer.data(), request.imageName.Length / sizeof(wchar_t));
    // Use the same Win32 path format as QueryFullProcessImageNameW so access
    // changes do not create a second saved identity for the same icon.
    const DWORD drives = GetLogicalDrives();
    wchar_t drive[]{L'A', L':', L'\0'};
    std::wstring path;
    std::size_t prefixLength = 0;
    for (unsigned i = 0; i < 26; ++i)
    {
        if (!(drives & (DWORD{1} << i))) continue;
        drive[0] = static_cast<wchar_t>(L'A' + i);
        wchar_t target[2048];
        if (!QueryDosDeviceW(drive, target, static_cast<DWORD>(std::size(target)))) continue;
        const auto length = std::wcslen(target);
        if (length > prefixLength && devicePath.size() > length && devicePath[length] == L'\\' &&
            CompareStringOrdinal(devicePath.data(), static_cast<int>(length), target, static_cast<int>(length), TRUE) == CSTR_EQUAL)
        {
            path.assign(drive);
            path.append(devicePath.substr(length));
            prefixLength = length;
        }
    }
    return path;
}

std::wstring_view ExecutableFilename(const std::wstring& path)
{
    const std::wstring_view filename(path);
    const auto separator = filename.find_last_of(L"\\/");
    return separator == std::wstring_view::npos ? filename : filename.substr(separator + 1);
}

std::wstring ReadApplicationName(const std::wstring& path)
{
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), nullptr);
    if (!size || size > 1024 * 1024) return {};
    std::vector<BYTE> bytes(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, bytes.data())) return {};

    struct Translation { WORD language, codepage; };
    void* translations = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(bytes.data(), L"\\VarFileInfo\\Translation", &translations, &length) || !translations)
        return {};
    const auto* table = static_cast<const Translation*>(translations);
    for (const auto* field : {L"FileDescription", L"ProductName"})
    {
        for (UINT index = 0; index < length / sizeof(Translation); ++index)
        {
            wchar_t key[96]{};
            swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\%ls",
                static_cast<unsigned>(table[index].language), static_cast<unsigned>(table[index].codepage), field);
            void* value = nullptr;
            UINT count = 0;
            if (!VerQueryValueW(bytes.data(), key, &value, &count) || !value || !count) continue;
            const auto* text = static_cast<const wchar_t*>(value);
            const std::wstring_view name(text, wcsnlen_s(text, count));
            const auto first = name.find_first_not_of(L" \t\r\n");
            if (first != std::wstring_view::npos)
                return std::wstring(name.substr(first, name.find_last_not_of(L" \t\r\n") - first + 1));
        }
    }
    return {};
}

void ResolveApplication(Icon& icon, std::unordered_map<std::wstring, std::wstring>& pendingNames)
{
    if (!icon.application.empty()) return;
    const auto pid = icon.identity.process;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    DWORD error = process ? ERROR_SUCCESS : GetLastError();
    if (process)
    {
        wchar_t path[32768]{};
        DWORD count = static_cast<DWORD>(std::size(path));
        const BOOL resolved = QueryFullProcessImageNameW(process, 0, path, &count);
        if (!resolved) error = GetLastError();
        CloseHandle(process);
        if (resolved) icon.application.assign(path, count);
    }
    if (error == ERROR_ACCESS_DENIED)
    {
        // The PID query does not hold a process handle. Confirm that the
        // registered HWND still belongs to this process after resolving it.
        auto path = QueryProcessImageById(pid);
        DWORD owner = 0;
        if (!path.empty() && GetWindowThreadProcessId(reinterpret_cast<HWND>(icon.identity.window), &owner) && owner == pid)
            icon.application = std::move(path);
    }
    if (icon.application.empty()) return;
    auto filename = ExecutableFilename(icon.application);
    if (filename.size() > 4 && _wcsicmp(filename.data() + filename.size() - 4, L".exe") == 0)
        filename.remove_suffix(4);
    icon.applicationName = filename;
    pendingNames.try_emplace(icon.application);

    if (!icon.persistentKey.empty()) return;
    auto normalized = icon.application;
    CharLowerBuffW(normalized.data(), static_cast<DWORD>(normalized.size()));
    icon.persistentKey = "app:" + Utf8(normalized) + ":" + std::to_string(icon.identity.id);
}

bool ApplicationIs(const Icon& icon, const wchar_t* expected)
{
    return _wcsicmp(ExecutableFilename(icon.application).data(), expected) == 0;
}

bool CompatibilityEnabled(const wchar_t* disableFile)
{
    const auto path = GetDataFilePath(disableFile);
    const auto attributes = path.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(path.c_str());
    return attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

using PopupClock = std::chrono::steady_clock;

void ArmPopup32(HWND receiver, DWORD process, DWORD owner, DWORD serial, PopupClock::time_point deadline)
{
    if (deployment::GetInjectableRuntimeFilePath(L"SnowDesktopDockMinimizeHook32.dll").empty()) return;
    const auto library = hook_entry::CurrentImplementation(hook_entry::Payload::Dock32);
    const auto helper = deployment::GetRuntimeFilePath(L"SnowDesktopDockMinimizeHost32.exe");
    if (library.empty() || helper.empty()) return;
    auto command = L"\"" + helper + L"\" " + first_show::kArmHelperSwitch + L" " +
        std::to_wstring(owner) + L" " + std::to_wstring(serial) + L" " +
        std::to_wstring(HandleToULong(receiver)) + L" " + std::to_wstring(process) +
        L" \"" + library.wstring() + L"\"";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION child{};
    if (PopupClock::now() >= deadline) return;
    if (CreateProcessW(helper.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
        nullptr, nullptr, &startup, &child))
    {
        CloseHandle(child.hThread);
        WaitForSingleObject(child.hProcess, 150);
        CloseHandle(child.hProcess);
    }
}

bool ArmPopup(HWND receiver, first_show::Request request, PopupClock::time_point deadline)
{
    if (PopupClock::now() >= deadline) return false;
    if (!request.process || request.process == GetCurrentProcessId()) return false;
    const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, request.process);
    if (!process) return false;
    USHORT processMachine = IMAGE_FILE_MACHINE_UNKNOWN, nativeMachine = IMAGE_FILE_MACHINE_UNKNOWN;
    const bool architectureKnown = IsWow64Process2(process, &processMachine, &nativeMachine) != FALSE;
    CloseHandle(process);
    const USHORT machine = processMachine == IMAGE_FILE_MACHINE_UNKNOWN ? nativeMachine : processMachine;
    if (!architectureKnown || (machine != IMAGE_FILE_MACHINE_I386 && machine != IMAGE_FILE_MACHINE_AMD64))
        return false;
    if (IsRectEmpty(&request.icon)) return false;
    if (!PtInRect(&request.icon, request.anchor))
        request.anchor = {request.icon.left + (request.icon.right - request.icon.left) / 2,
            request.icon.top + (request.icon.bottom - request.icon.top) / 2};
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromPoint(request.anchor, MONITOR_DEFAULTTONEAREST), &monitor))
        return false;
    request.work = monitor.rcWork;
    static std::atomic<DWORD> nextSerial{0};
    const auto serial = ++nextSerial;
    const auto owner = GetCurrentProcessId();
    const auto requestName = first_show::RequestName(owner, serial);
    const auto mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, sizeof(first_show::Request), requestName.c_str());
    if (!mapping) return false;
    const auto mappingStatus = GetLastError();
    struct Close { HANDLE handle; ~Close() { CloseHandle(handle); } } close{mapping};
    if (mappingStatus == ERROR_ALREADY_EXISTS) return false;
    auto* view = static_cast<first_show::Request*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(request)));
    if (!view) return false;
    struct Unmap { void* view; ~Unmap() { UnmapViewOfFile(view); } } unmap{view};
    request.receiver = reinterpret_cast<UINT_PTR>(receiver);
    request.expires = GetTickCount64() + first_show::kLifetimeMs;
    *view = request;
    if (machine == IMAGE_FILE_MACHINE_I386)
        ArmPopup32(receiver, request.process, owner, serial, deadline);
    else
    {
        const auto path = deployment::GetTaskbarHookPath();
        if (const auto module = LoadLibraryExW(path.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS))
        {
            if (PopupClock::now() < deadline)
                first_show::SendArm(module, receiver, request.process, owner, serial);
            FreeLibrary(module);
        }
    }
    return InterlockedCompareExchange(&view->armed, 0, 0) != 0;
}
struct Connection
{
    SharedState* shared = nullptr;
    HANDLE mapping = nullptr, signal = nullptr, explorer = nullptr;
    HMODULE module = nullptr;
    HWND window = nullptr;
    ~Connection()
    {
        if (shared)
        {
            InterlockedExchange(&shared->stop, 1);
            if (window) PostMessageW(window, RegisterWindowMessageW(kDetachMessage), shared->owner,
                static_cast<LPARAM>(Read(shared->epoch)));
            UnmapViewOfFile(shared);
        }
        for (HANDLE handle : {mapping, signal, explorer}) if (handle) CloseHandle(handle);
        if (module) FreeLibrary(module);
    }
};

struct BitmapBootstrap
{
    HANDLE mapping = nullptr;
    ModernBootstrapRequest* request = nullptr;
    std::uint64_t epoch = 0;
    ULONGLONG started = 0;
    ~BitmapBootstrap() { Reset(); }
    void Reset()
    {
        if (request) UnmapViewOfFile(request);
        if (mapping) CloseHandle(mapping);
        request = nullptr;
        mapping = nullptr;
        started = 0;
    }
    bool Post(const Connection& connection, const taskbar_hook::ModernTrayAdapter& adapter)
    {
        started = 0;
        if (!request)
        {
            const auto name = ModernBootstrapName(connection.shared->owner, epoch);
            mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                sizeof(ModernBootstrapRequest), name.c_str());
            if (!mapping || GetLastError() == ERROR_ALREADY_EXISTS) { Reset(); return false; }
            request = static_cast<ModernBootstrapRequest*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS,
                0, 0, sizeof(ModernBootstrapRequest)));
            if (!request) { Reset(); return false; }
            new(request) ModernBootstrapRequest{epoch, adapter};
        }
        InterlockedExchange(&request->result, 0);
        const UINT message = RegisterWindowMessageW(kModernBootstrapMessage);
        if (!message || !PostMessageW(connection.window, message, connection.shared->owner,
                static_cast<LPARAM>(epoch))) return false;
        started = GetTickCount64();
        return true;
    }
};
}
struct Service::Impl
{
    // Keep the future alive after a timeout. Destroying an unfinished async
    // future on the input path would wait for the helper/hook anyway.
    std::mutex popupMutex;
    std::future<bool> popupPreparation;

    bool PreparePopup(HWND target, first_show::Request request)
    {
        using namespace std::chrono_literals;
        std::unique_lock lock(popupMutex, std::try_to_lock);
        if (!lock || (popupPreparation.valid() &&
            popupPreparation.wait_for(0ms) != std::future_status::ready))
            return false; // Never queue stale hover or button events.

        const auto started = PopupClock::now();
        const auto deadline = started + 32ms;
        popupPreparation = std::async(std::launch::async, [target, request, started, deadline] {
            const bool armed = ArmPopup(target, request, deadline);
            const auto finished = PopupClock::now();
            if (finished >= deadline && ShouldWriteDiagnosticLog(DiagnosticLogModule::Tray, DiagnosticLogLevel::Debug))
            {
                wchar_t message[160]{};
                swprintf_s(message, L"Tray popup preparation slow pid=%lu surface=%u elapsedMs=%lld armed=%u",
                    request.process, static_cast<unsigned>(request.surface),
                    std::chrono::duration_cast<std::chrono::milliseconds>(finished - started).count(),
                    static_cast<unsigned>(armed));
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, message, DiagnosticLogLevel::Debug);
            }
            return armed;
        });
        return popupPreparation.wait_until(deadline) == std::future_status::ready &&
            popupPreparation.get();
    }

    mutable std::mutex mutex;
    Snapshot snapshot;
    bool nativeTooltipsRequested = false;
    ChangeNotifications changes;
    hook_registration::Statistics registrationStatistics;
    void Changed() { ++snapshot.revision; changes.Publish(); }
    std::shared_ptr<Connection> connection;
    GeometryTable geometries;
    FocusReturnTracker focus;
    MenuPlacementGuard menuPlacement;
    std::uint64_t focusSerial = 0;
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::jthread worker;
    Impl()
    {
        if (stop) worker = std::jthread([this](std::stop_token token) { Run(token); });
        else { snapshot.degraded = true; snapshot.error = GetLastError(); }
    }
    ~Impl()
    {
        worker.request_stop(); if (stop) SetEvent(stop);
        if (worker.joinable()) worker.join();
        connection.reset();
        if (stop) CloseHandle(stop);
    }
    SharedState* GeometryState() const { return connection ? connection->shared : nullptr; }
    void PublishFocus()
    {
        if (connection && connection->shared)
            WriteFocusTicket(*connection->shared, focus.Current() ? focus.Current()->ticket : FocusTicket{});
    }
    void CancelFocus() { focus.Cancel(); PublishFocus(); }
    void PruneGeometries()
    {
        geometries.Prune(snapshot.icons, GeometryState());
    }
    bool FocusIconExists() const
    {
        const auto* pending = focus.Current();
        return pending && std::any_of(snapshot.icons.begin(), snapshot.icons.end(), [&](const auto& icon) {
            return icon.key == pending->key && !(icon.state & NIS_HIDDEN) &&
                SameFocusIdentity(icon.identity, pending->ticket.identity);
        });
    }
    std::shared_ptr<Connection> Connect(DWORD& error, const wchar_t*& stage)
    {
        if (!runtime_modules::Allowed(runtime_modules::Module::Tray)) { error = ERROR_ACCESS_DISABLED_BY_POLICY; return {}; }
        stage = L"findExplorer";
        auto result = std::make_shared<Connection>();
        result->window = FindWindowW(L"Shell_TrayWnd", nullptr);
        DWORD shellProcess = 0, candidateProcess = 0;
        GetWindowThreadProcessId(GetShellWindow(), &shellProcess);
        GetWindowThreadProcessId(result->window, &candidateProcess);
        if (!shellProcess || candidateProcess != shellProcess)
        {
            struct Search { DWORD process; HWND window = nullptr; } search{shellProcess};
            EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
                auto& match = *reinterpret_cast<Search*>(parameter);
                DWORD process = 0; GetWindowThreadProcessId(window, &process);
                wchar_t name[64]{}; GetClassNameW(window, name, 64);
                if (process == match.process && wcscmp(name, L"Shell_TrayWnd") == 0)
                { match.window = window; return FALSE; }
                return TRUE;
            }, reinterpret_cast<LPARAM>(&search));
            result->window = search.window;
        }
        DWORD explorer = 0;
        const DWORD thread = GetWindowThreadProcessId(result->window, &explorer);
        if (!thread) { error = ERROR_FILE_NOT_FOUND; return {}; }
        stage = L"openExplorer";
        result->explorer = OpenProcess(SYNCHRONIZE, FALSE, explorer);
        if (!result->explorer) { error = GetLastError(); return {}; }
        const auto pid = GetCurrentProcessId();
        stage = L"createMapping";
        result->mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
            sizeof(SharedState), ObjectName(pid, L"State").c_str());
        if (!result->mapping) { error = GetLastError(); return {}; }
        if (GetLastError() == ERROR_ALREADY_EXISTS) { error = ERROR_ALREADY_EXISTS; return {}; }
        stage = L"mapView";
        result->shared = static_cast<SharedState*>(MapViewOfFile(result->mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedState)));
        if (!result->shared) { error = GetLastError(); return {}; }
        new(result->shared) SharedState;
        auto& state = *result->shared;
        state.owner = pid;
        FILETIME creation{}, exit{}, kernel{}, user{};
        GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user);
        state.ownerCreation = static_cast<std::uint64_t>(creation.dwHighDateTime) << 32 | creation.dwLowDateTime;
        InterlockedExchange64(&state.epoch, static_cast<LONG64>(GetTickCount64()) + 1);
        stage = L"createSignal";
        result->signal = CreateEventW(nullptr, FALSE, FALSE, ObjectName(pid, L"Signal").c_str());
        if (!result->signal) { error = GetLastError(); return {}; }
        error = AttachCollector(result->window, state, result->module, stage,
            [] { return deployment::GetTaskbarHookPath(); }, {}, &registrationStatistics);
        if (error) return {};
        stage = L"collectorReady";
        HANDLE handles[]{stop, result->explorer, result->signal};
        const auto deadline = GetTickCount64() + 3000;
        while (!Read(state.ready) && GetTickCount64() < deadline)
        {
            const DWORD waited = WaitForMultipleObjects(3, handles, FALSE, 100);
            if (waited == WAIT_OBJECT_0 || waited == WAIT_OBJECT_0 + 1) { error = ERROR_CANCELLED; return {}; }
            // The bootstrap supplement may fill the ring before Ready.
            if (Read(state.write) != Read(state.read)) break;
        }
        if (!Read(state.ready))
        {
            // Worker readiness is set before optional bootstrap in the collector.
            error = ERROR_TIMEOUT; return {};
        }
        stage = L"connected";
        error = ERROR_SUCCESS;
        return result;
    }
    void Reregister(const std::shared_ptr<Connection>& current)
    {
        if (!runtime_modules::Allowed(runtime_modules::Module::Tray)) return;
        DWORD_PTR armed = 0;
        // Prepare the collector before asking existing applications to ADD
        // again. This bounded handshake runs on the service worker, never the
        // host UI thread, and does not choose a callback protocol for them.
        if (!SendMessageTimeoutW(current->window, RegisterWindowMessageW(kReregisterMessage),
                current->shared->owner, static_cast<LPARAM>(Read(current->shared->epoch)),
                SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, &armed) || !armed)
        {
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, L"Tray re-registration skipped: collector handshake unavailable", DiagnosticLogLevel::Warning);
            return;
        }
        struct Recipients
        {
            DWORD host, explorer;
            UINT message;
            unsigned posted = 0, failed = 0;
        } recipients{GetCurrentProcessId(), current->shared->explorer,
            RegisterWindowMessageW(L"TaskbarCreated")};
        if (!recipients.explorer || !recipients.message)
        {
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, L"Tray re-registration skipped: recipient identity unavailable", DiagnosticLogLevel::Warning);
            return;
        }
        // Explorer also consumes shell lifecycle signals. An application icon
        // re-registration request must exclude all of its windows (issue #29).
        EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
            auto& state = *reinterpret_cast<Recipients*>(parameter);
            const auto result = PostReregistration(window, state.host, state.explorer, state.message);
            if (result == ReregistrationPost::Posted) ++state.posted;
            else if (result == ReregistrationPost::Failed) ++state.failed;
            return TRUE;
        }, reinterpret_cast<LPARAM>(&recipients));
        wchar_t message[192]{};
        swprintf_s(message, L"Tray re-registration applications posted=%u failed=%u excludedExplorer=%lu",
            recipients.posted, recipients.failed, recipients.explorer);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, message, recipients.failed ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
    }
    void Run(std::stop_token token)
    {
        // Resolve outside Explorer and without blocking normal tray events.
        // The helper owns DbgHelp's process-global state and a bounded job.
        std::future<taskbar_hook::AutoHideResolution> symbols;
        std::optional<taskbar_hook::ModernTrayAdapter> modernAdapter;
        bool symbolsRequested = false;
        DWORD reportedError = MAXDWORD;
        std::wstring reportedStage;
        hook_registration::Retry registrationRetry;
        DWORD retryExplorer = 0;
        while (!token.stop_requested())
        {
            if (!runtime_modules::Allowed(runtime_modules::Module::Tray))
            { WaitForSingleObject(stop, 100); registrationRetry.Reset(); continue; }
            DWORD currentExplorer = 0;
            GetWindowThreadProcessId(GetShellWindow(), &currentExplorer);
            if (currentExplorer != retryExplorer)
            { registrationRetry.Reset(); retryExplorer = currentExplorer; }
            if (!registrationRetry.Ready(GetTickCount64()))
            { WaitForSingleObject(stop, static_cast<DWORD>((std::min)(registrationRetry.Remaining(GetTickCount64()), ULONGLONG{250}))); continue; }
            DWORD error = 0;
            const wchar_t* stage = L"start";
            auto current = Connect(error, stage);
            if (error != reportedError || reportedStage != stage)
            {
                wchar_t message[256]{};
                swprintf_s(message, L"Tray connection stage=%s error=%lu pid=%lu registrations=%llu successful=%llu failed=%llu",
                    stage, error, GetCurrentProcessId(), registrationStatistics.attempts,
                    registrationStatistics.successes, registrationStatistics.failures);
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, message, error ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
                reportedError = error; reportedStage = stage;
            }
            {
                std::lock_guard guard(mutex);
                snapshot.connected = current != nullptr; snapshot.degraded = !current;
                snapshot.error = error; snapshot.icons.clear(); Changed();
                connection = current; geometries.Reset(); CancelFocus(); menuPlacement.Cancel();
            }
            runtime_modules::SetError(runtime_modules::Module::Tray, error);
            if (!current) { registrationRetry.Failed(error, GetTickCount64()); continue; }
            runtime_modules::Activity collecting(runtime_modules::Module::Tray);
            registrationRetry.Reset();
            if (!symbolsRequested)
            {
                symbolsRequested = true;
                wchar_t executable[32768]{};
                const DWORD length = GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable)));
                if (length && length < std::size(executable))
                {
                    const auto cache = std::filesystem::path(GetDataDirectoryPath()) / L"ShellHookSymbols";
                    try
                    {
                        symbols = std::async(std::launch::async, [path = std::filesystem::path(executable), cache, cancel = stop] {
                            try { return taskbar_hook::RunTaskbarSymbolHelper(path, cache, cancel); }
                            catch (...) { return taskbar_hook::AutoHideResolution{.error = ERROR_NOT_ENOUGH_MEMORY}; }
                        });
                    }
                    catch (...) { WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, L"Tray modern bootstrap symbol worker unavailable", DiagnosticLogLevel::Warning); }
                }
            }
            Reregister(current);
            auto& state = *current->shared;
            LONG lost = 0;
            unsigned resyncAttempts = 0;
            ULONGLONG lastResync = 0;
            const auto connectedAt = GetTickCount64();
            bool reportedCollection = false;
            std::uint64_t supplementedEpoch = 0;
            unsigned supplementAttempts = 0;
            BitmapBootstrap bitmapBootstrap;
            HANDLE handles[]{stop, current->explorer, current->signal};
            while (!token.stop_requested() && runtime_modules::Allowed(runtime_modules::Module::Tray))
            {
                if (symbols.valid() && symbols.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
                {
                    const auto resolved = symbols.get();
                    if (resolved.modernTrayError == ERROR_SUCCESS) modernAdapter = resolved.modernTray;
                    wchar_t message[192]{};
                    swprintf_s(message, L"Tray modern bootstrap symbols error=%lu resolverError=%lu",
                        resolved.modernTrayError, resolved.error);
                    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, message,
                        resolved.modernTrayError || resolved.error ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
                }
                const auto epoch = static_cast<std::uint64_t>(Read(state.epoch));
                std::unordered_map<std::wstring, std::wstring> pendingNames;
                bool refreshTooltips = false;
                if (modernAdapter)
                {
                    std::lock_guard guard(mutex);
                    refreshTooltips = std::exchange(nativeTooltipsRequested, false);
                }
                if (modernAdapter && modernAdapter->layout.softwareBitmap && supplementedEpoch != epoch)
                {
                    if (bitmapBootstrap.epoch != epoch)
                    {
                        bitmapBootstrap.Reset();
                        bitmapBootstrap.epoch = epoch;
                        supplementAttempts = 0;
                    }
                    const LONG result = bitmapBootstrap.request ? Read(bitmapBootstrap.request->result) : 0;
                    const bool timedOut = bitmapBootstrap.started && GetTickCount64() - bitmapBootstrap.started >= 1500;
                    if (result > 0 || timedOut || ((!bitmapBootstrap.started || result < 0) && supplementAttempts >= 3))
                    {
                        supplementedEpoch = epoch; supplementAttempts = 0;
                        wchar_t message[176]{};
                        swprintf_s(message, L"Tray software bitmap bootstrap queued=%ld epoch=%llu",
                            result > 0 ? result - 1 : -1L, static_cast<unsigned long long>(epoch));
                        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, message,
                            result > 0 ? DiagnosticLogLevel::Info : DiagnosticLogLevel::Warning);
                    }
                    else if (!bitmapBootstrap.started || result < 0)
                    {
                        ++supplementAttempts;
                        bitmapBootstrap.Post(*current, *modernAdapter);
                    }
                }
                else if (modernAdapter && supplementedEpoch != epoch)
                {
                    // Capture before draining the live ring. Ordinary ADD,
                    // MODIFY and DELETE events take precedence over bootstrap.
                    const auto supplemented = BootstrapModernTray(state.explorer, epoch, *modernAdapter);
                    if (!supplemented.empty() && epoch == static_cast<std::uint64_t>(Read(state.epoch)))
                    {
                        std::lock_guard guard(mutex);
                        std::size_t added = 0;
                        for (const auto& event : supplemented) if (Apply(snapshot.icons, event))
                        {
                            Changed(); ++added;
                            wchar_t registration[256]{};
                            swprintf_s(registration, L"Tray registration pid=%lu id=%lu hwnd=%p operation=%lu effectiveVersion=%lu callback=%lu hidden=%u",
                                event.identity.process, event.identity.id, reinterpret_cast<HWND>(event.identity.window),
                                event.operation, event.version, event.callback, (event.state & NIS_HIDDEN) ? 1u : 0u);
                            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, registration, DiagnosticLogLevel::Debug);
                        }
                        for (auto& icon : snapshot.icons) ResolveApplication(icon, pendingNames);
                        wchar_t message[192]{};
                        swprintf_s(message, L"Tray modern native read captured=%zu changed=%zu epoch=%llu",
                            supplemented.size(), added, static_cast<unsigned long long>(epoch));
                        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, message);
                        supplementedEpoch = epoch; supplementAttempts = 0;
                    }
                    else if (++supplementAttempts >= 3) { supplementedEpoch = epoch; supplementAttempts = 0; }
                }
                const auto drainEvents = [&] {
                    Event event;
                    while (Consume(state, event))
                    {
                        if (event.epoch != static_cast<std::uint64_t>(Read(state.epoch))) continue;
                        std::lock_guard guard(mutex);
                        if (event.operation == NIM_SETFOCUS)
                        {
                            if (FocusIconExists() && focus.Arrive(event, static_cast<std::uint64_t>(Read(state.epoch)),
                                reinterpret_cast<std::uint64_t>(GetForegroundWindow())))
                            {
                                const auto origin = reinterpret_cast<HWND>(focus.Current()->ticket.origin);
                                if (!PostMessageW(origin, FocusReturnMessage(), static_cast<WPARAM>(event.focusSerial), 0)) CancelFocus();
                            }
                            continue;
                        }
                        if (focus.Current() && (event.operation == NIM_ADD || event.operation == NIM_DELETE) &&
                            SameIdentity(event.identity, focus.Current()->ticket.identity)) CancelFocus();
                        if (Apply(snapshot.icons, event))
                        {
                            for (auto& icon : snapshot.icons) ResolveApplication(icon, pendingNames);
                            if (event.operation == NIM_ADD || event.operation == NIM_SETVERSION ||
                                event.operation == kBootstrapIcon)
                            {
                                const auto registered = std::find_if(snapshot.icons.begin(), snapshot.icons.end(),
                                    [&](const auto& icon) { return SameIdentity(icon.identity, event.identity); });
                                if (registered != snapshot.icons.end())
                                {
                                    wchar_t message[256]{};
                                    swprintf_s(message, L"Tray registration pid=%lu id=%lu hwnd=%p operation=%lu effectiveVersion=%lu callback=%lu",
                                        registered->identity.process, registered->identity.id,
                                        reinterpret_cast<HWND>(registered->identity.window), event.operation,
                                        registered->version, registered->callback);
                                    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, message, DiagnosticLogLevel::Debug);
                                }
                            }
                            Changed();
                        }
                    }
                };
                drainEvents();
                if (refreshTooltips && epoch == static_cast<std::uint64_t>(Read(state.epoch)))
                {
                    // First apply older queued notifications, then read native
                    // text. Notifications arriving during the read are drained
                    // afterwards, so DELETE/owner changes and newer tips win.
                    const auto native = BootstrapModernTray(state.explorer, epoch, *modernAdapter, modernAdapter->layout.softwareBitmap);
                    if (epoch == static_cast<std::uint64_t>(Read(state.epoch)))
                    {
                        std::lock_guard guard(mutex);
                        std::size_t changed = 0;
                        for (const auto& fresh : native)
                            if (RefreshNativeTooltip(snapshot.icons, fresh)) { Changed(); ++changed; }
                        wchar_t message[192]{};
                        swprintf_s(message, L"Tray tooltip refresh captured=%zu changed=%zu epoch=%llu",
                            native.size(), changed, static_cast<unsigned long long>(epoch));
                        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, message);
                    }
                    drainEvents();
                }
                if (!pendingNames.empty())
                {
                    // File metadata can block. Publish filenames first and read the
                    // version resources without holding the snapshot mutex.
                    for (auto& [path, name] : pendingNames) name = ReadApplicationName(path);
                    std::lock_guard guard(mutex);
                    bool changed = false;
                    for (auto& icon : snapshot.icons)
                    {
                        const auto found = pendingNames.find(icon.application);
                        if (found == pendingNames.end() || found->second.empty() || icon.applicationName == found->second)
                            continue;
                        icon.applicationName = found->second;
                        changed = true;
                    }
                    if (changed) Changed();
                }
                if (!reportedCollection && GetTickCount64() - connectedAt >= 5000)
                {
                    std::lock_guard guard(mutex);
                    wchar_t message[256]{};
                    const auto hidden = std::count_if(snapshot.icons.begin(), snapshot.icons.end(),
                        [](const auto& icon) { return (icon.state & NIS_HIDDEN) != 0; });
                    const auto incomplete = std::count_if(snapshot.icons.begin(), snapshot.icons.end(),
                        [](const auto& icon) { return !icon.callback || icon.Pixels().empty(); });
                    swprintf_s(message, L"Tray collection icons=%zu hidden=%zu incomplete=%zu received=%ld decoded=%ld rejected=%ld lastSize=%ld resync=%ld",
                        snapshot.icons.size(), static_cast<std::size_t>(hidden), static_cast<std::size_t>(incomplete),
                        Read(state.received), Read(state.decoded), Read(state.rejected), Read(state.lastSize), Read(state.resync));
                    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, message); reportedCollection = true;
                }
                if (Read(state.resync) != lost && GetTickCount64() - lastResync >= 3000)
                {
                    lost = Read(state.resync); lastResync = GetTickCount64();
                    { std::lock_guard guard(mutex); snapshot.degraded = true; Changed(); }
                    // A persistent unknown Shell layout must not cause endless
                    // system-wide re-registration broadcasts.
                    if (resyncAttempts++ < 3)
                    {
                        InterlockedIncrement64(&state.epoch);
                        // Re-registration is a supplement, not an authoritative
                        // empty snapshot. Some applications do not re-add after
                        // a synthetic TaskbarCreated; preserve their live icons.
                        { std::lock_guard guard(mutex);
                            CancelFocus(); menuPlacement.Cancel(); Changed(); }
                        Reregister(current);
                    }
                }
                {
                    std::lock_guard guard(mutex);
                    const auto previous = snapshot.icons.size();
                    std::erase_if(snapshot.icons, [](const auto& icon) {
                        DWORD pid = 0; GetWindowThreadProcessId(reinterpret_cast<HWND>(icon.identity.window), &pid);
                        return !pid || pid != icon.identity.process;
                    });
                    if (previous != snapshot.icons.size()) Changed();
                    if (!snapshot.degraded && Read(state.rejected))
                    { snapshot.degraded = true; Changed(); }
                    PruneGeometries();
                    if (focus.Current() && !FocusIconExists()) { CancelFocus(); menuPlacement.Cancel(); }
                }
                if (!runtime_modules::Allowed(runtime_modules::Module::Tray) || !Read(state.ready) || !IsWindow(current->window)) break;
                const DWORD result = WaitForMultipleObjects(3, handles, FALSE, 250);
                if (result == WAIT_OBJECT_0 || result == WAIT_OBJECT_0 + 1) break;
            }
            {
                std::lock_guard guard(mutex);
                CancelFocus(); menuPlacement.Cancel(); connection.reset(); snapshot.icons.clear(); snapshot.connected = false; Changed();
            }
            current.reset();
        }
    }
};
Service::Service() : impl_(std::make_unique<Impl>()) {}
Service::~Service() = default;
Snapshot Service::Current() const { std::lock_guard guard(impl_->mutex); return impl_->snapshot; }
void Service::RefreshNativeTooltips()
{
    std::lock_guard guard(impl_->mutex);
    impl_->nativeTooltipsRequested = true;
    if (impl_->connection && impl_->connection->signal) SetEvent(impl_->connection->signal);
}
void Service::SubscribeChanges(HWND window)
{
    std::lock_guard guard(impl_->mutex);
    impl_->changes.Subscribe(window);
    impl_->changes.Publish();
}
void Service::UnsubscribeChanges(HWND window)
{ std::lock_guard guard(impl_->mutex); impl_->changes.Unsubscribe(window); }
bool Service::AcknowledgeChange(HWND window, std::uint64_t token)
{ std::lock_guard guard(impl_->mutex); return impl_->changes.Acknowledge(window, token); }
void Service::SetGeometry(const std::string& key, RECT rect)
{
    const GeometryUpdate update{key, rect};
    SetGeometries(std::span<const GeometryUpdate>(&update, 1));
}
void Service::SetGeometries(std::span<const GeometryUpdate> updates)
{
    std::lock_guard guard(impl_->mutex);
    impl_->geometries.Set(impl_->snapshot.icons, updates, impl_->GeometryState());
}
void Service::ClearGeometries()
{ std::lock_guard guard(impl_->mutex); impl_->geometries.Clear(impl_->GeometryState()); }
void Service::BeginHover(const std::string& key, HWND receiver, HWND bar, RECT bounds, RECT row, bool preferAbove,
    HoverPopup& popup)
{
    if (IsRectEmpty(&bounds)) return;
    Identity identity{};
    const wchar_t* disableHover = nullptr;
    bool wpsHover = false;
    auto surface = first_show::Surface::AppBarOnly;
    {
        std::lock_guard guard(impl_->mutex);
        const auto found = std::find_if(impl_->snapshot.icons.begin(), impl_->snapshot.icons.end(),
            [&](const auto& icon) { return icon.key == key; });
        if (found == impl_->snapshot.icons.end() || (found->state & NIS_HIDDEN)) return;
        identity = found->identity;
        if (ApplicationIs(*found, L"QQ.exe"))
        {
            surface = first_show::Surface::ChromiumHover;
            disableHover = L"tray-disable-qq";
        }
        else if (ApplicationIs(*found, L"wpscloudsvr.exe"))
        {
            surface = first_show::Surface::QtToolHover;
            disableHover = L"tray-disable-wps";
            wpsHover = true;
        }
        else if (ApplicationIs(*found, L"douyin_tray.exe"))
        {
            surface = first_show::Surface::DouyinHover;
            disableHover = L"tray-disable-douyin";
        }
    }
    const auto target = reinterpret_cast<HWND>(identity.window);
    DWORD process = 0;
    if (!GetWindowThreadProcessId(target, &process) || process != identity.process) return;
    const bool knownHover = disableHover != nullptr;
    if (!knownHover)
    {
        wchar_t qtPrefix[80]{};
        if (first_show::HasClass(target, first_show::kElectronTrayClass))
        {
            surface = first_show::Surface::ChromiumHover;
            disableHover = L"tray-disable-chromium-hover";
        }
        else if (first_show::ReadQt5TrayPrefix(target, qtPrefix))
        {
            surface = first_show::Surface::QtToolHover;
            disableHover = L"tray-disable-qt-hover";
        }
    }
    if (disableHover && !CompatibilityEnabled(disableHover))
        surface = first_show::Surface::AppBarOnly;
    const POINT anchor{bounds.left + (bounds.right - bounds.left) / 2,
        bounds.top + (bounds.bottom - bounds.top) / 2};
    // Some apps display the popup while handling the first mouse callback.
    bool armed = false;
    const bool appbarEnabled = CompatibilityEnabled(L"tray-disable-appbar-position");
    if ((appbarEnabled || surface != first_show::Surface::AppBarOnly) &&
        runtime_modules::Allowed(runtime_modules::Module::Tray))
    {
        try
        {
            first_show::Request request;
            request.anchor = anchor; request.icon = bounds; request.row = row;
            request.gap = MulDiv(6, static_cast<int>(GetDpiForWindow(receiver)), USER_DEFAULT_SCREEN_DPI);
            request.preferAbove = preferAbove; request.surface = surface; request.process = identity.process;
            request.presenter = reinterpret_cast<UINT_PTR>(receiver);
            if (appbarEnabled) request.bar = reinterpret_cast<UINT_PTR>(bar);
            armed = impl_->PreparePopup(target, request);
        }
        catch (...) { /* Keep the original hover if optional preparation fails. */ }
    }
    auto placement = HoverPopup::Placement::ObserveOnly;
    if (CompatibilityEnabled(L"tray-disable-hover-reposition"))
    {
        // QQ may resize the list after the first-show session has expired.
        if (knownHover && surface == first_show::Surface::ChromiumHover &&
            first_show::HasClass(target, first_show::kElectronTrayClass))
            placement = HoverPopup::Placement::AnchorQq;
        else if (!armed || !knownHover || surface == first_show::Surface::AppBarOnly)
            placement = HoverPopup::Placement::AvoidRow;
    }
    popup.Watch(receiver, target, identity.process, bounds, row, preferAbove, placement, wpsHover);
    if (!Activate(key, Activation::Hover, anchor, {}, {}, identity)) popup.EndHover();
}
bool Service::Activate(const std::string& key, Activation action, POINT anchor, FocusOrigin origin,
    std::optional<RECT> invocationBounds, std::optional<Identity> expectedIdentity)
{
    return DispatchActivation(key, action, anchor, origin, invocationBounds, expectedIdentity) ==
        ActivationDelivery::Complete;
}

ActivationDelivery Service::DispatchActivation(const std::string& key, Activation action, POINT anchor,
    FocusOrigin origin, std::optional<RECT> invocationBounds, std::optional<Identity> expectedIdentity)
{
    // Leaving an existing hover is cleanup, including after policy revocation.
    if (!runtime_modules::Allowed(runtime_modules::Module::Tray) && action != Activation::Leave)
        return ActivationDelivery::None;
    Icon icon;
    RECT geometry{};
    {
        std::lock_guard guard(impl_->mutex);
        const auto found = std::find_if(impl_->snapshot.icons.begin(), impl_->snapshot.icons.end(), [&](const auto& item) { return item.key == key; });
        if (found == impl_->snapshot.icons.end() || (found->state & NIS_HIDDEN)) return ActivationDelivery::None;
        if (expectedIdentity && !SameFocusIdentity(found->identity, *expectedIdentity)) return ActivationDelivery::None;
        icon = *found;
        if (const auto* bounds = impl_->geometries.Find(key); bounds &&
            SameFocusIdentity(bounds->identity, icon.identity)) geometry = bounds->rect;
    }
    DWORD pid = 0;
    if (invocationBounds) geometry = *invocationBounds;
    const HWND target = reinterpret_cast<HWND>(icon.identity.window);
    if (!GetWindowThreadProcessId(target, &pid) || pid != icon.identity.process || !icon.callback)
    {
        if (action != Activation::Hover && action != Activation::Leave)
        {
            wchar_t message[192]{};
            swprintf_s(message, L"Tray activation rejected pid=%lu actualPid=%lu id=%lu hwnd=%p callback=%lu action=%u",
                icon.identity.process, pid, icon.identity.id, target, icon.callback, static_cast<unsigned>(action));
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, message, DiagnosticLogLevel::Warning);
        }
        return ActivationDelivery::None;
    }
    const bool gesture = action != Activation::Hover && action != Activation::Leave;
    std::uint64_t serial = 0;
    if (gesture)
    {
        DWORD originProcess = 0, sourceProcess = 0;
        GetWindowThreadProcessId(origin.target, &originProcess);
        if (!origin.source) origin.source = origin.target;
        GetWindowThreadProcessId(origin.source, &sourceProcess);
        std::lock_guard guard(impl_->mutex);
        impl_->CancelFocus();
        if (impl_->connection && impl_->snapshot.connected && originProcess == GetCurrentProcessId() &&
            sourceProcess == originProcess && IsWindowVisible(origin.target) && IsWindowVisible(origin.source))
        {
            FocusTicket ticket;
            ticket.epoch = static_cast<std::uint64_t>(Read(impl_->connection->shared->epoch));
            ticket.serial = serial = ++impl_->focusSerial;
            ticket.origin = reinterpret_cast<std::uint64_t>(origin.target);
            ticket.source = reinterpret_cast<std::uint64_t>(origin.source);
            ticket.identity = icon.identity; ticket.started = GetTickCount();
            ticket.keyboard = action == Activation::Keyboard || action == Activation::ContextKeyboard;
            impl_->focus.Arm(ticket, key);
            if (impl_->FocusIconExists()) impl_->PublishFocus();
            else { impl_->CancelFocus(); return ActivationDelivery::None; }
        }
    }
    if ((action == Activation::Keyboard || action == Activation::ContextKeyboard) && !IsRectEmpty(&geometry))
        anchor = {geometry.left + (geometry.right - geometry.left) / 2,
            geometry.top + (geometry.bottom - geometry.top) / 2};
    bool foregroundGranted = true;
    if (gesture)
    {
        foregroundGranted = AllowSetForegroundWindow(pid) != FALSE;
        RECT barBounds{};
        DWORD originProcess = 0; GetWindowThreadProcessId(origin.target, &originProcess);
        if (originProcess == GetCurrentProcessId() && IsWindowVisible(origin.target))
            GetWindowRect(origin.target, &barBounds);
        const bool context = action == Activation::RightDown || action == Activation::RightUp ||
            action == Activation::ContextKeyboard;
        impl_->menuPlacement.Arm(target, anchor, geometry,
            action == Activation::LeftUp || action == Activation::RightUp || action == Activation::MiddleUp, barBounds,
            context);
        if (!CompatibilityEnabled(L"tray-disable-menu-reposition")) impl_->menuPlacement.CancelPlacement();
        const bool answerAppbar = origin.barAtBottom.has_value() && CompatibilityEnabled(L"tray-disable-appbar-position");
        if (answerAppbar)
        {
            try
            {
                first_show::Request request;
                request.anchor = anchor; request.icon = geometry; request.process = pid;
                request.bar = reinterpret_cast<UINT_PTR>(origin.target);
                request.preferAbove = *origin.barAtBottom;
                impl_->PreparePopup(target, request);
            }
            catch (...) { /* Keep dispatching the original gesture if optional preparation fails. */ }
        }
    }
    bool accepted = true;
    bool delivered = false;
    DWORD error = ERROR_SUCCESS;
    for (const auto callback : Callbacks(icon, action, anchor))
    {
        if (SendNotifyMessageW(target, icon.callback, callback.wp, callback.lp))
            delivered = true;
        else
        {
            accepted = false;
            error = GetLastError();
        }
    }
    if ((action == Activation::Hover || action == Activation::Leave) &&
        ShouldWriteDiagnosticLog(DiagnosticLogModule::Tray, DiagnosticLogLevel::Debug) &&
        ApplicationIs(icon, L"douyin_tray.exe"))
    {
        POINT cursor{};
        GetCursorPos(&cursor);
        wchar_t message[320]{};
        swprintf_s(message, L"Douyin tray hover action=%ls tick=%lu pid=%lu version=%lu cursor=(%ld,%ld) icon=(%ld,%ld,%ld,%ld) accepted=%u",
            action == Activation::Hover ? L"open" : L"close", GetTickCount(), pid, icon.version,
            cursor.x, cursor.y, geometry.left, geometry.top, geometry.right, geometry.bottom, accepted ? 1u : 0u);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, message, DiagnosticLogLevel::Debug);
    }
    if (gesture && action != Activation::LeftDown && action != Activation::RightDown && action != Activation::MiddleDown)
    {
        wchar_t message[384]{};
        swprintf_s(message, L"Tray activation pid=%lu id=%lu hwnd=%p callback=%lu action=%u version=%lu geometry=%u rect=(%ld,%ld,%ld,%ld) anchor=(%ld,%ld) foregroundGrant=%u accepted=%u error=%lu",
            icon.identity.process, icon.identity.id, target, icon.callback,
            static_cast<unsigned>(action), icon.version, IsRectEmpty(&geometry) ? 0u : 1u,
            geometry.left, geometry.top, geometry.right, geometry.bottom, anchor.x, anchor.y,
            foregroundGranted ? 1u : 0u, accepted ? 1u : 0u, error);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Tray, message, accepted ? DiagnosticLogLevel::Debug : DiagnosticLogLevel::Warning);
    }
    if (!accepted && serial)
    {
        std::lock_guard guard(impl_->mutex);
        if (impl_->focus.Current() && impl_->focus.Current()->ticket.serial == serial) impl_->CancelFocus();
    }
    if (!accepted) impl_->menuPlacement.Cancel();
    if (accepted) return ActivationDelivery::Complete;
    return delivered ? ActivationDelivery::Partial : ActivationDelivery::None;
}

ActivationDelivery Service::ActivatePrimary(const std::string& key, bool doubleClick, POINT anchor,
    FocusOrigin focus, std::optional<RECT> invocationBounds, std::optional<Identity> expectedIdentity)
{
    if (!runtime_modules::Allowed(runtime_modules::Module::Tray)) return ActivationDelivery::None;
    if (!expectedIdentity)
    {
        const auto snapshot = Current();
        const auto icon = std::find_if(snapshot.icons.begin(), snapshot.icons.end(), [&](const auto& item) { return item.key == key; });
        if (icon == snapshot.icons.end()) return ActivationDelivery::None;
        expectedIdentity = icon->identity;
    }
    const auto send = [&](Activation action) {
        return DispatchActivation(key, action, anchor, focus, invocationBounds, expectedIdentity);
    };
    const auto first = send(Activation::LeftDown);
    if (first != ActivationDelivery::Complete) return first;
    if (send(Activation::LeftUp) != ActivationDelivery::Complete ||
        (doubleClick && (send(Activation::DoubleClick) != ActivationDelivery::Complete ||
            send(Activation::LeftUp) != ActivationDelivery::Complete)))
        return ActivationDelivery::Partial;
    return ActivationDelivery::Complete;
}
void Service::CancelFocusReturn(HWND origin)
{
    std::lock_guard guard(impl_->mutex);
    if (!origin || (impl_->focus.Current() && impl_->focus.Current()->ticket.origin == reinterpret_cast<std::uint64_t>(origin)))
    { impl_->CancelFocus(); impl_->menuPlacement.Cancel(); }
}
void Service::ObserveForeground(HWND window, DWORD eventTime)
{
    DWORD process = 0; GetWindowThreadProcessId(window, &process);
    std::lock_guard guard(impl_->mutex);
    const bool nativeReturn = impl_->connection && impl_->focus.Current() && window == impl_->connection->window &&
        static_cast<std::uint64_t>(Read(impl_->connection->shared->focusClaimed)) == impl_->focus.Current()->ticket.serial;
    if (impl_->focus.ObserveForeground(reinterpret_cast<std::uint64_t>(window), process, eventTime, nativeReturn))
    { impl_->PublishFocus(); impl_->menuPlacement.CancelPlacement(); }
}
std::optional<FocusDelivery> Service::TakeFocusReturn(HWND origin, std::uint64_t serial)
{
    DWORD process = 0; GetWindowThreadProcessId(origin, &process);
    std::lock_guard guard(impl_->mutex);
    const auto* pending = impl_->focus.Current();
    if (!pending || pending->ticket.origin != reinterpret_cast<std::uint64_t>(origin) ||
        pending->ticket.serial != serial) return {};
    if (!impl_->connection || !impl_->FocusIconExists() || process != GetCurrentProcessId() || !IsWindowVisible(origin))
    { impl_->CancelFocus(); return {}; }
    auto result = impl_->focus.Take(reinterpret_cast<std::uint64_t>(origin), serial,
        static_cast<std::uint64_t>(Read(impl_->connection->shared->epoch)),
        reinterpret_cast<std::uint64_t>(GetForegroundWindow()));
    impl_->PublishFocus();
    impl_->menuPlacement.Cancel();
    return result;
}
MenuPopupEvidence Service::MenuPopups(HWND target) const
{ return impl_->menuPlacement.Popups(target); }
void Service::OpenNativeTray()
{
    // Win+B is the supported keyboard entry into the native notification area;
    // it also works when a private protocol or elevated owner cannot be mirrored.
    INPUT input[4]{};
    for (auto& item : input) item.type = INPUT_KEYBOARD;
    input[0].ki.wVk = VK_LWIN; input[1].ki.wVk = 'B';
    input[2].ki.wVk = 'B'; input[2].ki.dwFlags = KEYEVENTF_KEYUP;
    input[3].ki.wVk = VK_LWIN; input[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, input, sizeof(INPUT));
}
}
