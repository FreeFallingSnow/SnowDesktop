#pragma once

#include <windows.h>

namespace snowdesktop
{
// Restoration belongs to the presentation transition, not to a cached HWND.
// Explorer may replace the ListView while the custom desktop is active.
class ExplorerIconVisibility
{
public:
    enum class RestoreResult
    {
        NoRequest,
        Restored,
        MissingListView,
        WaitingForVisibility,
        ShowFailed,
        ShowSettingNotEnabled
    };

    void Hide(HWND listView) noexcept;
    void CancelUnmodifiedLabelEdit(HWND listView) const noexcept;

    void RequestRestore(bool force = false) noexcept
    {
        restorePending_ = restorePending_ || hiddenByUs_ || force;
    }

    bool RestorePending() const noexcept { return restorePending_; }

    // The caller discovers the current Explorer desktop on every attempt.
    // Keep the request pending until the layer is visible and its Shell setting is enabled.
    RestoreResult TryRestore(HWND listView) noexcept;

    // Exit and the standalone recovery command have no future host timer.
    // Rediscover on each retry and stop within the caller's finite budget.
    template <typename FindListView>
    bool RestoreWhenReady(FindListView&& findListView, DWORD timeoutMs = 1500) noexcept
    {
        RequestRestore();
        const ULONGLONG start = GetTickCount64();
        for (;;)
        {
            const auto result = TryRestore(findListView());
            if (result == RestoreResult::NoRequest || result == RestoreResult::Restored)
                return true;
            const ULONGLONG elapsed = GetTickCount64() - start;
            if (elapsed >= timeoutMs) return false;
            const auto remaining = static_cast<DWORD>(timeoutMs - elapsed);
            Sleep(remaining < 50 ? remaining : 50);
        }
    }

private:
    bool hiddenByUs_ = false;
    bool restorePending_ = false;
};
}
