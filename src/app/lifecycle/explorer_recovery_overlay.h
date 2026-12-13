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

private:
    std::shared_ptr<ExplorerRecoveryPresentation> presentation_;
};

}
