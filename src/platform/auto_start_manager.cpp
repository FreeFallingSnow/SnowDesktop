#include "auto_start_manager.h"
#include "platform/process_image.h"
#include "auto_start_elevation.h"
#include "deployment_context.h"
#include "diagnostics/diagnostic_log.h"

#include <windows.h>
#include <objbase.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <taskschd.h>
#include <wrl/client.h>

#include <cwctype>
#include <cstring>
#include <filesystem>
#include <new>
#include <string_view>
#include <vector>

namespace
{
using Microsoft::WRL::ComPtr;
using snowdesktop::UnifiedAutoStartOwner;
using snowdesktop::UnifiedAutoStartTaskState;
using snowdesktop::auto_start::State;
using snowdesktop::auto_start::Target;

constexpr wchar_t kTaskName[] = L"Startup";
constexpr wchar_t kTaskAuthor[] = L"SnowDesktop";
constexpr wchar_t kTaskDescription[] =
    L"Starts the selected SnowDesktop deployment when this user signs in.";
constexpr wchar_t kMigrationEnableDescription[] =
    L"SnowDesktop auto-start migration pending; desired state: enabled.";
constexpr wchar_t kMigrationDisableDescription[] =
    L"SnowDesktop auto-start migration pending; desired state: disabled.";
constexpr wchar_t kTriggerId[] = L"SnowDesktopLogon";
constexpr wchar_t kPortableArgument[] = L"--snowdesktop-autostart-owner=portable";
constexpr wchar_t kPackagedArgument[] = L"--snowdesktop-autostart-owner=packaged";
constexpr wchar_t kPackagedExecutionAlias[] = L"SnowDesktopStore.exe";

std::wstring FormatError(std::wstring_view operation, HRESULT result)
{
    wchar_t code[24]{};
    swprintf_s(code, L"0x%08X", static_cast<unsigned int>(result));
    std::wstring message(operation);
    message += L" (";
    message += code;
    message += L")";
    wchar_t* systemMessage = nullptr;
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER |
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
        static_cast<DWORD>(result), 0,
        reinterpret_cast<wchar_t*>(&systemMessage), 0, nullptr);
    if (length && systemMessage)
    {
        message += L": ";
        message.append(systemMessage, length);
        while (!message.empty() && iswspace(message.back())) message.pop_back();
    }
    LocalFree(systemMessage);
    return message;
}

struct TaskFailure { std::wstring message; HRESULT result = E_FAIL; };

void Check(HRESULT result, std::wstring_view operation)
{
    if (FAILED(result)) throw TaskFailure{FormatError(operation, result), result};
}

std::wstring ExceptionMessage()
{
    try { throw; }
    catch (const TaskFailure& error) { return error.message; }
    catch (const std::filesystem::filesystem_error& error)
    {
        return FormatError(L"AutoStart.FileSystem",
            HRESULT_FROM_WIN32(error.code().value()));
    }
    catch (const std::bad_alloc&)
    {
        return FormatError(L"AutoStart.Allocation", E_OUTOFMEMORY);
    }
    catch (...) { return FormatError(L"AutoStart.Exception", E_UNEXPECTED); }
}

bool ReportFailure(std::wstring message, std::wstring* error)
{
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, message.c_str(), DiagnosticLogLevel::Error);
    if (error) *error = std::move(message);
    return false;
}

class ScopedBstr final
{
public:
    explicit ScopedBstr(std::wstring_view value)
        : value_(SysAllocStringLen(value.data(), static_cast<UINT>(value.size())))
    {
        Check(value_ ? S_OK : E_OUTOFMEMORY, L"SysAllocStringLen");
    }
    ~ScopedBstr() { SysFreeString(value_); }
    ScopedBstr(const ScopedBstr&) = delete;
    ScopedBstr& operator=(const ScopedBstr&) = delete;
    [[nodiscard]] BSTR get() const noexcept { return value_; }
private:
    BSTR value_ = nullptr;
};

template<typename Object, typename Getter>
std::wstring ReadText(Object* object, Getter getter, const wchar_t* operation)
{
    BSTR text = nullptr;
    const HRESULT result = (object->*getter)(&text);
    struct Cleanup { BSTR value; ~Cleanup() { SysFreeString(value); } } cleanup{text};
    Check(result, operation);
    return text ? std::wstring(text, SysStringLen(text)) : std::wstring{};
}

bool MissingTaskObject(HRESULT result) noexcept
{
    return result == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
        result == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
}

ComPtr<ITaskService> ConnectTaskService()
{
    ComPtr<ITaskService> service;
    Check(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&service)), L"CoCreateInstance(TaskScheduler)");
    VARIANT empty{};
    Check(service->Connect(empty, empty, empty, empty), L"ITaskService::Connect");
    return service;
}

std::wstring CurrentUserSid()
{
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken))
        Check(HRESULT_FROM_WIN32(GetLastError()), L"OpenProcessToken");
    struct TokenCloser { HANDLE value; ~TokenCloser() { CloseHandle(value); } } token{rawToken};
    DWORD required = 0;
    GetTokenInformation(rawToken, TokenUser, nullptr, 0, &required);
    const DWORD error = GetLastError();
    if (error != ERROR_INSUFFICIENT_BUFFER || required == 0)
        Check(error ? HRESULT_FROM_WIN32(error) : E_UNEXPECTED, L"GetTokenInformation(size)");
    std::vector<std::byte> buffer(required);
    if (!GetTokenInformation(rawToken, TokenUser, buffer.data(), required, &required))
        Check(HRESULT_FROM_WIN32(GetLastError()), L"GetTokenInformation(TokenUser)");
    const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
    LPWSTR rawSid = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &rawSid))
        Check(HRESULT_FROM_WIN32(GetLastError()), L"ConvertSidToStringSidW");
    std::wstring result(rawSid);
    LocalFree(rawSid);
    return result;
}

std::wstring CurrentExecutablePath()
{
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0) Check(HRESULT_FROM_WIN32(GetLastError()), L"GetModuleFileNameW");
    if (length >= path.size()) Check(HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER), L"GetModuleFileNameW");
    path.resize(length);
    return path;
}

std::wstring ExecutablePathFromCommand(std::wstring_view command)
{
    while (!command.empty() && iswspace(command.front()))
        command.remove_prefix(1);
    if (command.empty())
        return {};
    if (command.front() == L'"')
    {
        command.remove_prefix(1);
        const std::size_t end = command.find(L'"');
        if (end == std::wstring_view::npos)
            return {};
        return std::wstring(command.substr(0, end));
    }
    const std::size_t end = command.find_first_of(L" \t\r\n");
    return std::wstring(command.substr(0, end));
}

bool SameExecutablePath(
    const std::wstring& left, const std::wstring& right)
{
    if (left.empty() || right.empty())
        return false;
    std::error_code error;
    if (std::filesystem::equivalent(left, right, error))
        return true;
    error.clear();
    const std::filesystem::path absoluteLeft =
        std::filesystem::absolute(left, error).lexically_normal();
    if (error)
        return false;
    const std::filesystem::path absoluteRight =
        std::filesystem::absolute(right, error).lexically_normal();
    if (error)
        return false;
    const std::wstring leftText = absoluteLeft.wstring();
    const std::wstring rightText = absoluteRight.wstring();
    return CompareStringOrdinal(leftText.c_str(),
        static_cast<int>(leftText.size()), rightText.c_str(),
        static_cast<int>(rightText.size()), TRUE) == CSTR_EQUAL;
}

UnifiedAutoStartOwner OwnerFromArguments(std::wstring_view arguments)
{
    // Ownership is a command-line token, not the byte-for-byte entire command.
    const std::wstring command = L"SnowDesktop.exe " + std::wstring(arguments);
    int count = 0;
    LPWSTR* values = CommandLineToArgvW(command.c_str(), &count);
    if (!values) Check(HRESULT_FROM_WIN32(GetLastError()), L"CommandLineToArgvW");
    UnifiedAutoStartOwner owner = UnifiedAutoStartOwner::Unknown;
    for (int index = 1; index < count; ++index)
    {
        const std::wstring_view value(values[index]);
        if (value == kPortableArgument) owner = UnifiedAutoStartOwner::Portable;
        else if (value == kPackagedArgument) owner = UnifiedAutoStartOwner::Packaged;
        else if (value == snowdesktop::kAutoStartSteamArgument) owner = UnifiedAutoStartOwner::Steam;
    }
    LocalFree(values);
    return owner;
}

ComPtr<ITaskFolder> EnsureTaskFolder(ITaskService* service, const std::wstring& path)
{
    ComPtr<ITaskFolder> folder;
    const ScopedBstr folderPath(path);
    HRESULT result = service->GetFolder(folderPath.get(), &folder);
    if (SUCCEEDED(result)) return folder;
    if (!MissingTaskObject(result)) Check(result, L"ITaskService::GetFolder(" + path + L")");
    ComPtr<ITaskFolder> root;
    const ScopedBstr rootPath(L"\\");
    Check(service->GetFolder(rootPath.get(), &root), L"ITaskService::GetFolder(root)");
    VARIANT empty{};
    result = root->CreateFolder(folderPath.get(), empty, &folder);
    if (result == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS))
        result = service->GetFolder(folderPath.get(), &folder);
    Check(result, L"ITaskFolder::CreateFolder(" + path + L")");
    return folder;
}

ComPtr<IRegisteredTask> OpenRegisteredTask(ITaskService* service, const std::wstring& path)
{
    ComPtr<ITaskFolder> folder;
    const ScopedBstr folderPath(path);
    HRESULT result = service->GetFolder(folderPath.get(), &folder);
    if (MissingTaskObject(result)) return {};
    Check(result, L"ITaskService::GetFolder(" + path + L")");
    ComPtr<IRegisteredTask> task;
    const ScopedBstr name(kTaskName);
    result = folder->GetTask(name.get(), &task);
    if (MissingTaskObject(result)) return {};
    Check(result, L"ITaskFolder::GetTask(" + path + L"\\Startup)");
    return task;
}

State QueryRegisteredTask(IRegisteredTask* task, const std::wstring& folder)
{
    State state;
    try
    {
        VARIANT_BOOL enabled = VARIANT_FALSE;
        Check(task->get_Enabled(&enabled), L"IRegisteredTask::get_Enabled");
        state.enabledKnown = true;
        state.enabled = enabled != VARIANT_FALSE;
        ComPtr<ITaskDefinition> definition;
        Check(task->get_Definition(&definition), L"IRegisteredTask::get_Definition");
        ComPtr<IRegistrationInfo> registration;
        Check(definition->get_RegistrationInfo(&registration), L"ITaskDefinition::get_RegistrationInfo");
        const auto uri = ReadText(registration.Get(), &IRegistrationInfo::get_URI, L"IRegistrationInfo::get_URI");
        if (uri != folder + L"\\Startup")
        {
            state.status = UnifiedAutoStartTaskState::Foreign;
            throw TaskFailure{FormatError(L"AutoStart.TaskIdentity(" + uri + L")", HRESULT_FROM_WIN32(ERROR_INVALID_DATA))};
        }
        const auto description = ReadText(registration.Get(), &IRegistrationInfo::get_Description, L"IRegistrationInfo::get_Description");
        state.migrationPending = description == kMigrationEnableDescription || description == kMigrationDisableDescription;
        state.enableAfterMigration = description == kMigrationEnableDescription;
        ComPtr<IActionCollection> actions;
        Check(definition->get_Actions(&actions), L"ITaskDefinition::get_Actions");
        LONG count = 0;
        Check(actions->get_Count(&count), L"IActionCollection::get_Count");
        Check(count == 1 ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA), L"AutoStart.ActionCount=" + std::to_wstring(count));
        ComPtr<IAction> action;
        Check(actions->get_Item(1, &action), L"IActionCollection::get_Item");
        ComPtr<IExecAction> execute;
        Check(action.As(&execute), L"QueryInterface(IExecAction)");
        state.target.executable = ReadText(execute.Get(), &IExecAction::get_Path, L"IExecAction::get_Path");
        state.target.arguments = ReadText(execute.Get(), &IExecAction::get_Arguments, L"IExecAction::get_Arguments");
        state.target.workingDirectory = ReadText(execute.Get(), &IExecAction::get_WorkingDirectory, L"IExecAction::get_WorkingDirectory");
        state.target.owner = OwnerFromArguments(state.target.arguments);
        Check(!state.target.executable.empty() && state.target.owner != UnifiedAutoStartOwner::Unknown
            ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA), L"AutoStart.TaskTarget(" + state.target.arguments + L")");
        ComPtr<ITaskSettings> settings;
        int priority = 0;
        if (SUCCEEDED(definition->get_Settings(&settings)) && settings &&
            SUCCEEDED(settings->get_Priority(&priority)) && priority >= 0 && priority <= 10)
        {
            state.priority = priority;
        }
        state.status = enabled == VARIANT_FALSE ? UnifiedAutoStartTaskState::Disabled : UnifiedAutoStartTaskState::Enabled;
    }
    catch (...) { state.error = ExceptionMessage(); }
    return state;
}

struct LogonTaskDefinition
{
    ComPtr<ITaskDefinition> definition;
    std::wstring userId;
};

LogonTaskDefinition ReadSnowDesktopLogonTask(IRegisteredTask* task, const std::wstring& path)
{
    ComPtr<ITaskDefinition> definition;
    Check(task->get_Definition(&definition), L"IRegisteredTask::get_Definition");
    ComPtr<IRegistrationInfo> registration;
    Check(definition->get_RegistrationInfo(&registration), L"ITaskDefinition::get_RegistrationInfo");
    Check(ReadText(registration.Get(), &IRegistrationInfo::get_URI, L"IRegistrationInfo::get_URI") == path &&
        ReadText(registration.Get(), &IRegistrationInfo::get_Source, L"IRegistrationInfo::get_Source") == kTaskAuthor
        ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA), L"AutoStart.TaskIdentity");
    ComPtr<IPrincipal> principal;
    Check(definition->get_Principal(&principal), L"ITaskDefinition::get_Principal");
    TASK_LOGON_TYPE logonType{};
    TASK_RUNLEVEL_TYPE runLevel{};
    Check(principal->get_LogonType(&logonType), L"IPrincipal::get_LogonType");
    Check(principal->get_RunLevel(&runLevel), L"IPrincipal::get_RunLevel");
    Check(logonType == TASK_LOGON_INTERACTIVE_TOKEN && runLevel == TASK_RUNLEVEL_LUA
        ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA), L"AutoStart.TaskPrincipal");
    auto user = ReadText(principal.Get(), &IPrincipal::get_UserId, L"IPrincipal::get_UserId");
    Check(!user.empty() ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA), L"AutoStart.TaskRunAsAccount");
    return {std::move(definition), std::move(user)};
}

void VerifyRepairTaskOwner(const std::wstring& user, const std::wstring& userSid)
{
    if (user == userSid) return;
    alignas(DWORD) BYTE sid[SECURITY_MAX_SID_SIZE]{};
    wchar_t domain[256]{};
    DWORD sidSize = sizeof(sid);
    DWORD domainSize = static_cast<DWORD>(std::size(domain));
    SID_NAME_USE use{};
    if (!LookupAccountNameW(nullptr, user.c_str(), sid, &sidSize, domain, &domainSize, &use))
        Check(HRESULT_FROM_WIN32(GetLastError()), L"LookupAccountNameW(startup task owner)");
    LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(sid, &text))
        Check(HRESULT_FROM_WIN32(GetLastError()), L"ConvertSidToStringSidW(startup task owner)");
    const bool sameUser = userSid == text;
    LocalFree(text);
    Check(sameUser ? S_OK : E_ACCESSDENIED, L"AutoStart.RepairTaskOwner");
}

std::wstring StartupTaskSecurity(const std::wstring& userSid)
{
    // Keep the user ACE independent of the shared folder secured by WindowSupport.
    return L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + userSid + L")";
}

void RecreateTask(ITaskFolder* folder, BSTR name, const std::wstring& path,
    const std::wstring& userSid, VARIANT security, ITaskDefinition* replacement,
    ComPtr<IRegisteredTask>& registered)
{
    ComPtr<IRegisteredTask> current;
    Check(folder->GetTask(name, &current), L"ITaskFolder::GetTask(" + path + L")");
    const auto previous = ReadSnowDesktopLogonTask(current.Get(), path);
    VerifyRepairTaskOwner(previous.userId, userSid);
    constexpr LONG flags = TASK_CREATE | TASK_DONT_ADD_PRINCIPAL_ACE | TASK_IGNORE_REGISTRATION_TRIGGERS;
    const auto create = [&](BSTR taskName, ITaskDefinition* definition, LONG extraFlags) {
        VARIANT empty{};
        return folder->RegisterTaskDefinition(taskName, definition, flags | extraFlags,
            empty, empty, TASK_LOGON_INTERACTIVE_TOKEN, security, registered.ReleaseAndGetAddressOf());
    };

    // Changing the shared parent ACL can strip even administrators' write
    // access to an inherited task ACL. Test creation before removing it.
    GUID guid{};
    Check(CoCreateGuid(&guid), L"CoCreateGuid(startup repair)");
    wchar_t suffix[40]{};
    Check(StringFromGUID2(guid, suffix, static_cast<int>(std::size(suffix))) != 0
        ? S_OK : E_UNEXPECTED, L"StringFromGUID2(startup repair)");
    const ScopedBstr probeName(std::wstring(L"StartupRepair-") + suffix);
    Check(create(probeName.get(), replacement, TASK_DISABLE), L"AutoStart.PreflightTaskRepair");
    Check(folder->DeleteTask(probeName.get(), 0), L"AutoStart.DeleteRepairProbe");

    Check(folder->DeleteTask(name, 0), L"ITaskFolder::DeleteTask(" + path + L")");
    const HRESULT result = create(name, replacement, 0);
    if (SUCCEEDED(result)) return;

    auto error = FormatError(L"AutoStart.RecreateTask(" + path + L")", result);
    if (result != HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS))
    {
        const HRESULT restored = create(name, previous.definition.Get(), 0);
        if (FAILED(restored))
            error += L"\n" + FormatError(L"AutoStart.RestoreTask(" + path + L")", restored);
    }
    throw TaskFailure{std::move(error), result};
}

void ConfigureDefinition(ITaskDefinition* definition, const Target& target,
    bool enabled, int priority, std::wstring_view description, const std::wstring& folder,
    const std::wstring& userSid)
{
    const ScopedBstr sid(userSid);
    const ScopedBstr author(kTaskAuthor);
    const ScopedBstr text(description);
    const ScopedBstr uri(folder + L"\\Startup");
    ComPtr<IRegistrationInfo> registration;
    Check(definition->get_RegistrationInfo(&registration), L"ITaskDefinition::get_RegistrationInfo");
    Check(registration->put_Author(author.get()), L"IRegistrationInfo::put_Author");
    Check(registration->put_Source(author.get()), L"IRegistrationInfo::put_Source");
    Check(registration->put_Description(text.get()), L"IRegistrationInfo::put_Description");
    Check(registration->put_URI(uri.get()), L"IRegistrationInfo::put_URI");
    ComPtr<IPrincipal> principal;
    const ScopedBstr principalId(L"SnowDesktopCurrentUser");
    Check(definition->get_Principal(&principal), L"ITaskDefinition::get_Principal");
    Check(principal->put_Id(principalId.get()), L"IPrincipal::put_Id");
    Check(principal->put_UserId(sid.get()), L"IPrincipal::put_UserId");
    Check(principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN), L"IPrincipal::put_LogonType");
    Check(principal->put_RunLevel(TASK_RUNLEVEL_LUA), L"IPrincipal::put_RunLevel");
    ComPtr<ITaskSettings> settings;
    const ScopedBstr noLimit(L"PT0S");
    Check(definition->get_Settings(&settings), L"ITaskDefinition::get_Settings");
    Check(settings->put_Enabled(enabled ? VARIANT_TRUE : VARIANT_FALSE), L"ITaskSettings::put_Enabled");
    Check(settings->put_Priority(priority), L"ITaskSettings::put_Priority");
    Check(settings->put_StartWhenAvailable(VARIANT_TRUE), L"ITaskSettings::put_StartWhenAvailable");
    Check(settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE), L"ITaskSettings::put_DisallowStartIfOnBatteries");
    Check(settings->put_StopIfGoingOnBatteries(VARIANT_FALSE), L"ITaskSettings::put_StopIfGoingOnBatteries");
    Check(settings->put_MultipleInstances(TASK_INSTANCES_IGNORE_NEW), L"ITaskSettings::put_MultipleInstances");
    Check(settings->put_ExecutionTimeLimit(noLimit.get()), L"ITaskSettings::put_ExecutionTimeLimit");
    ComPtr<ITriggerCollection> triggers;
    ComPtr<ITrigger> trigger;
    ComPtr<ILogonTrigger> logonTrigger;
    const ScopedBstr triggerId(kTriggerId);
    Check(definition->get_Triggers(&triggers), L"ITaskDefinition::get_Triggers");
    Check(triggers->Create(TASK_TRIGGER_LOGON, &trigger), L"ITriggerCollection::Create(LOGON)");
    Check(trigger.As(&logonTrigger), L"QueryInterface(ILogonTrigger)");
    Check(logonTrigger->put_Id(triggerId.get()), L"ILogonTrigger::put_Id");
    Check(logonTrigger->put_UserId(sid.get()), L"ILogonTrigger::put_UserId");
    ComPtr<IActionCollection> actions;
    ComPtr<IAction> action;
    ComPtr<IExecAction> execute;
    const ScopedBstr path(target.executable);
    const ScopedBstr arguments(target.arguments);
    const ScopedBstr workingDirectory(target.workingDirectory);
    Check(definition->get_Actions(&actions), L"ITaskDefinition::get_Actions");
    Check(actions->Create(TASK_ACTION_EXEC, &action), L"IActionCollection::Create(EXEC)");
    Check(action.As(&execute), L"QueryInterface(IExecAction)");
    Check(execute->put_Path(path.get()), L"IExecAction::put_Path");
    Check(execute->put_Arguments(arguments.get()), L"IExecAction::put_Arguments");
    Check(execute->put_WorkingDirectory(workingDirectory.get()), L"IExecAction::put_WorkingDirectory");
}

bool SameTarget(const Target& left, const Target& right)
{
    return left.owner == right.owner && SameExecutablePath(left.executable, right.executable);
}

void AppendError(std::wstring& errors, const std::wstring& next)
{
    if (next.empty()) return;
    if (!errors.empty()) errors += L"\n";
    errors += next;
}

bool MissingValue(DWORD result)
{
    return result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND;
}

std::wstring RegistryOperation(const wchar_t* operation,
    const std::wstring& key, const std::wstring& name)
{
    return std::wstring(operation) + L"(HKCU\\" + key + L"\\" + name + L")";
}
} // namespace

namespace snowdesktop::auto_start
{
std::wstring DescribeError(std::wstring_view operation, std::int32_t code)
{
    return FormatError(operation, code);
}
State RunStore::Query() const noexcept
{
    State state;
    try
    {
        const auto value = deployment::QueryUnvirtualizedCurrentUserValue(
            runKey_.c_str(), valueName_.c_str());
        if (MissingValue(value.win32Result))
        {
            state.status = UnifiedAutoStartTaskState::Missing;
            return state;
        }
        Check(HRESULT_FROM_WIN32(value.win32Result),
            RegistryOperation(L"RegQueryValueExW", runKey_, valueName_));
        Check(value.type == REG_SZ && value.size >= sizeof(wchar_t) &&
            value.size <= value.data.size() && value.size % sizeof(wchar_t) == 0
            ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA), L"AutoStart.RunValue");
        std::wstring command(value.size / sizeof(wchar_t), L'\0');
        std::memcpy(command.data(), value.data.data(), value.size);
        Check(command.back() == L'\0' ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA),
            L"AutoStart.RunTerminator");
        command.pop_back();
        state.target.executable = ExecutablePathFromCommand(command);
        const auto end = !command.empty() && command.front() == L'"'
            ? command.find(L'"', 1) : command.find_first_of(L" \t");
        if (end != std::wstring::npos) state.target.arguments = command.substr(end + 1);
        while (!state.target.arguments.empty() && iswspace(state.target.arguments.front()))
            state.target.arguments.erase(0, 1);
        state.target.owner = OwnerFromArguments(state.target.arguments);
        Check(!state.target.executable.empty() && state.target.owner != UnifiedAutoStartOwner::Unknown
            ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA), L"AutoStart.RunTarget");
        state.target.workingDirectory =
            std::filesystem::path(state.target.executable).parent_path().wstring();
        const auto approval = deployment::QueryUnvirtualizedCurrentUserValue(
            approvalKey_.c_str(), valueName_.c_str());
        auto approved = PortableAutoStartApprovalState::Missing;
        if (!MissingValue(approval.win32Result))
        {
            Check(HRESULT_FROM_WIN32(approval.win32Result),
                RegistryOperation(L"RegQueryValueExW", approvalKey_, valueName_));
            Check(approval.type == REG_BINARY && approval.size == kPortableAutoStartApprovalPayloadSize
                ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA), L"AutoStart.RunApproval");
            approved = DecodePortableAutoStartApprovalState(approval.data[0]);
            Check(approved != PortableAutoStartApprovalState::Error
                ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA), L"AutoStart.RunApprovalState");
        }
        state.status = IsPortableAutoStartApprovalActive(approved)
            ? UnifiedAutoStartTaskState::Enabled : UnifiedAutoStartTaskState::Disabled;
        state.enabledKnown = true;
        state.enabled = state.status == UnifiedAutoStartTaskState::Enabled;
    }
    catch (...) { state.error = ExceptionMessage(); }
    return state;
}

bool RunStore::Configure(const Target& target, bool enabled, std::wstring* error) const noexcept
{
    if (error) error->clear();
    try
    {
        if (!target.error.empty()) throw TaskFailure{target.error};
        Check(!target.executable.empty() && !target.arguments.empty() &&
            target.owner != UnifiedAutoStartOwner::Unknown ? S_OK : E_INVALIDARG,
            L"AutoStart.RunTarget");
        const std::wstring command = L"\"" + target.executable + L"\" " + target.arguments;
        // Run has a documented 260-character limit; never silently truncate it.
        Check(command.size() <= 260 ? S_OK : HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE),
            L"AutoStart.RunCommandLength=" + std::to_wstring(command.size()));
        FILETIME now{};
        GetSystemTimeAsFileTime(&now);
        const auto approval = BuildPortableAutoStartApprovalPayload(enabled,
            (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime);
        std::wstring errors;
        const auto write = [&](const std::wstring& key, DWORD type, const void* data, DWORD size) {
            const auto result = deployment::SetUnvirtualizedCurrentUserValue(
                key.c_str(), valueName_.c_str(), type, data, size);
            if (result != ERROR_SUCCESS)
                AppendError(errors, FormatError(RegistryOperation(L"RegSetValueExW", key, valueName_),
                    HRESULT_FROM_WIN32(result)));
        };
        // Disable approval before replacing a retained command; enable approval
        // after writing the new command so Windows cannot launch an old target.
        if (!enabled) write(approvalKey_, REG_BINARY, approval.data(), static_cast<DWORD>(approval.size()));
        if (enabled || errors.empty())
            write(runKey_, REG_SZ, command.c_str(), static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
        else
        {
            const auto removed = deployment::DeleteUnvirtualizedCurrentUserValue(runKey_.c_str(), valueName_.c_str());
            if (removed != ERROR_SUCCESS && !MissingValue(removed))
                AppendError(errors, FormatError(RegistryOperation(L"RegDeleteValueW", runKey_, valueName_),
                    HRESULT_FROM_WIN32(removed)));
        }
        if (enabled && errors.empty())
            write(approvalKey_, REG_BINARY, approval.data(), static_cast<DWORD>(approval.size()));
        const State actual = Query();
        AppendError(errors, actual.error);
        if (actual.status != (enabled ? UnifiedAutoStartTaskState::Enabled : UnifiedAutoStartTaskState::Disabled) ||
            !SameTarget(actual.target, target) || actual.target.arguments != target.arguments)
            AppendError(errors, FormatError(L"AutoStart.VerifyRunState", HRESULT_FROM_WIN32(ERROR_INVALID_DATA)));
        if (!errors.empty()) throw TaskFailure{errors};
        return true;
    }
    catch (...) { return ReportFailure(ExceptionMessage(), error); }
}

bool RunStore::Delete(std::wstring* error) const noexcept
{
    if (error) error->clear();
    try
    {
        // Keep a disabled approval marker if deleting Run fails: removing it
        // would otherwise re-enable a registration disabled in Task Manager.
        const auto result = deployment::DeleteUnvirtualizedCurrentUserValue(runKey_.c_str(), valueName_.c_str());
        Check(result == ERROR_SUCCESS || MissingValue(result) ? S_OK : HRESULT_FROM_WIN32(result),
            RegistryOperation(L"RegDeleteValueW", runKey_, valueName_));
        const auto approval = deployment::DeleteUnvirtualizedCurrentUserValue(approvalKey_.c_str(), valueName_.c_str());
        Check(approval == ERROR_SUCCESS || MissingValue(approval) ? S_OK : HRESULT_FROM_WIN32(approval),
            RegistryOperation(L"RegDeleteValueW", approvalKey_, valueName_));
        const auto actual = Query();
        if (!actual.error.empty()) throw TaskFailure{actual.error};
        Check(actual.status == UnifiedAutoStartTaskState::Missing ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA),
            L"AutoStart.VerifyRunDeletion");
        return true;
    }
    catch (...) { return ReportFailure(ExceptionMessage(), error); }
}

State LoginStore::Query() const noexcept
{
    auto run = run_.Query();
    const auto task = task_.Query();
    if (run.status == UnifiedAutoStartTaskState::Missing) return task;
    if (run.status == UnifiedAutoStartTaskState::Enabled) return run;
    // An enabled or unreadable task cannot be reported as fully disabled merely
    // because the fallback is disabled. An established fallback also supersedes
    // stale migration intent in an already-disabled task.
    if (task.status != UnifiedAutoStartTaskState::Missing &&
        !(task.enabledKnown && !task.enabled)) return task;
    return run;
}

bool LoginStore::Configure(const Target& target, bool enabled, std::wstring* error) const noexcept
{
    if (error) error->clear();
    if (!target.error.empty()) return ReportFailure(target.error, error);
    if (target.executable.empty() || target.arguments.empty() ||
        target.owner == UnifiedAutoStartOwner::Unknown)
        return ReportFailure(FormatError(L"AutoStart.Target", E_INVALIDARG), error);
    std::wstring taskError;
    std::int32_t failureCode = S_OK;
    if (task_.Configure(target, enabled, kTaskDescription, &taskError, &failureCode))
        return run_.Delete(error);

    if (elevate_ && (failureCode == E_ACCESSDENIED ||
        failureCode == HRESULT_FROM_WIN32(ERROR_PRIVILEGE_NOT_HELD) ||
        failureCode == HRESULT_FROM_WIN32(ERROR_ELEVATION_REQUIRED)))
    {
        std::wstring elevationError;
        if (elevate_(target, enabled, &elevationError)) return run_.Delete(error);
        if (elevationError.empty()) elevationError = FormatError(L"AutoStart.ElevatedRetry", E_FAIL);
        AppendError(taskError, elevationError);
    }

    std::wstring disableError, runError;
    const auto previousTask = task_.Query();
    if (enabled && previousTask.enabledKnown && previousTask.enabled)
    {
        // Stage the replacement without enabling a second login entry.
        if (run_.Configure(target, false, &runError) && task_.SetEnabled(false, &disableError))
        {
            if (run_.Configure(target, true, &runError)) return true;
            // Restore the old task if Windows did not enable the replacement.
            if (run_.Query().status == UnifiedAutoStartTaskState::Disabled)
                (void)task_.SetEnabled(true, &disableError);
        }
        AppendError(taskError, disableError);
        AppendError(taskError, runError);
        return ReportFailure(std::move(taskError), error);
    }

    // Disable requests still attempt both mechanisms even if the first fails.
    const bool configured = run_.Configure(target, enabled, &runError);
    const bool disabled = (!enabled || configured) && task_.SetEnabled(false, &disableError);
    const auto task = task_.Query();
    const bool inactive = disabled || task.status == UnifiedAutoStartTaskState::Missing ||
        (task.enabledKnown && !task.enabled);
    if (configured && (inactive || (enabled && !task.enabledKnown &&
        task.status == UnifiedAutoStartTaskState::Unavailable)))
        return true;
    AppendError(taskError, disableError);
    AppendError(taskError, runError);
    AppendError(taskError, task.error);
    return ReportFailure(std::move(taskError), error);
}

Target CurrentDeploymentTarget() noexcept
{
    const auto& context = deployment::GetRuntimeDeploymentContext();
    if (context.kind == deployment::RuntimeDeploymentKind::Packaged)
        return PackagedDeploymentTarget();

    if (context.kind == deployment::RuntimeDeploymentKind::SteamManaged)
    {
        Target target;
        target.owner = UnifiedAutoStartOwner::Steam;
        target.executable = context.launcher.wstring();
        target.arguments = kAutoStartSteamArgument;
        target.workingDirectory = context.installRoot.wstring();
        return target;
    }

    // Local Steam development profiles are intentionally unable to replace
    // the production login task.
    if (!deployment::CanOwnProductionAutoStart(context.kind))
    {
        Target target;
        target.error = FormatError(L"AutoStart.CurrentDeploymentTarget", E_NOTIMPL);
        return target;
    }

    Target target;
    target.owner = UnifiedAutoStartOwner::Portable;
    try { target.executable = process_image::ForRole(CurrentExecutablePath(), process_image::Desktop).wstring(); }
    catch (...) { target.error = ExceptionMessage(); }
    target.arguments = kPortableArgument;
    if (!target.executable.empty())
        target.workingDirectory =
            std::filesystem::path(target.executable).parent_path().wstring();
    return target;
}

Target PackagedDeploymentTarget() noexcept
{
    Target target;
    target.owner = UnifiedAutoStartOwner::Packaged;
    target.arguments = kPackagedArgument;
    PWSTR localAppData = nullptr;
    const HRESULT result = SHGetKnownFolderPath(
        FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &localAppData);
    if (FAILED(result))
    {
        target.error = FormatError(L"SHGetKnownFolderPath(LocalAppData)", result);
        return target;
    }
    target.executable = (std::filesystem::path(localAppData) /
        L"Microsoft" / L"WindowsApps" / kPackagedExecutionAlias).wstring();
    CoTaskMemFree(localAppData);
    return target;
}

Target PortableTargetFromLegacyCommand(std::wstring_view command) noexcept
{
    Target target;
    target.owner = UnifiedAutoStartOwner::Portable;
    target.executable = ExecutablePathFromCommand(command);
    target.arguments = kPortableArgument;
    if (!target.executable.empty())
        target.workingDirectory =
            std::filesystem::path(target.executable).parent_path().wstring();
    return target;
}

State TaskStore::Query() const noexcept
{
    State state;
    try
    {
        const auto service = ConnectTaskService();
        const auto task = OpenRegisteredTask(service.Get(), folder_);
        if (!task) state.status = UnifiedAutoStartTaskState::Missing;
        else state = QueryRegisteredTask(task.Get(), folder_);
    }
    catch (...) { state.error = ExceptionMessage(); }
    if (!state.error.empty()) ReportFailure(state.error, nullptr);
    return state;
}

bool TaskStore::Configure(const Target& target, bool enabled,
    std::wstring_view description, std::wstring* error, std::int32_t* failureCode) const noexcept
{
    if (error) error->clear();
    if (failureCode) *failureCode = S_OK;
    try
    {
        if (!target.error.empty()) throw TaskFailure{target.error};
        Check(!target.executable.empty() && !target.arguments.empty()
            ? S_OK : E_INVALIDARG, L"AutoStart.Target");
        // An explicit write repairs stale definitions. Reading/classifying the
        // old task must not veto an operation Windows would allow.
        const auto service = ConnectTaskService();
        const auto folder = EnsureTaskFolder(service.Get(), folder_);
        const std::wstring sid = userSid_.empty() ? CurrentUserSid() : userSid_;
        int priority = kAutoStartPriorityChoices.front();
        try
        {
            if (const auto existing = OpenRegisteredTask(service.Get(), folder_))
            {
                const State before = QueryRegisteredTask(existing.Get(), folder_);
                if (before.priority != kUnavailableAutoStartPriority)
                {
                    priority = before.priority;
                }
            }
        }
        catch (...) { /* A stale registration must not veto an explicit enable or disable. */ }
        ComPtr<ITaskDefinition> definition;
        Check(service->NewTask(0, &definition), L"ITaskService::NewTask");
        ConfigureDefinition(definition.Get(), target, enabled, priority, description, folder_, sid);
        const ScopedBstr name(kTaskName);
        VARIANT empty{};
        const ScopedBstr taskSecurity(StartupTaskSecurity(sid));
        VARIANT security{};
        security.vt = VT_BSTR;
        security.bstrVal = taskSecurity.get();
        ComPtr<IRegisteredTask> registered;
        const HRESULT result = folder->RegisterTaskDefinition(name.get(), definition.Get(),
            TASK_CREATE_OR_UPDATE | TASK_DONT_ADD_PRINCIPAL_ACE, empty, empty,
            TASK_LOGON_INTERACTIVE_TOKEN, security, &registered);
        const std::wstring path = folder_ + L"\\Startup";
        if (result == E_ACCESSDENIED && !userSid_.empty())
            RecreateTask(folder.Get(), name.get(), path, sid, security, definition.Get(), registered);
        else
            Check(result, L"ITaskFolder::RegisterTaskDefinition(" + path + L")");
        const State after = QueryRegisteredTask(registered.Get(), folder_);
        if (!after.error.empty()) throw TaskFailure{after.error};
        const auto expected = enabled ? UnifiedAutoStartTaskState::Enabled : UnifiedAutoStartTaskState::Disabled;
        const bool pending = description == kMigrationEnableDescription || description == kMigrationDisableDescription;
        Check(after.status == expected && after.priority == priority && SameTarget(after.target, target) &&
            after.target.arguments == target.arguments &&
            after.migrationPending == pending && (!pending ||
                after.enableAfterMigration == (description == kMigrationEnableDescription))
            ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA), L"AutoStart.VerifyRegisteredTask");
        return true;
    }
    catch (const TaskFailure& failure)
    {
        if (failureCode) *failureCode = failure.result;
        return ReportFailure(failure.message, error);
    }
    catch (...)
    {
        if (failureCode) *failureCode = E_UNEXPECTED;
        return ReportFailure(ExceptionMessage(), error);
    }
}

bool TaskStore::SetEnabled(bool enabled, std::wstring* error) const noexcept
{
    if (error) error->clear();
    try
    {
        const auto service = ConnectTaskService();
        const auto task = OpenRegisteredTask(service.Get(), folder_);
        if (!task && !enabled) return true;
        Check(task ? S_OK : HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND), L"ITaskFolder::GetTask(Startup)");
        Check(task->put_Enabled(enabled ? VARIANT_TRUE : VARIANT_FALSE), L"IRegisteredTask::put_Enabled");
        VARIANT_BOOL actual = VARIANT_FALSE;
        Check(task->get_Enabled(&actual), L"IRegisteredTask::get_Enabled");
        Check((actual != VARIANT_FALSE) == enabled ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA), L"AutoStart.VerifyEnabled");
        return true;
    }
    catch (...) { return ReportFailure(ExceptionMessage(), error); }
}

bool TaskStore::SetPriority(int priority, std::wstring* error, std::int32_t* failureCode) const noexcept
{
    if (error) error->clear();
    if (failureCode) *failureCode = S_OK;
    try
    {
        Check(IsAutoStartPriorityChoice(priority) ? S_OK : E_INVALIDARG, L"AutoStart.Priority");
        const auto service = ConnectTaskService();
        const auto task = OpenRegisteredTask(service.Get(), folder_);
        Check(task ? S_OK : HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND), L"ITaskFolder::GetTask(Startup)");
        const auto before = QueryRegisteredTask(task.Get(), folder_);
        Check(before.status == UnifiedAutoStartTaskState::Enabled && !before.migrationPending &&
            before.priority != kUnavailableAutoStartPriority ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED),
            L"AutoStart.PriorityRequiresEnabledTask");
        const std::wstring path = folder_ + L"\\Startup";
        const auto existing = ReadSnowDesktopLogonTask(task.Get(), path);
        if (before.priority == priority) return true;

        ComPtr<ITaskSettings> settings;
        Check(existing.definition->get_Settings(&settings), L"ITaskDefinition::get_Settings");
        Check(settings->put_Priority(priority), L"ITaskSettings::put_Priority");
        // Use the validated definition's principal even under alternate UAC
        // credentials. A priority update does not need to rewrite the DACL.
        VARIANT empty{};
        const ScopedBstr folderPath(folder_);
        const ScopedBstr name(kTaskName);
        ComPtr<ITaskFolder> folder;
        Check(service->GetFolder(folderPath.get(), &folder), L"ITaskService::GetFolder");
        ComPtr<IRegisteredTask> registered;
        const HRESULT result = folder->RegisterTaskDefinition(name.get(), existing.definition.Get(),
            TASK_UPDATE | TASK_DONT_ADD_PRINCIPAL_ACE | TASK_IGNORE_REGISTRATION_TRIGGERS,
            empty, empty, TASK_LOGON_INTERACTIVE_TOKEN, empty, &registered);
        if (result == E_INVALIDARG && userSid_.empty() && (priority == 1 || priority == 0))
        {
            // Retry only a rejected high/realtime registration in the helper.
            // Keep the original HRESULT in diagnostics and never recreate on E_INVALIDARG.
            if (failureCode) *failureCode = HRESULT_FROM_WIN32(ERROR_ELEVATION_REQUIRED);
            return ReportFailure(FormatError(L"AutoStart.UpdatePriority", result), error);
        }
        if (result == E_ACCESSDENIED && !userSid_.empty())
        {
            const ScopedBstr protectedAcl(StartupTaskSecurity(userSid_));
            VARIANT security{};
            security.vt = VT_BSTR;
            security.bstrVal = protectedAcl.get();
            RecreateTask(folder.Get(), name.get(), path, userSid_, security, existing.definition.Get(), registered);
        }
        else
            Check(result, L"AutoStart.UpdatePriority");
        const State after = QueryRegisteredTask(registered.Get(), folder_);
        Check(after.status == before.status && after.priority == priority &&
            SameTarget(after.target, before.target) && after.target.arguments == before.target.arguments
            ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA), L"AutoStart.VerifyTaskPriority");
        return true;
    }
    catch (const TaskFailure& failure)
    {
        if (failureCode) *failureCode = failure.result;
        return ReportFailure(failure.message, error);
    }
    catch (...)
    {
        if (failureCode) *failureCode = E_UNEXPECTED;
        return ReportFailure(ExceptionMessage(), error);
    }
}

bool TaskStore::Delete(std::wstring* error) const noexcept
{
    if (error) error->clear();
    try
    {
        const auto service = ConnectTaskService();
        const auto task = OpenRegisteredTask(service.Get(), folder_);
        if (!task) return true;
        ComPtr<ITaskFolder> folder;
        const ScopedBstr path(folder_);
        const ScopedBstr name(kTaskName);
        Check(service->GetFolder(path.get(), &folder), L"ITaskService::GetFolder");
        Check(folder->DeleteTask(name.get(), 0), L"ITaskFolder::DeleteTask");
        Check(!OpenRegisteredTask(service.Get(), folder_) ? S_OK : HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS), L"AutoStart.VerifyDeleted");
        return true;
    }
    catch (...) { return ReportFailure(ExceptionMessage(), error); }
}

State Query() noexcept { return LoginStore{}.Query(); }
bool Apply(const Target& target, bool enabled, std::wstring* error) noexcept
{
    return LoginStore(TaskStore{}, RunStore{}, ConfigureElevated).Configure(target, enabled, error);
}
bool Configure(const Target& target, bool enabled, std::wstring* error) noexcept
{
    return TaskStore{}.Configure(target, enabled, kTaskDescription, error);
}
bool ConfigureMigration(const Target& target, bool enabled, std::wstring* error) noexcept
{
    return TaskStore{}.Configure(target, false,
        enabled ? kMigrationEnableDescription : kMigrationDisableDescription, error);
}
bool SetEnabled(bool enabled, std::wstring* error) noexcept
{
    return TaskStore{}.SetEnabled(enabled, error);
}
bool SetPriority(int priority, std::wstring* error) noexcept
{
    if (RunStore{}.Query().status == UnifiedAutoStartTaskState::Enabled)
        return ReportFailure(FormatError(L"AutoStart.PriorityRequiresEnabledTask", HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)), error);
    std::int32_t failureCode = S_OK;
    if (TaskStore{}.SetPriority(priority, error, &failureCode)) return true;
    if (IsAutoStartPriorityChoice(priority) && (failureCode == E_ACCESSDENIED ||
        failureCode == HRESULT_FROM_WIN32(ERROR_PRIVILEGE_NOT_HELD) ||
        failureCode == HRESULT_FROM_WIN32(ERROR_ELEVATION_REQUIRED)))
        return SetPriorityElevated(priority, error);
    return false;
}
bool Delete(std::wstring* error) noexcept { return TaskStore{}.Delete(error); }
bool IsCurrentDeploymentTarget(const Target& target) noexcept
{
    try { return SameTarget(target, CurrentDeploymentTarget()); }
    catch (...) { return false; }
}
} // namespace snowdesktop::auto_start
