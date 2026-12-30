#pragma once

#include <array>

namespace snowdesktop
{
// Presentation only. Existing profiles can have both flags set.
enum class BarDisplayMode { Always, Desktop, Summoned };
inline constexpr std::array<const char*, 3> kBarDisplayLabels{
    "settings.bars.taskbarVisible", "settings.bars.desktopVisible", "settings.dock.showOnlyWhenSummoned"};

template<class Layout>
constexpr BarDisplayMode GetBarDisplayMode(const Layout& layout)
{
    return layout.showOnlyWhenSummoned ? BarDisplayMode::Summoned :
        layout.reserveScreenSpace ? BarDisplayMode::Always : BarDisplayMode::Desktop;
}

template<class Layout>
constexpr void SetBarDisplayMode(Layout& layout, BarDisplayMode mode)
{
    layout.showOnlyWhenSummoned = mode == BarDisplayMode::Summoned;
    layout.reserveScreenSpace = mode == BarDisplayMode::Always;
}
}
