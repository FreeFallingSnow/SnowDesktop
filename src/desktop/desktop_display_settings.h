#pragma once

#include "common/constants.h"
#include "ui/render/font_weight_rules.h"
#include "dock/dock_layout_settings.h"
#include "icons/icon_beautify.h"
#include "icons/icon_shadow_settings.h"

namespace snowdesktop
{
/** Desktop presentation values persisted as part of the layout document. */
struct DesktopDisplaySettings
{
    bool dockEnabled = kDefaultDockEnabled;
    float iconSpacingScale = 1.0f;
    float scrollingIconSpacingYScale = 1.0f;
    float listRowSpacingScale = 1.0f;
    float itemIconSizeScale = kDefaultItemIconSizeScale;
    float iconOpacity = 1.0f;
    float exposedWidgetIconOpacity = 1.0f;
    float titleOpacity = 1.0f;
    float titleShadowStrength = 1.0f;
    float exposedWidgetTitleOpacity = 1.0f;
    float exposedWidgetTitleShadowStrength = 1.0f;
    float itemFontSizeCu = kDefaultItemFontSizeCu;
    float listItemFontSizeCu = kDefaultItemFontSizeCu;
    float fanTitleFontSizeCu = kDefaultItemFontSizeCu;
    int itemFontWeight = font_weight_rules::kDefaultWeight;
    int desktopTitleLines = 2;
    int largeFolderTitleLines = 2;
    int scrollingTitleLines = 2;
    bool titleEllipsis = true;
    int shortcutArrowMode = 0;
    bool groupComponentBadges = true;
    bool beautifyFileThumbnails = false;
    IconBeautifySettings iconBeautify;
    IconShadowSettings iconShadows;
};
} // namespace snowdesktop
