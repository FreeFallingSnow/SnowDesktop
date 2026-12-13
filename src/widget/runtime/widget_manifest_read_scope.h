#pragma once

#include "widget/packages/widget_script_manifest.h"

#include <string>
#include <unordered_map>

class WidgetEngine;

namespace snowdesktop::widget_runtime
{
// Shares package-ID manifest reads across the synchronous startup layout
// restore. The cache ends before widget activation or later package changes.
class WidgetManifestReadScope final
{
public:
    WidgetManifestReadScope() : previous_(current_) { current_ = this; }
    ~WidgetManifestReadScope() { current_ = previous_; }
    WidgetManifestReadScope(const WidgetManifestReadScope&) = delete;
    WidgetManifestReadScope& operator=(const WidgetManifestReadScope&) = delete;

private:
    friend class ::WidgetEngine;

    inline static thread_local WidgetManifestReadScope* current_ = nullptr;
    WidgetManifestReadScope* previous_;
    std::unordered_map<std::wstring, LuaWidgetManifest> manifests_;
};
}
