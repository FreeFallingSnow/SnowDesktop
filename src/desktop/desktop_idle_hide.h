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
    int pointerX = 0;
    int pointerY = 0;
    bool pointerValid = false;
    bool pointerOnDesktop = false;
    bool enabled = false;
    bool autoRestore = true;
    bool suspended = false;
    bool interactionBusy = false;
    bool desktopHidden = false;
    int delaySeconds = kDefaultDelaySeconds;
};

// Owns only automatic hiding. Manual visibility changes revoke that ownership.
class State
{
public:
    bool AutoHidden() const noexcept { return autoHidden_; }

    bool IsLastPointerPosition(int x, int y) const noexcept
    {
        return pointerKnown_ && pointerX_ == x && pointerY_ == y;
    }

    void ObserveActivity(std::uint64_t at) noexcept
    {
        if (idleFloor_ && *idleFloor_ < at)
            idleFloor_ = at;
    }

    void Reset(std::uint64_t now) noexcept
    {
        autoHidden_ = false;
        idleFloor_ = now;
    }

    Action Update(const Sample& sample) noexcept
    {
        const auto previousSampleAt = lastSampleAt_;
        lastSampleAt_ = sample.now;
        const bool moved = sample.pointerValid && pointerKnown_ &&
            !IsLastPointerPosition(sample.pointerX, sample.pointerY);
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
        // Fall back to live desktop movement when the host did not receive
        // input (for example, over an Explorer-owned wallpaper surface).
        if (!idleFloor_ || (moved && sample.pointerOnDesktop && *idleFloor_ <= previousSampleAt))
            idleFloor_ = sample.now;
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
