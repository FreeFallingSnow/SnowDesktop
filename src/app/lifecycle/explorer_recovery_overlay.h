#pragma once

#include <windows.h>
#include <memory>
#include <string>

namespace snowdesktop
{

struct ExplorerRecoveryText
{
    std::wstring title;
    std::wstring waiting;
    std::wstring restarting;
    std::wstring starting;
    std::wstring startFailed;
    std::wstring restartFailed;
    std::wstring startAction;
    std::wstring exitAction;
    std::wstring missing;
    std::wstring partial;
    std::wstring reattach;
    std::wstring taskManager;
    std::wstring retry;
};

struct ExplorerRecoveryPresentation;

// Application-owned presentation with its own message pump. It can dispatch
// a launch without Explorer or the desktop host's UI queue.
class ExplorerRecoveryOverlay final
{
public:
    ExplorerRecoveryOverlay() = default;
    ~ExplorerRecoveryOverlay();
    ExplorerRecoveryOverlay(const ExplorerRecoveryOverlay&) = delete;
    ExplorerRecoveryOverlay& operator=(const ExplorerRecoveryOverlay&) = delete;

    bool Start(HINSTANCE instance, HWND exitTarget, ExplorerRecoveryText text,
        DWORD restartProcessId, bool clearDesktopLayout);
    void Finish() noexcept;
    bool ShellOperationPending() const noexcept;
    bool LayoutResetFailed() const noexcept;
    ULONGLONG Elapsed() const noexcept;
    bool TakeRetryRequest() noexcept;
    bool ShouldLogWait(const wchar_t* reason, DWORD explorer, DWORD taskbar) noexcept;

private:
    std::shared_ptr<ExplorerRecoveryPresentation> presentation_;
    // Only accessed on the desktop thread. Display changes can recreate
    // the independent panel without restarting the recovery deadline.
    bool retried_ = false;
    ULONGLONG lastLog_ = 0;
    const wchar_t* lastReason_ = nullptr;
    DWORD lastExplorer_ = 0;
    DWORD lastTaskbar_ = 0;
};

}
