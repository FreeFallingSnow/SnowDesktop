#pragma once

#include <windows.h>

namespace snowdesktop::dock
{
struct AutoHideRecoveryNotice
{
    bool observedOn = false;
    ULONGLONG pendingUntil = 0, quietUntil = 0;

    constexpr void Reset(ULONGLONG quiet = 0)
    {
        observedOn = false;
        pendingUntil = 0;
        if (quiet > quietUntil) quietUntil = quiet;
    }

    constexpr void Queued(ULONGLONG now)
    {
        // Startup and repeated retries do not constitute new on-to-off changes.
        if (observedOn && now >= quietUntil) pendingUntil = now + 20000;
        observedOn = false;
    }

    constexpr bool ConfirmEnabled(ULONGLONG now)
    {
        observedOn = true;
        const bool notify = now < pendingUntil && now >= quietUntil;
        pendingUntil = 0;
        if (notify) quietUntil = now + 30000;
        return notify;
    }
};

// Reuse the host control tick for all hidden modes, including native auto-hide
// without a taskbar hook. Only the settings worker changes Windows preferences.
struct DisplayAutoHideRecovery
{
    ULONGLONG nextCheck = 0, missingSince = 0, healthySince = 0, retryAfter = 0;
    ULONGLONG lastSignal = 0, settleAfter = 0;
    unsigned retries = 0;
    bool attempted = false, finalCheck = false;

    constexpr void Schedule(ULONGLONG now)
    {
        // Keep the first deadline and one trailing check. A stream of
        // notifications must not grant a fresh write budget every four seconds.
        const bool burst = lastSignal && now - lastSignal < 1500;
        lastSignal = now;
        if (nextCheck || burst)
        {
            settleAfter = now + 1500;
            return;
        }
        nextCheck = now + 1500;
        settleAfter = 0;
        finalCheck = false;
        retries = 0;
        retryAfter = missingSince = healthySince = 0;
    }

    constexpr bool Take(ULONGLONG now, bool enabled)
    {
        if (!attempted)
        {
            attempted = true;
            Schedule(now);
            return true;
        }
        if (nextCheck)
        {
            if (now < nextCheck) return false;
            if (settleAfter <= now) settleAfter = 0;
            nextCheck = finalCheck ? 0 : now + 2500;
            finalCheck = true;
            return true;
        }
        if (settleAfter && now >= settleAfter)
        {
            settleAfter = 0;
            missingSince = healthySince = retryAfter = 0;
            retries = 0;
            return true;
        }

        // A late reset can occur without another broadcast. A single good
        // read between failed writes must not replenish the retry budget.
        if (enabled)
        {
            missingSince = 0;
            if (!healthySince) healthySince = now;
            if (now - healthySince >= 5000) { retries = 0; retryAfter = 0; }
            return false;
        }
        healthySince = 0;
        if (!missingSince) missingSince = now;
        if (now - missingSince < 500 || now < retryAfter || retries >= 3) return false;
        retryAfter = now + (retries == 0 ? 2500 : 10000);
        ++retries;
        return true;
    }
};
}
