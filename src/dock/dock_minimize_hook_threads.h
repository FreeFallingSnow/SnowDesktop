#pragma once

#include <windows.h>
#include "../platform/runtime_module_policy.h"
#include <span>
#include <unordered_map>
#include <algorithm>
#include <string>
#include <vector>
#include "dock_cloak_dispatcher.h"

namespace snowdesktop::dock_minimize
{
class ThreadHooks final
{
public:
    ~ThreadHooks() { Stop(); }
    ThreadHooks(const ThreadHooks&) = delete;
    ThreadHooks& operator=(const ThreadHooks&) = delete;

    explicit ThreadHooks(HookApi api = {}) : api_(api) {}
    bool Start(const std::wstring& path)
    {
        if (!runtime_modules::Allowed(runtime_modules::Module::WindowMinimize)) return false;
        if (module_) return true;
        module_ = LoadLibraryExW(path.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!module_) return false;
#ifdef _WIN64
        constexpr char exportName[] = "SnowDesktopDockMinimizeHook";
        constexpr char cloakExport[] = "SnowDesktopDockSourceCloakHook";
        constexpr char showDesktopEventExport[] = "SnowDesktopShowDesktopMinimizeEvent";
#else
        constexpr char exportName[] = "_SnowDesktopDockMinimizeHook@12";
        constexpr char cloakExport[] = "_SnowDesktopDockSourceCloakHook@12";
        constexpr char showDesktopEventExport[] = "_SnowDesktopShowDesktopMinimizeEvent@28";
#endif
        procedure_ = reinterpret_cast<HOOKPROC>(GetProcAddress(module_, exportName));
        cloakProcedure_ = reinterpret_cast<HOOKPROC>(GetProcAddress(module_, cloakExport));
        showDesktopEventProcedure_ = reinterpret_cast<WINEVENTPROC>(GetProcAddress(module_, showDesktopEventExport));
        if (!procedure_ || !cloakProcedure_ || !dispatcher_.Start(module_, cloakProcedure_, api_))
        { Stop(); return false; }
        return true;
    }

    void Sync(std::span<const DWORD> threads, bool observeShowDesktop = false)
    {
        std::vector<DWORD> desired(threads.begin(), threads.end());
        std::sort(desired.begin(), desired.end());
        for (auto it = hooks_.begin(); it != hooks_.end();)
        {
            if (!std::binary_search(desired.begin(), desired.end(), it->first))
            {
                api_.remove(it->second);
                it = hooks_.erase(it);
            }
            else ++it;
        }
        for (auto it = retries_.begin(); it != retries_.end();)
            if (!std::binary_search(desired.begin(), desired.end(), it->first)) it = retries_.erase(it);
            else ++it;
        if (!procedure_) return;
        for (const DWORD thread : threads)
        {
            if (!runtime_modules::Allowed(runtime_modules::Module::WindowMinimize)) break;
            if (thread && !hooks_.contains(thread))
            {
                auto& retry = retries_[thread];
                if (!retry.Ready(GetTickCount64())) continue;
                SetLastError(0);
                const HHOOK minimize = api_.install(WH_CBT, procedure_, module_, thread);
                ++statistics_.attempts; statistics_.lastThread = thread;
                if (minimize)
                { hooks_.emplace(thread, minimize); retries_.erase(thread); ++statistics_.successes; statistics_.lastError = 0; }
                else
                {
                    const DWORD error = GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
                    ++statistics_.failures; statistics_.lastError = error;
                    retry.Failed(error, GetTickCount64());
                }
            }
        }
        SyncShowDesktopEvents(desired, observeShowDesktop);
    }

    bool HasThread(DWORD thread) const noexcept { return hooks_.contains(thread); }
    bool HasPendingRetries() const noexcept
    {
        return !retries_.empty() || std::ranges::any_of(showDesktopEvents_, [](const auto& entry) {
            return !entry.second.hook;
        });
    }
    std::size_t HookCount() const noexcept { return hooks_.size(); }
    HWND CloakWindow() const noexcept { return dispatcher_.Window(); }
    hook_registration::Statistics RegistrationStatistics() const noexcept { return statistics_; }
    hook_registration::Statistics CloakStatistics() const { return dispatcher_.Statistics(); }
    std::size_t CloakHookCount() const { return dispatcher_.HookCount(); }

    void Stop() noexcept
    {
        for (const auto& [thread, event] : showDesktopEvents_)
        {
            (void)thread;
            if (event.hook) UnhookWinEvent(event.hook);
        }
        showDesktopEvents_.clear();
        for (const auto& [thread, hook] : hooks_)
        {
            (void)thread;
            api_.remove(hook);
        }
        hooks_.clear();
        retries_.clear();
        dispatcher_.Stop();
        procedure_ = nullptr;
        cloakProcedure_ = nullptr;
        showDesktopEventProcedure_ = nullptr;
        if (module_) FreeLibrary(module_);
        module_ = nullptr;
    }

private:
    struct ShowDesktopEvent
    {
        HWINEVENTHOOK hook = nullptr;
        hook_registration::Retry retry;
    };

    void SyncShowDesktopEvents(std::span<const DWORD> threads, bool enabled)
    {
        for (auto it = showDesktopEvents_.begin(); it != showDesktopEvents_.end();)
        {
            if (!enabled || !std::binary_search(threads.begin(), threads.end(), it->first))
            {
                if (it->second.hook) UnhookWinEvent(it->second.hook);
                it = showDesktopEvents_.erase(it);
            }
            else ++it;
        }
        if (!enabled || !showDesktopEventProcedure_) return;

        const ULONGLONG now = GetTickCount64();
        for (const DWORD thread : threads)
        {
            if (!thread || !hooks_.contains(thread)) continue;
            auto& event = showDesktopEvents_[thread];
            if (event.hook || !event.retry.Ready(now)) continue;
            SetLastError(0);
            event.hook = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZESTART,
                module_, showDesktopEventProcedure_, 0, thread, WINEVENT_INCONTEXT | WINEVENT_SKIPOWNPROCESS);
            if (!event.hook)
                event.retry.Failed(GetLastError() ? GetLastError() : ERROR_GEN_FAILURE, now);
        }
    }

    HMODULE module_ = nullptr;
    HOOKPROC procedure_ = nullptr;
    HOOKPROC cloakProcedure_ = nullptr;
    WINEVENTPROC showDesktopEventProcedure_ = nullptr;
    HookApi api_;
    CloakDispatcher dispatcher_;
    hook_registration::Statistics statistics_;
    std::unordered_map<DWORD, HHOOK> hooks_;
    std::unordered_map<DWORD, hook_registration::Retry> retries_;
    std::unordered_map<DWORD, ShowDesktopEvent> showDesktopEvents_;
};

inline bool Is32BitProcess(DWORD process) noexcept
{
    const HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process);
    if (!handle) return false;
    BOOL wow64 = FALSE;
    const bool result = IsWow64Process(handle, &wow64) && wow64;
    CloseHandle(handle);
    return result;
}
}
