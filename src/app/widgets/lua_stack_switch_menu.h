#pragma once

#include "ui/menu/modern_menu.h"

#include <string>
#include <vector>

struct DesktopWidget;

namespace snowdesktop
{
class LuaStackSwitchMenu
{
public:
    void Append(HMENU menu, const std::vector<DesktopWidget>& widgets, size_t owner,
        const DesktopWidget* active);
    void Prepare(UINT command, std::vector<modern_menu::Item>& children) const;
    const std::wstring* MemberForCommand(UINT command) const;

    enum class MoveResult { Unhandled, Stale, Moved };
    MoveResult Move(UINT command, std::vector<modern_menu::Item>& items,
        std::vector<DesktopWidget>& widgets, size_t owner) const;

    static constexpr UINT kSubmenuCommand = 49999;

private:
    std::vector<std::wstring> memberIds_;
};
}
