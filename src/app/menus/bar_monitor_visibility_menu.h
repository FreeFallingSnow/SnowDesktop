#pragma once

#include "common/l10n.h"
#include "dock/dock_layout_settings.h"
#include "ui/menu/modern_menu.h"

#include <iterator>
#include <string>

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
            AppendMenuW(menu, MF_STRING, firstCommand_ + index, Label(index, IsVisible(index)).c_str());
    }

    static std::wstring Label(UINT index, bool visible)
    {
        std::wstring label = _LW(kBarMonitorRoleLabels[index]);
        label += L"\t";
        label += _LW(visible ? "app.interact.shown" : "app.interact.hidden");
        return label;
    }

    bool Handles(UINT command) const
    {
        return command >= firstCommand_ && command - firstCommand_ < std::size(kBarMonitorRoleLabels);
    }

    bool Toggle(UINT command, std::vector<modern_menu::Item>& items, SettingsController* controller);

private:
    bool IsVisible(UINT index) const
    {
        return (selected_ & BarMonitorRoleBit(static_cast<BarMonitorRole>(index))) != 0;
    }

    UINT firstCommand_;
    int selected_;
};

} // namespace snowdesktop
