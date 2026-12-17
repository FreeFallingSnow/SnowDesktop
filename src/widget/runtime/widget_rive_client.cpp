#include "widget_rive_client.h"
#include "widget/packages/widget_rive_format.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace snowdesktop::widget_runtime::rive
{
namespace
{
std::atomic<unsigned> workers{0};
constexpr DWORD StartupTimeoutMs = 1500;
constexpr DWORD RequestTimeoutMs = 48;
constexpr ULONGLONG RetryIntervalMs = 2000;

std::filesystem::path WorkerPath()
{
    wchar_t module[32768];
    const DWORD length = GetModuleFileNameW(nullptr, module, 32768);
    if (!length || length >= 32768) return {};
    const auto directory = std::filesystem::path(module).parent_path();
    return directory / L"SnowDesktop.Runtime" / L"SnowDesktopRive.exe";
}

bool Launch(const std::filesystem::path& path, HANDLE job, HANDLE mapping,
    HANDLE request, HANDLE done, HANDLE& process)
{
    if (path.empty()) return false;
    HANDLE handles[]{mapping, request, done};
    std::wstring command = L"\"" + path.wstring() + L"\"";
    for (HANDLE handle : handles)
        command += L" " + std::to_wstring(reinterpret_cast<std::uintptr_t>(handle));
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<std::byte> storage(size);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size)) return false;
    PROCESS_INFORMATION info{};
    const bool launched = UpdateProcThreadAttribute(startup.lpAttributeList, 0,
        PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr) &&
        CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, TRUE,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_SUSPENDED,
            nullptr, path.parent_path().c_str(), &startup.StartupInfo, &info);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    if (!launched) return false;
    process = info.hProcess;
    const bool started = AssignProcessToJobObject(job, process) &&
        ResumeThread(info.hThread) != static_cast<DWORD>(-1);
    CloseHandle(info.hThread);
    if (!started) TerminateProcess(process, 1);
    return started;
}
}

Client::~Client()
{
    disconnect();
    if (reserved_) --workers;
}

void Client::disconnect()
{
    // Dropping the kill-on-close job wakes an outstanding startup wait.
    // Keep the process, completion event and mapping alive until it returns.
    if (job_) CloseHandle(job_);
    job_ = nullptr;
    if (opening_.valid())
    {
        opening_.wait();
        opening_ = {};
    }
    if (channel_) UnmapViewOfFile(channel_);
    channel_ = nullptr;
    for (HANDLE* handle : {&process_, &mapping_, &request_, &done_})
    {
        if (*handle) CloseHandle(*handle);
        *handle = nullptr;
    }
}

Error Client::open(const Options& options, std::string_view bytes)
{
    if (reserved_ || !options.width || options.width > MaxSide ||
        !options.height || options.height > MaxSide || bytes.size() > MaxBytes ||
        !widget::rive_format::Validate(bytes)) return Error::Invalid;
    reserved_ = true;
    if (++workers > 16) return Error::Limit;
    // Never reopen a changed package path or trust initialization data from
    // a failed worker. The same bounded player slot lives until Lua disposal.
    options_ = options;
    asset_.assign(bytes);
    frame_.pixels.resize(width() * height() * 4u);
    const auto started = launch();
    if (started != Error::None) return started;
    const auto result = wait(StartupTimeoutMs);
    if (result == Error::None) publish();
    return result;
}

Error Client::launch()
{
    job_ = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
        JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.ProcessMemoryLimit = 192u * 1024u * 1024u;
    if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits,
        sizeof(limits))) return Error::Worker;

    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0,
        static_cast<DWORD>(sizeof(Channel)), nullptr);
    request_ = CreateEventW(&sa, FALSE, FALSE, nullptr);
    done_ = CreateEventW(&sa, FALSE, FALSE, nullptr);
    if (!mapping_ || !request_ || !done_) return Error::Worker;
    channel_ = static_cast<Channel*>(MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Channel)));
    if (!channel_) return Error::Worker;
    channel_->protocol = Protocol;
    channel_->options = options_;
    channel_->length = static_cast<unsigned>(asset_.size());
    std::memcpy(channel_->buffer, asset_.data(), asset_.size());
    if (!Launch(WorkerPath(), job_, mapping_, request_, done_, process_)) return Error::Worker;
    return Error::None;
}

void Client::reconnect()
{
    const auto now = GetTickCount64();
    if (now < nextRetry_) return;
    nextRetry_ = now + RetryIntervalMs;
    // Import may take longer than a normal frame. Start it immediately after
    // transport loss, without blocking a Lua event on the full open timeout.
    try
    {
        const auto started = launch();
        if (started == Error::None)
        {
            opening_ = std::async(std::launch::async, [this] {
                const auto result = wait(StartupTimeoutMs);
                if (result == Error::Timeout) TerminateProcess(process_, 1);
                return result;
            });
            return;
        }
        failure_ = started;
    }
    catch (...) { failure_ = Error::Worker; }
    disconnect();
}

void Client::publish()
{
    frame_.machine = channel_->machine;
    frame_.active = channel_->active;
    frame_.artboardWidth = channel_->artboardWidth;
    frame_.artboardHeight = channel_->artboardHeight;
    std::memcpy(frame_.pixels.data(), channel_->buffer, frame_.pixels.size());
}

Error Client::wait(DWORD milliseconds)
{
    HANDLE handles[]{done_, process_};
    const DWORD result = WaitForMultipleObjects(2, handles, FALSE, milliseconds);
    if (result == WAIT_OBJECT_0) return channel_->error;
    return result == WAIT_TIMEOUT ? Error::Timeout : Error::Worker;
}

Error Client::submit(const Request& request)
{
    if (paused && request.op == Op::Advance) return Error::None;
    if (!channel_)
    {
        if (!reserved_) return Error::Closed;
        reconnect();
        if (!channel_) return failure_;
    }
    if (opening_.valid())
    {
        if (opening_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
            return Error::Timeout;
        failure_ = opening_.get();
        if (failure_ != Error::None)
        {
            disconnect();
            return failure_;
        }
    }
    channel_->request = request;
    const auto error = SetEvent(request_) ? wait(RequestTimeoutMs) : Error::Worker;
    if (error == Error::Timeout || error == Error::Worker || error == Error::Renderer)
    {
        // Do not replay a trigger or advance whose reply was lost.
        failure_ = error;
        disconnect();
        reconnect();
    }
    else if (error == Error::None && (request.op == Op::Advance || request.op == Op::Seek))
        publish();
    return error;
}

const char* Message(Error error)
{
    switch (error)
    {
    case Error::None: return nullptr;
    case Error::Invalid: return "invalidRive";
    case Error::Unsupported: return "unsupportedAsset";
    case Error::Artboard: return "invalidArtboard";
    case Error::Playback: return "invalidPlayback";
    case Error::Input: return "invalidInput";
    case Error::Renderer: return "renderFailed";
    case Error::Timeout: return "timeout";
    case Error::Closed: return "closed";
    case Error::Worker: return "workerUnavailable";
    case Error::Limit: return "playerLimit";
    case Error::InvalidOperation: return "invalidOperation";
    }
    return "workerUnavailable";
}
}
