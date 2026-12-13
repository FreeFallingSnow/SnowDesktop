#pragma once

#include "ui/preview/component_preview.h"

namespace snowdesktop
{
inline component_preview::ApplySettings NativeWidgetCreationDefaults(
    component_preview::ApplyKind kind)
{
    using component_preview::ApplyKind;
    component_preview::ApplySettings settings;
    settings.kind = kind;
    if (kind != ApplyKind::Collection)
    {
        settings.columns = 3;
        settings.rows = 3;
    }
    settings.showFileCategories = kind == ApplyKind::FileCategories || kind == ApplyKind::FileGroup;
    settings.showSearchBox = kind == ApplyKind::FileCategories;
    return settings;
}
} // namespace snowdesktop
