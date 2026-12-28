#pragma once

#include "dock/dock_fullscreen_types.h"
#include "windows_compat.h"
#include <winrt/Microsoft.UI.Xaml.Controls.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace snowdesktop::winui
{
class ApplicationRulesEditor final
{
public:
    enum class Kind { DockFullscreen, Games, FullscreenExclusions, StatusBarMaximized, DockMaximized };
    using Localize = std::function<std::wstring(std::string_view)>;
    using Query = std::function<std::vector<DockFullscreenApplication>()>;
    // A missing policy removes the named executable. Path lists use Allow as
    // their presence value and have no policy selector.
    using Edit = std::function<void(const std::wstring&, std::optional<DockFullscreenPolicy>)>;
    using DefaultEdit = std::function<void(DockFullscreenPolicy)>;

    ApplicationRulesEditor(Kind kind, Localize localize, Query query, Edit edit,
        DefaultEdit editDefault = {});
    ~ApplicationRulesEditor();
    winrt::Microsoft::UI::Xaml::Controls::Expander AppendTo(const winrt::Microsoft::UI::Xaml::Controls::StackPanel& parent);
    void Apply(DockFullscreenPolicy policy, const std::vector<DockFullscreenException>& rules);
    void Apply(const std::vector<std::wstring>& paths);
    void SetAvailability(bool active, bool editable);
    void RefreshText();
    winrt::Microsoft::UI::Xaml::FrameworkElement FocusTarget(bool defaultPolicy);
    static void SetPath(std::vector<std::wstring>& apps, const std::wstring& path, bool adding);
    static void SetDockRule(std::vector<DockFullscreenException>& rules,
        const std::wstring& path, std::optional<DockFullscreenPolicy> policy);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
