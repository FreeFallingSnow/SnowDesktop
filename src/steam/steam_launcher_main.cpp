#include "steam_runtime_environment.h"
#include "steam_runtime_manager.h"
#include "common/language_fallback.h"
#include "platform/auto_start_launch.h"
#include "platform/auto_start_rules.h"
#include "launcher_messages.h"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <exception>

namespace
{
bool retryRequested = false;
enum class IncompleteLaunchChoice { Cancel, Start, Previous };
constexpr std::size_t kRuntimeFileRoleCount =
    static_cast<std::size_t>(snowdesktop::steam_runtime::RuntimeFileRole::Count);
static_assert(std::size(kLauncherMessages[0].fileRoles) == kRuntimeFileRoleCount);

std::wstring DescribeMissingModules(const LauncherMessage& messages,
    const std::vector<std::filesystem::path>& files, std::size_t limit)
{
    std::array<std::vector<std::filesystem::path>, kRuntimeFileRoleCount> byRole;
    for (const auto& file : files)
        byRole[static_cast<std::size_t>(snowdesktop::steam_runtime::GetRuntimeFileRole(file))]
            .push_back(file);

    std::wstring result;
    std::size_t shown = 0;
    for (std::size_t role = 0; role < byRole.size() && shown < limit; ++role)
    {
        const auto& names = byRole[role];
        if (names.empty())
            continue;
        result += L"\n\n" + std::wstring(messages.fileRoles[role]);
        for (const auto& name : names)
        {
            if (shown == limit)
                break;
            result += L"\n" + name.generic_wstring();
            ++shown;
        }
    }
    if (shown < files.size())
        result += L"\n…";
    return result;
}

std::filesystem::path CurrentExecutableDirectory()
{
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(
        nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size())
        return {};
    path.resize(length);
    return std::filesystem::path(path).parent_path();
}

std::wstring QuoteArgument(std::wstring_view argument)
{
    if (!argument.empty() &&
        argument.find_first_of(L" \t\n\v\"") == std::wstring_view::npos)
        return std::wstring(argument);
    std::wstring result(L"\"");
    std::size_t slashes = 0;
    for (const wchar_t character : argument)
    {
        if (character == L'\\')
        {
            ++slashes;
            continue;
        }
        if (character == L'\"')
        {
            result.append(slashes * 2 + 1, L'\\');
            result.push_back(L'\"');
        }
        else
        {
            result.append(slashes, L'\\');
            result.push_back(character);
        }
        slashes = 0;
    }
    result.append(slashes * 2, L'\\');
    result.push_back(L'\"');
    return result;
}

void AppendLauncherLog(const std::filesystem::path& installRoot,
    std::string_view message)
{
    std::ofstream stream(installRoot / L".snowdesktop" /
        L"launcher.log", std::ios::binary | std::ios::app);
    if (!stream)
    {
        wchar_t temporary[MAX_PATH + 1]{};
        const DWORD length = GetTempPathW(MAX_PATH, temporary);
        if (!length || length > MAX_PATH) { OutputDebugStringA(std::string(message).c_str()); return; }
        stream.clear();
        stream.open(std::filesystem::path(temporary) / L"SnowDesktop-launcher.log",
            std::ios::binary | std::ios::app);
        if (!stream) { OutputDebugStringA(std::string(message).c_str()); return; }
    }
    SYSTEMTIME time{};
    GetSystemTime(&time);
    char prefix[64]{};
    sprintf_s(prefix, "%04u-%02u-%02uT%02u:%02u:%02uZ ",
        time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
        time.wSecond);
    stream << prefix << message << '\n';
}

void AppendMissingFilesLog(const std::filesystem::path& installRoot,
    const std::vector<std::filesystem::path>& files)
{
    if (files.empty())
        return;
    std::string detail = "missing Steam payload files:";
    for (const auto& file : files)
    {
        const auto utf8 = file.generic_u8string();
        detail += "\n  " + std::string(utf8.begin(), utf8.end());
    }
    AppendLauncherLog(installRoot, detail);
}

IncompleteLaunchChoice ShowLaunchFailure(const std::filesystem::path& installRoot,
    std::string_view detail, bool pending = false, bool warning = false,
    const std::vector<std::filesystem::path>& missingFiles = {},
    bool allowIncomplete = false,
    bool canStartPrevious = false,
    DWORD launchError = ERROR_SUCCESS)
{
    wchar_t localeName[LOCALE_NAME_MAX_LENGTH]{};
    GetUserDefaultLocaleName(localeName, LOCALE_NAME_MAX_LENGTH);
    char localeUtf8[LOCALE_NAME_MAX_LENGTH * 4]{};
    WideCharToMultiByte(CP_UTF8, 0, localeName, -1, localeUtf8,
        static_cast<int>(sizeof(localeUtf8)), nullptr, nullptr);
    std::vector<std::string> languages;
    for (const auto& entry : kLauncherMessages)
        languages.emplace_back(entry.language);
    std::string language = snowdesktop::localization::ResolveBestLanguage(
        languages, localeUtf8);
    if (language.empty())
        language = "en-US";
    const LauncherMessage* messages = &kLauncherMessages[0];
    for (const auto& entry : kLauncherMessages)
        if (language == entry.language)
            messages = &entry;
    std::wstring message = pending ? messages->pending :
        warning ? messages->warning : messages->message;
    constexpr std::size_t visibleNames = 5;
    if (!missingFiles.empty())
    {
        if (allowIncomplete)
            message = messages->missingFilesHint;
        else
            message += L"\n\n" + std::wstring(messages->missingFilesHint);
        message += DescribeMissingModules(*messages, missingFiles, visibleNames);
    }
    const bool policyBlocked = launchError == ERROR_SYSTEM_INTEGRITY_POLICY_VIOLATION ||
        launchError == ERROR_ACCESS_DISABLED_BY_POLICY;
    if (policyBlocked)
        message += L"\n\n" + std::wstring(messages->policyBlocked);
    if (policyBlocked || (missingFiles.empty() &&
        (launchError == ERROR_VIRUS_INFECTED || launchError == ERROR_VIRUS_DELETED ||
            detail.find("Win32 error 32") != std::string_view::npos ||
            detail.find("Win32 error 33") != std::string_view::npos)))
        message += L"\n\n" + std::wstring(messages->securitySoftwareHint);
    const int length = MultiByteToWideChar(CP_UTF8, 0, detail.data(),
        static_cast<int>(detail.size()), nullptr, 0);
    std::wstring wideDetail(static_cast<std::size_t>(length), L'\0');
    if (length > 0)
        MultiByteToWideChar(CP_UTF8, 0, detail.data(),
            static_cast<int>(detail.size()), wideDetail.data(), length);
    if (missingFiles.size() > visibleNames)
        wideDetail += DescribeMissingModules(*messages, missingFiles, 20);
    if (!installRoot.empty())
        wideDetail += L"\n\n" + (installRoot / L".snowdesktop" /
            L"launcher.log").wstring();

    const bool canRetry = !pending && !warning;
    if (!missingFiles.empty())
    {
        constexpr int startAnywayId = 100;
        constexpr int startPreviousId = 101;
        const TASKDIALOG_BUTTON buttons[]{
            {startAnywayId, messages->startAnyway},
            {startPreviousId, messages->startPreviousRuntime},
        };
        TASKDIALOGCONFIG dialog{};
        dialog.cbSize = sizeof(dialog);
        dialog.dwCommonButtons = canRetry ? TDCBF_RETRY_BUTTON | TDCBF_CANCEL_BUTTON : TDCBF_OK_BUTTON;
        dialog.nDefaultButton = allowIncomplete ? startAnywayId : canRetry ? IDRETRY : IDOK;
        dialog.pszWindowTitle = L"SnowDesktop";
        dialog.pszMainIcon = (allowIncomplete || pending || warning) ? TD_WARNING_ICON : TD_ERROR_ICON;
        dialog.pszMainInstruction = allowIncomplete ? messages->optionalFiles : nullptr;
        dialog.pszContent = message.c_str();
        dialog.pszExpandedInformation = wideDetail.c_str();
        if (allowIncomplete)
        {
            dialog.cButtons = canStartPrevious ? 2u : 1u;
            dialog.pButtons = buttons;
        }
        int action = IDCANCEL;
        if (SUCCEEDED(TaskDialogIndirect(&dialog, &action, nullptr, nullptr)))
        {
            retryRequested = canRetry && action == IDRETRY;
            if (allowIncomplete && action == startAnywayId)
                return IncompleteLaunchChoice::Start;
            if (action == startPreviousId && canStartPrevious)
                return IncompleteLaunchChoice::Previous;
            return IncompleteLaunchChoice::Cancel;
        }
    }

    message += L"\n\n" + wideDetail;
    const int action = MessageBoxW(nullptr, message.c_str(), L"SnowDesktop",
        (canRetry ? MB_RETRYCANCEL : MB_OK) |
        ((pending || warning) ? MB_ICONWARNING : MB_ICONERROR) | MB_SETFOREGROUND);
    // Windows localizes its standard Retry/Cancel buttons. Retry repeats the
    // whole transaction after the user releases a lock, never duplicates a
    // host that is still running or bypasses a failed copy/hash operation.
    retryRequested = canRetry && action == IDRETRY;
    return IncompleteLaunchChoice::Cancel;
}

bool LaunchRuntime(const std::filesystem::path& executable,
    const std::vector<std::wstring>& arguments, unsigned protocol,
    DWORD& error, bool& ready, bool& canRecover, bool& pending,
    bool currentPrivilegesAccepted)
{
    canRecover = true;
    snowdesktop::steam_runtime::startup::Channel channel;
    if (protocol != 0 && !channel.Create(currentPrivilegesAccepted))
    {
        error = ERROR_INVALID_HANDLE;
        return false;
    }
    std::wstring command = QuoteArgument(executable.wstring());
    for (const std::wstring& argument : arguments)
    {
        command.push_back(L' ');
        command += QuoteArgument(argument);
    }
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> environment =
        snowdesktop::BuildSnowDesktopDetachedRuntimeEnvironment(channel.Name());
    if (environment.empty())
    {
        error = ERROR_BAD_ENVIRONMENT;
        return false;
    }
    const std::wstring workingDirectory =
        executable.parent_path().wstring();
    // Windows only implicitly inherits idle and below-normal priority classes.
    const bool launchAtSignIn = std::find(arguments.begin(), arguments.end(),
        snowdesktop::kAutoStartSteamArgument) != arguments.end();
    const DWORD priorityClass = launchAtSignIn ? GetPriorityClass(GetCurrentProcess()) : 0;
    const DWORD creationFlags = CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT |
        CREATE_SUSPENDED | priorityClass;
    if (!CreateProcessW(executable.c_str(), mutableCommand.data(), nullptr,
            nullptr, FALSE, creationFlags | CREATE_BREAKAWAY_FROM_JOB,
            environment.data(), workingDirectory.c_str(), &startup,
            &process))
    {
        error = GetLastError();
        if (error != ERROR_ACCESS_DENIED)
        {
            return false;
        }
        mutableCommand.assign(command.begin(), command.end());
        mutableCommand.push_back(L'\0');
        if (!CreateProcessW(executable.c_str(), mutableCommand.data(),
                nullptr, nullptr, FALSE, creationFlags,
                environment.data(), workingDirectory.c_str(), &startup,
                &process))
        {
            error = GetLastError();
            return false;
        }
    }
    if (protocol != 0) channel.SetChild(process.dwProcessId);
    if (ResumeThread(process.hThread) == static_cast<DWORD>(-1))
    {
        error = GetLastError();
        // This child has never run. Do not leave a newly created suspended
        // process behind when its initial resume fails.
        TerminateProcess(process.hProcess, ERROR_PROCESS_ABORTED);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return false;
    }
    CloseHandle(process.hThread);
    if (protocol == 0)
    {
        // Old hosts do not implement readiness. Keep them launchable, but
        // never treat process creation as confirmation or authorize pruning.
        CloseHandle(process.hProcess);
        return true;
    }
    const HANDLE waits[] = {channel.ReadyEvent(), process.hProcess};
    const DWORD waited = WaitForMultipleObjects(2, waits, FALSE, 60000);
    const DWORD waitError = waited == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
    const auto phase = channel.CurrentPhase();
    ready = phase == snowdesktop::steam_runtime::startup::Phase::Ready;
    canRecover = phase < snowdesktop::steam_runtime::startup::Phase::DataAccess;
    DWORD childExit = 0;
    const bool readExit = waited == WAIT_OBJECT_0 + 1 &&
        GetExitCodeProcess(process.hProcess, &childExit) != FALSE;
    CloseHandle(process.hProcess);
    if (ready) return true;
    if (waited == WAIT_TIMEOUT)
    {
        // Leave a slow host alive. Neither downgrade nor clean up while it
        // may still be initializing and accessing shared user data.
        pending = true;
        canRecover = false;
        error = ERROR_TIMEOUT;
        return false;
    }
    if (readExit)
    {
        if (childExit == ERROR_SUCCESS || childExit == ERROR_CANCELLED)
            return true; // activation of an existing instance or user cancellation
        error = childExit;
        return false;
    }
    canRecover = false;
    error = waitError != ERROR_SUCCESS ? waitError : ERROR_PROCESS_ABORTED;
    return false;
}
}

int RunLauncher(bool& maintenance, bool currentPrivilegesAccepted)
{
    const std::filesystem::path installRoot = CurrentExecutableDirectory();
    if (installRoot.empty())
    {
        ShowLaunchFailure(installRoot, "cannot locate the launcher directory");
        return ERROR_PATH_NOT_FOUND;
    }

    int argumentCount = 0;
    wchar_t** rawArguments = CommandLineToArgvW(
        GetCommandLineW(), &argumentCount);
    if (!rawArguments)
    {
        const DWORD error = GetLastError();
        ShowLaunchFailure(installRoot, "cannot read launch arguments (Win32 error " +
            std::to_string(error) + ")");
        return static_cast<int>(error);
    }
    bool applyOnly = false;
    bool pruneOnly = false;
    bool noUi = false;
    std::vector<std::wstring> forwarded;
    for (int index = 1; index < argumentCount; ++index)
    {
        if (wcscmp(rawArguments[index],
                L"--snowdesktop-launcher-apply-only") == 0)
        {
            applyOnly = true;
        }
        else if (wcscmp(rawArguments[index],
                L"--snowdesktop-launcher-prune-only") == 0)
        {
            pruneOnly = true;
        }
        else if (wcscmp(rawArguments[index], L"--snowdesktop-launcher-no-ui") == 0)
        {
            noUi = true;
        }
        else if (wcscmp(rawArguments[index],
                snowdesktop::auto_start_launch::kExplorerRelaunchArgument) == 0 ||
            snowdesktop::auto_start_launch::IsExplorerAckArgument(rawArguments[index]))
        {
            // This guard belongs to the launcher process. The runtime must
            // still get its own first handoff if its token is elevated.
        }
        else
        {
            forwarded.emplace_back(rawArguments[index]);
        }
    }
    LocalFree(rawArguments);
    maintenance = applyOnly || pruneOnly || noUi;

    // Legacy hosts provide no runtime identity or readiness acknowledgement.
    // Keep their maintenance invocation compatible without activating or
    // deleting a runtime on behalf of an unknown caller.
    if (pruneOnly)
        return 0;

    auto preparation =
        snowdesktop::steam_runtime::ApplyDistribution(installRoot, applyOnly, !maintenance);
    auto& applied = preparation.runtime;
    if (!applied.error.empty())
        AppendLauncherLog(installRoot, applied.error);
    AppendMissingFilesLog(installRoot, applied.missingFiles);
    if (!applied.ok)
    {
        if (!maintenance)
            ShowLaunchFailure(installRoot, applied.error, false, false, applied.missingFiles);
        return ERROR_INSTALL_FAILURE;
    }
    if (applyOnly)
        return 0;

    const bool offeredIncomplete = !applied.missingOptionalFiles.empty();
    bool chosePrevious = false;
    if (offeredIncomplete)
    {
        const auto choice = ShowLaunchFailure(installRoot, applied.error, false, false,
            applied.missingOptionalFiles, true, preparation.previousRuntime.has_value());
        if (choice == IncompleteLaunchChoice::Cancel)
            return ERROR_CANCELLED;
        chosePrevious = choice == IncompleteLaunchChoice::Previous;
        if (chosePrevious)
            applied = std::move(*preparation.previousRuntime);
        AppendLauncherLog(installRoot, chosePrevious ?
            "user chose to start the preserved version" :
            "user chose to start without optional runtime files");
    }

    DWORD recoveredFromError = ERROR_SUCCESS;
    for (unsigned attempt = 0; attempt < 2; ++attempt)
    {
        snowdesktop::steam_runtime::LaunchAttempt launchAttempt;
        std::string recordError;
        if (!snowdesktop::steam_runtime::BeginRuntimeLaunch(
                installRoot, applied, launchAttempt, recordError, chosePrevious))
        {
            AppendLauncherLog(installRoot, recordError);
            const auto missing = snowdesktop::steam_runtime::FindMissingRuntimeFiles(applied);
            AppendMissingFilesLog(installRoot, missing);
            if (!maintenance)
                ShowLaunchFailure(installRoot, recordError, false, false, missing);
            return ERROR_INSTALL_FAILURE;
        }
        DWORD launchError = ERROR_SUCCESS;
        bool ready = false;
        bool canRecover = false;
        bool pending = false;
        if (LaunchRuntime(applied.executable, forwarded, applied.launcherProtocol,
                launchError, ready, canRecover, pending, currentPrivilegesAccepted))
        {
            if (ready && applied.missingOptionalFiles.empty())
            {
                std::string confirmationError;
                if (snowdesktop::steam_runtime::ConfirmRuntimeStarted(
                        installRoot, applied.executable, confirmationError))
                {
                    if (!offeredIncomplete)
                    {
                        const auto pruned = snowdesktop::steam_runtime::PruneInactiveRuntimes(
                            installRoot, applied.executable);
                        if (!pruned.error.empty()) AppendLauncherLog(installRoot, pruned.error);
                        if (pruned.retained != 0)
                            AppendLauncherLog(installRoot, "occupied inactive runtimes retained until a later launch");
                    }
                }
                else
                    AppendLauncherLog(installRoot, confirmationError);
            }
            if (!maintenance && !chosePrevious &&
                applied.missingOptionalFiles.empty() && !applied.error.empty())
                ShowLaunchFailure(installRoot, applied.error, false, true, applied.missingFiles,
                    false, false, recoveredFromError);
            return 0;
        }
        std::string detail = pending
            ? "startup confirmation timed out; the host was left running and all runtimes were preserved"
            : "runtime startup failed (Win32/exit code " + std::to_string(launchError) + "); " +
                (canRecover ? "before data access" : "after data access; automatic downgrade disabled");
        const auto launchTarget = applied.executable.u8string();
        detail += "; launch target: " + std::string(launchTarget.begin(), launchTarget.end());
        AppendLauncherLog(installRoot, detail);
        auto missing = canRecover ? snowdesktop::steam_runtime::FindMissingRuntimeFiles(applied) :
            std::vector<std::filesystem::path>{};
        AppendMissingFilesLog(installRoot, missing);
        if (canRecover && attempt == 0 && !chosePrevious)
        {
            auto recovered = snowdesktop::steam_runtime::RecoverAfterLaunchFailure(
                installRoot, applied, launchAttempt);
            AppendLauncherLog(installRoot, recovered.error);
            if (recovered.ok)
            {
                recovered.error += "; " + detail;
                recovered.missingFiles = std::move(missing);
                recoveredFromError = launchError;
                applied = std::move(recovered);
                continue;
            }
            detail += "; " + recovered.error;
        }
        if (!maintenance && launchError != ERROR_CANCELLED)
            ShowLaunchFailure(installRoot, detail, pending, false, missing, false, false, launchError);
        return static_cast<int>(launchError);
    }
    return ERROR_INSTALL_FAILURE;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    // Steam, login tasks and other launchers may pass an elevated token.
    // Normalize every launch before the runtime handshake or runtime updates.
    const auto autoStartLaunch = snowdesktop::auto_start_launch::Normalize();
    if (autoStartLaunch.handled || autoStartLaunch.error)
    {
        const std::wstring detail = std::wstring(autoStartLaunch.operation) +
            L" error=" + std::to_wstring(autoStartLaunch.error) +
            L" childPid=" + std::to_wstring(autoStartLaunch.childProcessId) +
            (autoStartLaunch.currentPrivilegesAccepted ? L"; continuing with current privileges" : L"");
        std::string utf8(detail.size() * 4 + 1, '\0');
        const int size = WideCharToMultiByte(CP_UTF8, 0, detail.c_str(), -1,
            utf8.data(), static_cast<int>(utf8.size()), nullptr, nullptr);
        utf8.resize(size > 0 ? static_cast<std::size_t>(size - 1) : 0);
        AppendLauncherLog(CurrentExecutableDirectory(), utf8);
        if (autoStartLaunch.handled) return static_cast<int>(autoStartLaunch.error);
    }
    // Loader/critical-error dialogs can block CreateProcess itself, before
    // our exit monitoring starts. Report those failures through our log/UI.
    SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS);
    bool maintenance = false;
    for (;;)
    {
        retryRequested = false;
        int result = ERROR_INSTALL_FAILURE;
        try { result = RunLauncher(maintenance, autoStartLaunch.currentPrivilegesAccepted); }
        catch (const std::exception& error)
        {
            const auto root = CurrentExecutableDirectory();
            AppendLauncherLog(root, error.what());
            if (!maintenance) ShowLaunchFailure(root, error.what());
        }
        if (!retryRequested) return result;
    }
}
