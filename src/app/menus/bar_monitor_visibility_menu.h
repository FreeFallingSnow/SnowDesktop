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
        : firstCommand_(firstCommand), selected_(enabled ? BarMonitorVisibility(scope, mask) : 0)
    {
    }

    void Append(HMENU menu) const
    {
        for (UINT index = 0; index < std::size(kBarMonitorRoleLabels); ++index)
            AppendMenuW(menu, MF_STRING | (IsChecked(index) ? MF_CHECKED : 0),
                firstCommand_ + index, _LW(kBarMonitorRoleLabels[index]));
    }

    bool Handles(UINT command) const
    {
        return command >= firstCommand_ && command - firstCommand_ < std::size(kBarMonitorRoleLabels);
    }

    bool Toggle(UINT command, std::vector<modern_menu::Item>& items, SettingsController* controller);

private:
    bool IsChecked(UINT index) const
    {
        return (selected_ & BarMonitorRoleBit(static_cast<BarMonitorRole>(index))) != 0;
    }

    UINT firstCommand_;
    int selected_;
};

} // namespace snowdesktop
