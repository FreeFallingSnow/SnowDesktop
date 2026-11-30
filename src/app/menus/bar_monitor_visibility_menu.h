#pragma once

#include "common/l10n.h"
#include "dock/dock_layout_settings.h"
#include "ui/menu/modern_menu.h"

#include <iterator>

namespace snowdesktop
{

class SettingsController;
inline constexpr UINT kDockMonitorVisibilityFirst = 41830;
inline constexpr UINT kStatusBarMonitorVisibilityFirst = 42010;

class BarMonitorVisibilityMenu
{
public:
    BarMonitorVisibilityMenu(UINT firstCommand, bool enabled, DockMonitorScope scope, int mask)
        : firstCommand_(firstCommand), original_(enabled ? BarMonitorVisibility(scope, mask) : 0), selected_(original_)
    {
    }

    void Append(HMENU menu) const
    {
        for (UINT index = 0; index < std::size(kBarMonitorRoleLabels); ++index)
            AppendMenuW(menu, MF_STRING | (IsChecked(index) ? MF_CHECKED : 0),
                firstCommand_ + index, _LW(kBarMonitorRoleLabels[index]));
    }

    bool Toggle(UINT command, std::vector<modern_menu::Item>& items)
    {
        if (command < firstCommand_ || command - firstCommand_ >= std::size(kBarMonitorRoleLabels))
            return false;
        const auto index = command - firstCommand_;
        selected_ ^= BarMonitorRoleBit(static_cast<BarMonitorRole>(index));
        modern_menu::VisitItems(items, [&](auto& item) {
            if (item.command == command) item.checked = IsChecked(index);
        });
        return true;
    }

    // Changing the source screen can destroy the window that owns the menu.
    // Apply the edited roles after the menu loop has returned.
    bool Queue(SettingsController& controller, HWND dialogOwner) const;

private:
    bool IsChecked(UINT index) const
    {
        return (selected_ & BarMonitorRoleBit(static_cast<BarMonitorRole>(index))) != 0;
    }

    UINT firstCommand_;
    int original_, selected_;
};

} // namespace snowdesktop
