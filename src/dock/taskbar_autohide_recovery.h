#pragma once

#include <windows.h>

namespace snowdesktop::dock
{
enum class AutoHideWrite { Failed, Unchanged, Changed };
enum class AutoHideAction { None, Enable, Disable, Notify, DisableFailed };

// One initial request plus three retries. An explicit off request has a
// single lifetime, even across Explorer replacements and display changes.
struct AutoHideRecovery
{
    unsigned attempts = 0;
    ULONGLONG retryAt = 0, healthySince = 0, missingSince = 0, quietUntil = 0;
    ULONGLONG disableUntil = 0;
    bool observedOn = false, restored = false;

    constexpr void Reset()
    {
        const auto quiet = quietUntil;
        *this = {};
        quietUntil = quiet;
    }

    constexpr void Select(ULONGLONG now, bool enable)
    {
        Reset();
        if (!enable) disableUntil = now + 20000;
    }

    constexpr void EnvironmentChanged(ULONGLONG now, bool newTarget)
    {
        // Raw notifications silence this loss. Only a settled monitor
        // change or a new Explorer can rearm enablement. Keep the backoff.
        if (newTarget && !disableUntil) attempts = 0;
        observedOn = restored = false;
        if (newTarget) healthySince = 0;
        if (quietUntil < now + 5000) quietUntil = now + 5000;
    }

    constexpr void Complete(ULONGLONG now, bool enable, AutoHideWrite result)
    {
        restored = enable && observedOn && result == AutoHideWrite::Changed;
        constexpr ULONGLONG delays[] = {1000, 3000, 10000};
        retryAt = now + (attempts < 3 ? delays[attempts] : 1000);
        ++attempts;
    }

    constexpr AutoHideAction Observe(ULONGLONG now, bool required, bool enabled, bool available = true)
    {
        using Action = AutoHideAction;
        if (disableUntil)
        {
            // A transient zero from a starting Shell is not confirmation.
            if (available && !enabled)
            {
                if (!healthySince) healthySince = now;
                if (now - healthySince >= 1000)
                {
                    Reset();
                    return Action::None;
                }
            }
            else healthySince = 0;
            if (now >= disableUntil || (available && enabled && attempts >= 4 && now >= retryAt))
            {
                Reset();
                return Action::DisableFailed;
            }
            return available && enabled && attempts < 4 && now >= retryAt ? Action::Disable : Action::None;
        }
        if (!required)
        {
            Reset();
            return Action::None;
        }
        if (!available)
        {
            observedOn = restored = false;
            healthySince = 0;
            return Action::None;
        }
        if (enabled)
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
        if (!missingSince)
        {
            missingSince = now;
            // Notification eligibility belongs to the loss, not the retry
            // that finally succeeds after the quiet period.
            observedOn = observedOn && now >= quietUntil;
        }
        if (attempts >= 4 || now < retryAt) return Action::None;
        if (observedOn && now - missingSince < 500) return Action::None;
        return Action::Enable;
    }
};
}
