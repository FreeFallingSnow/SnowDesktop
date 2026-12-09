#pragma once

#include "desktop_idle_hide_preferences.h"
#include <cstdint>
#include <optional>

namespace snowdesktop::desktop_idle_hide
{
enum class Action { None, Hide, Show };

struct Sample
{
    std::uint64_t now = 0;
    std::uint64_t inputIdleMs = 0;
    int pointerX = 0;
    int pointerY = 0;
    bool pointerValid = false;
    bool pointerOnDesktop = false;
    bool enabled = false;
    bool autoRestore = true;
    bool suspended = false;
    bool interactionBusy = false;
    bool desktopHidden = false;
    bool inputKnown = false;
    int delaySeconds = kDefaultDelaySeconds;
};

// Owns only automatic hiding. Manual visibility changes revoke that ownership.
class State
{
public:
    bool AutoHidden() const noexcept { return autoHidden_; }

    void Reset(std::uint64_t now) noexcept
    {
        autoHidden_ = false;
        idleFloor_ = now;
    }

    Action Update(const Sample& sample) noexcept
    {
        const auto elapsedSinceSample = sample.now - lastSampleAt_;
        lastSampleAt_ = sample.now;
        const bool moved = sample.pointerValid && pointerKnown_ &&
            (sample.pointerX != pointerX_ || sample.pointerY != pointerY_);
        pointerKnown_ = sample.pointerValid;
        if (pointerKnown_)
        {
            pointerX_ = sample.pointerX;
            pointerY_ = sample.pointerY;
        }
        if (!sample.desktopHidden)
            autoHidden_ = false;
        if (!sample.enabled)
        {
            const bool restore = autoHidden_;
            autoHidden_ = false;
            idleFloor_.reset();
            return restore ? Action::Show : Action::None;
        }
        if (sample.suspended || sample.interactionBusy)
        {
            idleFloor_.reset();
            if (sample.suspended && sample.autoRestore && autoHidden_)
            {
                autoHidden_ = false;
                return Action::Show;
            }
            return Action::None;
        }
        if (sample.desktopHidden)
        {
            if (sample.autoRestore && autoHidden_ && moved && sample.pointerOnDesktop)
            {
                Reset(sample.now);
                return Action::Show;
            }
            return Action::None;
        }
        if (!sample.pointerValid || !sample.inputKnown)
        {
            idleFloor_.reset();
            return Action::None;
        }
        // Use the Windows input time for physical movement. Cursor changes
        // without a recent input event still count at the time we observe them.
        if (!idleFloor_ || (moved && sample.inputIdleMs > elapsedSinceSample))
            idleFloor_ = sample.now;
        // A Windows input timestamp can regress. Keep the newest activity seen.
        if (sample.inputIdleMs < sample.now - *idleFloor_)
            idleFloor_ = sample.now - sample.inputIdleMs;
        const auto delay = static_cast<std::uint64_t>(NormalizeDelay(sample.delaySeconds)) * 1000;
        if (sample.now - *idleFloor_ >= delay)
        {
            autoHidden_ = true;
            return Action::Hide;
        }
        return Action::None;
    }

private:
    bool autoHidden_ = false;
    bool pointerKnown_ = false;
    int pointerX_ = 0;
    int pointerY_ = 0;
    std::uint64_t lastSampleAt_ = 0;
    std::optional<std::uint64_t> idleFloor_;
};
}
