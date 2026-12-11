#pragma once

#include <utility>
#include <windows.h>

namespace snowdesktop::modern_menu {

inline bool IsKeyboardContextKey(WPARAM key, bool shift) noexcept
{
    return key == VK_APPS || (key == VK_F10 && shift);
}

// A context key can pass through several synchronous menu builders.
// Give only the first software popup the request to show its key tips.
class KeyboardContextMenu
{
public:
    explicit KeyboardContextMenu(bool requested = true) : previous_(std::exchange(pending_, requested)) {}
    ~KeyboardContextMenu() { pending_ = previous_; }
    KeyboardContextMenu(const KeyboardContextMenu&) = delete;
    KeyboardContextMenu& operator=(const KeyboardContextMenu&) = delete;

    static bool Pending() noexcept { return pending_; }
    static bool Consume() noexcept { return std::exchange(pending_, false); }

private:
    static inline thread_local bool pending_ = false;
    const bool previous_;
};

} // namespace snowdesktop::modern_menu
