#pragma once

#include <windows.h>

namespace snowdesktop::dock
{
enum class AutoHideWrite { Failed, Unchanged, Changed };
enum class AutoHideAction { None, Enable, Disable, Notify };

// One attempt plus three retries per loss. Only a real change of target,
// an explicit selection or sustained health grants a new budget.
struct AutoHideRecovery
{
    unsigned attempts = 0;
    ULONGLONG retryAt = 0, healthySince = 0, missingSince = 0, quietUntil = 0;
    bool disablePending = false, observedOn = false, restored = false;

    constexpr void Reset(bool pendingOff = false)
    {
        const auto quiet = quietUntil;
        *this = {};
        quietUntil = quiet;
        disablePending = pendingOff;
    }

    constexpr void EnvironmentChanged(ULONGLONG now, bool replaced)
    {
        if (replaced) Reset(disablePending);
        observedOn = restored = false;
        if (quietUntil < now + 5000) quietUntil = now + 5000;
    }

    constexpr void Complete(ULONGLONG now, bool enable, AutoHideWrite result)
    {
        if (!enable && result != AutoHideWrite::Failed) disablePending = false;
        restored = enable && observedOn && result == AutoHideWrite::Changed && now >= quietUntil;
        constexpr ULONGLONG delays[] = {1000, 3000, 10000};
        if (attempts < 3) retryAt = now + delays[attempts];
        ++attempts;
    }

    constexpr AutoHideAction Observe(ULONGLONG now, bool required, bool enabled)
    {
        using Action = AutoHideAction;
        if (disablePending && !enabled) disablePending = false;
        if (!required && !disablePending)
        {
            Reset();
            return Action::None;
        }
        if (enabled && !disablePending)
        {
            observedOn = true;
            missingSince = 0;
            if (!healthySince) healthySince = now;
            if (now - healthySince >= 5000) attempts = 0;
            const bool notify = restored && now >= quietUntil;
            restored = false;
            if (notify) quietUntil = now + 30000;
            return notify ? Action::Notify : Action::None;
        }

        restored = false;
        healthySince = 0;
        if (attempts >= 4 || (attempts && now < retryAt)) return Action::None;
        if (disablePending) return Action::Disable;
        if (!missingSince) missingSince = now;
        if (observedOn && now - missingSince < 500) return Action::None;
        return Action::Enable;
    }
};
}
