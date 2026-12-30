#pragma once

#include "common/l10n.h"
#include "settings/bar_display_mode.h"
#include <windows.h>
#include <string>

namespace snowdesktop
{
// The parent carries the icon and current value. The three plain choices
// share one checkmark gutter, including in the merged bar's item menu.
inline HMENU AppendBarDisplayModeMenu(HMENU parent, UINT base, BarDisplayMode mode)
{
    const auto choices = CreatePopupMenu();
    if (!choices) return nullptr;
    const auto selected = static_cast<UINT>(mode);
    for (UINT index = 0; index < kBarDisplayLabels.size(); ++index)
        AppendMenuW(choices, MF_STRING | (index == selected ? MF_CHECKED : 0),
            base + index, _LW(kBarDisplayLabels[index]));
    const auto title = std::wstring(_LW("settings.bars.displayMode")) + L"\t" + _LW(kBarDisplayLabels[selected]);
    if (AppendMenuW(parent, MF_POPUP, reinterpret_cast<UINT_PTR>(choices), title.c_str())) return choices;
    DestroyMenu(choices);
    return nullptr;
}
}
