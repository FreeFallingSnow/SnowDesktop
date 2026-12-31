#include "pch.h"
#include "diagnostics/diagnostic_log_modules.h"
#include "settings/settings_snapshot.h"

#include "SettingsShell.xaml.h"
#include "widget/view/widget_host_placeholder.h"
#include "widget/permissions/widget_permission_state.h"
#include "ui/render/app_font.h"
#include "platform/usage_guide.h"
#include "settings/settings_page_catalog.h"
#include "settings_focus_feedback.h"
#include "settings_presenter_controls.h"
#include "shell_symbol_notice.h"
#if __has_include("SettingsShell.g.cpp")
#include "SettingsShell.g.cpp"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <utility>
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.System.h>

namespace winrt::SnowDesktop::implementation
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxa = winrt::Microsoft::UI::Xaml::Automation;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
namespace muxi = winrt::Microsoft::UI::Xaml::Input;
namespace muxm = winrt::Microsoft::UI::Xaml::Media;
namespace muxmi = winrt::Microsoft::UI::Xaml::Media::Imaging;
namespace wfc = winrt::Windows::Foundation::Collections;

namespace
{
using snowdesktop::CanonicalizeSettingsRoute;
using snowdesktop::SettingsPage;
using snowdesktop::SettingsRoute;
using Module = snowdesktop::runtime_modules::Module;
using SymbolFile = snowdesktop::taskbar_hook::SymbolFile;

std::optional<SymbolFile> SettingsPageSymbolFile(SettingsPage page)
{
    switch (page)
    {
    case SettingsPage::AnimationPerformance: return SymbolFile::Explorer;
    case SettingsPage::Dock:
    case SettingsPage::StatusBar: return SymbolFile::Taskbar;
    default: return std::nullopt;
    }
}

constexpr std::uint32_t ModuleBit(Module module) noexcept
{
    return 1u << static_cast<unsigned>(module);
}

constexpr std::uint32_t SettingsPageModules(SettingsPage page) noexcept
{
    switch (page)
    {
    case SettingsPage::Taskbar: return ModuleBit(Module::Taskbar) | ModuleBit(Module::WindowMinimize) | ModuleBit(Module::StartMenu);
    case SettingsPage::DesktopStyle: return ModuleBit(Module::Taskbar);
    case SettingsPage::Dock: return ModuleBit(Module::Taskbar) | ModuleBit(Module::Tray) | ModuleBit(Module::WindowMinimize) | ModuleBit(Module::StartMenu);
    case SettingsPage::StatusBar: return ModuleBit(Module::Tray);
    case SettingsPage::AnimationPerformance: return ModuleBit(Module::WindowMinimize);
    case SettingsPage::ContextMenu: return ModuleBit(Module::StartMenu);
    case SettingsPage::Widgets: return ModuleBit(Module::WallpaperPreview);
    default: return 0;
    }
}

[[nodiscard]] muxm::Brush CreateSystemWindowFallbackBrush()
{
    const COLORREF color = GetSysColor(COLOR_WINDOW);
    return muxm::SolidColorBrush{winrt::Windows::UI::Color{
        0xFF, GetRValue(color), GetGValue(color), GetBValue(color)}};
}

[[nodiscard]] bool IsHighContrastEnabled() noexcept
{
    HIGHCONTRASTW state{};
    state.cbSize = sizeof(state);
    return SystemParametersInfoW(
               SPI_GETHIGHCONTRAST, sizeof(state), &state, 0) != FALSE &&
        (state.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

// An image overlay belongs to the existing confirmation session. It never
// opens another dialog, reads files again, or confirms a publication.
struct PreviewLightbox : std::enable_shared_from_this<PreviewLightbox>
{
    muxc::Primitives::Popup popup;
    muxc::Grid surface;
    muxc::ScrollViewer viewer;
    muxc::Image image;
    muxc::TextBlock caption, percentage;
    muxc::Button previous, next, close;
    mux::XamlRoot::Changed_revoker rootChanged;
    std::vector<muxmi::BitmapImage> bitmaps;
    std::vector<std::wstring> titles;
    winrt::weak_ref<muxc::FlipView> gallery;
    winrt::weak_ref<muxc::Button> returnButton;
    int index = 0;
    bool dragging = false, pendingFit = false;
    std::uint32_t pointerId = 0;
    winrt::Windows::Foundation::Point dragOrigin{};
    double dragX = 0, dragY = 0;

    ~PreviewLightbox()
    {
        rootChanged.revoke();
        try { popup.IsOpen(false); popup.Child(nullptr); } catch (...) {}
    }

    void Fit()
    {
        if (viewer.ViewportWidth() <= 0 || viewer.ViewportHeight() <= 0)
        { pendingFit = true; return; }
        pendingFit = false;
        const auto bitmap = bitmaps.at(index);
        const auto factor = static_cast<float>(std::min({1.,
            viewer.ViewportWidth()/bitmap.PixelWidth(),
            viewer.ViewportHeight()/bitmap.PixelHeight()}));
        viewer.ChangeView(0., 0., std::clamp(factor, .1f, 8.f), true);
    }

    void Zoom(float factor, double x, double y)
    {
        factor = std::clamp(factor, .1f, 8.f);
        const auto old = viewer.ZoomFactor();
        const auto offset = [old, factor](double position, double current, double viewport, double pixels) {
            const auto before = std::max(0., (viewport-pixels*old)/2);
            const auto after = std::max(0., (viewport-pixels*factor)/2);
            return std::max(0., (current+position-before)*factor/old+after-position);
        };
        viewer.ChangeView(offset(x, viewer.HorizontalOffset(), viewer.ViewportWidth(), image.Width()),
            offset(y, viewer.VerticalOffset(), viewer.ViewportHeight(), image.Height()), factor, true);
    }

    void Select(int value)
    {
        dragging = false; surface.ReleasePointerCaptures();
        index = std::clamp(value, 0, static_cast<int>(bitmaps.size())-1);
        const auto bitmap = bitmaps.at(index);
        image.Source(bitmap); image.Width(bitmap.PixelWidth()); image.Height(bitmap.PixelHeight());
        caption.Text(titles.at(index) + L"  " + std::to_wstring(index+1) + L" / " + std::to_wstring(bitmaps.size()));
        previous.IsEnabled(index > 0); next.IsEnabled(index+1 < static_cast<int>(bitmaps.size()));
        if (auto current = gallery.get()) current.SelectedIndex(index);
        Fit();
    }

    void Resize()
    {
        const auto size = popup.XamlRoot().Size();
        surface.Width(size.Width); surface.Height(size.Height);
        if (popup.IsOpen()) Fit();
    }

    void Open(int value)
    {
        Resize(); Select(value); popup.IsOpen(true);
    }

    void Close()
    {
        dragging = false; surface.ReleasePointerCaptures(); popup.IsOpen(false);
    }

    static std::shared_ptr<PreviewLightbox> Create(const mux::XamlRoot& root,
        std::vector<muxmi::BitmapImage> images, std::vector<std::wstring> imageTitles,
        const muxc::FlipView& source, const muxc::Button& opener,
        const std::array<std::wstring, 6>& labels)
    {
        auto state = std::make_shared<PreviewLightbox>();
        state->bitmaps = std::move(images); state->titles = std::move(imageTitles);
        state->gallery = winrt::make_weak(source); state->returnButton = winrt::make_weak(opener);
        const auto get = [weak = std::weak_ptr{state}] { return weak.lock(); };
        auto& self = *state;
        self.popup.XamlRoot(root); self.popup.IsLightDismissEnabled(false);
        self.popup.ShouldConstrainToRootBounds(true); self.popup.Child(self.surface);
        self.surface.RequestedTheme(mux::ElementTheme::Dark);
        self.surface.TabFocusNavigation(muxi::KeyboardNavigationMode::Cycle);
        if (IsHighContrastEnabled()) self.surface.Background(CreateSystemWindowFallbackBrush());
        else self.surface.Background(muxm::SolidColorBrush{winrt::Windows::UI::Color{240, 16, 18, 22}});
        muxa::AutomationProperties::SetAutomationId(self.surface, L"PreviewLightbox");
        for (const auto height : {mux::GridLength{1., mux::GridUnitType::Auto},
                 mux::GridLength{1., mux::GridUnitType::Star}, mux::GridLength{1., mux::GridUnitType::Auto}})
        { muxc::RowDefinition row; row.Height(height); self.surface.RowDefinitions().Append(row); }

        muxc::Grid header; header.ColumnSpacing(16); header.Margin({20, 12, 20, 8});
        muxc::ColumnDefinition titleColumn, closeColumn; closeColumn.Width({1, mux::GridUnitType::Auto});
        header.ColumnDefinitions().Append(titleColumn); header.ColumnDefinitions().Append(closeColumn);
        self.caption.VerticalAlignment(mux::VerticalAlignment::Center);
        self.caption.TextTrimming(mux::TextTrimming::CharacterEllipsis);
        muxa::AutomationProperties::SetAutomationId(self.caption, L"PreviewLightboxCaption");
        self.close.Content(muxc::SymbolIcon{muxc::Symbol::Cancel});
        muxa::AutomationProperties::SetName(self.close, labels[0]);
        muxa::AutomationProperties::SetAutomationId(self.close, L"PreviewLightboxClose");
        muxc::Grid::SetColumn(self.close, 1); header.Children().Append(self.caption); header.Children().Append(self.close);
        self.surface.Children().Append(header);

        self.viewer.Margin({64, 8, 64, 8});
        self.viewer.HorizontalScrollBarVisibility(muxc::ScrollBarVisibility::Auto);
        self.viewer.VerticalScrollBarVisibility(muxc::ScrollBarVisibility::Auto);
        self.viewer.HorizontalScrollMode(muxc::ScrollMode::Enabled); self.viewer.VerticalScrollMode(muxc::ScrollMode::Enabled);
        self.viewer.ZoomMode(muxc::ZoomMode::Enabled); self.viewer.MinZoomFactor(.1f); self.viewer.MaxZoomFactor(8.f);
        self.viewer.HorizontalContentAlignment(mux::HorizontalAlignment::Center);
        self.viewer.VerticalContentAlignment(mux::VerticalAlignment::Center);
        self.viewer.Content(self.image);
        muxa::AutomationProperties::SetAutomationId(self.viewer, L"PreviewZoomScrollViewer");
        muxc::Grid::SetRow(self.viewer, 1); self.surface.Children().Append(self.viewer);
        const auto appendArrow = [&](const muxc::Button& button, muxc::Symbol icon,
                                     mux::HorizontalAlignment alignment, const std::wstring& name, const wchar_t* id) {
            button.Content(muxc::SymbolIcon{icon}); button.HorizontalAlignment(alignment);
            button.VerticalAlignment(mux::VerticalAlignment::Center); button.Margin({12, 0, 12, 0});
            button.Visibility(self.bitmaps.size() > 1 ? mux::Visibility::Visible : mux::Visibility::Collapsed);
            muxa::AutomationProperties::SetName(button, name); muxa::AutomationProperties::SetAutomationId(button, id);
            muxc::Grid::SetRow(button, 1); self.surface.Children().Append(button);
        };
        appendArrow(self.previous, muxc::Symbol::Back, mux::HorizontalAlignment::Left, labels[4], L"PreviewPreviousImage");
        appendArrow(self.next, muxc::Symbol::Forward, mux::HorizontalAlignment::Right, labels[5], L"PreviewNextImage");
        muxc::StackPanel toolbar; toolbar.Orientation(muxc::Orientation::Horizontal); toolbar.Spacing(8);
        toolbar.HorizontalAlignment(mux::HorizontalAlignment::Center); toolbar.Margin({12, 8, 12, 16});
        muxc::Button minus, plus, fit;
        minus.Content(muxc::SymbolIcon{muxc::Symbol::ZoomOut}); plus.Content(muxc::SymbolIcon{muxc::Symbol::ZoomIn});
        fit.Content(winrt::box_value(labels[1]));
        muxa::AutomationProperties::SetName(minus, labels[2]); muxa::AutomationProperties::SetName(plus, labels[3]);
        muxa::AutomationProperties::SetAutomationId(minus, L"PreviewZoomOut");
        muxa::AutomationProperties::SetAutomationId(plus, L"PreviewZoomIn");
        muxa::AutomationProperties::SetAutomationId(fit, L"PreviewZoomFit");
        muxa::AutomationProperties::SetAutomationId(self.percentage, L"PreviewZoomPercent");
        self.percentage.Text(L"100%");
        self.percentage.VerticalAlignment(mux::VerticalAlignment::Center);
        toolbar.Children().Append(minus); toolbar.Children().Append(self.percentage);
        toolbar.Children().Append(plus); toolbar.Children().Append(fit);
        muxc::Grid::SetRow(toolbar, 2); self.surface.Children().Append(toolbar);

        self.close.Click([get](const auto&, const auto&) { if (auto s = get()) s->Close(); });
        self.previous.Click([get](const auto&, const auto&) { if (auto s = get()) s->Select(s->index-1); });
        self.next.Click([get](const auto&, const auto&) { if (auto s = get()) s->Select(s->index+1); });
        minus.Click([get](const auto&, const auto&) { if (auto s = get()) s->Zoom(s->viewer.ZoomFactor()/1.25f, s->viewer.ViewportWidth()/2, s->viewer.ViewportHeight()/2); });
        plus.Click([get](const auto&, const auto&) { if (auto s = get()) s->Zoom(s->viewer.ZoomFactor()*1.25f, s->viewer.ViewportWidth()/2, s->viewer.ViewportHeight()/2); });
        fit.Click([get](const auto&, const auto&) { if (auto s = get()) s->Fit(); });
        self.popup.Opened([get](const auto&, const auto&) { if (auto s = get()) { s->Fit(); s->close.Focus(mux::FocusState::Programmatic); } });
        self.popup.Closed([get](const auto&, const auto&) { if (auto s = get()) if (auto button = s->returnButton.get()) button.Focus(mux::FocusState::Programmatic); });
        self.viewer.SizeChanged([get](const auto&, const auto&) { if (auto s = get(); s && s->pendingFit) s->Fit(); });
        self.viewer.ViewChanged([get](const auto&, const auto&) {
            if (auto s = get()) s->percentage.Text(std::to_wstring(std::lround(s->viewer.ZoomFactor()*100)) + L"%");
        });
        self.viewer.AddHandler(mux::UIElement::PointerWheelChangedEvent(), winrt::box_value(muxi::PointerEventHandler{[get](const auto&, const muxi::PointerRoutedEventArgs& args) {
            if (auto s = get()) {
                const auto point = args.GetCurrentPoint(s->viewer);
                if (point.Properties().IsHorizontalMouseWheel()) return;
                const auto position = point.Position();
                s->Zoom(s->viewer.ZoomFactor()*std::pow(1.25f, point.Properties().MouseWheelDelta()/120.f), position.X, position.Y);
                args.Handled(true);
            }
        }}), true);
        self.image.PointerPressed([get](const auto&, const muxi::PointerRoutedEventArgs& args) {
            if (auto s = get()) {
                if (args.Pointer().PointerDeviceType() != winrt::Microsoft::UI::Input::PointerDeviceType::Mouse) return;
                const auto point = args.GetCurrentPoint(s->surface);
                if (!point.Properties().IsLeftButtonPressed()) return;
                if (!s->surface.CapturePointer(args.Pointer())) return;
                s->dragging = true; s->pointerId = args.Pointer().PointerId(); s->dragOrigin = point.Position();
                s->dragX = s->viewer.HorizontalOffset(); s->dragY = s->viewer.VerticalOffset(); args.Handled(true);
            }
        });
        self.surface.PointerMoved([get](const auto&, const muxi::PointerRoutedEventArgs& args) {
            if (auto s = get(); s && s->dragging && args.Pointer().PointerId() == s->pointerId) {
                const auto point = args.GetCurrentPoint(s->surface).Position();
                s->viewer.ChangeView(std::max(0., s->dragX+s->dragOrigin.X-point.X), std::max(0., s->dragY+s->dragOrigin.Y-point.Y), nullptr, true);
                args.Handled(true);
            }
        });
        self.surface.PointerReleased([get](const auto&, const muxi::PointerRoutedEventArgs& args) {
            if (auto s = get(); s && s->dragging && args.Pointer().PointerId() == s->pointerId) {
                s->dragging = false; s->surface.ReleasePointerCapture(args.Pointer()); args.Handled(true);
            }
        });
        self.surface.PointerCaptureLost([get](const auto&, const auto&) { if (auto s = get()) s->dragging = false; });
        self.surface.Tapped([get](const auto&, const muxi::TappedRoutedEventArgs& args) {
            if (auto s = get()) {
                if (args.OriginalSource() == s->surface) { s->Close(); args.Handled(true); }
            }
        });
        self.surface.AddHandler(mux::UIElement::KeyDownEvent(), winrt::box_value(muxi::KeyEventHandler{[get](const auto&, const muxi::KeyRoutedEventArgs& args) {
            if (auto s = get()) {
                using winrt::Windows::System::VirtualKey;
                switch (args.Key()) {
                case VirtualKey::Escape: s->Close(); break;
                case VirtualKey::Left: s->Select(s->index-1); break;
                case VirtualKey::Right: s->Select(s->index+1); break;
                default: return;
                }
                args.Handled(true);
            }
        }}), true);
        self.rootChanged = root.Changed(winrt::auto_revoke, [get](const auto&, const auto&) { if (auto s = get()) s->Resize(); });
        return state;
    }
};

[[nodiscard]] mux::DependencyObject VisualParent(
    const mux::DependencyObject& element) noexcept
{
    if (!element)
        return nullptr;
    try
    {
        return muxm::VisualTreeHelper::GetParent(element);
    }
    catch (...)
    {
        return nullptr;
    }
}

[[nodiscard]] muxc::NumberBox FindNumberBoxAncestor(
    const winrt::Windows::Foundation::IInspectable& element) noexcept
{
    auto current = element.try_as<mux::DependencyObject>();
    while (current)
    {
        if (const auto number = current.try_as<muxc::NumberBox>())
            return number;
        current = VisualParent(current);
    }
    return nullptr;
}

// Collapsed Expander contents may not have a visual parent yet. Walk the
// owned content tree before checking IsLoaded so deep links can realize them.
bool ExpandFocusContainers(const mux::DependencyObject& node,
    const mux::FrameworkElement& target, bool& expanded)
{
    if (!node) return false;
    const auto expander = node.try_as<muxc::Expander>();
    bool found = node == target;
    if (!found)
    {
        if (expander)
            found = ExpandFocusContainers(expander.Content().try_as<mux::DependencyObject>(), target, expanded);
        else if (const auto panel = node.try_as<muxc::Panel>())
        {
            for (const auto& child : panel.Children())
                if (ExpandFocusContainers(child, target, expanded)) { found = true; break; }
        }
        else if (const auto border = node.try_as<muxc::Border>())
            found = ExpandFocusContainers(border.Child(), target, expanded);
        else if (const auto content = node.try_as<muxc::ContentControl>())
            found = ExpandFocusContainers(content.Content().try_as<mux::DependencyObject>(), target, expanded);
    }
    if (found && expander && !expander.IsExpanded())
    {
        expander.IsExpanded(true);
        expanded = true;
    }
    return found;
}

[[nodiscard]] bool IsWithinNumberBox(
    const winrt::Windows::Foundation::IInspectable& element,
    const muxc::NumberBox& number) noexcept
{
    auto current = element.try_as<mux::DependencyObject>();
    while (current)
    {
        if (const auto ancestor = current.try_as<muxc::NumberBox>();
            ancestor && ancestor == number)
        {
            return true;
        }
        current = VisualParent(current);
    }
    return false;
}

[[nodiscard]] muxc::ImageIcon CreateColorNavigationIcon(
    std::wstring_view uri)
{
    muxmi::SvgImageSource source{};
    source.UriSource(winrt::Windows::Foundation::Uri{winrt::hstring{uri}});
    muxc::ImageIcon icon{};
    icon.Source(source);
    icon.Width(22.0);
    icon.Height(22.0);
    return icon;
}

[[nodiscard]] muxc::FontIcon CreateHighContrastNavigationIcon(
    std::wstring_view glyph)
{
    muxc::FontIcon icon{};
    icon.Glyph(std::wstring(glyph));
    icon.FontSize(18.0);
    return icon;
}

[[nodiscard]] muxc::IconElement CreateExtensionIcon(std::wstring_view name, bool highContrast)
{
    const auto asset = name == L"performance" ? L"screen-time" : name == L"display" ? L"desktop" :
        name == L"network" ? L"preview-browser" : name == L"calendar" ? L"calendar" :
        name == L"appearance" ? L"appearance" : name == L"widgets" ? L"widgets" : L"general";
    const auto glyph = name == L"performance" ? L"\xE9D9" : name == L"display" ? L"\xE7F4" :
        name == L"network" ? L"\xE968" : name == L"calendar" ? L"\xE787" :
        name == L"appearance" ? L"\xE790" : name == L"widgets" ? L"\xECA5" : L"\xE713";
    if (highContrast) return CreateHighContrastNavigationIcon(glyph);
    return CreateColorNavigationIcon(std::wstring(L"ms-appx:///Assets/Settings/Icons/") + asset + L".svg");
}

struct LocalizedFallback
{
    std::string_view key;
    std::wstring_view value;
};

constexpr std::array kFallbackStrings{
    LocalizedFallback{"app.settings.title", L"SnowDesktop Settings"},
    LocalizedFallback{"settings.shell.title", L"Settings"},
    LocalizedFallback{"settings.shell.back", L"Back"},
    LocalizedFallback{"settings.shell.toggleNavigation", L"Toggle navigation pane"},
    LocalizedFallback{"settings.search.placeholder", L"Find a setting"},
    LocalizedFallback{"settings.search.clear", L"Clear search"},
    LocalizedFallback{"settings.progress.cancel", L"Cancel"},
    LocalizedFallback{"settings.nav.home", L"Get started"},
    LocalizedFallback{"settings.nav.general", L"General"},
    LocalizedFallback{"settings.nav.personalization", L"Personalization"},
    LocalizedFallback{"settings.nav.desktop", L"Desktop"},
    LocalizedFallback{"settings.nav.pages", L"Pages & grid"},
    LocalizedFallback{"settings.nav.group.desktopShell", L"Desktop & shell"},
    LocalizedFallback{"settings.nav.group.data", L"Data"},
    LocalizedFallback{"settings.nav.group.other", L"Other"},
    LocalizedFallback{"settings.nav.group.widgetsAndCategories", L"Widgets & categories"},
    LocalizedFallback{"settings.widgetBehavior.title", L"Widget preferences"},
    LocalizedFallback{"settings.widgetBehavior.description", L"Choose common widget interactions, title bars and tabs, and popup expansion behavior."},
    LocalizedFallback{"settings.nav.categories", L"Categories & rules"},
    LocalizedFallback{"settings.nav.dock", L"Dock"},
    LocalizedFallback{"settings.nav.taskbar", L"Windows taskbar"},
    LocalizedFallback{"settings.nav.widgets", L"Widgets"},
    LocalizedFallback{"settings.nav.backup", L"Backup & data"},
    LocalizedFallback{"settings.nav.about", L"About"},
    LocalizedFallback{"settings.nav.developer", L"Developer tools"},
    LocalizedFallback{"settings.agentOperations.title", L"Agent Operations"},
    LocalizedFallback{"settings.nav.debug", L"Debug"},
    LocalizedFallback{"settings.page.home.description", L"Learn the basics and explore more ways to use SnowDesktop."},
    LocalizedFallback{"settings.page.general.description", L"Startup, language, navigation, hotkeys and everyday behavior."},
    LocalizedFallback{"settings.page.personalization.description", L"Theme, widget surfaces, desktop icons and icon beautification."},
    LocalizedFallback{"settings.page.desktop.description", L"Desktop behavior, display selection and pointer interaction."},
    LocalizedFallback{"settings.page.pages.description", L"Reorder desktop pages and adjust each page's grid."},
    LocalizedFallback{"settings.page.categories.description", L"Manage category label counts and automatic matching rules."},
    LocalizedFallback{"settings.page.dock.description", L"Configure Dock behavior, placement and items."},
    LocalizedFallback{"settings.page.taskbar.description", L"Configure Windows taskbar behavior, default appearance and scenario overrides."},
    LocalizedFallback{"settings.page.widgets.description", L"Manage installed widgets, sources, permissions and instances."},
    LocalizedFallback{"settings.page.widget.description", L"Adjust this widget's settings."},
    LocalizedFallback{"settings.page.backup.description", L"Back up, restore, migrate and open SnowDesktop data."},
    LocalizedFallback{"settings.page.about.description", L"Version, updates, project links, licenses and third-party notices."},
    LocalizedFallback{"settings.page.developer.description", L"Development overrides and widget authoring tools."},
    LocalizedFallback{"settings.page.debug.description", L"Diagnostics available only while Debug is unlocked."},
    LocalizedFallback{"settings.home.theme", L"Current theme"},
    LocalizedFallback{"settings.home.theme.description", L"Review colors, materials and appearance."},
    LocalizedFallback{"settings.home.dock", L"Dock status"},
    LocalizedFallback{"settings.home.dock.description", L"Open Dock and taskbar settings."},
    LocalizedFallback{"settings.home.widgets", L"Installed widgets"},
    LocalizedFallback{"settings.home.widgets.description", L"Manage widgets and their settings."},
    LocalizedFallback{"settings.home.backup", L"Backup status"},
    LocalizedFallback{"settings.home.backup.description", L"Create or restore a backup."},
    LocalizedFallback{"settings.general.startup", L"Startup and desktop"},
    LocalizedFallback{"settings.general.startup.description", L"Control startup and software desktop behavior."},
    LocalizedFallback{"settings.general.advancedFeatures", L"Advanced features"},
    LocalizedFallback{"settings.general.advancedFeatures.description", L"Unlock large software icons for a more distinctive desktop."},
    LocalizedFallback{"settings.general.advancedFeatures.unlockStatus", L"Unlock status"},
    LocalizedFallback{"settings.general.advancedFeatures.registered", L"Unlocked"},
    LocalizedFallback{"settings.general.advancedFeatures.registeredUntil", L"Offline access until {0}. Start SnowDesktop while Steam is online; successful verification automatically refreshes the offline record."},
    LocalizedFallback{"settings.general.advancedFeatures.unregistered", L"Not unlocked"},
    LocalizedFallback{"settings.general.advancedFeatures.checking", L"Checking Steam..."},
    LocalizedFallback{"settings.general.advancedFeatures.unavailable", L"Steam Bridge unavailable"},
    LocalizedFallback{"settings.general.advancedFeatures.portable", L"Available with the Steam version"},
    LocalizedFallback{"settings.general.advancedFeatures.register", L"Unlock"},
    LocalizedFallback{"settings.general.advancedFeatures.unlock", L"Unlock"},
    LocalizedFallback{"settings.general.advancedFeatures.unlockRequired", L"Please unlock advanced features before enabling them."},
    LocalizedFallback{"settings.general.advancedFeatures.reminder", L"Start Steam, sign in online to an account that owns SnowDesktop, then unlock."},
    LocalizedFallback{"settings.general.advancedFeatures.largeIcons", L"Large software icons"},
    LocalizedFallback{"settings.general.advancedFeatures.largeIconsDescription", L"Personalize software icons, freely adjust their size, and display Steam games as posters."},
    LocalizedFallback{"settings.general.advancedFeatures.largeIconsUsage", L"To use: right-click a software icon → Icon personalization → Convert to large icon"},
    LocalizedFallback{"settings.general.advancedFeatures.availableAfterUnlock", L"Available after unlocking"},
    LocalizedFallback{"settings.general.advancedFeatures.infoTitle", L"Unlock and offline access information"},
    LocalizedFallback{"settings.general.advancedFeatures.offlineInfo", L"Starting SnowDesktop while Steam is online automatically updates the offline record after successful verification."},
    LocalizedFallback{"settings.general.advancedFeatures.retry", L"Retry unlocking"},
    LocalizedFallback{"settings.general.advancedFeatures.updateGuide", L"How to update"},
    LocalizedFallback{"settings.general.advancedFeatures.updateInstructions", L"Check for client updates in the Steam menu. After updating, fully exit and reopen Steam, then launch SnowDesktop from your library and retry. If it still fails, share the client version and build date from Help → About Steam, along with the error details."},
    LocalizedFallback{"settings.general.advancedFeatures.steamUpdateRequired", L"Steam needs a client or interface update. Update and restart Steam, then retry unlocking."},
    LocalizedFallback{"settings.general.advancedFeatures.notOwned", L"The current Steam account does not own SnowDesktop."},
    LocalizedFallback{"workshop_manager.steam_unavailable_hint", L"Cannot connect to the Steam client. Start Steam; if it is already open, make sure both apps use the same Windows user and privilege level, then retry."},
    LocalizedFallback{"workshop_manager.steam_offline_hint", L"Steam is offline or the account is not signed in. Restore the connection and sign in to Steam, then retry once the client no longer shows No Connection."},
    LocalizedFallback{"workshop_manager.steam_outdated_hint", L"The Steam client version is incompatible and lacks a required interface. Check for client updates in the Steam menu, then fully exit and reopen Steam. Launch SnowDesktop from your library and retry. If it still fails, share the client version and build date from Help → About Steam, along with the error details below."},
    LocalizedFallback{"workshop_manager.steam_interface_hint", L"Steam interfaces are unavailable. Update and restart Steam; if the problem persists, verify the integrity of SnowDesktop files."},
    LocalizedFallback{"workshop_manager.steam_app_mismatch_hint", L"The Steam app identity does not match. Launch SnowDesktop from your Steam library and verify its file integrity."},
    LocalizedFallback{"workshop_manager.steam_bridge_unavailable_hint", L"This Steam Bridge does not support Steam features. Verify the integrity of SnowDesktop files in Steam."},
    LocalizedFallback{"workshop_manager.steam_initialization_hint", L"Steam initialization failed. Restart Steam and launch SnowDesktop from your Steam library; if it still fails, share the error details below."},
    LocalizedFallback{"settings.general.advancedFeatures.failed", L"Steam verification could not be completed. Retry; if it still fails, verify the integrity of SnowDesktop files and share the error details."},
    LocalizedFallback{"settings.general.advancedFeatures.storageFailed", L"Steam ownership was verified, but the unlock state could not be saved. Check data folder write permissions and available disk space, then retry."},
    LocalizedFallback{"settings.general.language", L"Language"},
    LocalizedFallback{"settings.general.language.description", L"Choose the language used by SnowDesktop."},
    LocalizedFallback{"settings.general.hotkeys", L"Keyboard shortcuts"},
    LocalizedFallback{"settings.general.hotkeys.description", L"Record and check global shortcuts."},
    LocalizedFallback{"settings.general.navigation", L"Navigation and interaction"},
    LocalizedFallback{"settings.general.navigation.description", L"Configure paging, click-through and double-click behavior."},
    LocalizedFallback{"settings.personalization.theme", L"Theme and material"},
    LocalizedFallback{"settings.personalization.theme.description", L"Set themes plus widget-surface, navigation, popup and context-menu appearance."},
    LocalizedFallback{"settings.personalization.colors", L"Colors and gradients"},
    LocalizedFallback{"settings.personalization.colors.description", L"Customize accents, surfaces and gradients."},
    LocalizedFallback{"settings.personalization.windowPinBorder", L"Pinned window border"},
    LocalizedFallback{"settings.dock.attentionDot.title", L"Dock attention dot"},
    LocalizedFallback{"settings.dock.attentionDot.size", L"Dot size"},
    LocalizedFallback{"settings.dock.attentionDot.position", L"Dot position"},
    LocalizedFallback{"settings.dock.attentionDot.positionHint", L"Negative values move toward the icon center; positive values move outward. The offset is a percentage of the icon size."},
    LocalizedFallback{"settings.personalization.windowPinBorder.show", L"Show pinned window border"},
    LocalizedFallback{"settings.personalization.windowPinBorder.hint", L"Hiding the border keeps the window pinned."},
    LocalizedFallback{"settings.personalization.windowPinBorder.color", L"Border color"},
    LocalizedFallback{"settings.personalization.windowPinBorder.width", L"Border thickness"},
    LocalizedFallback{"settings.personalization.windowPinBorder.opacity", L"Border opacity"},
    LocalizedFallback{"settings.personalization.menu", L"Context menu"},
    LocalizedFallback{"settings.personalization.menu.description", L"Configure SnowDesktop context-menu appearance."},
    LocalizedFallback{"settings.personalization.widgets", L"Interface & layout"},
    LocalizedFallback{"settings.personalization.widgets.description", L"Adjust interface fonts, tooltip font size and layout details."},
    LocalizedFallback{"settings.desktop.layout", L"Icon layout"},
    LocalizedFallback{"settings.desktop.layout.description", L"Adjust icon size, title and list fonts, and shortcut arrows."},
    LocalizedFallback{"settings.desktop.beautify", L"Icon beautification"},
    LocalizedFallback{"settings.desktop.beautify.description", L"Apply complete icon appearance rules."},
    LocalizedFallback{"settings.desktop.categories", L"Categories"},
    LocalizedFallback{"settings.desktop.categories.description", L"Manage category tabs, layout and matching rules."},
    LocalizedFallback{"settings.dock.dock", L"Dock"},
    LocalizedFallback{"settings.dock.dock.description", L"Enable, position and size the Dock."},
    LocalizedFallback{"settings.dock.items", L"Dock items and monitors"},
    LocalizedFallback{"settings.dock.items.description", L"Choose monitors, layout and common items."},
    LocalizedFallback{"settings.dock.taskbar", L"Taskbar"},
    LocalizedFallback{"settings.dock.taskbar.description", L"Set theme, dynamic rules, alignment and auto-hide."},
    LocalizedFallback{"settings.widgets.installed", L"Installed widgets"},
    LocalizedFallback{"settings.widgets.installed.description", L"Search, enable, disable or uninstall widgets."},
    LocalizedFallback{"settings.widgets.sources", L"Sources and Workshop"},
    LocalizedFallback{"settings.widgets.sources.description", L"Install widgets and synchronize sources."},
    LocalizedFallback{"settings.widgets.permissions", L"Permissions"},
    LocalizedFallback{"settings.widgets.permissions.description", L"Manage access to files, folders and system features."},
    LocalizedFallback{"settings.widget.fields", L"Widget settings"},
    LocalizedFallback{"settings.widget.fields.description", L"Settings for this widget are currently unavailable."},
    LocalizedFallback{"settings.backup.layout", L"Layout backup"},
    LocalizedFallback{"settings.backup.layout.description", L"Create and restore desktop-layout backups."},
    LocalizedFallback{"settings.backup.full", L"Full backup and migration"},
    LocalizedFallback{"settings.backup.full.description", L"Export, import, restore or migrate all data."},
    LocalizedFallback{"settings.backup.directory", L"Data directory"},
    LocalizedFallback{"settings.backup.directory.description", L"Open the current SnowDesktop data directory."},
    LocalizedFallback{"settings.about.version", L"Version and updates"},
    LocalizedFallback{"settings.about.version.description", L"Check the installed version and update status."},
    LocalizedFallback{"settings.about.project", L"Project and licenses"},
    LocalizedFallback{"settings.about.project.description", L"Open project links and license information."},
    LocalizedFallback{"settings.about.thirdparty", L"Third-party notices"},
    LocalizedFallback{"settings.about.thirdparty.description", L"Review third-party software information."},
    LocalizedFallback{"settings.developer.overrides", L"Development overrides"},
    LocalizedFallback{"settings.developer.overrides.description", L"Manage local development sources and overrides."},
    LocalizedFallback{"settings.developer.tools", L"Widget tools"},
    LocalizedFallback{"settings.developer.tools.description", L"Inspect and reload widget packages."},
    LocalizedFallback{"settings.debug.runtime", L"Runtime diagnostics"},
    LocalizedFallback{"settings.debug.runtime.description", L"Inspect diagnostic state and traces."},
};

std::wstring DefaultLocalizedString(std::string_view key)
{
    const auto it = std::find_if(
        kFallbackStrings.begin(), kFallbackStrings.end(),
        [key](const LocalizedFallback& entry) { return entry.key == key; });
    return it == kFallbackStrings.end()
        ? std::wstring{}
        : std::wstring(it->value);
}

muxc::StackPanel SearchSuggestion(const snowdesktop::SettingsSearchResult& result,
    const std::wstring& context)
{
    muxc::StackPanel row;
    muxc::TextBlock title;
    title.Text(result.label);
    title.TextWrapping(mux::TextWrapping::Wrap);
    row.Children().Append(title);
    if (!context.empty())
    {
        muxc::TextBlock path;
        path.Text(context);
        path.FontSize(12);
        path.Opacity(0.75);
        path.TextWrapping(mux::TextWrapping::Wrap);
        row.Children().Append(path);
    }
    muxa::AutomationProperties::SetName(row, result.label + L" " + context);
    return row;
}

std::wstring FormatSingleValue(
    std::wstring format, std::wstring_view value)
{
    if (const std::size_t marker = format.find(L"%s");
        marker != std::wstring::npos)
    {
        format.replace(marker, 2, value.data(), value.size());
    }
    return format;
}

bool IsWidgetsBackendPage(SettingsPage page) noexcept
{
    return page == SettingsPage::Widgets ||
        page == SettingsPage::DeveloperTools || page == SettingsPage::AgentOperations;
}

muxc::InfoBarSeverity ToInfoBarSeverity(SettingsShellInfoSeverity severity)
{
    switch (severity)
    {
    case SettingsShellInfoSeverity::Success:
        return muxc::InfoBarSeverity::Success;
    case SettingsShellInfoSeverity::Warning:
        return muxc::InfoBarSeverity::Warning;
    case SettingsShellInfoSeverity::Error:
        return muxc::InfoBarSeverity::Error;
    case SettingsShellInfoSeverity::Informational:
    default:
        return muxc::InfoBarSeverity::Informational;
    }
}
}

SettingsShell::SettingsShell()
    : ownerThreadId_(GetCurrentThreadId())
{
    InitializeComponent();
    // A closed InfoBar hides only its template; the control's own margin still
    // participates in the shell's Auto rows. Keep the banner controls collapsed
    // while closed so the empty status/prerequisite rows reserve no space.
    snowdesktop::winui::presenter_controls::BindInfoBarVisibility(StatusInfoBar());
    snowdesktop::winui::presenter_controls::BindInfoBarVisibility(FocusPrerequisiteInfoBar());
    moduleLoadNoticeTimer_.Interval(std::chrono::seconds(1));
    moduleLoadNoticeTimer_.Tick([weak = get_weak()](const auto&, const auto&) {
        if (const auto self = weak.get()) self->RefreshModuleLoadNotice();
    });
    solidFallbackBackground_ = ShellRoot().Background();
    if (!solidFallbackBackground_)
        solidFallbackBackground_ = CreateSystemWindowFallbackBrush();
    searchItems_ = winrt::single_threaded_observable_vector<
        winrt::Windows::Foundation::IInspectable>();
    SearchSuggestions().ItemsSource(searchItems_);
    HookEvents();
    // Both the host and preview install the localizer before attaching the
    // shell. SetLocalizer renders the navigation labels and initial route.
    RenderConditionalPages();
}

void SettingsShell::EnsurePresentersForPage(SettingsPage page)
{
    const auto localize = [this](std::string_view key) {
        return Localize(key);
    };
    const auto cardStyle = [this]() {
        return Resources().Lookup(
            winrt::box_value(L"SettingsShellCardStyle")).as<mux::Style>();
    };
    const auto ensureGeneral = [&]() {
        if (generalPage_)
            return;
        generalPage_ =
            std::make_unique<snowdesktop::winui::GeneralPagePresenter>(
                localize, cardStyle(), Resources().Lookup(
                    winrt::box_value(L"SettingsShellCardButtonStyle")).as<mux::Style>());
        generalPage_->SetActions(generalPageActions_);
    };
    const auto ensurePersonalization = [&]() {
        if (personalizationPage_)
            return;
        personalizationPage_ = std::make_unique<
            snowdesktop::winui::PersonalizationPagePresenter>(
                localize, cardStyle(), Resources().Lookup(
                    winrt::box_value(L"SettingsShellCardButtonStyle")).as<mux::Style>());
        personalizationPage_->SetActions(personalizationPageActions_);
    };
    const auto ensureDesktop = [&]() {
        if (desktopPage_)
            return;
        desktopPage_ =
            std::make_unique<snowdesktop::winui::DesktopPagePresenter>(
                localize, cardStyle(), [weak = get_weak()](const SettingsRoute& route) {
                    if (const auto self = weak.get()) (void)self->Navigate(route, true);
                });
        desktopPage_->SetActions(desktopPageActions_);
    };
    const auto ensureDock = [&]() {
        if (dockPage_)
            return;
        dockPage_ =
            std::make_unique<snowdesktop::winui::DockPagePresenter>(
                localize, cardStyle());
        dockPage_->SetActions(dockPageActions_);
    };
    const auto ensureCalendar = [&]() {
        if (calendarPage_) return;
        calendarPage_ = std::make_unique<snowdesktop::winui::CalendarPagePresenter>(localize, cardStyle());
        calendarPage_->SetActions(calendarPageActions_);
    };
    const auto ensureGameMode = [&]() {
        if (gameModePage_) return;
        gameModePage_ = std::make_unique<snowdesktop::winui::GameModePagePresenter>(localize, cardStyle());
        gameModePage_->SetActions(dockPageActions_, generalPageActions_);
    };
    const auto ensureScreenTime = [&]() {
        if (screenTimePage_) return;
        screenTimePage_ = std::make_unique<snowdesktop::winui::ScreenTimePagePresenter>(localize, cardStyle());
        screenTimePage_->SetActions(screenTimePageActions_);
        screenTimePage_->SetCollectionState(
            navigation_.Generation(), screenTimeEnabled_);
    };
    const auto ensureAnimation = [&]() {
        if (animationPage_) return;
        animationPage_ = std::make_unique<snowdesktop::winui::AnimationPerformancePagePresenter>(
            localize, cardStyle(), Resources().Lookup(winrt::box_value(
                L"SettingsShellCardButtonStyle")).as<mux::Style>(),
            [this](const SettingsRoute& route) { RequestRoute(route); });
        animationPage_->SetActions(dockPageActions_);
    };
    const auto ensureHomeAbout = [&]() {
        if (homeAboutPage_)
            return;
        homeAboutPage_ =
            std::make_unique<snowdesktop::winui::HomeAboutPagePresenter>(
                localize, cardStyle(),
                Resources().Lookup(winrt::box_value(
                    L"SettingsShellCardButtonStyle")).as<mux::Style>());
        homeAboutPage_->SetActions(homeAboutPageActions_);
    };
    const auto ensurePageLayout = [&]() {
        if (pageLayoutPage_)
            return;
        pageLayoutPage_ = std::make_unique<
            snowdesktop::winui::PageLayoutPagePresenter>(
                localize, cardStyle());
        pageLayoutPage_->SetActions(pageLayoutPageActions_);
    };
    const auto ensureWidgets = [&]() {
        if (widgetsPage_)
            return;
        widgetsPage_ =
            std::make_unique<snowdesktop::winui::WidgetsPagePresenter>(
                localize, cardStyle(),
                Resources().Lookup(winrt::box_value(
                    L"SettingsShellFluentGlyphTemplate"))
                    .as<mux::DataTemplate>(),
                Resources().Lookup(winrt::box_value(
                    L"SettingsShellFontAwesomeGlyphTemplate"))
                    .as<mux::DataTemplate>());
        widgetsPage_->SetActions(widgetsPageActions_);
        const auto agentToggle = [weak = get_weak()](bool GeneralSettings::*field) {
            return [weak, field](bool enabled) {
                if (const auto shell = weak.get(); shell && !shell->closed_ &&
                    shell->generalPageActions_.commitGeneral)
                {
                    shell->generalPageActions_.commitGeneral(shell->navigation_.Generation(),
                        [field, enabled](GeneralSettings& general) { general.*field = enabled; });
                }
            };
        };
        widgetsPage_->SetAgentActions(agentToggle(&GeneralSettings::agentOperationsEnabled),
            agentToggle(&GeneralSettings::showAgentInputBorder));
        widgetsPage_->ApplyAgentSettings(agentOperationsEnabled_, showAgentInputBorder_);
    };
    const auto ensureBackup = [&]() {
        if (backupDataPage_)
            return;
        backupDataPage_ =
            std::make_unique<snowdesktop::winui::BackupDataPagePresenter>(
                localize, cardStyle());
        backupDataPage_->SetActions(backupDataPageActions_);
    };

    switch (page)
    {
    case SettingsPage::QuickNavigation:
        ensureGeneral(); ensurePersonalization(); break;
    case SettingsPage::RuntimeModules:
        if (!runtimeModulesPage_) runtimeModulesPage_ = std::make_unique<snowdesktop::winui::RuntimeModulesPagePresenter>(localize, cardStyle(), dockPageActions_, runtimeModulesQuery_);
        break;
    case SettingsPage::About:
    case SettingsPage::Debug:
    case SettingsPage::DiagnosticLogs:
        ensureHomeAbout();
        break;
    case SettingsPage::DesktopContentStorage:
    case SettingsPage::Home:
    case SettingsPage::General:
    case SettingsPage::Desktop:
        ensureGeneral();
        break;
    case SettingsPage::ContextMenu:
        ensurePersonalization();
        if (!contextMenuPage_)
        {
            contextMenuPage_ = std::make_unique<snowdesktop::winui::ContextMenuPagePresenter>(localize, cardStyle());
            contextMenuPage_->SetActions(personalizationPageActions_);
        }
        break;
    case SettingsPage::Calendar:
        ensureCalendar();
        break;
    case SettingsPage::ScreenTime:
        ensureScreenTime();
        break;
    case SettingsPage::GameMode:
        ensureGameMode();
        break;
    case SettingsPage::AnimationPerformance:
        ensureAnimation();
        break;
    case SettingsPage::DesktopPages:
        ensureGeneral();
        ensurePageLayout();
        break;
    case SettingsPage::LargeIcon:
        if (!largeIconPage_) largeIconPage_ = std::make_unique<snowdesktop::winui::LargeIconPagePresenter>(
            localize, cardStyle(), largeIconSettingsAction_, [this] {
                if (!closed_ && navigation_.Route().page == SettingsPage::LargeIcon) RenderPageHeading();
            }, iconLibraryAction_);
        break;
    case SettingsPage::IconLibrary:
        if (!iconLibraryPage_) iconLibraryPage_ = std::make_unique<snowdesktop::winui::IconLibraryPagePresenter>(localize, iconLibraryAction_);
        break;
    case SettingsPage::Personalization:
    case SettingsPage::AppearanceTheme:
        ensurePersonalization();
        ensureDock();
        EnsurePresentersForPage(SettingsPage::StatusBar);
        break;
    case SettingsPage::ThemeManager:
    case SettingsPage::WidgetBehavior:
        ensurePersonalization();
        break;
    case SettingsPage::AppearanceWidgets:
        ensurePersonalization();
        ensureDesktop();
        break;
    case SettingsPage::AppearanceDesktopIcons:
        ensurePersonalization();
        ensureDesktop();
        break;
    case SettingsPage::DesktopCategories:
    case SettingsPage::AppearanceIconBeautification:
        ensureDesktop();
        break;
    case SettingsPage::DesktopStyle:
        if (!desktopStylePage_)
        {
            desktopStylePage_ = std::make_unique<snowdesktop::winui::DesktopStylePagePresenter>(
                localize, cardStyle(), [weak = get_weak()](std::string preset, std::optional<BarMonitorRole> role, bool visible) {
                    if (const auto shell = weak.get()) shell->ApplyDesktopStyle(std::move(preset), false, role, visible);
                });
            desktopStylePage_->SetActions(dockPageActions_);
            desktopStylePage_->SetNavigateCallback([weak = get_weak()](SettingsRoute route) {
                if (const auto shell = weak.get(); shell && !shell->closed_) shell->RequestRoute(route);
            });
        }
        break;
    case SettingsPage::Dock:
        ensureGeneral();
        ensureDock();
        ensurePersonalization();
        ensureAnimation();
        break;
    case SettingsPage::Taskbar:
        ensureDock();
        break;
    case SettingsPage::StatusBar:
        if (!statusBarPage_)
        {
            statusBarPage_ = std::make_unique<snowdesktop::winui::StatusBarPagePresenter>(localize, cardStyle(),
                [weak = get_weak()](SettingsRoute route) {
                    if (const auto shell = weak.get(); shell && !shell->closed_) shell->RequestRoute(std::move(route));
                });
            statusBarPage_->SetActions(dockPageActions_);
        }
        break;
    case SettingsPage::Widgets:
        ensureWidgets();
        break;
    case SettingsPage::DeveloperTools:
    case SettingsPage::AgentOperations:
        ensureWidgets();
        break;
    case SettingsPage::WidgetSettings:
        (void)EnsureWidgetSettingsPresenter();
        break;
    case SettingsPage::BackupAndData:
        ensureBackup();
        break;
    default:
        break;
    }
}

SettingsShell::~SettingsShell()
{
    Close();
}

void SettingsShell::Close() noexcept
{
    if (closed_)
        return;
    closed_ = true;
    CancelNavigationSelection();
    focusSearchWhenPaneOpens_ = false;
    StopFocusHighlight();
    try
    {
        UnhookEvents();
        moduleLoadNoticeTimer_.Stop();
        if (generalPage_)
        {
            generalPage_->Deactivate();
            generalPage_->Close();
        }
        if (personalizationPage_)
        {
            personalizationPage_->Deactivate();
            personalizationPage_->Close();
        }
        if (desktopPage_)
        {
            desktopPage_->Deactivate();
            desktopPage_->Close();
        }
        if (dockPage_)
        {
            dockPage_->Deactivate();
            dockPage_->Close();
        }
        if (animationPage_)
        {
            animationPage_->Deactivate();
            animationPage_->Close();
        }
        if (homeAboutPage_)
        {
            homeAboutPage_->Deactivate();
            homeAboutPage_->Close();
        }
        if (pageLayoutPage_)
        {
            pageLayoutPage_->Deactivate();
            pageLayoutPage_->Close();
        }
        if (widgetSettingsPage_)
        {
            widgetSettingsPage_->Deactivate();
            widgetSettingsPage_->Close();
        }
        if (widgetSettingsService_)
            widgetSettingsService_->SetEventCallbacks({}, {});
        if (widgetsPage_)
        {
            widgetsPage_->Deactivate();
            widgetsPage_->Close();
        }
        if (backupDataPage_)
        {
            backupDataPage_->Deactivate();
            backupDataPage_->Close();
        }
        if (activeDialog_)
            activeDialog_.Hide();
    }
    catch (...)
    {
    }
    activeDialog_ = nullptr;
    routeRequested_ = {};
    searchRequested_ = {};
    cancelOperation_ = {};
    actualThemeChanged_ = {};
    if (calendarPage_) calendarPage_->Close();
    calendarPage_.reset();
    if (screenTimePage_) screenTimePage_->Close();
    screenTimePage_.reset();
    gameModePage_.reset();
    if (contextMenuPage_) contextMenuPage_->Close();
    contextMenuPage_.reset();
    generalPage_.reset();
    personalizationPage_.reset();
    desktopPage_.reset();
    dockPage_.reset();
    if (statusBarPage_) statusBarPage_->Close();
    statusBarPage_.reset();
    if (desktopStylePage_) desktopStylePage_->Close();
    desktopStylePage_.reset();
    animationPage_.reset();
    runtimeModulesPage_.reset();
    homeAboutPage_.reset();
    pageLayoutPage_.reset();
    largeIconPage_.reset();
    iconAppearancePage_.reset();
    iconLibraryPage_.reset();
    widgetSettingsPage_.reset();
    widgetSettingsService_ = nullptr;
    widgetsPage_.reset();
    backupDataPage_.reset();
    generalPageActions_ = {};
    calendarPageActions_ = {};
    screenTimePageActions_ = {};
    personalizationPageActions_ = {};
    desktopPageActions_ = {};
    dockPageActions_ = {};
    homeAboutPageActions_ = {};
    pageLayoutPageActions_ = {};
    widgetsPageActions_ = {};
    backupDataPageActions_ = {};
    localizer_ = {};
    searchResults_.clear();
    breadcrumbRoutes_.clear();
    focusTargets_.clear();
}

void SettingsShell::ReleaseSessionResources() noexcept
{
    if (closed_)
        return;

    CancelNavigationSelection();
    sessionActive_ = false;
    focusSearchWhenPaneOpens_ = false;
    try
    {
        PageCards().Children().Clear();
        if (generalPage_)
        {
            generalPage_->Deactivate();
            generalPage_->Close();
        }
        if (personalizationPage_)
        {
            personalizationPage_->Deactivate();
            personalizationPage_->Close();
        }
        if (desktopPage_)
        {
            desktopPage_->Deactivate();
            desktopPage_->Close();
        }
        if (dockPage_)
        {
            dockPage_->Deactivate();
            dockPage_->Close();
        }
        if (animationPage_)
        {
            animationPage_->Deactivate();
            animationPage_->Close();
        }
        if (homeAboutPage_)
        {
            homeAboutPage_->Deactivate();
            homeAboutPage_->Close();
        }
        if (pageLayoutPage_)
        {
            pageLayoutPage_->Deactivate();
            pageLayoutPage_->Close();
        }
        if (widgetSettingsPage_)
        {
            widgetSettingsPage_->Deactivate();
            widgetSettingsPage_->Close();
        }
        if (widgetSettingsService_)
            widgetSettingsService_->SetEventCallbacks({}, {});
        if (widgetsPage_)
        {
            widgetsPage_->Deactivate();
            widgetsPage_->Close();
        }
        if (backupDataPage_)
        {
            backupDataPage_->Deactivate();
            backupDataPage_->Close();
        }
        if (activeDialog_)
            activeDialog_.Hide();
        ClearSearch();
        PageHeaderIconHost().Content(nullptr);
        PageHeaderIconHost().Visibility(mux::Visibility::Collapsed);
        PageBreadcrumb().ItemsSource(nullptr);
    }
    catch (...)
    {
    }

    activeDialog_ = nullptr;
    if (calendarPage_) calendarPage_->Close();
    calendarPage_.reset();
    if (screenTimePage_) screenTimePage_->Close();
    screenTimePage_.reset();
    gameModePage_.reset();
    if (contextMenuPage_) contextMenuPage_->Close();
    contextMenuPage_.reset();
    generalPage_.reset();
    personalizationPage_.reset();
    desktopPage_.reset();
    dockPage_.reset();
    if (statusBarPage_) statusBarPage_->Close();
    statusBarPage_.reset();
    if (desktopStylePage_) desktopStylePage_->Close();
    desktopStylePage_.reset();
    animationPage_.reset();
    runtimeModulesPage_.reset();
    homeAboutPage_.reset();
    pageLayoutPage_.reset();
    largeIconPage_.reset();
    iconAppearancePage_.reset();
    iconLibraryPage_.reset();
    widgetSettingsPage_.reset();
    widgetsPage_.reset();
    backupDataPage_.reset();
    searchResults_.clear();
    breadcrumbRoutes_.clear();
    focusTargets_.clear();
    renderedPageRoute_.reset();
}

void SettingsShell::SetLocalizer(LocalizeCallback localizer)
{
    localizer_ = std::move(localizer);
    RefreshLocalizedText();
}

void SettingsShell::RefreshLocalizedText()
{
    if (closed_)
        return;

    const auto setNavigationLabel = [](const muxc::NavigationViewItem& item, const std::wstring& value) {
        muxc::TextBlock text;
        text.Text(value);
        text.TextWrapping(mux::TextWrapping::NoWrap);
        text.TextTrimming(mux::TextTrimming::CharacterEllipsis);
        text.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        item.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        item.Content(text);
        muxa::AutomationProperties::SetName(item, value);
        muxc::ToolTipService::SetToolTip(item, winrt::box_value(value));
    };
    setNavigationLabel(DesktopOrganizationItem(), Localize("settings.nav.group.organization"));
    setNavigationLabel(DesktopLayoutItem(), Localize("settings.nav.group.layout"));
    setNavigationLabel(PersonalizationItem(), Localize("settings.nav.group.appearanceInteraction"));
    for (const auto page : {SettingsPage::General, SettingsPage::QuickNavigation,
        SettingsPage::DesktopStyle, SettingsPage::AnimationPerformance, SettingsPage::Calendar,
        SettingsPage::ScreenTime, SettingsPage::GameMode,
        SettingsPage::ContextMenu, SettingsPage::AppearanceTheme, SettingsPage::ThemeManager, SettingsPage::IconLibrary,
        SettingsPage::AppearanceDesktopIcons, SettingsPage::AppearanceIconBeautification,
        SettingsPage::WidgetBehavior, SettingsPage::Desktop, SettingsPage::DesktopPages,
        SettingsPage::DesktopCategories, SettingsPage::Dock, SettingsPage::StatusBar, SettingsPage::Taskbar})
        setNavigationLabel(NavigationItemForPage(page), Localize(snowdesktop::SettingsPageTitleKey(page)));
    setNavigationLabel(ModsItem(), Localize("app.widget.mod_group"));
    setNavigationLabel(WidgetsItem(), Localize(snowdesktop::SettingsPageTitleKey(SettingsPage::Widgets)));
    setNavigationLabel(BackupItem(), Localize(snowdesktop::SettingsPageTitleKey(SettingsPage::BackupAndData)));
    setNavigationLabel(AdvancedSettingsItem(), Localize("modules.advanced"));
    setNavigationLabel(DesktopContentStorageItem(), Localize(snowdesktop::SettingsPageTitleKey(SettingsPage::DesktopContentStorage)));
    setNavigationLabel(RuntimeModulesItem(), Localize("modules.title"));
    setNavigationLabel(DiagnosticLogsItem(), Localize(snowdesktop::SettingsPageTitleKey(SettingsPage::DiagnosticLogs)));
    setNavigationLabel(AgentOperationsItem(), Localize("settings.agentOperations.title"));
    setNavigationLabel(AboutItem(), Localize("app.settings.about"));
    setNavigationLabel(DeveloperItem(), Localize("app.settings.widgets_developer_tools"));
    RenderAgentSkillUpdateBadge();
    setNavigationLabel(DebugItem(), Localize("app.settings.debug"));
    SettingsSearchBox().PlaceholderText(
        Localize("settings.search.placeholder"));
    CancelOperationButton().Content(
        winrt::box_value(Localize("settings.progress.cancel")));
    IntegratedTitleBarText().Text(Localize("app.settings.title"));

    muxa::AutomationProperties::SetName(
        NavigationRoot(), Localize("settings.shell.title"));
    muxa::AutomationProperties::SetName(
        SettingsSearchBox(), Localize("settings.search.placeholder"));
    muxa::AutomationProperties::SetName(
        CompactSearchButton(), Localize("settings.search.placeholder"));
    muxc::ToolTipService::SetToolTip(
        CompactSearchButton(),
        winrt::box_value(Localize("settings.search.placeholder")));

    ApplyNavigationIcons();

    if (generalPage_)
        generalPage_->RefreshLocalizedText();
    if (calendarPage_) calendarPage_->RefreshLocalizedText();
    if (screenTimePage_) screenTimePage_->RefreshLocalizedText();
    if (gameModePage_) gameModePage_->RefreshText();
    if (contextMenuPage_) contextMenuPage_->RefreshLocalizedText();
    if (personalizationPage_)
        personalizationPage_->RefreshLocalizedText();
    if (desktopPage_)
        desktopPage_->RefreshLocalizedText();
    if (dockPage_)
        dockPage_->RefreshLocalizedText();
    if (statusBarPage_) statusBarPage_->RefreshLocalizedText();
    if (desktopStylePage_) desktopStylePage_->RefreshLocalizedText();
    if (animationPage_)
        animationPage_->RefreshLocalizedText();
    if (homeAboutPage_)
        homeAboutPage_->RefreshLocalizedText();
    if (pageLayoutPage_)
        pageLayoutPage_->RefreshLocalizedText();
    if (largeIconPage_) largeIconPage_->RefreshLocalizedText();
    if (iconAppearancePage_) iconAppearancePage_->RefreshLocalizedText();
    if (iconLibraryPage_) iconLibraryPage_->RefreshLocalizedText();
    if (widgetSettingsPage_)
        widgetSettingsPage_->RefreshLocalizedText();
    if (widgetsPage_)
        widgetsPage_->RefreshLocalizedText();
    if (backupDataPage_)
        backupDataPage_->RefreshLocalizedText();
    RenderRoute(true, false);
    if (!searchResults_.empty())
    {
        auto results = searchResults_;
        (void)SetSearchResults(
            std::move(results), navigation_.Generation(), searchRequestId_);
    }
}

void SettingsShell::RefreshRuntimeState() noexcept
{
    if (closed_ || ownerThreadId_ != GetCurrentThreadId())
        return;
    if (generalPage_)
        generalPage_->RefreshRuntimeState();
}

void SettingsShell::SetSystemBackdropActive(bool active) noexcept
{
    if (closed_ || ownerThreadId_ != GetCurrentThreadId())
        return;

    try
    {
        if (active)
        {
            // The DesktopWindowXamlSource owns the material. Any opaque root
            // brush would cover it completely.
            ShellRoot().Background(muxm::Brush{nullptr});
            return;
        }

        // Re-resolve the theme resource when possible so Windows 10 and high
        // contrast changes get the current solid color rather than a stale
        // brush cached at shell construction.
        muxm::Brush fallback = solidFallbackBackground_;
        if (const auto application = mux::Application::Current())
        {
            if (const auto resource = application.Resources().TryLookup(
                    winrt::box_value(
                        L"ApplicationPageBackgroundThemeBrush")))
            {
                if (const auto brush = resource.try_as<muxm::Brush>())
                    fallback = brush;
            }
        }
        if (!fallback)
            fallback = CreateSystemWindowFallbackBrush();
        ShellRoot().Background(fallback);
    }
    catch (...)
    {
        // Backdrop decoration must never make the settings session unusable.
        try
        {
            ShellRoot().Background(solidFallbackBackground_);
        }
        catch (...)
        {
        }
    }
}

void SettingsShell::SetActualThemeChangedCallback(
    ActualThemeChangedCallback callback)
{
    if (closed_ || ownerThreadId_ != GetCurrentThreadId())
        return;

    actualThemeChanged_ = std::move(callback);
    NotifyActualThemeChanged();
}

void SettingsShell::SetIntegratedTitleBarInsets(
    double leftInset, double rightInset)
{
    if (closed_ || ownerThreadId_ != GetCurrentThreadId())
        return;

    leftInset = std::max(0.0, leftInset);
    rightInset = std::max(0.0, rightInset);
    if (leftInset != integratedTitleBarLeftInset_)
    {
        integratedTitleBarLeftInset_ = leftInset;
        TitleBarLeftInsetColumn().Width(
            mux::GridLength{leftInset, mux::GridUnitType::Pixel});
    }
    if (rightInset != integratedTitleBarRightInset_)
    {
        integratedTitleBarRightInset_ = rightInset;
        TitleBarRightInsetColumn().Width(
            mux::GridLength{rightInset, mux::GridUnitType::Pixel});
    }
}

void SettingsShell::NotifyActualThemeChanged() noexcept
{
    if (closed_ || ownerThreadId_ != GetCurrentThreadId())
        return;

    const ActualThemeChangedCallback callback = actualThemeChanged_;
    if (!callback)
        return;

    try
    {
        callback(ShellRoot().ActualTheme() == mux::ElementTheme::Dark);
    }
    catch (...)
    {
        // Theme notification is presentation-only and must not unwind through
        // the XAML event dispatcher or window initialization.
    }
}

void SettingsShell::SetRouteRequestedCallback(
    RouteRequestedCallback callback)
{
    routeRequested_ = std::move(callback);
}

void SettingsShell::SetSearchRequestedCallback(
    SearchRequestedCallback callback)
{
    searchRequested_ = std::move(callback);
}

void SettingsShell::SetCancelOperationCallback(
    CancelOperationCallback callback)
{
    cancelOperation_ = std::move(callback);
}

void SettingsShell::SetCalendarPageActions(snowdesktop::winui::CalendarPageActions actions)
{
    calendarPageActions_ = std::move(actions);
    if (calendarPage_) calendarPage_->SetActions(calendarPageActions_);
}

void SettingsShell::SetScreenTimePageActions(
    snowdesktop::winui::ScreenTimePageActions actions)
{
    screenTimePageActions_ = std::move(actions);
    if (screenTimePage_) screenTimePage_->SetActions(screenTimePageActions_);
}

void SettingsShell::SetGeneralPageActions(
    snowdesktop::winui::GeneralPageActions actions)
{
    actions.navigate = [this](const SettingsRoute& route) { RequestRoute(route); };
    generalPageActions_ = std::move(actions);
    if (gameModePage_) gameModePage_->SetActions(dockPageActions_, generalPageActions_);
    if (generalPage_)
        generalPage_->SetActions(generalPageActions_);
}

// Several presenters on the same page query the same library while applying
// and activating one snapshot. Never carry that read across navigation turns.
struct SettingsShell::ThemeReadPass
{
    SettingsShell& shell;
    ThemeReadPass* previous;
    std::uint64_t generation;
    bool invalidated = false;
    std::optional<snowdesktop::winui::ThemeLibraryResult> result;

    ThemeReadPass(SettingsShell& owner, std::uint64_t session)
        : shell(owner), previous(owner.themeReadPass_), generation(session)
    {
        shell.themeReadPass_ = this;
    }
    ~ThemeReadPass() { shell.themeReadPass_ = previous; }
};

snowdesktop::winui::ThemeLibraryAction SettingsShell::ShareThemeRead(
    snowdesktop::winui::ThemeLibraryAction action)
{
    using namespace snowdesktop::winui;
    if (!action) return {};
    return [weak = get_weak(), action = std::move(action)](
        std::uint64_t generation, const ThemeLibraryRequest& request) {
        const auto self = weak.get();
        if (!self || self->closed_) return ThemeLibraryResult{};
        auto* pass = self->themeReadPass_;
        if (request.command != ThemeLibraryCommand::Refresh)
        {
            // A write may deliver a nested snapshot before the outer read returns.
            for (; pass; pass = pass->previous) pass->invalidated = true;
            return action(generation, request);
        }
        if (!pass || pass->invalidated || generation != pass->generation) return action(generation, request);
        if (pass->result) return *pass->result;
        auto result = action(generation, request);
        if (result.succeeded) pass->result = result;
        return result;
    };
}

void SettingsShell::SetPersonalizationPageActions(
    snowdesktop::winui::PersonalizationPageActions actions)
{
    actions.themeLibrary = ShareThemeRead(std::move(actions.themeLibrary));
    personalizationPageActions_ = std::move(actions);
    if (personalizationPage_)
        personalizationPage_->SetActions(personalizationPageActions_);
    if (contextMenuPage_) contextMenuPage_->SetActions(personalizationPageActions_);
}

void SettingsShell::SetDesktopPageActions(
    snowdesktop::winui::DesktopPageActions actions)
{
    actions.themeLibrary = ShareThemeRead(std::move(actions.themeLibrary));
    desktopPageActions_ = std::move(actions);
    if (desktopPage_)
        desktopPage_->SetActions(desktopPageActions_);
}

void SettingsShell::SetDockPageActions(
    snowdesktop::winui::DockPageActions actions)
{
    actions.themeLibrary = ShareThemeRead(std::move(actions.themeLibrary));
    actions.iconLibrary = iconLibraryAction_;
    actions.editIconAppearance = [this](std::wstring target) {
        auto route = snowdesktop::SettingsRoute::ForPage(snowdesktop::SettingsPage::AppearanceIconBeautification);
        route.itemKey = std::move(target); (void)Navigate(route, true);
    };
    dockPageActions_ = std::move(actions);
    if (gameModePage_) gameModePage_->SetActions(dockPageActions_, generalPageActions_);
    if (statusBarPage_) statusBarPage_->SetActions(dockPageActions_);
    if (desktopStylePage_) desktopStylePage_->SetActions(dockPageActions_);
    if (dockPage_)
        dockPage_->SetActions(dockPageActions_);
    if (animationPage_)
        animationPage_->SetActions(dockPageActions_);
}

void SettingsShell::SetHomeAboutPageActions(
    snowdesktop::winui::HomeAboutPageActions actions)
{
    homeAboutPageActions_ = std::move(actions);
    if (homeAboutPage_)
        homeAboutPage_->SetActions(homeAboutPageActions_);
}

void SettingsShell::SetPageLayoutPageActions(
    snowdesktop::winui::PageLayoutPageActions actions)
{
    pageLayoutPageActions_ = std::move(actions);
    if (pageLayoutPage_)
        pageLayoutPage_->SetActions(pageLayoutPageActions_);
}

void SettingsShell::SetIconAppearanceAction(snowdesktop::IconAppearanceAction action)
{
    iconAppearanceAction_ = std::move(action);
    dockPageActions_.editIconAppearance = [this](std::wstring target) {
        auto route = snowdesktop::SettingsRoute::ForPage(snowdesktop::SettingsPage::AppearanceIconBeautification);
        route.itemKey = std::move(target); (void)Navigate(route, true);
    };
    if (dockPage_) dockPage_->SetActions(dockPageActions_);
}
void SettingsShell::OpenRequestedIconAppearance()
{
    if (sessionActive_ && iconAppearancePage_ && navigation_.Route().page == snowdesktop::SettingsPage::AppearanceIconBeautification)
        iconAppearancePage_->Activate(navigation_.Route().itemKey);
}

void SettingsShell::SetIconLibraryAction(snowdesktop::IconLibraryAction action)
{
    iconLibraryAction_ = std::move(action);
    dockPageActions_.iconLibrary = iconLibraryAction_;
    if (dockPage_) dockPage_->SetActions(dockPageActions_);
}

void SettingsShell::SetLargeIconSettingsAction(snowdesktop::LargeIconSettingsAction action)
{
    largeIconSettingsAction_ = std::move(action);
}

bool SettingsShell::ApplyHomeAboutStatusPatch(
    const snowdesktop::settings::HomeAboutStatusPatch& patch)
{
    if (generalPage_) generalPage_->ApplyOnboardingStatus(patch);
    const bool applied = homeAboutPage_ && homeAboutPage_->ApplyStatusPatch(patch);
    return generalPage_ || applied;
}

const snowdesktop::widget_runtime::WidgetInstanceSettingsPage* SettingsShell::ModPageFor(std::wstring_view id) const
{
    for (const auto& page : modPages_)
        if (page.id == id) return &page;
    return nullptr;
}

void SettingsShell::SetModPages(const std::vector<snowdesktop::widget_runtime::WidgetInstanceSettingsPage>& pages)
{
    auto children = ModsItem().MenuItems();
    children.Clear();
    modPages_ = pages;
    for (const auto& page : modPages_)
    {
        if (!page.inNavigation) continue;
        muxc::NavigationViewItem child;
        child.Name(winrt::hstring(L"Extension_" + page.icon));
        child.Tag(winrt::box_value(winrt::hstring(page.id)));
        child.Content(winrt::box_value(winrt::hstring(page.title)));
        children.Append(child);
    }
    navigationIconsHighContrast_.reset();
    ApplyNavigationIcons();
    ModsItem().Visibility(children.Size() == 0 ? mux::Visibility::Collapsed : mux::Visibility::Visible);
}

void SettingsShell::SetWidgetSettingsService(
    snowdesktop::widget_runtime::IWidgetSettingsService* service) noexcept
{
    if (closed_)
        return;
    try
    {
        if (widgetSettingsService_ == service)
        {
            if (sessionActive_ &&
                navigation_.Route().page == SettingsPage::WidgetSettings &&
                EnsureWidgetSettingsPresenter())
            {
                renderedPageRoute_.reset();
                RenderPageCards(true);
                ScheduleFocus();
            }
            return;
        }
        if (widgetSettingsService_)
            widgetSettingsService_->SetEventCallbacks({}, {});
        if (widgetSettingsPage_)
        {
            widgetSettingsPage_->Deactivate();
            widgetSettingsPage_->Close();
            widgetSettingsPage_.reset();
        }

        widgetSettingsService_ = service;
        if (widgetSettingsService_ && sessionActive_ &&
            navigation_.Route().page == SettingsPage::WidgetSettings &&
            EnsureWidgetSettingsPresenter())
        {
            renderedPageRoute_.reset();
            RenderPageCards(true);
            ScheduleFocus();
        }
    }
    catch (...)
    {
        try
        {
            if (widgetSettingsService_)
                widgetSettingsService_->SetEventCallbacks({}, {});
        }
        catch (...)
        {
        }
        widgetSettingsPage_.reset();
    }
}

bool SettingsShell::EnsureWidgetSettingsPresenter() noexcept
{
    if (widgetSettingsPage_)
        return true;
    if (!widgetSettingsService_)
        return false;
    try
    {
        widgetSettingsPage_ = std::make_unique<
            snowdesktop::winui::WidgetSettingsPresenter>(
                *widgetSettingsService_,
                [this](std::string_view key) { return Localize(key); },
                Resources().Lookup(
                    winrt::box_value(L"SettingsShellCardStyle"))
                    .as<mux::Style>());

        snowdesktop::winui::WidgetSettingsPresenterCallbacks callbacks;
        callbacks.nameChanged = [this] {
            if (!closed_ && navigation_.Route().page == SettingsPage::WidgetSettings) RenderPageHeading();
        };
        callbacks.openPackagePermissions = [weak = get_weak()](std::wstring packageId) {
            if (const auto shell = weak.get(); shell && !shell->closed_ && !packageId.empty())
            {
                auto route = SettingsRoute::ForPage(SettingsPage::Widgets, "widgets.permissions");
                route.itemKey = std::move(packageId);
                shell->RequestRoute(route);
            }
        };
        callbacks.requestValuePermission = [weak = get_weak()](
            snowdesktop::widget_runtime::WidgetSettingMutationGuard guard, std::string key,
            snowdesktop::widget_runtime::InteractionValue value) {
            const auto shell = weak.get();
            if (!shell || shell->closed_ || !shell->widgetSettingsService_ || shell->activeDialog_)
                return;
            auto* service = shell->widgetSettingsService_;
            const auto generation = shell->navigation_.Generation();
            const auto review = service->ReviewValuePermission(guard, key, value);
            if (!review)
            {
                (void)shell->ShowInfoForGeneration(generation, SettingsShellInfoSeverity::Error,
                    shell->Localize("settings.status.error"), shell->Localize("settings.widget.saveFailed"));
                return;
            }
            snowdesktop::winui::WidgetPermissionEditorRequest editor;
            editor.packageName = winrt::to_hstring(review->packageName).c_str();
            editor.author = winrt::to_hstring(review->author).c_str();
            editor.version = winrt::to_hstring(review->version).c_str();
            editor.sourceId = winrt::to_hstring(review->sourceId).c_str();
            editor.sourceExternalItemId = winrt::to_hstring(review->sourceExternalItemId).c_str();
            for (const auto& helper : review->nativeHelpers)
                editor.nativeHelpers.push_back({{}, winrt::to_hstring(helper.path).c_str(),
                    winrt::to_hstring(helper.sha256).c_str(), winrt::to_hstring(helper.purpose).c_str(),
                    winrt::to_hstring(helper.operations).c_str(), winrt::to_hstring(helper.reason).c_str(),
                    winrt::to_hstring(helper.denied).c_str()});
            for (const auto& domain : review->networkDomains)
                editor.declaredNetworkDomains.emplace_back(winrt::to_hstring(domain).c_str());
            snowdesktop::winui::WidgetPermissionSnapshot permission;
            permission.id = winrt::to_hstring(review->permission).c_str();
            if (const auto label = snowdesktop::widget::WidgetPermissionLabelLocalizationKey(review->permission))
                permission.labelKey = label;
            permission.granted = review->permission != "native.execute";
            editor.permissions.push_back(permission);
            shell->ShowWidgetPermissionEditorAsync(generation, shell->navigation_.Route(), std::move(editor),
                [weak, service, generation, guard = std::move(guard), key = std::move(key),
                 value = std::move(value), id = std::move(permission.id), identity = review->identity](auto answer) {
                    const auto activeShell = weak.get();
                    if (!activeShell || activeShell->closed_ || activeShell->widgetSettingsService_ != service ||
                        answer.action != snowdesktop::winui::WidgetPermissionEditorAction::Apply ||
                        std::ranges::find(answer.grantedPermissions, id) == answer.grantedPermissions.end())
                        return;
                    const auto result = service->SetWithPermission(guard, key, value, identity, answer.nativeAcknowledged);
                    if (!result.Succeeded())
                        (void)activeShell->ShowInfoForGeneration(generation, SettingsShellInfoSeverity::Error,
                            activeShell->Localize("settings.status.error"), activeShell->Localize("settings.widget.saveFailed"));
                });
        };
        callbacks.mutationCompleted =
            [this](std::string,
                   snowdesktop::widget_runtime::WidgetSettingMutationResult
                       result) {
                if (closed_ || result.Succeeded() ||
                    result.status == snowdesktop::widget_runtime::
                        WidgetSettingMutationStatus::Cancelled ||
                    result.status == snowdesktop::widget_runtime::
                        WidgetSettingMutationStatus::InvalidValue)
                    return;
                std::wstring message;
                if (!result.message.empty())
                    message = winrt::to_hstring(result.message).c_str();
                if (message.empty())
                    message = Localize("settings.widget.saveFailed");
                (void)ShowInfoForGeneration(
                    navigation_.Generation(),
                    SettingsShellInfoSeverity::Error,
                    Localize("settings.status.error"),
                    std::move(message));
            };
        callbacks.diagnostic =
            [](std::wstring widgetId, std::string settingKey,
               std::string diagnosticCode) {
                std::wstring message = L"SnowDesktop widget settings: ";
                message += widgetId;
                message += L" / ";
                message += winrt::to_hstring(settingKey).c_str();
                message += L" / ";
                message += winrt::to_hstring(diagnosticCode).c_str();
                message += L"\n";
                OutputDebugStringW(message.c_str());
            };
        widgetSettingsPage_->SetCallbacks(std::move(callbacks));
        auto dispatchers = widgetSettingsPage_->EventDispatchers();
        widgetSettingsService_->SetEventCallbacks(
            std::move(dispatchers.snapshotChanged),
            std::move(dispatchers.searchCompleted));

        const auto& route = navigation_.Route();
        if (route.page == SettingsPage::WidgetSettings)
        {
            if (const auto snapshot = widgetSettingsService_->Snapshot(
                    route.widgetInstanceId))
            {
                (void)widgetSettingsPage_->ApplySnapshot(*snapshot);
            }
        }
        return true;
    }
    catch (...)
    {
        try
        {
            widgetSettingsService_->SetEventCallbacks({}, {});
        }
        catch (...)
        {
        }
        widgetSettingsPage_.reset();
        return false;
    }
}

bool SettingsShell::ApplyWidgetSettingsSnapshot(
    const snowdesktop::widget_runtime::WidgetSettingsSnapshot& snapshot)
{
    if (closed_ || ownerThreadId_ != GetCurrentThreadId() ||
        !widgetSettingsPage_ ||
        navigation_.Route().page != SettingsPage::WidgetSettings ||
        navigation_.Route().widgetInstanceId != snapshot.widgetId)
    {
        return false;
    }

    // Creating the presenter for a newly reopened session binds the current
    // service snapshot immediately so its controls exist before rendering.
    // The host then submits that same authoritative snapshot to complete the
    // route transaction. Treat that exact replay as an idempotent success;
    // older or otherwise rejected publications must still fail.
    const bool alreadyApplied =
        widgetSettingsPage_->WidgetId() == snapshot.widgetId &&
        widgetSettingsPage_->Generation() == snapshot.generation &&
        widgetSettingsPage_->Revision() == snapshot.revision;
    if (!alreadyApplied && !widgetSettingsPage_->ApplySnapshot(snapshot))
        return false;

    unavailableWidgetSettings_.reset();
    renderedPageRoute_.reset();
    RenderPageHeading();
    RenderPageCards(true);
    ScheduleFocus();
    return true;
}

bool SettingsShell::HasUnavailableWidgetSettings() const noexcept
{
    const auto& route = navigation_.Route();
    return unavailableWidgetSettings_ && route.page == SettingsPage::WidgetSettings &&
        route.widgetInstanceId == unavailableWidgetSettings_->instanceId;
}

void SettingsShell::ShowUnavailableWidgetSettings(std::wstring instanceId,
    std::optional<snowdesktop::winui::WidgetSettingsRuntimeStatus> status,
    std::function<void(snowdesktop::widget_runtime::WidgetHostAction)> recover)
{
    const auto& route = navigation_.Route();
    if (closed_ || ownerThreadId_ != GetCurrentThreadId() ||
        route.page != SettingsPage::WidgetSettings || route.widgetInstanceId != instanceId)
        return;

    if (widgetSettingsPage_)
        widgetSettingsPage_->Deactivate();
    unavailableWidgetSettings_ = UnavailableWidgetSettings{
        std::move(instanceId), std::move(status), std::move(recover)};
    RenderPageHeading();
    RenderPageCards(true);
}

mux::UIElement SettingsShell::RenderUnavailableWidgetSettings()
{
    using namespace snowdesktop::widget_runtime;
    const auto& status = unavailableWidgetSettings_->status;
    const auto kind = status ? status->kind : WidgetHostStateKind::Ready;
    const auto text = WidgetHostPlaceholderTextFor(kind,
        status ? status->imageQuota : PackageImageQuota::None);
    const auto nativeAction = HostActionFor(kind);
    const bool updateRequired = nativeAction == WidgetHostAction::ShowHostRequirements;
    const auto action = updateRequired || nativeAction == WidgetHostAction::RequestPermission ||
        nativeAction == WidgetHostAction::OpenPackageSource
        ? nativeAction : WidgetHostAction::Reload;
    const auto button = updateRequired ? "settings.about.version" :
        action == WidgetHostAction::RequestPermission
        ? "app.widget.placeholder.reauthorize"
        : action == WidgetHostAction::OpenPackageSource
            ? "settings.nav.widgets" : "app.widget.placeholder.reload";

    muxc::InfoBar problem;
    problem.IsClosable(false);
    problem.Severity(muxc::InfoBarSeverity::Warning);
    problem.Title(Localize(text.title));
    if (*text.message)
        problem.Message(Localize(text.message));
    if (updateRequired || action == WidgetHostAction::OpenPackageSource || unavailableWidgetSettings_->recover)
    {
        muxc::Button fix;
        fix.Content(winrt::box_value(Localize(button)));
        muxa::AutomationProperties::SetAutomationId(fix, L"WidgetSettingsRecovery");
        fix.Click([weak = get_weak(), action,
                    instanceId = unavailableWidgetSettings_->instanceId](
                       const auto&, const auto&) {
            const auto self = weak.get();
            if (!self || self->closed_ || !self->HasUnavailableWidgetSettings() ||
                self->navigation_.Route().widgetInstanceId != instanceId)
                return;
            if (action == WidgetHostAction::ShowHostRequirements)
                self->RequestRoute(SettingsRoute::ForPage(SettingsPage::About));
            else if (action == WidgetHostAction::OpenPackageSource)
                self->RequestRoute(SettingsRoute::ForPage(SettingsPage::Widgets));
            else if (auto recover = self->unavailableWidgetSettings_->recover)
                recover(action);
        });
        problem.ActionButton(fix);
    }
    problem.IsOpen(true);
    return problem;
}

void SettingsShell::SetWidgetsPageActions(
    snowdesktop::winui::WidgetsPageActions actions)
{
    widgetsPageActions_ = std::move(actions);
    if (widgetsPage_)
        widgetsPage_->SetActions(widgetsPageActions_);
}

bool SettingsShell::ApplyWidgetsPageSnapshot(
    const snowdesktop::winui::WidgetsPageSnapshot& snapshot)
{
    const bool applied = !closed_ && ownerThreadId_ == GetCurrentThreadId() &&
        widgetsPage_ &&
        IsWidgetsBackendPage(navigation_.Route().page) &&
        navigation_.Generation() == snapshot.generation &&
        widgetsPage_->ApplySnapshot(snapshot);
    if (!applied)
        return false;

    const bool updateAvailable = std::any_of(
        snapshot.agentSkills.begin(), snapshot.agentSkills.end(),
        [](const auto& skill) {
            return skill.selected && skill.state ==
                snowdesktop::winui::WidgetAgentSkillInstallState::
                    UpdateAvailable;
        });
    SetAgentSkillUpdateAvailable(updateAvailable);
    SetControlSkillUpdateAvailable(std::any_of(snapshot.controlAgentSkills.begin(), snapshot.controlAgentSkills.end(),
        [](const auto& skill) { return skill.state == snowdesktop::winui::WidgetAgentSkillInstallState::UpdateAvailable; }));
    // The first package publication can arrive after route/layout focus.
    if (navigation_.Route().page == SettingsPage::Widgets &&
        navigation_.Route().focusId == "widgets.permissions" && !navigation_.Route().itemKey.empty())
        ScheduleFocus();
    return true;
}

void SettingsShell::SetBackupDataPageActions(
    snowdesktop::winui::BackupDataPageActions actions)
{
    backupDataPageActions_ = std::move(actions);
    if (backupDataPage_)
        backupDataPage_->SetActions(backupDataPageActions_);
}

bool SettingsShell::ApplyBackupDataPageSnapshot(
    const snowdesktop::winui::BackupDataPageSnapshot& snapshot)
{
    return !closed_ && ownerThreadId_ == GetCurrentThreadId() &&
        backupDataPage_ &&
        navigation_.Route().page == SettingsPage::BackupAndData &&
        navigation_.Generation() == snapshot.generation &&
        backupDataPage_->ApplySnapshot(snapshot);
}

bool SettingsShell::IsHotkeyCaptureActive() const noexcept
{
    return (generalPage_ && generalPage_->IsHotkeyCaptureActive()) ||
        (gameModePage_ && gameModePage_->IsHotkeyCaptureActive()) ||
        (homeAboutPage_ && homeAboutPage_->IsHotkeyCaptureActive());
}

void SettingsShell::CaptureRegisteredHotkey(
    UINT modifiers,
    UINT virtualKey)
{
    if (generalPage_)
        generalPage_->CaptureRegisteredHotkey(modifiers, virtualKey);
    if (homeAboutPage_)
        homeAboutPage_->CaptureRegisteredHotkey(modifiers, virtualKey);
    if (gameModePage_ && gameModePage_->IsHotkeyCaptureActive())
        gameModePage_->CaptureRegisteredHotkey(modifiers, virtualKey);
}

snowdesktop::widget_runtime::WidgetSettingMutationResult
SettingsShell::FlushPendingWidgetSettings()
{
    using snowdesktop::widget_runtime::WidgetSettingMutationResult;
    using snowdesktop::widget_runtime::WidgetSettingMutationStatus;
    if (closed_)
    {
        return {WidgetSettingMutationStatus::Unavailable,
            navigation_.Generation(), 0, "settingsShellClosed", {}};
    }
    if (!widgetSettingsPage_ || HasUnavailableWidgetSettings() ||
        navigation_.Route().page != SettingsPage::WidgetSettings)
    {
        return {WidgetSettingMutationStatus::Unchanged,
            navigation_.Generation(), 0, {}, {}};
    }
    return widgetSettingsPage_->FlushPendingEdits();
}

void SettingsShell::SuspendInteraction() noexcept
{
    if (closed_)
        return;
    navigationFeedback_.CancelHighlight();
    focusPendingLayout_ = false;
    StopFocusHighlight();
    try
    {
        FocusPrerequisiteInfoBar().IsOpen(false);
        moduleLoadNoticeTimer_.Stop();
        if (generalPage_)
            generalPage_->Deactivate();
        if (personalizationPage_)
            personalizationPage_->Deactivate();
        if (desktopPage_)
            desktopPage_->Deactivate();
        if (dockPage_)
            dockPage_->Deactivate();
        if (gameModePage_) gameModePage_->SetActive(false);
        if (animationPage_)
            animationPage_->Deactivate();
        if (calendarPage_) calendarPage_->Deactivate();
        if (statusBarPage_) statusBarPage_->Deactivate();
        if (desktopStylePage_) desktopStylePage_->Deactivate();
        if (runtimeModulesPage_) runtimeModulesPage_->Deactivate();
        if (contextMenuPage_) contextMenuPage_->Deactivate();
        if (homeAboutPage_)
            homeAboutPage_->Deactivate();
        if (pageLayoutPage_)
            pageLayoutPage_->Deactivate();
        if (largeIconPage_) largeIconPage_->Deactivate();
        if (iconAppearancePage_) iconAppearancePage_->Deactivate();
        if (iconLibraryPage_) iconLibraryPage_->Deactivate();
        if (widgetSettingsPage_)
            widgetSettingsPage_->Deactivate();
        if (widgetsPage_)
            widgetsPage_->Deactivate();
        if (backupDataPage_)
            backupDataPage_->Deactivate();
    }
    catch (...)
    {
    }
}

void SettingsShell::ResumeInteraction() noexcept
{
    if (closed_)
        return;
    try
    {
        ApplyNavigationIcons();
        renderedPageRoute_.reset();
        RenderPageCards(true);
        ScheduleFocus();
    }
    catch (...)
    {
    }
}

bool SettingsShell::TryApplyContentMigration(
    const snowdesktop::SettingsSnapshot& previous,
    const snowdesktop::SettingsSnapshot& next)
{
    // The dispatcher can coalesce progress with a real edit or navigation.
    // Compare against the last rendered publication, not the last one received.
    if (closed_ || ownerThreadId_ != GetCurrentThreadId() ||
        navigation_.Revision() != previous.revision || navigation_.Generation() != previous.generation ||
        previous.generation != next.generation || previous.route != next.route ||
        navigation_.Route() != next.route || previous.sessionActive != next.sessionActive ||
        previous.initialized != next.initialized || previous.domainRevisions != next.domainRevisions ||
        previous.dirtyDomains != next.dirtyDomains || previous.pendingPreviewDomains != next.pendingPreviewDomains ||
        previous.pendingCommitDomains != next.pendingCommitDomains || previous.retryRequired != next.retryRequired ||
        previous.externalReplacementPending != next.externalReplacementPending ||
        previous.lastActionMessage != next.lastActionMessage ||
        previous.desktopContentMigration == next.desktopContentMigration)
        return false;
    if (!navigation_.ApplyControllerUpdate(next.route, next.revision, next.generation)) return false;
    if (generalPage_) generalPage_->ApplyContentMigration(next.desktopContentMigration);
    return true;
}

bool SettingsShell::ApplySnapshot(
    const snowdesktop::SettingsSnapshot& snapshot) noexcept
{
    if (closed_ || ownerThreadId_ != GetCurrentThreadId())
        return false;
    try
    {
        RestoreModuleControls();
        const SettingsRoute previousRoute = navigation_.Route();
        const std::uint64_t previousGeneration = navigation_.Generation();
        runtimeModulePolicy_ = snapshot.values.general.runtimeModules;
        if (!navigation_.ApplyControllerUpdate(
                snapshot.route, snapshot.revision, snapshot.generation))
        {
            return false;
        }
        if (!snapshot.sessionActive || previousGeneration != navigation_.Generation() ||
            previousRoute != navigation_.Route())
            CancelNavigationSelection();
        ThemeReadPass themeRead(*this, snapshot.generation);
        const auto family = snowdesktop::app_fonts::XamlFamily();
        if (const auto current = FontFamily(); !current || current.Source() != family)
            FontFamily(muxm::FontFamily{family});
        sessionActive_ = snapshot.sessionActive;
        if (snapshot.route.page == SettingsPage::WidgetSettings && widgetLocation_ && sessionActive_)
        {
            const auto next = widgetLocation_(snapshot.route.widgetInstanceId, snapshot.route.widgetSurface);
            if (currentLocation_ != next || snapshot.route.widgetInstanceId != previousRoute.widgetInstanceId)
            {
                currentLocation_ = next;
                renderedPageRoute_.reset();
            }
        }
        else currentLocation_ = {};
        RenderConditionalPages();
        if (runtimeModulesPage_) runtimeModulesPage_->ApplySnapshot(snapshot);
        agentOperationsEnabled_ = snapshot.values.general.agentOperationsEnabled;
        showAgentInputBorder_ = snapshot.values.general.showAgentInputBorder;
        if (sessionActive_)
            EnsurePresentersForPage(navigation_.Route().page);
        if (widgetsPage_)
            widgetsPage_->ApplyAgentSettings(agentOperationsEnabled_, showAgentInputBorder_);
        if (runtimeModulesPage_) runtimeModulesPage_->ApplySnapshot(snapshot);
        if (generalPage_)
            generalPage_->ApplySnapshot(snapshot);
        if (calendarPage_) calendarPage_->ApplySnapshot(snapshot);
        screenTimeEnabled_ = snapshot.values.general.screenTimeEnabled;
        if (screenTimePage_) screenTimePage_->ApplySnapshot(snapshot);
        if (gameModePage_) gameModePage_->ApplySnapshot(snapshot);
        if (contextMenuPage_) contextMenuPage_->ApplySnapshot(snapshot);
        if (personalizationPage_)
            personalizationPage_->ApplySnapshot(snapshot);
        if (desktopPage_)
            desktopPage_->ApplySnapshot(snapshot);
        if (iconAppearancePage_) iconAppearancePage_->ApplyGlobalStyle(snapshot.values.desktop.iconBeautify);
        if (dockPage_)
            dockPage_->ApplySnapshot(snapshot);
        if (statusBarPage_) statusBarPage_->ApplySnapshot(snapshot);
        if (desktopStylePage_) desktopStylePage_->ApplySnapshot(snapshot);
        if (animationPage_)
            animationPage_->ApplySnapshot(snapshot);
        if (homeAboutPage_)
            homeAboutPage_->ApplySnapshot(snapshot);
        const bool routeChanged = previousRoute != navigation_.Route();
        const bool generationChanged =
            previousGeneration != navigation_.Generation();
        if (routeChanged || generationChanged)
            ClearInfo();
        if (routeChanged || generationChanged || !renderedPageRoute_)
            RenderRoute(false, true);
        ApplyModuleRestrictions();
        RenderControllerStatus(snapshot);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

bool SettingsShell::Navigate(
    const SettingsRoute& route,
    bool notifyHost) noexcept
{
    if (closed_ || ownerThreadId_ != GetCurrentThreadId())
        return false;
    try
    {
        CancelNavigationSelection();
        const SettingsRoute canonicalRoute =
            CanonicalizeSettingsRoute(route);
        const bool repeatedRoute = navigation_.Route() == canonicalRoute;
        if (notifyHost && routeRequested_)
        {
            // The host synchronously validates and commits the route before
            // the shell renders it. This is essential for component routes:
            // their instance and declarative settings snapshot must exist
            // before the presenter becomes active.
            routeRequested_(canonicalRoute);
            if (navigation_.Route() == canonicalRoute)
            {
                if (repeatedRoute)
                {
                    navigationFeedback_.Restart();
                    StopFocusHighlight();
                    FocusPrerequisiteInfoBar().IsOpen(false);
                    RenderRoute();
                }
                return true;
            }
            RenderRoute();
            return false;
        }

        const bool changed = navigation_.Navigate(canonicalRoute);
        if (changed)
            RenderRoute();
        else if (navigation_.IsRouteAvailable(canonicalRoute) &&
                 navigation_.Route() == canonicalRoute)
        {
            navigationFeedback_.Restart();
            StopFocusHighlight();
            FocusPrerequisiteInfoBar().IsOpen(false);
            RenderRoute();
        }
        else
            return false;

        return true;
    }
    catch (...)
    {
        return false;
    }
}

SettingsRoute SettingsShell::CurrentRoute() const
{
    return navigation_.Route();
}

std::uint64_t SettingsShell::CurrentGeneration() const noexcept
{
    return navigation_.Generation();
}

std::uint64_t SettingsShell::CurrentRevision() const noexcept
{
    return navigation_.Revision();
}

void SettingsShell::SetDebugPageVisible(bool visible)
{
    const auto replacement = navigation_.SetVisibility({visible});
    RenderConditionalPages();
    if (!searchResults_.empty())
    {
        auto visibleResults = searchResults_;
        (void)SetSearchResults(std::move(visibleResults),
            navigation_.Generation(), searchRequestId_);
    }
    if (replacement)
    {
        RenderRoute();
        if (routeRequested_)
            routeRequested_(*replacement);
    }
}

void SettingsShell::SetControlSkillUpdateAvailable(bool available)
{
    if (closed_ || ownerThreadId_ != GetCurrentThreadId() || controlSkillUpdateAvailable_ == available) return;
    controlSkillUpdateAvailable_ = available;
    RenderAgentSkillUpdateBadge();
}

void SettingsShell::SetAgentSkillUpdateAvailable(bool available)
{
    if (closed_ || ownerThreadId_ != GetCurrentThreadId() ||
        agentSkillUpdateAvailable_ == available)
    {
        return;
    }
    agentSkillUpdateAvailable_ = available;
    RenderAgentSkillUpdateBadge();
}

void SettingsShell::ShowSearchSuggestions()
{
    const auto box = SettingsSearchBox();
    const auto popup = SearchPopup();
    if (!searchFocused_ || searchResults_.empty() || box.Text().empty())
    {
        popup.IsOpen(false);
        return;
    }
    const auto root = ShellRoot();
    const auto origin = box.TransformToVisual(root).TransformPoint({ 0, 0 });
    const double top = box.ActualHeight() + 4;
    const double available = root.ActualWidth() - origin.X - 12;
    const double height = root.ActualHeight() - origin.Y - top - 20;
    if (available <= 10 || height <= 0)
    {
        popup.IsOpen(false);
        return;
    }
    popup.VerticalOffset(top);
    SearchSuggestions().Width((std::min)(440.0, available - 10.0));
    SearchSuggestions().MaxHeight((std::min)(400.0, height));
    popup.IsOpen(true);
}

bool SettingsShell::SetSearchResults(
    std::vector<snowdesktop::SettingsSearchResult> results,
    std::uint64_t generation,
    std::uint64_t requestId) noexcept
{
    if (closed_ || ownerThreadId_ != GetCurrentThreadId() ||
        generation != navigation_.Generation() ||
        requestId != searchRequestId_)
    {
        return false;
    }

    try
    {
        updatingSearch_ = true;
        std::erase_if(results, [this](const auto& result) {
            return !navigation_.IsRouteAvailable(result.route);
        });
        searchResults_ = std::move(results);
        searchItems_.Clear();
        for (const auto& result : searchResults_)
            searchItems_.Append(SearchSuggestion(result,
                result.DisplayContext(Localize(result.TypeKey()))));
        SearchSuggestions().SelectedIndex(-1);
        ShowSearchSuggestions();
        updatingSearch_ = false;
        return true;
    }
    catch (...)
    {
        updatingSearch_ = false;
        return false;
    }
}

void SettingsShell::ClearSearch()
{
    if (closed_)
        return;
    updatingSearch_ = true;
    ++searchRequestId_;
    searchResults_.clear();
    if (searchItems_)
        searchItems_.Clear();
    SettingsSearchBox().Text(L"");
    SearchPopup().IsOpen(false);
    updatingSearch_ = false;
}

std::uint64_t SettingsShell::CurrentSearchRequestId() const noexcept
{
    return searchRequestId_;
}

void SettingsShell::RegisterFocusTarget(
    std::string focusId,
    const mux::FrameworkElement& element)
{
    if (focusId.empty() || !element)
        return;
    focusTargets_.insert_or_assign(
        std::move(focusId), winrt::make_weak(element));
}

void SettingsShell::UnregisterFocusTarget(std::string_view focusId)
{
    focusTargets_.erase(std::string(focusId));
}

bool SettingsShell::ShowInfoForGeneration(
    std::uint64_t generation,
    SettingsShellInfoSeverity severity,
    std::wstring title,
    std::wstring message,
    bool closable) noexcept
{
    if (closed_ || generation != navigation_.Generation())
        return false;
    try
    {
        StatusInfoBar().Severity(ToInfoBarSeverity(severity));
        StatusInfoBar().Title(std::move(title));
        StatusInfoBar().Message(std::move(message));
        StatusInfoBar().IsClosable(closable);
        StatusInfoBar().IsOpen(true);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

void SettingsShell::ClearInfo() noexcept
{
    try
    {
        StatusInfoBar().IsOpen(false);
    }
    catch (...)
    {
    }
}

bool SettingsShell::ShowProgress(
    const SettingsShellProgress& progress) noexcept
{
    if (closed_ || progress.generation != navigation_.Generation())
        return false;
    try
    {
        progressGeneration_ = progress.generation;
        OperationProgressTitle().Text(progress.title);
        OperationProgressMessage().Text(progress.message);
        OperationProgressRing().IsIndeterminate(progress.indeterminate);
        OperationProgressRing().Value(
            std::clamp(progress.value, 0.0, 100.0));
        OperationProgressRing().IsActive(true);
        CancelOperationButton().Visibility(
            progress.cancellable
                ? mux::Visibility::Visible
                : mux::Visibility::Collapsed);
        CancelOperationButton().IsEnabled(progress.cancellable);
        ProgressHost().Visibility(mux::Visibility::Visible);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

void SettingsShell::HideProgress(std::uint64_t generation) noexcept
{
    if (generation != progressGeneration_)
        return;
    try
    {
        OperationProgressRing().IsActive(false);
        ProgressHost().Visibility(mux::Visibility::Collapsed);
    }
    catch (...)
    {
    }
}

void SettingsShell::ShowConfirmation(
    SettingsShellDialogRequest request,
    DialogCompletedCallback completed)
{
    if (closed_ || request.generation != navigation_.Generation())
    {
        if (completed)
            completed(false);
        return;
    }
    ShowConfirmationAsync(std::move(request), std::move(completed));
}

void SettingsShell::ShowWidgetInstallConfirmation(
    std::uint64_t generation,
    snowdesktop::winui::WidgetInstallConfirmationRequest request,
    DialogCompletedCallback completed)
{
    if (closed_ || generation != navigation_.Generation() ||
        !IsWidgetsBackendPage(navigation_.Route().page))
    {
        if (completed)
            completed(false);
        return;
    }
    ShowWidgetInstallConfirmationAsync(generation, navigation_.Route(),
        std::move(request), std::move(completed));
}

void SettingsShell::ShowWidgetPermissionEditor(
    std::uint64_t generation,
    snowdesktop::winui::WidgetPermissionEditorRequest request,
    snowdesktop::winui::WidgetsPageActions::PermissionEditorCompletion
        completed)
{
    if (closed_ || generation != navigation_.Generation() ||
        navigation_.Route().page != SettingsPage::Widgets)
    {
        if (completed)
            completed({});
        return;
    }
    ShowWidgetPermissionEditorAsync(generation, navigation_.Route(),
        std::move(request), std::move(completed));
}

void SettingsShell::OpenPaneAndFocusSearch()
{
    if (closed_)
        return;

    if (NavigationRoot().IsPaneOpen())
    {
        focusSearchWhenPaneOpens_ = false;
        (void)SettingsSearchBox().Focus(mux::FocusState::Keyboard);
        return;
    }

    focusSearchWhenPaneOpens_ = true;
    CompactSearchButton().Visibility(mux::Visibility::Collapsed);
    NavigationRoot().IsPaneOpen(true);
}

void SettingsShell::UpdateCompactSearchButtonVisibility() noexcept
{
    if (closed_ || ownerThreadId_ != GetCurrentThreadId())
        return;

    try
    {
        CompactSearchButton().Visibility(
            NavigationRoot().IsPaneOpen()
                ? mux::Visibility::Collapsed
                : mux::Visibility::Visible);
    }
    catch (...)
    {
    }
}

void SettingsShell::HookEvents()
{
    guideReturnToken_ = GuideReturnButton().Click([this](auto&&, auto&&) {
        if (closed_) return;
        if (const auto route = snowdesktop::usage_guide::ReturnDestination(navigation_.Route()))
            RequestRoute(*route);
    });
    guideReturnCloseToken_ = GuideReturnCloseButton().Click([this](auto&&, auto&&) {
        if (closed_) return;
        navigationFeedback_.DismissGuideReturn();
        focusPendingLayout_ = false;
        StopFocusHighlight();
        GuideReturnBanner().Visibility(mux::Visibility::Collapsed);
        (void)PageScrollViewer().Focus(mux::FocusState::Programmatic);
    });
    focusLayoutToken_ = PageContentGrid().LayoutUpdated([this](auto&&, auto&&) {
        if (closed_) return;
        if (iconLibraryPage_ && renderedPageRoute_ && renderedPageRoute_->page == SettingsPage::IconLibrary)
            iconLibraryPage_->FitViewport(PageScrollViewer(), PageSurface().Margin().Bottom);
        if (focusPendingLayout_) FocusPendingTarget();
        if (FocusPrerequisiteInfoBar().IsOpen()) RefreshFocusPrerequisite();
        UpdateFocusHighlight();
    });
    shellPointerPressedHandler_ = winrt::box_value(muxi::PointerEventHandler{
        [this](const winrt::Windows::Foundation::IInspectable&,
               const muxi::PointerRoutedEventArgs& args) {
            if (closed_)
                return;
            const auto focused = muxi::FocusManager::GetFocusedElement(
                ShellRoot().XamlRoot());
            const auto focusedNumber = FindNumberBoxAncestor(focused);
            if (!focusedNumber ||
                IsWithinNumberBox(args.OriginalSource(), focusedNumber))
            {
                return;
            }

            auto current = args.OriginalSource().try_as<mux::DependencyObject>();
            while (current)
            {
                if (const auto control = current.try_as<muxc::Control>();
                    control && control.Focus(mux::FocusState::Pointer))
                {
                    return;
                }
                current = VisualParent(current);
            }
            (void)PageScrollViewer().Focus(mux::FocusState::Pointer);
        }});
    ShellRoot().AddHandler(
        mux::UIElement::PointerPressedEvent(),
        shellPointerPressedHandler_,
        true);

    actualThemeChangedToken_ = ShellRoot().ActualThemeChanged(
        [this](const mux::FrameworkElement&,
               const winrt::Windows::Foundation::IInspectable&) {
            if (!closed_)
            {
                ApplyNavigationIcons();
                RenderPageHeaderIcon();
                NotifyActualThemeChanged();
            }
        });

    backKeyboardAcceleratorToken_ = BackKeyboardAccelerator().Invoked(
        [this](const muxi::KeyboardAccelerator&,
               const muxi::KeyboardAcceleratorInvokedEventArgs& args) {
            NavigateBack();
            args.Handled(true);
        });
    searchKeyboardAcceleratorToken_ = SearchKeyboardAccelerator().Invoked(
        [this](const muxi::KeyboardAccelerator&,
               const muxi::KeyboardAcceleratorInvokedEventArgs& args) {
            OpenPaneAndFocusSearch();
            args.Handled(true);
        });
    compactSearchButtonClickToken_ = CompactSearchButton().Click(
        [this](const winrt::Windows::Foundation::IInspectable&,
               const mux::RoutedEventArgs&) {
            OpenPaneAndFocusSearch();
        });
    paneOpeningToken_ = NavigationRoot().PaneOpening(
        [this](const muxc::NavigationView&,
               const winrt::Windows::Foundation::IInspectable&) {
            CompactSearchButton().Visibility(mux::Visibility::Collapsed);
        });
    paneOpenedToken_ = NavigationRoot().PaneOpened(
        [this](const muxc::NavigationView&,
               const winrt::Windows::Foundation::IInspectable&) {
            UpdateCompactSearchButtonVisibility();
            if (closed_ || !focusSearchWhenPaneOpens_)
                return;
            focusSearchWhenPaneOpens_ = false;
            (void)SettingsSearchBox().Focus(mux::FocusState::Keyboard);
        });
    paneClosedToken_ = NavigationRoot().PaneClosed(
        [this](const muxc::NavigationView&,
               const winrt::Windows::Foundation::IInspectable&) {
            focusSearchWhenPaneOpens_ = false;
            UpdateCompactSearchButtonVisibility();
        });
    navigationDisplayModeChangedToken_ = NavigationRoot().DisplayModeChanged(
        [this](const muxc::NavigationView&,
               const muxc::NavigationViewDisplayModeChangedEventArgs&) {
            UpdateCompactSearchButtonVisibility();
        });
    selectionChangedToken_ = NavigationRoot().SelectionChanged(
        [this](const muxc::NavigationView&,
               const muxc::NavigationViewSelectionChangedEventArgs& args) {
            if (updatingNavigation_ || closed_ || !sessionActive_)
                return;
            if (args.SelectedItem() != NavigationRoot().SelectedItem())
                return;
            const auto item =
                args.SelectedItem().try_as<muxc::NavigationViewItem>();
            if (!item)
            {
                CancelNavigationSelection();
                return;
            }
            const auto tag = winrt::unbox_value_or<winrt::hstring>(item.Tag(), L"");
            if (std::wstring_view(tag).starts_with(L"mod-"))
            {
                QueueNavigationSelection(SettingsRoute::ForWidget(std::wstring(tag)));
                return;
            }
            for (const SettingsPage page : {
                     SettingsPage::General,
                     SettingsPage::AnimationPerformance,
                     SettingsPage::AppearanceTheme, SettingsPage::ThemeManager, SettingsPage::IconLibrary,
                     SettingsPage::AppearanceDesktopIcons,
                     SettingsPage::AppearanceIconBeautification,
                     SettingsPage::Desktop, SettingsPage::DesktopPages,
                     SettingsPage::DesktopCategories,
                     SettingsPage::WidgetBehavior,
                     SettingsPage::DesktopStyle, SettingsPage::QuickNavigation, SettingsPage::Dock, SettingsPage::StatusBar, SettingsPage::Taskbar,
                     SettingsPage::Widgets, SettingsPage::Calendar, SettingsPage::ScreenTime, SettingsPage::GameMode, SettingsPage::ContextMenu,
                     SettingsPage::BackupAndData, SettingsPage::About, SettingsPage::RuntimeModules, SettingsPage::DiagnosticLogs,
                     SettingsPage::DesktopContentStorage,
                     SettingsPage::DeveloperTools, SettingsPage::AgentOperations, SettingsPage::Debug})
            {
                if (NavigationItemForPage(page) == item)
                {
                    QueueNavigationSelection(SettingsRoute::ForPage(page));
                    return;
                }
            }
        });
    breadcrumbClickedToken_ = PageBreadcrumb().ItemClicked(
        [this](const muxc::BreadcrumbBar&,
               const muxc::BreadcrumbBarItemClickedEventArgs& args) {
            const auto index = static_cast<std::size_t>(args.Index());
            if (index < breadcrumbRoutes_.size() &&
                index + 1 < breadcrumbRoutes_.size())
            {
                RequestRoute(breadcrumbRoutes_[index]);
            }
        });

    searchTextChangedToken_ = SettingsSearchBox().TextChanged(
        [this](const muxc::AutoSuggestBox& sender,
               const muxc::AutoSuggestBoxTextChangedEventArgs& args) {
            if (closed_ || updatingSearch_ ||
                args.Reason() != muxc::AutoSuggestionBoxTextChangeReason::UserInput)
            {
                return;
            }
            ++searchRequestId_;
            searchResults_.clear();
            searchItems_.Clear();
            SearchPopup().IsOpen(false);
            const std::wstring query = sender.Text().c_str();
            if (searchRequested_)
            {
                searchRequested_(
                    query, navigation_.Generation(), searchRequestId_);
            }
        });

    searchQuerySubmittedToken_ = SettingsSearchBox().QuerySubmitted(
        [this](const muxc::AutoSuggestBox&,
               const muxc::AutoSuggestBoxQuerySubmittedEventArgs&) {
            if (!TrySelectSearchResult(SearchSuggestions().SelectedItem()) &&
                !searchResults_.empty())
            {
                SearchPopup().IsOpen(false);
                RequestRoute(searchResults_.front().route);
            }
        });

    searchItemClickToken_ = SearchSuggestions().ItemClick(
        [this](const auto&, const muxc::ItemClickEventArgs& args) {
            (void)TrySelectSearchResult(args.ClickedItem());
        });
    searchKeyToken_ = SettingsSearchBox().PreviewKeyDown(
        [this](const auto&, const muxi::KeyRoutedEventArgs& args) {
            using Key = winrt::Windows::System::VirtualKey;
            if (args.Key() == Key::Escape && SearchPopup().IsOpen())
            {
                SearchPopup().IsOpen(false);
                args.Handled(true);
                return;
            }
            if (searchResults_.empty() || (args.Key() != Key::Down && args.Key() != Key::Up))
                return;
            ShowSearchSuggestions();
            const auto list = SearchSuggestions();
            const int last = static_cast<int>(searchResults_.size()) - 1;
            const int current = list.SelectedIndex();
            list.SelectedIndex(args.Key() == Key::Down
                ? (current == last ? 0 : current + 1)
                : (current <= 0 ? last : current - 1));
            list.ScrollIntoView(list.SelectedItem());
            args.Handled(true);
        });
    // Focus belongs to the inner TextBox, so observe its routed events.
    searchGotFocusToken_ = SettingsSearchBox().GotFocus(
        [this](const auto&, const auto&) {
            searchFocused_ = true;
            ShowSearchSuggestions();
        });
    searchLostFocusToken_ = SettingsSearchBox().LostFocus(
        [this](const auto&, const auto&) {
            searchFocused_ = false;
            SearchPopup().IsOpen(false);
        });
    searchSizeToken_ = ShellRoot().SizeChanged(
        [this](const auto&, const auto&) {
            if (SearchPopup().IsOpen()) ShowSearchSuggestions();
        });

    cancelOperationToken_ = CancelOperationButton().Click(
        [this](const winrt::Windows::Foundation::IInspectable&,
               const mux::RoutedEventArgs&) {
            CancelOperationButton().IsEnabled(false);
            if (cancelOperation_)
                cancelOperation_(progressGeneration_);
        });
    UpdateCompactSearchButtonVisibility();
}

void SettingsShell::UnhookEvents() noexcept
{
    try
    {
        if (guideReturnToken_.value) GuideReturnButton().Click(guideReturnToken_);
        if (guideReturnCloseToken_.value) GuideReturnCloseButton().Click(guideReturnCloseToken_);
        if (focusLayoutToken_.value) PageContentGrid().LayoutUpdated(focusLayoutToken_);
        if (shellPointerPressedHandler_)
        {
            ShellRoot().RemoveHandler(
                mux::UIElement::PointerPressedEvent(),
                shellPointerPressedHandler_);
        }
        if (actualThemeChangedToken_.value)
            ShellRoot().ActualThemeChanged(actualThemeChangedToken_);
        if (backKeyboardAcceleratorToken_.value)
            BackKeyboardAccelerator().Invoked(backKeyboardAcceleratorToken_);
        if (searchKeyboardAcceleratorToken_.value)
            SearchKeyboardAccelerator().Invoked(searchKeyboardAcceleratorToken_);
        if (compactSearchButtonClickToken_.value)
            CompactSearchButton().Click(compactSearchButtonClickToken_);
        if (paneOpeningToken_.value)
            NavigationRoot().PaneOpening(paneOpeningToken_);
        if (paneOpenedToken_.value)
            NavigationRoot().PaneOpened(paneOpenedToken_);
        if (paneClosedToken_.value)
            NavigationRoot().PaneClosed(paneClosedToken_);
        if (navigationDisplayModeChangedToken_.value)
        {
            NavigationRoot().DisplayModeChanged(
                navigationDisplayModeChangedToken_);
        }
        if (selectionChangedToken_.value)
            NavigationRoot().SelectionChanged(selectionChangedToken_);
        if (breadcrumbClickedToken_.value)
            PageBreadcrumb().ItemClicked(breadcrumbClickedToken_);
        if (searchTextChangedToken_.value)
            SettingsSearchBox().TextChanged(searchTextChangedToken_);
        if (searchQuerySubmittedToken_.value)
            SettingsSearchBox().QuerySubmitted(searchQuerySubmittedToken_);
        if (searchItemClickToken_.value)
            SearchSuggestions().ItemClick(searchItemClickToken_);
        if (searchKeyToken_.value)
            SettingsSearchBox().PreviewKeyDown(searchKeyToken_);
        if (searchGotFocusToken_.value)
            SettingsSearchBox().GotFocus(searchGotFocusToken_);
        if (searchLostFocusToken_.value)
            SettingsSearchBox().LostFocus(searchLostFocusToken_);
        if (searchSizeToken_.value)
            ShellRoot().SizeChanged(searchSizeToken_);
        if (cancelOperationToken_.value)
            CancelOperationButton().Click(cancelOperationToken_);
    }
    catch (...)
    {
    }
    actualThemeChangedToken_ = {};
    guideReturnToken_ = {}; guideReturnCloseToken_ = {}; focusLayoutToken_ = {};
    backKeyboardAcceleratorToken_ = {};
    searchKeyboardAcceleratorToken_ = {};
    compactSearchButtonClickToken_ = {};
    paneOpeningToken_ = {};
    paneOpenedToken_ = {};
    paneClosedToken_ = {};
    navigationDisplayModeChangedToken_ = {};
    selectionChangedToken_ = {};
    breadcrumbClickedToken_ = {};
    searchTextChangedToken_ = {};
    searchQuerySubmittedToken_ = {};
    searchItemClickToken_ = {};
    searchKeyToken_ = {};
    searchGotFocusToken_ = {};
    searchLostFocusToken_ = {};
    searchSizeToken_ = {};
    searchFocused_ = false;
    cancelOperationToken_ = {};
    shellPointerPressedHandler_ = nullptr;
}

void SettingsShell::RenderRoute(
    bool forcePageCards,
    bool scheduleFocus)
{
    RenderNavigationSelection(scheduleFocus);
    const auto route = navigation_.Route();
    if (navigationFeedback_.UpdateRoute(route, navigation_.Generation()) || forcePageCards)
    {
        StopFocusHighlight();
        FocusPrerequisiteInfoBar().IsOpen(false);
    }
    focusPendingLayout_ = false;
    const auto guideTopic = snowdesktop::usage_guide::ParseTopic(route.guideTopic);
    GuideReturnBanner().Visibility(guideTopic && navigationFeedback_.ShowGuideReturn()
        ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    if (guideTopic)
    {
        const auto* lesson = snowdesktop::usage_guide::Find(*guideTopic);
        const auto text = Localize("start.returnSettings") + L" · " + Localize(lesson->title);
        GuideReturnText().Text(text);
        muxa::AutomationProperties::SetName(GuideReturnButton(), text);
    }
    const auto closeReturnLabel = Localize("start.closeReturnBanner");
    muxa::AutomationProperties::SetName(GuideReturnCloseButton(), closeReturnLabel);
    muxc::ToolTipService::SetToolTip(GuideReturnCloseButton(), winrt::box_value(closeReturnLabel));
    if (renderedPageRoute_ && renderedPageRoute_->page == SettingsPage::AppearanceDesktopIcons && route.page == SettingsPage::LargeIcon)
    {
        largeIconParentOffset_ = PageScrollViewer().VerticalOffset();
        largeIconParentFocus_ = {};
        if (const auto focus = muxi::FocusManager::GetFocusedElement(ShellRoot().XamlRoot()).try_as<mux::FrameworkElement>())
            largeIconParentFocus_ = winrt::make_weak(focus);
    }
    restoreLargeIconParent_ = renderedPageRoute_ && renderedPageRoute_->page == SettingsPage::LargeIcon &&
        route.page == SettingsPage::AppearanceDesktopIcons;
    RenderPageHeading();
    RenderPageHeaderIcon();
    RenderPageCards(forcePageCards);
    if (scheduleFocus)
        ScheduleFocus();
}

void SettingsShell::RenderPageHeading()
{
    const auto page = navigation_.Route().page;
    const auto title = PageTitleText(page);
    PageTitle().Text(title);
    const auto description = PageDescriptionText(page);
    PageSubtitle().Text(description);
    PageSubtitle().Visibility(description.empty() ? mux::Visibility::Collapsed : mux::Visibility::Visible);
    muxa::AutomationProperties::SetName(PageTitle(), title);
    RenderBreadcrumb();
}

void SettingsShell::CancelNavigationSelection() noexcept
{
    ++selectionVersion_;
    selectionFrame_.revoke();
    if (selectionFallback_)
    {
        try { selectionFallback_.Stop(); } catch (...) {}
        selectionFallback_ = nullptr;
    }
}

void SettingsShell::QueueNavigationSelection(const SettingsRoute& route)
{
    CancelNavigationSelection();
    if (route == navigation_.Route())
        return;

    // NavigationView starts its composition animations just before SelectionChanged.
    // Let XAML submit that frame before the synchronous controller and presenter work.
    const auto version = selectionVersion_;
    const auto commit = [weak = get_weak(), version, route] {
        if (const auto shell = weak.get(); shell && shell->selectionVersion_ == version)
            shell->RequestRoute(route);
    };
    try
    {
        const auto queue = DispatcherQueue();
        // A hidden or occluded island may not receive a rendering tick.
        selectionFallback_ = queue.CreateTimer();
        selectionFallback_.IsRepeating(false);
        selectionFallback_.Interval(std::chrono::milliseconds(80));
        selectionFallback_.Tick([commit](const auto&, const auto&) { commit(); });
        selectionFallback_.Start();
        selectionFrame_ = muxm::CompositionTarget::Rendering(winrt::auto_revoke,
            [weak = get_weak(), version, queue, commit](const auto&, const auto&) {
                if (const auto shell = weak.get(); shell && shell->selectionVersion_ == version)
                {
                    shell->selectionFrame_.revoke();
                    (void)queue.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, commit);
                }
            });
    }
    catch (...)
    {
        commit();
    }
}

void SettingsShell::RenderNavigationSelection(bool revealCurrent)
{
    if (selectionFallback_)
        return;
    updatingNavigation_ = true;
    SettingsPage selectedPage = navigation_.Route().page;
    if (selectedPage == SettingsPage::WidgetSettings)
        selectedPage = SettingsPage::Widgets;
    if (selectedPage == SettingsPage::LargeIcon)
        selectedPage = SettingsPage::AppearanceDesktopIcons;
    if (selectedPage == SettingsPage::Personalization)
        selectedPage = SettingsPage::AppearanceTheme;
    auto selected = NavigationItemForPage(selectedPage);
    if (navigation_.Route().page == SettingsPage::WidgetSettings)
        for (const auto& entry : ModsItem().MenuItems())
        {
            auto item = entry.try_as<muxc::NavigationViewItem>();
            if (item && navigation_.Route().widgetInstanceId ==
                std::wstring_view(winrt::unbox_value_or<winrt::hstring>(item.Tag(), L"")))
            {
                selected = item;
                ModsItem().IsExpanded(true);
                break;
            }
        }
    if (revealCurrent)
    {
        switch (snowdesktop::SettingsPageCategory(selectedPage))
        {
        case snowdesktop::SettingsCategory::DesktopOrganization: DesktopOrganizationItem().IsExpanded(true); break;
        case snowdesktop::SettingsCategory::DesktopLayout: DesktopLayoutItem().IsExpanded(true); break;
        case snowdesktop::SettingsCategory::Appearance: PersonalizationItem().IsExpanded(true); break;
        case snowdesktop::SettingsCategory::Advanced: AdvancedSettingsItem().IsExpanded(true); break;
        default: break;
        }
    }
    NavigationRoot().SelectedItem(selected);
    if (revealCurrent && selected) selected.StartBringIntoView();
    const bool canGoBack = navigation_.CanGoBack();
    BackKeyboardAccelerator().IsEnabled(canGoBack);
    updatingNavigation_ = false;
}

void SettingsShell::NavigateBack()
{
    if (closed_)
        return;
    if (selectionFallback_)
    {
        CancelNavigationSelection();
        RenderNavigationSelection(false);
        return;
    }
    const auto route = navigation_.PeekBack();
    if (!route)
        return;
    if (routeRequested_)
        routeRequested_(*route);
    else if (navigation_.GoBack())
        RenderRoute();
}

void SettingsShell::ApplyNavigationIcons()
{
    struct IconDescriptor
    {
        muxc::NavigationViewItem item;
        std::wstring_view asset;
        std::wstring_view fallbackGlyph;
    };

    const std::array descriptors{
        IconDescriptor{DesktopOrganizationItem(),
            L"ms-appx:///Assets/Settings/Icons/desktop.svg", L"\xE7F4"},
        IconDescriptor{DesktopLayoutItem(),
            L"ms-appx:///Assets/Settings/Icons/desktop-layout.svg", L"\xE8A9"},
        IconDescriptor{GeneralItem(),
            L"ms-appx:///Assets/Settings/Icons/general.svg", L"\xE713"},
        IconDescriptor{AnimationItem(),
            L"ms-appx:///Assets/Settings/Icons/animation-performance.svg", L"\xE768"},
        IconDescriptor{PersonalizationItem(),
            L"ms-appx:///Assets/Settings/Icons/appearance.svg", L"\xE771"},
        IconDescriptor{IconLibraryItem(), L"ms-appx:///Assets/Settings/Icons/icon-library.svg", L"\xE8B9"},
        IconDescriptor{ThemeManagerItem(), L"ms-appx:///Assets/Settings/Icons/theme-manager.svg", L"\xE2B1"},
        IconDescriptor{AppearanceThemeItem(),
            L"ms-appx:///Assets/Settings/Icons/appearance-theme.svg",
            L"\xE790"},
        IconDescriptor{AppearanceDesktopIconsItem(),
            L"ms-appx:///Assets/Settings/Icons/appearance-desktop-icons.svg",
            L"\xE790"},
        IconDescriptor{AppearanceIconBeautificationItem(),
            L"ms-appx:///Assets/Settings/Icons/appearance-icon-beautification.svg",
            L"\xE793"},
        IconDescriptor{DesktopStyleItem(),
            L"ms-appx:///Assets/Settings/Icons/desktop-style.svg", L"\xE7F4"},
        IconDescriptor{DesktopItem(),
            L"ms-appx:///Assets/Settings/Icons/desktop.svg", L"\xE7F4"},
        IconDescriptor{PagesItem(),
            L"ms-appx:///Assets/Settings/Icons/pages.svg", L"\xE8A5"},
        IconDescriptor{CategoriesItem(),
            L"ms-appx:///Assets/Settings/Icons/categories.svg", L"\xE8B7"},
        IconDescriptor{QuickNavigationItem(), L"ms-appx:///Assets/Settings/Icons/search.svg", L"\xE721"},
        IconDescriptor{DockItem(),
            L"ms-appx:///Assets/Settings/Icons/dock.svg", L"\xEBC8"},
        IconDescriptor{StatusBarItem(),
            L"ms-appx:///Assets/Settings/Icons/status-bar.svg", L"\xE737"},
        IconDescriptor{TaskbarItem(),
            L"ms-appx:///Assets/Settings/Icons/taskbar.svg", L"\xEBC8"},
        IconDescriptor{ContextMenuItem(), L"ms-appx:///Assets/Settings/Icons/context-menu.svg", L"\xE700"},
        IconDescriptor{CalendarItem(), L"ms-appx:///Assets/Settings/Icons/calendar.svg", L"\xE787"},
        IconDescriptor{ScreenTimeItem(), L"ms-appx:///Assets/Settings/Icons/screen-time.svg", L"\xE81C"},
        IconDescriptor{GameModeItem(), L"ms-appx:///Assets/Settings/Icons/game-mode.svg", L"\xE7FC"},
        IconDescriptor{ModsItem(), L"ms-appx:///Assets/Settings/Icons/appearance-widgets.svg", L"\xECA5"},
        IconDescriptor{WidgetsItem(),
            L"ms-appx:///Assets/Settings/Icons/widgets.svg", L"\xECA5"},
        IconDescriptor{WidgetBehaviorItem(),
            L"ms-appx:///Assets/Settings/Icons/collections-folders.svg", L"\xE713"},
        IconDescriptor{BackupItem(),
            L"ms-appx:///Assets/Settings/Icons/backup.svg", L"\xE74E"},
        IconDescriptor{AdvancedSettingsItem(), L"ms-appx:///Assets/Settings/Icons/general.svg", L"\xE713"},
        IconDescriptor{AgentOperationsItem(), L"ms-appx:///Assets/Settings/Icons/agent-operations.svg", L"\xE99A"},
        IconDescriptor{DesktopContentStorageItem(), L"ms-appx:///Assets/Settings/Icons/desktop-content.svg", L"\xE8B7"},
        IconDescriptor{RuntimeModulesItem(), L"ms-appx:///Assets/Settings/Icons/widgets.svg", L"\xECA5"},
        IconDescriptor{DiagnosticLogsItem(), L"ms-appx:///Assets/Settings/Icons/debug.svg", L"\xE7BA"},
        IconDescriptor{AboutItem(),
            L"ms-appx:///Assets/Settings/Icons/about.svg", L"\xE946"},
        IconDescriptor{DeveloperItem(),
            L"ms-appx:///Assets/Settings/Icons/developer.svg", L"\xEC7A"},
        IconDescriptor{DebugItem(),
            L"ms-appx:///Assets/Settings/Icons/debug.svg", L"\xE7BA"},
    };

    const bool highContrast = IsHighContrastEnabled();
    if (navigationIconsHighContrast_ &&
        *navigationIconsHighContrast_ == highContrast)
    {
        return;
    }
    for (const auto& descriptor : descriptors)
    {
        if (highContrast)
        {
            descriptor.item.Icon(CreateHighContrastNavigationIcon(
                descriptor.fallbackGlyph));
        }
        else
        {
            descriptor.item.Icon(CreateColorNavigationIcon(
                descriptor.asset));
        }
    }
    for (const auto& entry : ModsItem().MenuItems())
    {
        const auto child = entry.as<muxc::NavigationViewItem>();
        const auto tag = winrt::unbox_value_or<winrt::hstring>(child.Tag(), L"");
        if (const auto* page = ModPageFor(tag))
            child.Icon(CreateExtensionIcon(page->icon, highContrast));
    }
    navigationIconsHighContrast_ = highContrast;
}

void SettingsShell::RenderPageHeaderIcon()
{
    PageHeaderIconHost().Content(nullptr);
    PageHeaderIconHost().Visibility(mux::Visibility::Collapsed);
    const auto& route = navigation_.Route();
    muxc::IconElement icon{nullptr};
    if (const auto* page = route.page == SettingsPage::WidgetSettings ? ModPageFor(route.widgetInstanceId) : nullptr)
        icon = CreateExtensionIcon(page->icon, IsHighContrastEnabled());
    else if (auto item = NavigationItemForPage(route.page))
        icon = item.Icon();
    if (!icon) return;

    if (const auto sourceIcon = icon.try_as<muxc::ImageIcon>())
    {
        muxc::ImageIcon headerIcon{};
        headerIcon.Source(sourceIcon.Source());
        headerIcon.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        headerIcon.VerticalAlignment(mux::VerticalAlignment::Stretch);
        PageHeaderIconHost().Content(headerIcon);
        PageHeaderIconHost().Visibility(mux::Visibility::Visible);
        return;
    }
    if (const auto sourceIcon = icon.try_as<muxc::FontIcon>())
    {
        muxc::FontIcon headerIcon{};
        headerIcon.Glyph(sourceIcon.Glyph());
        headerIcon.FontSize(34.0);
        PageHeaderIconHost().Content(headerIcon);
        PageHeaderIconHost().Visibility(mux::Visibility::Visible);
    }
}

void SettingsShell::RenderBreadcrumb()
{
    breadcrumbRoutes_.clear();
    auto items = winrt::single_threaded_observable_vector<
        winrt::Windows::Foundation::IInspectable>();
    const auto route = navigation_.Route();
    if (route.page == SettingsPage::WidgetSettings)
    {
        const auto parent = SettingsRoute::ForPage(SettingsPage::Widgets);
        const auto* extension = ModPageFor(route.widgetInstanceId);
        breadcrumbRoutes_.push_back(parent);
        items.Append(winrt::box_value(extension && extension->inNavigation
            ? Localize("app.widget.mod_group") : PageTitleText(SettingsPage::Widgets)));
        const auto name = PageSubjectName(SettingsPage::WidgetSettings);
        items.Append(winrt::box_value(name.empty() ? PageTitleText(SettingsPage::WidgetSettings) : name));
        if (!extension && widgetLocation_)
        {
            const auto& instance = currentLocation_.first;
            const auto& location = currentLocation_.second;
            if (!location.empty())
            {
                breadcrumbRoutes_.push_back(instance.empty() ? parent : SettingsRoute::ForWidget(instance));
                items.Append(winrt::box_value(location));
            }
        }
        breadcrumbRoutes_.push_back(route);
    }
    if (route.page == SettingsPage::LargeIcon)
    {
        const auto parent = navigation_.PeekBack();
        breadcrumbRoutes_.push_back(parent && parent->page == SettingsPage::AppearanceDesktopIcons
            ? *parent : SettingsRoute::ForPage(SettingsPage::AppearanceDesktopIcons));
        items.Append(winrt::box_value(PageTitleText(SettingsPage::AppearanceDesktopIcons)));
        breadcrumbRoutes_.push_back(route);
        items.Append(winrt::box_value(PageTitleText(SettingsPage::LargeIcon)));
    }
    PageBreadcrumb().Visibility(!breadcrumbRoutes_.empty()
            ? mux::Visibility::Visible
            : mux::Visibility::Collapsed);
    PageBreadcrumb().ItemsSource(items);
}

void SettingsShell::ApplyDesktopStyle(std::string preset, bool animations,
    std::optional<BarMonitorRole> role, bool dockVisible)
{
    if (closed_ || !sessionActive_ || activeDialog_ ||
        navigation_.Route().page != SettingsPage::DesktopStyle ||
        !dockPageActions_.invokeHost)
        return;
    const auto generation = navigation_.Generation();
    const bool needsConfirmation = !animations && preset == "native" && dockVisible;
    const auto invoke = [weak = get_weak(), generation, preset, animations, needsConfirmation, role](bool accepted) {
        const auto shell = weak.get();
        if (!accepted || !shell || shell->closed_ || !shell->sessionActive_ ||
            shell->navigation_.Generation() != generation ||
            shell->navigation_.Route().page != SettingsPage::DesktopStyle ||
            !shell->dockPageActions_.invokeHost)
            return;
        snowdesktop::SettingsHostActions::Request request;
        request.action = animations
            ? snowdesktop::SettingsHostActions::Action::ApplyDesktopStyleAnimations
            : snowdesktop::SettingsHostActions::Action::ApplyDesktopStylePreset;
        request.value = winrt::to_hstring(preset).c_str();
        request.boolValue = needsConfirmation;
        if (role && *role != BarMonitorRole::First)
        {
            const auto& actions = shell->dockPageActions_;
            const auto access = actions.advancedFeatureStatus ? actions.advancedFeatureStatus() :
                snowdesktop::winui::GeneralAdvancedFeatureStatus{};
            if (!access.bridgeAvailable || !access.registered)
            {
                if (access.bridgeAvailable && actions.openAdvancedFeatureUnlock) actions.openAdvancedFeatureUnlock();
                return;
            }
        }
        request.desktopStyleMonitorRole = role;
        const auto invokeHost = shell->dockPageActions_.invokeHost;
        const auto result = invokeHost(generation, std::move(request));
        if (!result.Succeeded() || animations || shell->closed_ || !shell->sessionActive_ ||
            shell->navigation_.Generation() != generation ||
            shell->navigation_.Route().page != SettingsPage::DesktopStyle ||
            !shell->desktopStylePage_ || !shell->desktopStylePage_->NeedsRecommendedAnimations(
                preset, role.value_or(BarMonitorRole::First)))
            return;
        SettingsShellDialogRequest recommendation;
        recommendation.generation = generation;
        recommendation.title = shell->Localize("settings.desktopStyle.animationPrompt.title");
        recommendation.message = shell->Localize("settings.desktopStyle.animationPrompt.description") + L"\n\n" +
            shell->Localize("settings.desktopStyle." + preset + ".animations");
        recommendation.primaryButtonText = shell->Localize("settings.desktopStyle.applyAnimations");
        recommendation.closeButtonText = shell->Localize("settings.desktopStyle.animationPrompt.keep");
        shell->ShowConfirmation(std::move(recommendation), [weak, generation, preset, role](bool recommended) {
            if (const auto current = weak.get(); recommended && current && !current->closed_ &&
                current->sessionActive_ && current->navigation_.Generation() == generation &&
                current->navigation_.Route().page == SettingsPage::DesktopStyle)
                current->ApplyDesktopStyle(preset, true, role, false);
        });
    };
    if (needsConfirmation)
    {
        SettingsShellDialogRequest request;
        request.generation = generation;
        request.title = Localize("settings.dock.disableConfirm.title");
        request.message = Localize("settings.dock.disableConfirm.description");
        request.primaryButtonText = Localize("settings.desktopStyle.applyLayout");
        request.closeButtonText = Localize("settings.dialog.cancel");
        request.destructive = true;
        ShowConfirmation(std::move(request), invoke);
    }
    else invoke(true);
}

void SettingsShell::RenderPageCards(bool forcePageCards)
{
    SettingsRoute pageRoute = navigation_.Route();
    // The library is a gallery and command surface; let it use the window's
    // width instead of the prose-reading column used by ordinary settings.
    PageSurface().MaxWidth(pageRoute.page == SettingsPage::IconLibrary
        ? std::numeric_limits<double>::infinity() : 1000.);
    auto pageMargin = PageSurface().Margin();
    pageMargin.Bottom = pageRoute.page == SettingsPage::ScreenTime ? 16.0 : 48.0;
    PageSurface().Margin(pageMargin);
    pageRoute.focusId.clear();
    pageRoute.guideTopic.clear();
    if (!sessionActive_)
    {
        moduleLoadNoticeTimer_.Stop();
        moduleLoadNotice_ = nullptr;
        shellSymbolNotice_ = nullptr;
        if (desktopPage_)
            desktopPage_->SetCategoryPageActive(false);
        PageCards().Children().Clear();
        focusTargets_.clear();
        renderedPageRoute_.reset();
        return;
    }
    EnsurePresentersForPage(pageRoute.page);
    if (!forcePageCards && renderedPageRoute_ &&
        *renderedPageRoute_ == pageRoute)
    {
        return;
    }

    if (desktopPage_)
        desktopPage_->SetCategoryPageActive(pageRoute.page == SettingsPage::DesktopCategories);

    const auto usesGeneralPresenter = [](SettingsPage page) {
        return page == SettingsPage::QuickNavigation || page == SettingsPage::General ||
            page == SettingsPage::Desktop || page == SettingsPage::DesktopContentStorage ||
            page == SettingsPage::Dock ||
            page == SettingsPage::DesktopPages;
    };
    const auto usesPersonalizationPresenter = [](SettingsPage page) {
        return page == SettingsPage::Personalization ||
            page == SettingsPage::ThemeManager || page == SettingsPage::AppearanceTheme ||
            page == SettingsPage::AppearanceWidgets || page == SettingsPage::WidgetBehavior ||
            page == SettingsPage::ContextMenu || page == SettingsPage::Dock ||
            page == SettingsPage::QuickNavigation ||
            page == SettingsPage::AppearanceDesktopIcons;
    };
    const auto usesDesktopPresenter = [](SettingsPage page) {
        return page == SettingsPage::AppearanceWidgets ||
            page == SettingsPage::DesktopCategories ||
            page == SettingsPage::AppearanceDesktopIcons ||
            page == SettingsPage::AppearanceIconBeautification;
    };
    const auto usesDockPresenter = [](SettingsPage page) {
        return page == SettingsPage::Dock ||
            page == SettingsPage::Taskbar || page == SettingsPage::AppearanceTheme || page == SettingsPage::Personalization;
    };
    const bool leavingGeneral = renderedPageRoute_ &&
        usesGeneralPresenter(renderedPageRoute_->page) &&
        !usesGeneralPresenter(pageRoute.page);
    if (leavingGeneral && generalPage_)
        generalPage_->Deactivate();
    const bool leavingPersonalization = renderedPageRoute_ &&
        usesPersonalizationPresenter(renderedPageRoute_->page) &&
        !usesPersonalizationPresenter(pageRoute.page);
    if (leavingPersonalization && personalizationPage_)
        personalizationPage_->Deactivate();
    const bool leavingDesktop = renderedPageRoute_ &&
        usesDesktopPresenter(renderedPageRoute_->page) &&
        !usesDesktopPresenter(pageRoute.page);
    if (leavingDesktop && desktopPage_)
        desktopPage_->Deactivate();
    const bool leavingDock = renderedPageRoute_ &&
        usesDockPresenter(renderedPageRoute_->page) &&
        !usesDockPresenter(pageRoute.page);
    if (leavingDock && dockPage_)
        dockPage_->Deactivate();
    if (renderedPageRoute_ && animationPage_ &&
        (renderedPageRoute_->page == SettingsPage::AnimationPerformance || renderedPageRoute_->page == SettingsPage::Dock) &&
        pageRoute.page != SettingsPage::AnimationPerformance && pageRoute.page != SettingsPage::Dock)
        animationPage_->Deactivate();
    if (calendarPage_ && pageRoute.page != SettingsPage::Calendar) calendarPage_->Deactivate();
    if (screenTimePage_ && pageRoute.page != SettingsPage::ScreenTime) screenTimePage_->Deactivate();
    if (gameModePage_ && pageRoute.page != SettingsPage::GameMode) gameModePage_->SetActive(false);
    if (statusBarPage_ && pageRoute.page != SettingsPage::StatusBar &&
        pageRoute.page != SettingsPage::AppearanceTheme && pageRoute.page != SettingsPage::Personalization) statusBarPage_->Deactivate();
    if (desktopStylePage_ && pageRoute.page != SettingsPage::DesktopStyle) desktopStylePage_->Deactivate();
    if (runtimeModulesPage_ && pageRoute.page != SettingsPage::RuntimeModules) runtimeModulesPage_->Deactivate();
    if (contextMenuPage_ && pageRoute.page != SettingsPage::ContextMenu) contextMenuPage_->Deactivate();
    const bool leavingHomeAbout = renderedPageRoute_ &&
        (renderedPageRoute_->page == SettingsPage::Home ||
            renderedPageRoute_->page == SettingsPage::About ||
            renderedPageRoute_->page == SettingsPage::Debug ||
            renderedPageRoute_->page == SettingsPage::DiagnosticLogs) &&
        pageRoute.page != SettingsPage::Home &&
        pageRoute.page != SettingsPage::About &&
        pageRoute.page != SettingsPage::Debug &&
        pageRoute.page != SettingsPage::DiagnosticLogs;
    if (leavingHomeAbout && homeAboutPage_)
        homeAboutPage_->Deactivate();
    const bool leavingPageLayout = renderedPageRoute_ &&
        renderedPageRoute_->page == SettingsPage::DesktopPages &&
        pageRoute.page != SettingsPage::DesktopPages;
    if (leavingPageLayout && pageLayoutPage_)
        pageLayoutPage_->Deactivate();
    if (iconAppearancePage_ && renderedPageRoute_ && renderedPageRoute_->page == SettingsPage::AppearanceIconBeautification &&
        (pageRoute.page != SettingsPage::AppearanceIconBeautification || pageRoute.itemKey != renderedPageRoute_->itemKey))
        iconAppearancePage_->Deactivate();
    if (iconLibraryPage_ && renderedPageRoute_ && renderedPageRoute_->page == SettingsPage::IconLibrary &&
        (pageRoute.page != SettingsPage::IconLibrary || pageRoute.itemKey != renderedPageRoute_->itemKey))
        iconLibraryPage_->Deactivate();
    if (largeIconPage_ && renderedPageRoute_ && renderedPageRoute_->page == SettingsPage::LargeIcon &&
        (pageRoute.page != SettingsPage::LargeIcon || pageRoute.itemKey != renderedPageRoute_->itemKey))
        largeIconPage_->Deactivate();
    const bool leavingWidgetSettings = renderedPageRoute_ &&
        renderedPageRoute_->page == SettingsPage::WidgetSettings &&
        pageRoute.page != SettingsPage::WidgetSettings;
    if (leavingWidgetSettings && widgetSettingsPage_)
        widgetSettingsPage_->Deactivate();
    if (unavailableWidgetSettings_ && !HasUnavailableWidgetSettings())
        unavailableWidgetSettings_.reset();
    const bool leavingWidgets = renderedPageRoute_ &&
        IsWidgetsBackendPage(renderedPageRoute_->page) &&
        !IsWidgetsBackendPage(pageRoute.page);
    if (leavingWidgets && widgetsPage_)
        widgetsPage_->Deactivate();
    const bool leavingBackup = renderedPageRoute_ &&
        renderedPageRoute_->page == SettingsPage::BackupAndData &&
        pageRoute.page != SettingsPage::BackupAndData;
    if (leavingBackup && backupDataPage_)
        backupDataPage_->Deactivate();

    if (renderedPageRoute_)
    {
        if (renderedPageRoute_->page != SettingsPage::WidgetSettings && renderedPageRoute_->page != SettingsPage::LargeIcon)
            pageOffsets_[renderedPageRoute_->page] = PageScrollViewer().VerticalOffset();
    }
    RestoreModuleControls();
    PageCards().Children().Clear();
    focusTargets_.clear();
    moduleNotice_ = muxc::InfoBar{};
    moduleNotice_.IsClosable(false);
    moduleNotice_.Severity(muxc::InfoBarSeverity::Warning);
    snowdesktop::winui::presenter_controls::BindInfoBarVisibility(moduleNotice_);
    moduleNotice_.IsOpen(false);
    muxc::Button moduleManage;
    moduleManage.Content(winrt::box_value(Localize("modules.manage")));
    moduleManage.Click([this](const auto&, const auto&) {
        RequestRoute(SettingsRoute::ForPage(SettingsPage::RuntimeModules));
    });
    moduleNotice_.ActionButton(moduleManage);
    PageCards().Children().Append(moduleNotice_);
    moduleLoadNotice_ = nullptr;
    shellSymbolNotice_ = nullptr;
    if (SettingsPageModules(pageRoute.page))
    {
        moduleLoadNotice_ = muxc::InfoBar{};
        moduleLoadNotice_.Title(Localize("modules.failed"));
        moduleLoadNotice_.Severity(muxc::InfoBarSeverity::Error);
        moduleLoadNotice_.IsClosable(false);
        snowdesktop::winui::presenter_controls::BindInfoBarVisibility(moduleLoadNotice_);
        PageCards().Children().Append(moduleLoadNotice_);
    }
    if (SettingsPageSymbolFile(pageRoute.page))
    {
        shellSymbolNotice_ = muxc::InfoBar{};
        shellSymbolNotice_.IsClosable(false);
        shellSymbolNotice_.IsOpen(false);
        snowdesktop::winui::presenter_controls::BindInfoBarVisibility(shellSymbolNotice_);
        PageCards().Children().Append(shellSymbolNotice_);
    }
    const auto addPlaceholder = [this](
                                    std::string focusId,
                                    std::string_view title,
                                    std::string_view description) {
        PageCards().Children().Append(CreatePlaceholderCard(
            std::move(focusId), title, description));
    };
    const auto registerDockFocus = [this](
                                       std::initializer_list<
                                           std::string_view> ids) {
        if (!dockPage_) return;
        for (const std::string_view id : ids)
        {
            RegisterFocusTarget(
                std::string(id), dockPage_->FocusTarget(id));
        }
    };
    const auto registerDesktopFocus = [this](
                                          std::initializer_list<
                                              std::string_view> ids) {
        if (!desktopPage_) return;
        for (const std::string_view id : ids)
        {
            RegisterFocusTarget(
                std::string(id), desktopPage_->FocusTarget(id));
        }
    };
    const auto registerPersonalizationFocus = [this](
        std::initializer_list<std::string_view> ids) {
        if (!personalizationPage_) return;
        for (const std::string_view id : ids)
        {
            RegisterFocusTarget(
                std::string(id), personalizationPage_->FocusTarget(id));
        }
    };
    switch (navigation_.Route().page)
    {
    case SettingsPage::DesktopStyle:
        if (desktopStylePage_)
        {
            PageCards().Children().Append(desktopStylePage_->Content());
            desktopStylePage_->RegisterFocusTargets([this](std::string id, const mux::FrameworkElement& element) {
                RegisterFocusTarget(std::move(id), element);
            });
            desktopStylePage_->Activate();
        }
        break;
    case SettingsPage::ContextMenu:
    {
        muxc::StackPanel menuSection;
        menuSection.Spacing(snowdesktop::winui::presenter_controls::kSettingsHeadingGap);
        if (personalizationPage_)
        {
            menuSection.Children().Append(personalizationPage_->MenuContent());
            registerPersonalizationFocus({"personalization.contextMenu"});
            personalizationPage_->Activate();
        }
        if (contextMenuPage_)
        {
            menuSection.Children().Append(contextMenuPage_->Content());
            contextMenuPage_->RegisterFocusTargets([this](std::string id, const mux::FrameworkElement& element) { RegisterFocusTarget(std::move(id), element); });
            contextMenuPage_->Activate();
        }
        PageCards().Children().Append(menuSection);
        break;
    }
    case SettingsPage::Calendar:
        if (calendarPage_)
        {
            PageCards().Children().Append(calendarPage_->Content());
            calendarPage_->RegisterFocusTargets([this](std::string id, const mux::FrameworkElement& element) { RegisterFocusTarget(std::move(id), element); });
            calendarPage_->Activate();
        }
        break;
    case SettingsPage::ScreenTime:
        if (screenTimePage_)
        {
            PageCards().Children().Append(screenTimePage_->Content());
            screenTimePage_->RegisterFocusTargets([this](std::string id, const mux::FrameworkElement& element) { RegisterFocusTarget(std::move(id), element); });
            screenTimePage_->Activate();
        }
        break;
    case SettingsPage::GameMode:
        if (gameModePage_)
        {
            PageCards().Children().Append(gameModePage_->Content());
            gameModePage_->SetActive(true);
        }
        break;
    case SettingsPage::AnimationPerformance:
        if (animationPage_)
        {
            if (dockPage_) dockPage_->SetSupplementalContent(nullptr, nullptr, nullptr);
            PageCards().Children().Append(animationPage_->Content());
            animationPage_->RegisterFocusTargets([this](std::string id, const mux::FrameworkElement& element) {
                RegisterFocusTarget(std::move(id), element);
            });
            animationPage_->Activate();
        }
        break;
    case SettingsPage::Home:
    case SettingsPage::General:
        if (generalPage_)
        {
            PageCards().Children().Append(generalPage_->Root());
            generalPage_->RegisterFocusTargets(
                [this](std::string focusId,
                       const mux::FrameworkElement& element) {
                    RegisterFocusTarget(std::move(focusId), element);
                });
            generalPage_->Activate(pageRoute.focusId);
        }
        break;
    case SettingsPage::QuickNavigation:
        if (generalPage_)
        {
            PageCards().Children().Append(generalPage_->QuickNavigationContent());
            generalPage_->RegisterFocusTargets([this](std::string id, const mux::FrameworkElement& target) {RegisterFocusTarget(std::move(id),target);});
            generalPage_->Activate();
        }
        if (personalizationPage_)
        {
            PageCards().Children().Append(personalizationPage_->QuickNavigationAppearanceContent());
            personalizationPage_->Activate();
        }
        break;
    case SettingsPage::ThemeManager:
        if (personalizationPage_)
        {
            PageCards().Children().Append(personalizationPage_->ThemeManagementContent());
            registerPersonalizationFocus({"personalization.savedThemes"});
            personalizationPage_->Activate();
        }
        break;
    case SettingsPage::Personalization:
    case SettingsPage::AppearanceTheme:
        if (personalizationPage_)
        {
            PageCards().Children().Append(
                personalizationPage_->ThemeContent());
            PageCards().Children().Append(personalizationPage_->QuickNavigationAppearanceContent());
            if (dockPage_)
            {
                dockPage_->SetSupplementalContent(personalizationPage_->DockAppearanceContent(), nullptr, nullptr);
                PageCards().Children().Append(dockPage_->DockThemeContent());
                PageCards().Children().Append(dockPage_->TaskbarAppearanceContent());
                dockPage_->ActivateTaskbar();
                registerDockFocus({"taskbar.theme", "taskbar.contentTheme",
                    "taskbar.dynamic.visibleWindow", "taskbar.dynamic.maximizedWindow", "taskbar.dynamic.shellUi"});
            }
            if (statusBarPage_)
            {
                PageCards().Children().Append(statusBarPage_->AppearanceContent());
                statusBarPage_->RegisterFocusTargets([this](std::string id, const mux::FrameworkElement& element) {
                    if (id == "statusBar.theme" || id == "statusBar.appWindow" || id == "statusBar.maximizedWindow")
                        RegisterFocusTarget(std::move(id), element);
                });
                statusBarPage_->Activate();
            }
            registerPersonalizationFocus({
                "personalization.theme",
                "personalization.globalTheme",
                "personalization.dockAppearance",
                "personalization.quickNavigationTheme",
                "personalization.backgroundColor",
                "personalization.borderColor",
                "personalization.widgetAlpha",
                "personalization.borderAlpha",
                "personalization.borderWidth",
                "personalization.edgeHighlight",
                "personalization.edgeHighlightWidth",
                "personalization.edgeHighlightStrength",
                "personalization.collectionPopupTheme",
                "personalization.enableGradient",
                "personalization.gradientEndAlpha",
                "personalization.glass",
                "personalization.blurRadius",
                "personalization.acrylic",
                "personalization.contentTheme",
                "personalization.contextMenu"});
            personalizationPage_->Activate();
        }
        break;
    case SettingsPage::AppearanceWidgets:
        break;
    case SettingsPage::WidgetBehavior:
        if (personalizationPage_)
        {
            PageCards().Children().Append(personalizationPage_->WidgetCommonContent());
            PageCards().Children().Append(
                personalizationPage_->WidgetBehaviorContent());
            registerPersonalizationFocus({
                "personalization.widgetTransformCursors",
                "personalization.folderDoubleClickPreview",
                "personalization.scrollableTitleBarOnTop",
                "personalization.showGroupTabCounts",
                "personalization.popupHoverOpen",
                "personalization.groupTabHoverSwitch",
                "personalization.categoryTabHoverSwitch",
                "personalization.tabHoverDelayMs",
                "personalization.popupHoverDelayMs",
                "personalization.popupCloseOnMouseLeave"});
            personalizationPage_->Activate();
        }
        break;
    case SettingsPage::DesktopContentStorage:
        if (generalPage_)
        {
            PageCards().Children().Append(generalPage_->DesktopContentStorageContent());
            generalPage_->RegisterFocusTargets([this](std::string id, const mux::FrameworkElement& element) {
                RegisterFocusTarget(std::move(id), element);
            });
            generalPage_->Activate();
        }
        break;
    case SettingsPage::Desktop:
        if (generalPage_)
        {
            PageCards().Children().Append(
                generalPage_->DesktopBehaviorContent());
            generalPage_->RegisterFocusTargets(
                [this](std::string focusId,
                       const mux::FrameworkElement& element) {
                    RegisterFocusTarget(std::move(focusId), element);
                });
            generalPage_->Activate();
        }
        break;
    case SettingsPage::DesktopPages:
        if (pageLayoutPage_ && generalPage_)
        {
            PageCards().Children().Append(pageLayoutPage_->Content());
            PageCards().Children().Append(
                generalPage_->PageNavigationContent());
            for (const std::string_view focusId : {
                     "pages.order", "pages.add", "pages.grid",
                     "pages.columns", "pages.rows", "pages.name", "pages.delete"})
            {
                RegisterFocusTarget(std::string(focusId),
                    pageLayoutPage_->FocusTarget(focusId));
            }
            generalPage_->RegisterFocusTargets(
                [this](std::string focusId,
                       const mux::FrameworkElement& element) {
                    RegisterFocusTarget(std::move(focusId), element);
                });
            pageLayoutPage_->Activate();
            generalPage_->Activate();
        }
        break;
    case SettingsPage::IconLibrary:
        if (iconLibraryPage_)
        {
            PageCards().Children().Append(iconLibraryPage_->Content());
            RegisterFocusTarget("iconLibrary", iconLibraryPage_->Content());
            RegisterFocusTarget("iconLibrary.import", iconLibraryPage_->Content());
            RegisterFocusTarget("iconLibrary.exportIco", iconLibraryPage_->Content());
            iconLibraryPage_->Activate(pageRoute.itemKey);
        }
        break;
    case SettingsPage::LargeIcon:
        if (largeIconPage_)
        {
            largeIconPage_->Activate(pageRoute.itemKey);
            PageCards().Children().Append(largeIconPage_->Content());
        }
        break;
    case SettingsPage::AppearanceDesktopIcons:
        if (personalizationPage_)
        {
            if (desktopPage_) personalizationPage_->SetLayoutSpacingContent(desktopPage_->LayoutSpacingContent());
            PageCards().Children().Append(personalizationPage_->TypographyContent());
            registerPersonalizationFocus({"personalization.font", "personalization.tooltipFontSize",
                "desktop.categoryLayout", "desktop.tabHeight", "personalization.tabHeight", "personalization.luaWidgetRowHeight",
                "personalization.cornerRadius", "personalization.barHeight"});
            personalizationPage_->Activate();
        }
        if (desktopPage_)
        {
            PageCards().Children().Append(
                desktopPage_->DesktopIconsContent());
            registerDesktopFocus({
                "desktop.spacing", "desktop.iconSpacing",
                "desktop.scrollingIconSpacingY", "desktop.listRowSpacing",
                "desktop.iconSize", "desktop.iconOpacity", "desktop.exposedWidgetIconOpacity",
                "desktop.titleOpacity", "desktop.titleShadowStrength",
                "desktop.exposedWidgetTitleOpacity", "desktop.exposedWidgetTitleShadowStrength",
                "desktop.itemFontSize", "desktop.listFontSize",
                "desktop.fontWeight", "desktop.shortcutArrow", "desktop.titleLines", "desktop.largeFolderTitleLines", "desktop.scrollingTitleLines", "desktop.titleOverflow"});
            desktopPage_->Activate();
        }
        if (personalizationPage_)
        {
            PageCards().Children().Append(personalizationPage_->WindowPinBorderContent());
            PageCards().Children().Append(personalizationPage_->DockAttentionDotContent());
            registerPersonalizationFocus({"dock.attentionDotSize", "dock.attentionDotOffset"});
            registerPersonalizationFocus({"personalization.windowPinBorder.show", "personalization.windowPinBorder.color",
                "personalization.windowPinBorder.width", "personalization.windowPinBorder.opacity"});
        }
        break;
    case SettingsPage::AppearanceIconBeautification:
        if (desktopPage_)
        {
            PageCards().Children().Append(
                desktopPage_->IconBeautificationContent());
            registerDesktopFocus({
                "desktop.iconBeautify",
                "desktop.iconBeautify.mode",
                "desktop.iconShadows",
                "desktop.iconBeautify.backgroundSource",
                "desktop.iconBeautify.filterMode",
                "desktop.iconBeautify.backgroundColor",
                "desktop.iconBeautify.backgroundOpacity",
                "desktop.iconBeautify.glass",
                "desktop.iconBeautify.blurRadius",
                "desktop.iconBeautify.edgeReflection",
                "desktop.iconBeautify.reflectionWidth",
                "desktop.iconBeautify.reflectionStrength",
                "desktop.iconBeautify.gradient",
                "desktop.iconBeautify.gradientEndColor",
                "desktop.iconBeautify.gradientDirection",
                "desktop.iconBeautify.shape",
                "desktop.iconBeautify.contentScale",
                "desktop.iconBeautify.highlightStrength",
                "desktop.iconBeautify.highlightSize",
                "desktop.iconBeautify.highlightAngle",
                "desktop.iconBeautify.shadeStrength",
                "desktop.iconBeautify.edgeHighlight",
                "desktop.iconBeautify.filter",
                "desktop.iconBeautify.filterColor",
                "desktop.iconBeautify.filterStrength",
                "desktop.iconBeautify.shadowStrength",
                "desktop.iconBeautify.outline",
                "desktop.iconBeautify.outlineWidth",
                "desktop.iconBeautify.outlineOpacity",
                "desktop.iconBeautify.outlineColor"});
            desktopPage_->Activate();
        }
        if (!iconAppearancePage_) iconAppearancePage_ = std::make_unique<snowdesktop::winui::IconAppearancePresenter>(
            [this](std::string_view key) { return Localize(std::string(key).c_str()); }, iconAppearanceAction_);
        PageCards().Children().Append(iconAppearancePage_->Content());
        RegisterFocusTarget("desktop.iconBeautify.overrides", iconAppearancePage_->Content());
        iconAppearancePage_->Activate();
        break;
    case SettingsPage::DesktopCategories:
        if (desktopPage_)
        {
            PageCards().Children().Append(desktopPage_->CategoryContent());
            for (const std::string_view focusId : {
                      "desktop.categoryCounts",
                      "desktop.categories",
                      "desktop.categoryRules",
                      "desktop.category.add"})
            {
                RegisterFocusTarget(
                    std::string(focusId),
                    desktopPage_->FocusTarget(focusId));
            }
            desktopPage_->Activate();
        }
        break;
    case SettingsPage::Dock:
        if (dockPage_ && generalPage_)
        {
            dockPage_->SetSupplementalContent(personalizationPage_->DockAppearanceContent(),
                animationPage_->DockContent(), generalPage_->DockShortcutContent());
            PageCards().Children().Append(dockPage_->DockEnableContent());
            PageCards().Children().Append(dockPage_->DockContent());
            PageCards().Children().Append(dockPage_->DockAppearanceContent());
            RegisterFocusTarget("personalization.dockAppearance", personalizationPage_->FocusTarget("personalization.dockAppearance"));
            for (const auto* id : {"dock.maximizedWindow", "dock.appWindow"})
                RegisterFocusTarget(id, personalizationPage_->FocusTarget(id));
            personalizationPage_->Activate();
            animationPage_->RegisterFocusTargets([this](std::string id, const mux::FrameworkElement& element) {
                if (id == "animation.hover" || id == "animation.hoverScale" || id == "animation.launch" || id == "animation.window")
                    RegisterFocusTarget(std::move(id), element);
            });
            animationPage_->Activate();
            generalPage_->RegisterFocusTargets(
                [this](std::string focusId,
                       const mux::FrameworkElement& element) {
                    RegisterFocusTarget(std::move(focusId), element);
                });
            registerDockFocus({
                "dock.enable", "dock.position", "dock.layout",
                "dock.monitor", "dock.thickness", "dock.edgeDistanceScale", "dock.mergedBarHeight",
                "dock.mergedCenterWidthScalePercent", "dock.mergedIconScale", "dock.lastMonitorUseHomeSize",
                "dock.floatingShortcutMode", "dock.floatingEdgeSwipe",
                "dock.fullscreenPolicy",
                "dock.fullscreenExceptions",
                "dock.startIcon", "dock.searchIcon",
                "dock.showWindowsButton", "dock.startMenuKeepTaskbarHidden", "dock.startMenuKeepTaskbarHiddenOnWinKey", "dock.showQuickSearchButton", "dock.showFrequentItems",
                "dock.frequentItemCount", "dock.keepWhenDesktopHidden",
                "dock.runningAreaCurrentMonitorOnly",
                "dock.allowDesktopContentOverlap", "dock.reserveScreenSpace", "dock.maximizedAppExceptions", "dock.blurReservedSpace",
                "dock.showOnlyWhenSummoned"});
            generalPage_->Activate();
            dockPage_->Activate();
        }
        break;
    case SettingsPage::Taskbar:
        if (dockPage_)
        {
            dockPage_->ActivateTaskbar();
            PageCards().Children().Append(dockPage_->TaskbarContent());
            registerDockFocus({
                "taskbar.displayMode", "taskbar.suppressSystemTaskbar", "taskbar.systemSettings", "taskbar.autoHide", "taskbar.alignment",
                "taskbar.systemTheme", "taskbar.theme",
                "taskbar.contentTheme", "taskbar.backgroundColor",
                "taskbar.borderColor", "taskbar.backgroundOpacity",
                "taskbar.borderOpacity", "taskbar.glass",
                "taskbar.blurRadius", "taskbar.acrylic",
                "taskbar.restartExplorer",
                "taskbar.dynamic.visibleWindow",
                "taskbar.dynamic.maximizedWindow",
                "taskbar.dynamic.shellUi"});
        }
        break;
    case SettingsPage::StatusBar:
        if (statusBarPage_)
        {
            PageCards().Children().Append(statusBarPage_->Content());
            statusBarPage_->RegisterFocusTargets([this](std::string id, const mux::FrameworkElement& element) {
                RegisterFocusTarget(std::move(id), element);
            });
            statusBarPage_->Activate(pageRoute.focusId);
        }
        break;
    case SettingsPage::DockAndTaskbar:
        // Compatibility routes are canonicalized before they enter history.
        break;
    case SettingsPage::Widgets:
        if (widgetsPage_)
        {
            PageCards().Children().Append(widgetsPage_->Content());
            widgetsPage_->Activate(navigation_.Generation());
            for (const std::string_view focusId : {
                     "widgets.search", "widgets.install",
                     "widgets.workshop", "widgets.developer",
                     "widgets.installed", "widgets.included",
                     "widgets.sources", "widgets.permissions"})
            {
                RegisterFocusTarget(std::string(focusId),
                    widgetsPage_->FocusTarget(focusId));
            }
        }
        break;
    case SettingsPage::WidgetSettings:
        if (HasUnavailableWidgetSettings())
        {
            PageCards().Children().Append(RenderUnavailableWidgetSettings());
        }
        else if (widgetSettingsPage_ &&
            widgetSettingsPage_->WidgetId() ==
                navigation_.Route().widgetInstanceId)
        {
            PageCards().Children().Append(widgetSettingsPage_->Content());
            if (widgetSettingsService_)
            {
                if (const auto snapshot = widgetSettingsService_->Snapshot(
                        navigation_.Route().widgetInstanceId))
                {
                    for (const auto& field : snapshot->fields)
                    {
                        RegisterFocusTarget(field.schema.key,
                            widgetSettingsPage_->FocusTarget(
                                field.schema.key));
                    }
                }
            }
            widgetSettingsPage_->Activate();
        }
        else
        {
            addPlaceholder("widget.fields", "settings.widget.fields",
                "settings.widget.fields.description");
        }
        break;
    case SettingsPage::BackupAndData:
        if (backupDataPage_)
        {
            PageCards().Children().Append(backupDataPage_->Content());
            for (const std::string_view focusId : {
                     "backup.layout", "backup.full", "backup.directory",
                     "backup.migration", "backup.clearData"})
            {
                RegisterFocusTarget(std::string(focusId),
                    backupDataPage_->FocusTarget(focusId));
            }
            backupDataPage_->Activate();
        }
        break;
    case SettingsPage::RuntimeModules:
        if (runtimeModulesPage_)
        {
            PageCards().Children().Append(runtimeModulesPage_->Content());
            for (const auto key : snowdesktop::runtime_modules::kKeys)
            { const auto focus = "runtimeModules." + std::string(key); RegisterFocusTarget(focus, runtimeModulesPage_->FocusTarget(focus)); }
            runtimeModulesPage_->Activate();
        }
        break;
    case SettingsPage::About:
        if (homeAboutPage_)
        {
            PageCards().Children().Append(homeAboutPage_->AboutContent());
            for (const std::string_view focusId : {
                     "about.version", "about.profile", "about.project",
                     "about.community", "about.thirdparty"})
            {
                RegisterFocusTarget(std::string(focusId),
                    homeAboutPage_->FocusTarget(
                        SettingsPage::About, focusId));
            }
            homeAboutPage_->Activate(SettingsPage::About);
        }
        break;
    case SettingsPage::AgentOperations:
        if (widgetsPage_)
        {
            PageCards().Children().Append(widgetsPage_->AgentOperationsContent());
            widgetsPage_->Activate(navigation_.Generation());
            RegisterFocusTarget("agentOperations.skill", widgetsPage_->AgentOperationsFocusTarget());
            RegisterFocusTarget("agentOperations.access", widgetsPage_->AgentAccessFocusTarget());
            RegisterFocusTarget("agentOperations.inputBorder", widgetsPage_->AgentInputBorderFocusTarget());
        }
        break;
    case SettingsPage::DeveloperTools:
        if (widgetsPage_)
        {
            PageCards().Children().Append(
                widgetsPage_->DeveloperToolsContent());
            widgetsPage_->Activate(navigation_.Generation());
            for (const std::string_view focusId : {
                     "developer.overrides", "developer.agentSkill",
                     "developer.workspace", "developer.cli",
                     "developer.publish", "developer.reference",
                     "developer.runtime", "developer.tools"})
            {
                RegisterFocusTarget(std::string(focusId),
                    widgetsPage_->DeveloperToolsFocusTarget(focusId));
            }
        }
        break;
    case SettingsPage::Debug:
        if (homeAboutPage_)
        {
            PageCards().Children().Append(homeAboutPage_->DebugContent());
            for (const std::string_view focusId : {
                     "debug.forceRestartHotkey", "debug.forceRestartHotkey.hotkey",
                     "debug.profile", "debug.desktop", "debug.clearProfile",
                     "debug.initialization", "debug.resetUnlock", "debug.demo_mode", "debug.animation",
                     "debug.crash"})
            {
                RegisterFocusTarget(std::string(focusId),
                    homeAboutPage_->FocusTarget(
                        SettingsPage::Debug, focusId));
            }
            homeAboutPage_->Activate(SettingsPage::Debug);
        }
        break;
    case SettingsPage::DiagnosticLogs:
        if (homeAboutPage_)
        {
            PageCards().Children().Append(homeAboutPage_->DiagnosticLogsContent());
            for (const auto* id : {"diagnostic-logs.export", "debug.logs", "debug.logs.all",
                     "diagnostic-logs.exportText", "diagnostic-logs.exportDumps", "diagnostic-logs.refresh",
                     "diagnostic-logs.runtime", "diagnostic-logs.crash", "diagnostic-logs.dumps",
                     "diagnostic-logs.rotate", "diagnostic-logs.automatic", "diagnostic-logs.count",
                     "diagnostic-logs.size", "diagnostic-logs.days"})
                RegisterFocusTarget(id, homeAboutPage_->FocusTarget(SettingsPage::DiagnosticLogs, id));
            for (const auto& descriptor : snowdesktop::diagnostics::LogModules)
            {
                const auto focusId = "debug.logs." + std::string(descriptor.id);
                RegisterFocusTarget(focusId, homeAboutPage_->FocusTarget(SettingsPage::DiagnosticLogs, focusId));
            }
            homeAboutPage_->Activate(SettingsPage::DiagnosticLogs);
        }
        break;
    default:
        break;
    }
    // Cross-page relationships follow the actual owners of each preference.
    // Object-specific and conditional links remain in their presenters.
    struct RelatedSetting { std::string_view label; SettingsPage page; const char* focus; const char* help; };
    std::vector<RelatedSetting> related;
    switch (pageRoute.page)
    {
    case SettingsPage::DesktopPages:
        related.push_back({"app.settings.layout_spacing", SettingsPage::AppearanceDesktopIcons, "desktop.iconSpacing", "app.settings.layout_spacing_hint"}); break;
    case SettingsPage::DesktopCategories:
        related.push_back({"app.settings.tab_height", SettingsPage::AppearanceDesktopIcons, "desktop.categoryLayout", "settings.related.tabHeight"});
        related.push_back({"settings.widgetBehavior.categoryTabHover", SettingsPage::WidgetBehavior, "personalization.categoryTabHoverSwitch", "settings.related.categoryHover"}); break;
    case SettingsPage::AppearanceTheme:
    case SettingsPage::Personalization:
        related.push_back({snowdesktop::SettingsPageTitleKey(SettingsPage::ThemeManager), SettingsPage::ThemeManager, "personalization.savedThemes", "settings.related.themeManager"});
        related.push_back({snowdesktop::SettingsPageTitleKey(SettingsPage::AppearanceDesktopIcons), SettingsPage::AppearanceDesktopIcons, "", "settings.related.globalAppearance"}); break;
    case SettingsPage::AppearanceDesktopIcons:
        related.push_back({snowdesktop::SettingsPageTitleKey(SettingsPage::AppearanceIconBeautification), SettingsPage::AppearanceIconBeautification, "desktop.iconBeautify", "settings.related.iconBeautification"}); break;
    case SettingsPage::AppearanceIconBeautification:
        related.push_back({"app.settings.icon_size", SettingsPage::AppearanceDesktopIcons, "desktop.iconSize", "app.settings.icon_size_hint"}); break;
    case SettingsPage::Widgets:
        related.push_back({"settings.widgetBehavior.title", SettingsPage::WidgetBehavior, "", "settings.widgetBehavior.description"}); break;
    case SettingsPage::Calendar:
        related.push_back({"statusBar.clockPanel", SettingsPage::StatusBar, "statusBar.clockPanel", "settings.related.clockPanel"}); break;
    default: break;
    }
    if (!related.empty())
    {
        namespace controls = snowdesktop::winui::presenter_controls;
        muxc::Border group;
        muxc::TextBlock heading;
        heading.Text(Localize("settings.common.relatedSettings"));
        muxc::StackPanel rows;
        const auto style = Resources().Lookup(winrt::box_value(L"SettingsShellCardStyle")).as<mux::Style>();
        controls::InitializeSettingsGroup(group, heading, rows, style);
        for (const auto& entry : related)
        {
            muxc::Button button;
            button.Content(winrt::box_value(Localize("start.openSettings")));
            controls::SettingRow row;
            row.Initialize(button); row.SetText(Localize(entry.label), Localize(entry.help));
            const auto route = SettingsRoute::ForPage(entry.page, entry.focus);
            button.Click([weak = get_weak(), route](const auto&, const auto&) {
                if (const auto self = weak.get()) (void)self->Navigate(route, true);
            });
            rows.Children().Append(row.root);
        }
        controls::UpdateSettingsSubrows(rows, 0);
        PageCards().Children().Append(group);
    }
    renderedPageRoute_ = std::move(pageRoute);
    ApplyModuleRestrictions();
    if (moduleLoadNotice_ && runtimeModulesQuery_)
    {
        moduleLoadNoticeTimer_.Start();
        RefreshModuleLoadNotice();
    }
    else
        moduleLoadNoticeTimer_.Stop();
}

void SettingsShell::RefreshModuleLoadNotice()
{
    namespace modules = snowdesktop::runtime_modules;
    using snowdesktop::winui::RuntimeModulesQueryScope;
    if (closed_ || !moduleLoadNotice_ || !runtimeModulesQuery_ || moduleLoadNoticePending_)
        return;

    moduleLoadNoticePending_ = true;
    try
    {
        runtimeModulesQuery_(RuntimeModulesQueryScope::Status,
            [weak = get_weak(), notice = moduleLoadNotice_, symbolNotice = shellSymbolNotice_,
             symbolFile = SettingsPageSymbolFile(navigation_.Route().page),
             relevant = SettingsPageModules(navigation_.Route().page)](modules::Snapshot snapshot) {
                const auto self = weak.get();
                if (!self) return;
                self->moduleLoadNoticePending_ = false;
                if (self->closed_ || self->moduleLoadNotice_ != notice ||
                    !self->moduleLoadNoticeTimer_.IsEnabled() || snapshot.modules.empty())
                    return;

                std::wstring message;
                for (const auto& status : snapshot.modules)
                {
                    const auto index = static_cast<std::size_t>(status.module);
                    if (index >= modules::kCount || !(relevant & ModuleBit(status.module)) ||
                        !status.allowed || !self->runtimeModulePolicy_.Allows(status.module) ||
                        status.error != ERROR_SYSTEM_INTEGRITY_POLICY_VIOLATION)
                        continue;
                    if (!message.empty()) message += L"\n";
                    message += self->Localize("modules." + std::string(modules::kKeys[index]) + ".name");
                }
                if (!message.empty())
                    message += L"\n" + self->Localize("modules.dllBlockedByPolicy");
                if (std::wstring_view(notice.Message()) != message) notice.Message(message);
                notice.IsOpen(!message.empty());
                if (symbolNotice && symbolFile && self->shellSymbolNotice_ == symbolNotice)
                {
                    const bool explorer = *symbolFile == SymbolFile::Explorer;
                    const auto& status = explorer ? snapshot.explorerSymbols : snapshot.taskbarSymbols;
                    const bool systemFallback = explorer && snapshot.showDesktopFallback;
                    if (status.phase == snowdesktop::taskbar_hook::SymbolPhase::Ready && !systemFallback)
                        symbolNotice.IsOpen(false);
                    else
                        snowdesktop::winui::UpdateShellSymbolNotice(symbolNotice,
                            [self](auto key) { return self->Localize(key); }, *symbolFile, status, systemFallback);
                }
            });
    }
    catch (...)
    {
        moduleLoadNoticePending_ = false;
    }
}

void SettingsShell::RestoreModuleControls()
{
    for (const auto& [weak, enabled] : moduleRestrictedControls_) if (const auto control = weak.get()) control.IsEnabled(enabled);
    moduleRestrictedControls_.clear();
}

void SettingsShell::ApplyModuleRestrictions()
{
    if (!moduleNotice_) return;
    RestoreModuleControls();
    const auto relevant = SettingsPageModules(navigation_.Route().page);
    std::wstring message;
    for (std::size_t i = 0; i < snowdesktop::runtime_modules::kCount; ++i)
    {
        const auto module = static_cast<Module>(i);
        if (!(relevant & ModuleBit(module)) || runtimeModulePolicy_.Allows(module)) continue;
        if (!message.empty()) message += L"\n";
        const auto key = std::string(snowdesktop::runtime_modules::kKeys[i]);
        message += Localize("modules." + key + ".name") + L" · " + Localize("modules." + key + ".impact");
    }
    moduleNotice_.Title(Localize("modules.disabledNotice"));
    moduleNotice_.Message(message); moduleNotice_.IsOpen(!message.empty());
    const auto restrictControl = [this](const muxc::Control& control) {
        for (const auto& [weak, unused] : moduleRestrictedControls_)
        { (void)unused; if (weak.get() == control) return; }
        moduleRestrictedControls_.emplace_back(winrt::make_weak(control), control.IsEnabled());
        control.IsEnabled(false);
    };
    for (const auto& [id, weak] : focusTargets_)
    {
        const auto element = weak.get(); if (!element) continue;
        const auto control = element.try_as<muxc::Control>(); if (!control) continue;
        bool disable = false;
        if (!runtimeModulePolicy_.Allows(Module::Taskbar) && (id == "taskbar.displayMode" || id == "desktopStyle.taskbar.displayMode" || id == "taskbar.suppressSystemTaskbar" || id == "taskbar.autoHide" || id == "dock.suppressSystemTaskbar"))
        {
            if (const auto combo = control.try_as<muxc::ComboBox>(); combo && combo.Items().Size() > 2)
                if (const auto item = combo.Items().GetAt(2).try_as<muxc::ComboBoxItem>()) restrictControl(item);
            continue;
        }
        if (!runtimeModulePolicy_.Allows(Module::Taskbar) && id.starts_with("taskbar.") &&
            id != "taskbar.autoHide" && id != "taskbar.alignment" && id != "taskbar.restartExplorer" &&
            id != "taskbar.systemSettings" && id != "taskbar.systemTheme" && id != "taskbar.systemPanel") disable = true;
        if (!runtimeModulePolicy_.Allows(Module::WindowMinimize) && (id == "dock.windowEffect" || id == "animation.windowEffect")) disable = true;
        if (!runtimeModulePolicy_.Allows(Module::Tray) && (id.starts_with("dock.tray") || id == "statusBar.tray")) disable = true;
        if ((!runtimeModulePolicy_.Allows(Module::StartMenu) || !runtimeModulePolicy_.Allows(Module::Taskbar)) &&
            (id == "dock.startMenuKeepTaskbarHidden" || id == "dock.startMenuKeepTaskbarHiddenOnWinKey")) disable = true;
        if (disable) restrictControl(control);
    }
}

void SettingsShell::RenderConditionalPages()
{
    DebugItem().Visibility(
        navigation_.Visibility().debug
            ? mux::Visibility::Visible
            : mux::Visibility::Collapsed);
}

void SettingsShell::RenderAgentSkillUpdateBadge()
{
    ControlSkillUpdateBadge().Visibility(controlSkillUpdateAvailable_
        ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    auto controlName = Localize("settings.agentOperations.title");
    if (controlSkillUpdateAvailable_) controlName += L", " + Localize("app.settings.widgets_skill_update_available");
    muxa::AutomationProperties::SetName(AgentOperationsItem(), controlName);
    DeveloperSkillUpdateBadge().Visibility(agentSkillUpdateAvailable_
        ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    std::wstring automationName =
        Localize("app.settings.widgets_developer_tools");
    if (agentSkillUpdateAvailable_)
    {
        automationName += L", ";
        automationName +=
            Localize("app.settings.widgets_skill_update_available");
    }
    muxa::AutomationProperties::SetName(DeveloperItem(), automationName);
}

void SettingsShell::RenderControllerStatus(
    const snowdesktop::SettingsSnapshot& snapshot)
{
    if (snapshot.lastActionMessage.empty())
        return;
    StatusInfoBar().Severity(
        snapshot.retryRequired ? muxc::InfoBarSeverity::Warning
                               : muxc::InfoBarSeverity::Informational);
    StatusInfoBar().Title(L"");
    StatusInfoBar().Message(snapshot.lastActionMessage);
    StatusInfoBar().IsClosable(true);
    StatusInfoBar().IsOpen(true);
}

void SettingsShell::ScheduleFocus()
{
    if (closed_)
        return;
    const std::uint64_t generation = navigation_.Generation();
    const SettingsRoute route = navigation_.Route();
    auto lifetime = get_strong();
    DispatcherQueue().TryEnqueue([lifetime, generation, route]() {
        if (!lifetime->closed_ &&
            lifetime->navigation_.Generation() == generation &&
            lifetime->navigation_.Route() == route)
        {
            lifetime->FocusPendingTarget();
        }
    });
}

mux::FrameworkElement SettingsShell::ResolveConditionalFocusTarget(
    bool reveal, snowdesktop::winui::SettingsFocusPrerequisite& prerequisite)
{
    const auto& route = navigation_.Route();
    const auto& focusId = route.focusId;
    prerequisite = {};
    if (focusId.empty()) return nullptr;
    if (route.page == SettingsPage::GameMode && gameModePage_)
        return gameModePage_->FocusTarget(focusId);
    if (route.page == SettingsPage::Widgets && widgetsPage_ &&
        (focusId != "widgets.permissions" || route.itemKey.empty()))
        return widgetsPage_->FocusTarget(focusId);
    if (route.page == SettingsPage::WidgetSettings && widgetSettingsPage_)
        return widgetSettingsPage_->FocusTarget(focusId, reveal, &prerequisite);
    if (route.page == SettingsPage::LargeIcon && largeIconPage_)
        return largeIconPage_->FocusTarget(focusId, &prerequisite, reveal);
    if (statusBarPage_ && (route.page == SettingsPage::StatusBar ||
        (route.page == SettingsPage::AppearanceTheme && focusId.starts_with("statusBar."))))
        return statusBarPage_->FocusTarget(focusId, &prerequisite);
    mux::FrameworkElement target{nullptr};
    if (personalizationPage_ && (route.page == SettingsPage::AppearanceTheme ||
        route.page == SettingsPage::QuickNavigation || route.page == SettingsPage::ThemeManager ||
        route.page == SettingsPage::AppearanceDesktopIcons || route.page == SettingsPage::WidgetBehavior ||
        route.page == SettingsPage::Widgets || route.page == SettingsPage::Dock || route.page == SettingsPage::ContextMenu))
        target = personalizationPage_->FocusTarget(focusId, reveal, &prerequisite);
    if (!target && desktopPage_ && (route.page == SettingsPage::AppearanceDesktopIcons ||
        route.page == SettingsPage::AppearanceIconBeautification || route.page == SettingsPage::DesktopCategories))
        target = desktopPage_->FocusTarget(focusId, reveal, &prerequisite);
    if (!target && dockPage_ && (route.page == SettingsPage::Dock || route.page == SettingsPage::Taskbar ||
        (route.page == SettingsPage::AppearanceTheme && focusId.starts_with("taskbar."))))
        target = dockPage_->FocusTarget(focusId, &prerequisite);
    if (!target && generalPage_ && (route.page == SettingsPage::General ||
        route.page == SettingsPage::QuickNavigation || route.page == SettingsPage::Desktop ||
        route.page == SettingsPage::DesktopPages || route.page == SettingsPage::Dock))
        target = generalPage_->FocusTarget(focusId, &prerequisite, reveal);
    return target;
}

std::wstring SettingsShell::FocusPrerequisiteMessage(
    const snowdesktop::winui::SettingsFocusPrerequisite& prerequisite) const
{
    if (prerequisite.messageKey.empty()) return {};
    auto message = Localize(prerequisite.messageKey);
    if (const auto placeholder = message.find(L"{0}"); placeholder != std::wstring::npos)
        message.replace(placeholder, 3, prerequisite.controlName);
    return message;
}

void SettingsShell::RefreshFocusPrerequisite()
{
    // A control/snapshot may satisfy or change the prerequisite after arrival.
    // This lookup only updates an already visible explanation: no expanding,
    // scrolling, focus changes, metadata writes or reopening a dismissed bar.
    if (!FocusPrerequisiteInfoBar().IsOpen()) return;
    snowdesktop::winui::SettingsFocusPrerequisite prerequisite;
    (void)ResolveConditionalFocusTarget(false, prerequisite);
    const auto message = FocusPrerequisiteMessage(prerequisite);
    if (message.empty()) FocusPrerequisiteInfoBar().IsOpen(false);
    else if (FocusPrerequisiteInfoBar().Message() != winrt::hstring(message))
        FocusPrerequisiteInfoBar().Message(message);
}

void SettingsShell::FocusPendingTarget()
{
    focusPendingLayout_ = false;
    if (restoreLargeIconParent_)
    {
        restoreLargeIconParent_ = false;
        if (auto target = largeIconParentFocus_.get()) (void)target.Focus(mux::FocusState::Keyboard);
        else (void)PageScrollViewer().Focus(mux::FocusState::Programmatic);
        PageScrollViewer().ChangeView(nullptr, largeIconParentOffset_, nullptr, true);
        return;
    }
    const auto& focusId = navigation_.Route().focusId;
    if (navigation_.Route().page == SettingsPage::DesktopStyle && desktopStylePage_)
        desktopStylePage_->Activate(focusId);
    if (navigation_.Route().page == SettingsPage::General &&
        focusId.starts_with("start."))
    {
        // The guide lives at the top of General. Selecting a section and
        // scrolling there needs no forced focus on SelectorBarItem: during
        // view replacement its internal presenter may not be realized yet
        // (the initialization crash dump stops inside WinUI's Focus call).
        // Normal Tab/arrow navigation still enters the native controls.
        if (generalPage_) generalPage_->Activate(focusId);
        PageScrollViewer().ChangeView(nullptr, 0.0, nullptr, true);
        return;
    }
    const auto& route = navigation_.Route();
    if (focusId.empty())
    {
        const auto offset = pageOffsets_.find(route.page);
        PageScrollViewer().ChangeView(nullptr, offset == pageOffsets_.end() ? 0.0 : offset->second, nullptr, true);
    }
    if (route.page == SettingsPage::Widgets && widgetsPage_ &&
        focusId == "widgets.permissions" && !route.itemKey.empty())
    {
        // Never move keyboard focus behind an open dialog. The route gate is
        // consumed before ShowAsync so snapshot/layout retries cannot reopen it.
        if (activeDialog_) return;
        if (navigationFeedback_.ConsumePackagePermissionEditor(
                IsLoaded() && widgetsPage_->CanOpenPackagePermissions(route.itemKey)))
        {
            widgetsPage_->OpenPackagePermissions(route.itemKey);
            return;
        }
    }
    if (!focusId.empty())
    {
        snowdesktop::winui::SettingsFocusPrerequisite prerequisite;
        auto target = ResolveConditionalFocusTarget(true, prerequisite);
        if (!target && route.page == SettingsPage::Widgets && focusId == "widgets.permissions" && !route.itemKey.empty() && widgetsPage_)
            target = widgetsPage_->FocusPackagePermissions(route.itemKey);
        if (!target)
        {
            const auto refreshTarget = [this](std::string id, const mux::FrameworkElement& element) {
                RegisterFocusTarget(std::move(id), element);
            };
            if (route.page == SettingsPage::StatusBar && statusBarPage_)
                statusBarPage_->RegisterFocusTargets(refreshTarget);
            if (route.page == SettingsPage::DesktopStyle && desktopStylePage_)
                desktopStylePage_->RegisterFocusTargets(refreshTarget);
            if (!target)
                if (const auto it = focusTargets_.find(focusId); it != focusTargets_.end()) target = it->second.get();
        }
        if (target)
        {
            bool expanded = false;
            ExpandFocusContainers(PageCards(), target, expanded);
            auto parent = VisualParent(target);
            while (parent && parent != PageCards())
            {
                if (const auto expander = parent.try_as<muxc::Expander>(); expander && !expander.IsExpanded())
                { expander.IsExpanded(true); expanded = true; }
                parent = VisualParent(parent);
            }
            if (expanded || !target.IsLoaded() || target.ActualHeight() <= 0)
            { focusPendingLayout_ = true; return; }
            HighlightSetting(target, FocusPrerequisiteMessage(prerequisite));
            (void)target.Focus(mux::FocusState::Programmatic);
            return;
        }
    }
    FocusPrerequisiteInfoBar().IsOpen(false);
    (void)PageScrollViewer().Focus(mux::FocusState::Programmatic);
}

void SettingsShell::HighlightSetting(const mux::FrameworkElement& target,
    const std::wstring& prerequisiteMessage)
{
    // A snapshot/layout refresh must not replay a locator the user has already
    // seen or dismissed. Explicit navigation rearms it, including the same route.
    const bool newLocator = navigationFeedback_.ConsumeHighlight();
    // A dismissed prerequisite stays dismissed during snapshot/layout updates.
    // An open message follows the current blocker and disappears when satisfied.
    // Keep it separate from operation errors and Steam unlock feedback.
    if (prerequisiteMessage.empty())
        FocusPrerequisiteInfoBar().IsOpen(false);
    else if (newLocator || FocusPrerequisiteInfoBar().IsOpen())
    {
        FocusPrerequisiteInfoBar().Message(prerequisiteMessage);
        FocusPrerequisiteInfoBar().IsOpen(true);
    }
    if (!newLocator) return;
    StopFocusHighlight();
    // Locate the outer setting card, ignoring labeled rows, nested expanders
    // and Borders inside editor templates. Never fall back to a single control.
    const auto cardStyle = Resources().Lookup(winrt::box_value(L"SettingsShellCardStyle")).as<mux::Style>();
    const auto buttonStyle = Resources().Lookup(winrt::box_value(L"SettingsShellCardButtonStyle")).as<mux::Style>();
    mux::FrameworkElement region{nullptr};
    auto node = target.as<mux::DependencyObject>();
    while (node && node != PageCards())
    {
        if (auto element = node.try_as<mux::FrameworkElement>())
        {
            if (element.Style() == cardStyle || element.Style() == buttonStyle ||
                element.Resources().HasKey(winrt::box_value(L"SnowDesktopSettingsCard")) ||
                node.try_as<muxc::Expander>())
                region = element;
        }
        node = muxm::VisualTreeHelper::GetParent(node);
    }
    mux::BringIntoViewOptions options;
    options.AnimationDesired(false);
    (region ? region : target).StartBringIntoView(options);
    if (!region) return;
    highlightTarget_ = winrt::make_weak(region);
    UpdateFocusHighlight();

    namespace animation = winrt::Microsoft::UI::Xaml::Media::Animation;
    animation::DoubleAnimation pulse;
    pulse.From(0.0);
    pulse.To(1.0);
    pulse.Duration(mux::DurationHelper::FromTimeSpan(std::chrono::milliseconds(400)));
    pulse.AutoReverse(true);
    pulse.RepeatBehavior(animation::RepeatBehaviorHelper::FromCount(3));
    pulse.FillBehavior(animation::FillBehavior::Stop);
    animation::Storyboard::SetTarget(pulse, FocusHighlight());
    animation::Storyboard::SetTargetProperty(pulse, L"Opacity");
    focusAnimation_ = animation::Storyboard{};
    focusAnimation_.Children().Append(pulse);
    const auto serial = focusAnimationSerial_;
    focusAnimationCompletedToken_ = focusAnimation_.Completed(
        [weak = get_weak(), serial](auto&&, auto&&) {
            if (const auto self = weak.get(); self && !self->closed_ &&
                self->focusAnimationSerial_ == serial)
                self->StopFocusHighlight();
        });
    focusAnimation_.Begin();
}

void SettingsShell::StopFocusHighlight() noexcept
{
    // Clear the target before layout runs again; a late completion from an old
    // route must not clear a newer card's animation.
    ++focusAnimationSerial_;
    highlightTarget_ = {};
    auto animation = std::exchange(focusAnimation_, nullptr);
    const auto completed = std::exchange(focusAnimationCompletedToken_, {});
    try
    {
        if (animation)
        {
            if (completed.value) animation.Completed(completed);
            animation.Stop();
        }
        FocusHighlightLayer().Visibility(mux::Visibility::Collapsed);
        FocusHighlight().Opacity(0);
    }
    catch (...)
    {
    }
}

void SettingsShell::UpdateFocusHighlight()
{
    const auto target = highlightTarget_.get();
    if (!target || !target.IsLoaded() || target.Visibility() != mux::Visibility::Visible)
    {
        if (target || focusAnimation_) StopFocusHighlight();
        return;
    }
    const auto bounds = target.TransformToVisual(PageContentGrid()).TransformBounds(
        {0, 0, static_cast<float>(target.ActualWidth()), static_cast<float>(target.ActualHeight())});
    // This overlay shares the scroll content's coordinates, has no layout
    // footprint and receives no input. Only update changed values during layout.
    const auto highlight = FocusHighlight();
    if (highlight.Width() != bounds.Width) highlight.Width(bounds.Width);
    if (highlight.Height() != bounds.Height) highlight.Height(bounds.Height);
    if (muxc::Canvas::GetLeft(highlight) != bounds.X) muxc::Canvas::SetLeft(highlight, bounds.X);
    if (muxc::Canvas::GetTop(highlight) != bounds.Y) muxc::Canvas::SetTop(highlight, bounds.Y);
    FocusHighlightLayer().Visibility(mux::Visibility::Visible);
}

void SettingsShell::RequestRoute(const SettingsRoute& route)
{
    (void)Navigate(route, true);
}

std::wstring SettingsShell::Localize(std::string_view key) const
{
    if (localizer_)
    {
        std::wstring localized = localizer_(key);
        if (!localized.empty())
            return localized;
    }
    return DefaultLocalizedString(key);
}

std::wstring SettingsShell::PageSubjectName(SettingsPage page) const
{
    const auto& route = navigation_.Route();
    if (page != route.page) return {};
    if (page == SettingsPage::LargeIcon && largeIconPage_)
        return std::wstring(largeIconPage_->NameForKey(route.itemKey));
    if (page == SettingsPage::WidgetSettings)
    {
        if (HasUnavailableWidgetSettings())
            return unavailableWidgetSettings_->status
                ? unavailableWidgetSettings_->status->name : std::wstring{};
        if (widgetSettingsPage_ && widgetSettingsPage_->WidgetId() == route.widgetInstanceId)
            return std::wstring(winrt::to_hstring(widgetSettingsPage_->WidgetName()));
    }
    return {};
}

std::wstring SettingsShell::PageTitleText(SettingsPage page) const
{
    if (const auto name = PageSubjectName(page); !name.empty())
        return page == SettingsPage::WidgetSettings ? Localize("app.settings.widgets") + L" · " + name : name;
    return Localize(snowdesktop::SettingsPageTitleKey(page));
}

std::wstring SettingsShell::PageDescriptionText(SettingsPage) const
{
    // Page titles and section headings already identify the available settings.
    // Keep effect/constraint guidance beside its control; search descriptions
    // remain in the independent settings catalogue.
    return {};
}

muxc::NavigationViewItem SettingsShell::NavigationItemForPage(
    SettingsPage page)
{
    switch (page)
    {
    case SettingsPage::Home: return GeneralItem();
    case SettingsPage::QuickNavigation: return QuickNavigationItem();
    case SettingsPage::General: return GeneralItem();
    case SettingsPage::ContextMenu: return ContextMenuItem();
    case SettingsPage::Calendar: return CalendarItem();
    case SettingsPage::ScreenTime: return ScreenTimeItem();
    case SettingsPage::GameMode: return GameModeItem();
    case SettingsPage::AnimationPerformance: return AnimationItem();
    case SettingsPage::Personalization:
    case SettingsPage::AppearanceTheme: return AppearanceThemeItem();
    case SettingsPage::ThemeManager: return ThemeManagerItem();
    case SettingsPage::IconLibrary: return IconLibraryItem();
    case SettingsPage::AppearanceWidgets: return AppearanceThemeItem();
    case SettingsPage::WidgetBehavior: return WidgetBehaviorItem();
    case SettingsPage::AppearanceDesktopIcons:
        return AppearanceDesktopIconsItem();
    case SettingsPage::AppearanceIconBeautification:
        return AppearanceIconBeautificationItem();
    case SettingsPage::Desktop: return DesktopItem();
    case SettingsPage::LargeIcon: return AppearanceDesktopIconsItem();
    case SettingsPage::DesktopPages: return PagesItem();
    case SettingsPage::DesktopCategories: return CategoriesItem();
    case SettingsPage::Dock:
    case SettingsPage::DockAndTaskbar: return DockItem();
    case SettingsPage::DesktopStyle: return DesktopStyleItem();
    case SettingsPage::Taskbar: return TaskbarItem();
    case SettingsPage::StatusBar: return StatusBarItem();
    case SettingsPage::Widgets:
    case SettingsPage::WidgetSettings: return WidgetsItem();
    case SettingsPage::BackupAndData: return BackupItem();
    case SettingsPage::RuntimeModules: return RuntimeModulesItem();
    case SettingsPage::DesktopContentStorage: return DesktopContentStorageItem();
    case SettingsPage::DiagnosticLogs: return DiagnosticLogsItem();
    case SettingsPage::AgentOperations: return AgentOperationsItem();
    case SettingsPage::About: return AboutItem();
    case SettingsPage::DeveloperTools: return DeveloperItem();
    case SettingsPage::Debug: return DebugItem();
    default: return nullptr;
    }
}

bool SettingsShell::TrySelectSearchResult(
    const winrt::Windows::Foundation::IInspectable& selectedItem)
{
    if (!selectedItem)
        return false;
    const std::size_t count = (std::min)(
        searchResults_.size(), static_cast<std::size_t>(searchItems_.Size()));
    for (std::size_t index = 0; index < count; ++index)
    {
        // Resolve by item identity so equal localized labels keep their routes.
        if (searchItems_.GetAt(static_cast<std::uint32_t>(index)) ==
            selectedItem)
        {
            SearchPopup().IsOpen(false);
            RequestRoute(searchResults_[index].route);
            return true;
        }
    }
    return false;
}

muxc::Border SettingsShell::CreatePlaceholderCard(
    std::string focusId,
    std::string_view titleKey,
    std::string_view descriptionKey)
{
    muxc::Border card;
    card.Style(Resources().Lookup(
        winrt::box_value(L"SettingsShellCardStyle")).as<mux::Style>());
    card.Tag(winrt::box_value(winrt::to_hstring(focusId)));
    card.IsTabStop(true);
    card.UseSystemFocusVisuals(true);

    muxc::StackPanel content;
    content.Spacing(3);
    muxc::TextBlock title;
    title.Text(Localize(titleKey));
    title.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
    title.TextWrapping(mux::TextWrapping::Wrap);
    muxc::TextBlock description;
    description.Text(Localize(descriptionKey));
    description.Opacity(0.72);
    description.TextWrapping(mux::TextWrapping::Wrap);
    content.Children().Append(title);
    content.Children().Append(description);
    card.Child(content);
    muxa::AutomationProperties::SetName(card, title.Text());
    RegisterFocusTarget(std::move(focusId), card);
    return card;
}

winrt::fire_and_forget SettingsShell::ShowConfirmationAsync(
    SettingsShellDialogRequest request,
    DialogCompletedCallback completed)
{
    auto lifetime = get_strong();
    try
    {
        if (activeDialog_)
            activeDialog_.Hide();
        muxc::ContentDialog dialog;
        activeDialog_ = dialog;
        dialog.XamlRoot(XamlRoot());
        dialog.Title(winrt::box_value(request.title));
        dialog.Content(winrt::box_value(request.message));
        if (request.detailsList)
        {
            muxc::StackPanel content;
            content.Spacing(8);
            muxc::TextBlock message;
            message.Text(request.message);
            message.TextWrapping(mux::TextWrapping::Wrap);
            content.Children().Append(message);
            muxc::TextBlock label;
            label.Text(request.detailsList->title);
            content.Children().Append(label);
            muxc::ListView entries;
            entries.MaxHeight(192);
            entries.SelectionMode(muxc::ListViewSelectionMode::None);
            muxc::ScrollViewer::SetHorizontalScrollBarVisibility(entries, muxc::ScrollBarVisibility::Auto);
            muxa::AutomationProperties::SetName(entries, label.Text());
            for (const auto& name : request.detailsList->items)
                entries.Items().Append(winrt::box_value(name));
            content.Children().Append(entries);
            dialog.Content(content);
        }
        muxc::FlipView gallery{nullptr};
        std::vector<muxmi::BitmapImage> previewBitmaps;
        std::vector<std::wstring> previewTitles;
        std::shared_ptr<PreviewLightbox> lightbox;
        if (!request.previewImages.empty() || !request.previewImagePath.empty())
        {
            muxc::StackPanel content; content.Spacing(8);
            gallery = muxc::FlipView{}; gallery.MaxWidth(400); gallery.Height(270);
            if (request.previewImages.empty()) request.previewImages.push_back({L"", request.previewImagePath});
            for (std::size_t index = 0; index < request.previewImages.size(); ++index)
            {
                const auto& item = request.previewImages[index];
                const auto file = co_await winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(item.path);
                const auto stream = co_await file.OpenReadAsync();
                winrt::Microsoft::UI::Xaml::Media::Imaging::BitmapImage bitmap;
                co_await bitmap.SetSourceAsync(stream);
                if (bitmap.PixelWidth() <= 0 || bitmap.PixelHeight() <= 0)
                    throw winrt::hresult_invalid_argument();
                if (closed_ || request.generation != navigation_.Generation())
                {
                    if (completed) completed(false);
                    co_return;
                }
                muxc::StackPanel slide; slide.Spacing(4);
                muxc::Image image; image.Source(bitmap); image.Height(236);
                previewBitmaps.push_back(bitmap);
                previewTitles.push_back(item.title.empty() ? request.title : item.title);
                image.Stretch(winrt::Microsoft::UI::Xaml::Media::Stretch::Uniform);
                muxc::TextBlock label;
                label.Text(item.title + L"  " + std::to_wstring(index + 1) + L" / " + std::to_wstring(request.previewImages.size()));
                label.HorizontalAlignment(mux::HorizontalAlignment::Center);
                slide.Children().Append(image); slide.Children().Append(label);
                gallery.Items().Append(slide);
            }
            content.Children().Append(gallery);
            muxc::Button enlarge;
            enlarge.Content(winrt::box_value(Localize("themeLibrary.enlargePreview")));
            enlarge.HorizontalAlignment(mux::HorizontalAlignment::Center);
            muxa::AutomationProperties::SetAutomationId(enlarge, L"PreviewEnlargeButton");
            lightbox = PreviewLightbox::Create(XamlRoot(), std::move(previewBitmaps),
                std::move(previewTitles), gallery, enlarge,
                {Localize("themeLibrary.closePreview"), Localize("themeLibrary.fitPreview"),
                 Localize("themeLibrary.zoomOut"), Localize("themeLibrary.zoomIn"),
                 Localize("app.settings.page_navigation_previous"), Localize("app.settings.page_navigation_next")});
            enlarge.Click([weak = std::weak_ptr{lightbox}, current = winrt::make_weak(gallery)](const auto&, const auto&) {
                if (auto viewer = weak.lock()) if (auto slides = current.get()) viewer->Open(slides.SelectedIndex());
            });
            for (std::uint32_t index = 0; index < gallery.Items().Size(); ++index)
            {
                auto image = gallery.Items().GetAt(index).as<muxc::StackPanel>().Children().GetAt(0).as<muxc::Image>();
                image.Tapped([weak = std::weak_ptr{lightbox}, index](const auto&, const muxi::TappedRoutedEventArgs& args) {
                    if (auto viewer = weak.lock()) viewer->Open(static_cast<int>(index));
                    args.Handled(true);
                });
            }
            content.Children().Append(enlarge);
            muxc::TextBlock caption; caption.Text(request.message);
            caption.TextWrapping(mux::TextWrapping::Wrap);
            content.Children().Append(caption);
            dialog.Content(content);
        }
        dialog.PrimaryButtonText(request.primaryButtonText);
        dialog.CloseButtonText(request.closeButtonText);
        muxc::TextBox nameInput{nullptr};
        if (request.textInput)
        {
            muxc::StackPanel inputContent;
            inputContent.Spacing(12);
            muxc::TextBlock help;
            help.Text(request.message);
            help.TextWrapping(mux::TextWrapping::Wrap);
            inputContent.Children().Append(help);
            nameInput = muxc::TextBox{};
            nameInput.Header(winrt::box_value(request.textInput->label));
            nameInput.MaxLength(request.textInput->maxLength);
            nameInput.Text(request.textInput->value);
            nameInput.SelectAll();
            muxa::AutomationProperties::SetAutomationId(nameInput, L"SettingsDialogNameInput");
            const auto nonBlank = [](std::wstring_view text) {
                return text.find_first_not_of(L" \t\r\n") != std::wstring_view::npos;
            };
            dialog.IsPrimaryButtonEnabled(nonBlank(nameInput.Text().c_str()));
            nameInput.TextChanged([weakInput = winrt::make_weak(nameInput), weakDialog = winrt::make_weak(dialog), nonBlank](const auto&, const auto&) {
                if (const auto input = weakInput.get())
                    if (const auto current = weakDialog.get())
                        current.IsPrimaryButtonEnabled(nonBlank(input.Text().c_str()));
            });
            inputContent.Children().Append(nameInput);
            dialog.Content(inputContent);
        }
        dialog.DefaultButton(
            (request.destructive || request.defaultClose) ? muxc::ContentDialogButton::Close
                                : muxc::ContentDialogButton::Primary);
        [[maybe_unused]] const auto closedRevoker = dialog.Closed(winrt::auto_revoke,
            [weak = std::weak_ptr{lightbox}](const auto&, const auto&) {
                if (auto viewer = weak.lock()) viewer->Close();
            });
        const auto result = co_await dialog.ShowAsync();
        if (activeDialog_ == dialog)
            activeDialog_ = nullptr;
        if (!closed_ && request.generation == navigation_.Generation() &&
            completed)
        {
            if (result == muxc::ContentDialogResult::Primary && request.textInput && request.textInput->completed)
                request.textInput->completed(nameInput.Text().c_str());
            completed(result == muxc::ContentDialogResult::Primary);
        }
    }
    catch (...)
    {
        activeDialog_ = nullptr;
        if (!closed_ && request.generation == navigation_.Generation() &&
            completed)
        {
            completed(false);
        }
    }
}

winrt::fire_and_forget SettingsShell::ShowWidgetInstallConfirmationAsync(
    std::uint64_t generation,
    SettingsRoute route,
    snowdesktop::winui::WidgetInstallConfirmationRequest request,
    DialogCompletedCallback completed)
{
    auto lifetime = get_strong();
    try
    {
        if (activeDialog_)
            activeDialog_.Hide();

        muxc::ContentDialog dialog;
        activeDialog_ = dialog;
        dialog.XamlRoot(XamlRoot());
        dialog.Title(winrt::box_value(Localize(
            "app.settings.widgets_confirm_install")));
        const bool hasLockWarning = std::any_of(request.reasons.begin(), request.reasons.end(),
            [](const auto& reason) {
                return reason.kind == snowdesktop::winui::
                    WidgetInstallConfirmationReasonKind::FileLockWarning;
            });
        dialog.PrimaryButtonText(Localize(hasLockWarning
            ? "settings.widgets.install.anyway"
            : "app.settings.widgets_confirm_install"));
        dialog.CloseButtonText(Localize("app.settings.cancel"));
        dialog.DefaultButton(hasLockWarning ? muxc::ContentDialogButton::Close
            : muxc::ContentDialogButton::Primary);

        muxc::StackPanel content;
        content.Spacing(8.0);
        content.MaxWidth(620.0);
        const auto appendText = [&](std::wstring text,
                                    bool emphasized = false) {
            muxc::TextBlock block;
            block.Text(std::move(text));
            block.TextWrapping(mux::TextWrapping::Wrap);
            if (emphasized)
            {
                block.FontWeight(
                    winrt::Windows::UI::Text::FontWeights::SemiBold());
            }
            content.Children().Append(block);
        };

        appendText(Localize(hasLockWarning
                ? "settings.widgets.install.lockWarning"
                : request.reasons.empty()
                    ? "settings.widgets.install.reviewPrompt"
                    : "app.settings.widgets_install_confirm"));
        if (!request.packageName.empty())
            appendText(request.packageName, true);
        if (!request.version.empty())
        {
            appendText(Localize("app.settings.version") + L": " +
                request.version);
        }
        if (!request.packageId.empty())
        {
            appendText(Localize("app.settings.widgets_package_id") +
                L": " + request.packageId);
        }
        if (!request.sha256.empty())
        {
            appendText(Localize("settings.widgets.install.fingerprint") +
                L":\n" + request.sha256);
        }

        for (const auto& reason : request.reasons)
        {
            std::wstring description;
            switch (reason.kind)
            {
            case snowdesktop::winui::
                    WidgetInstallConfirmationReasonKind::NewPermission:
            {
                std::wstring value = reason.value;
                if (!reason.valueLabelKey.empty())
                    value = Localize(reason.valueLabelKey);
                description = FormatSingleValue(Localize(
                    "app.settings.widgets_new_permission"), value);
                break;
            }
            case snowdesktop::winui::
                    WidgetInstallConfirmationReasonKind::NewWebsite:
                description = FormatSingleValue(Localize(
                    "app.settings.widgets_new_website"), reason.value);
                break;
            case snowdesktop::winui::
                    WidgetInstallConfirmationReasonKind::SourceChange:
                description = Localize(
                    "app.settings.widgets_source_change");
                break;
            case snowdesktop::winui::
                    WidgetInstallConfirmationReasonKind::Other:
            case snowdesktop::winui::
                    WidgetInstallConfirmationReasonKind::FileLockWarning:
            default:
                break;
            }
            if (!description.empty())
                appendText(L"• " + description);
        }

        if (!request.technicalDetails.empty())
        {
            muxc::Expander technicalDetails;
            technicalDetails.HorizontalAlignment(
                mux::HorizontalAlignment::Stretch);
            technicalDetails.HorizontalContentAlignment(
                mux::HorizontalAlignment::Stretch);
            technicalDetails.Header(winrt::box_value(Localize(
                "app.settings.widgets_technical_details")));
            muxc::TextBlock details;
            details.Text(request.technicalDetails);
            details.TextWrapping(mux::TextWrapping::Wrap);
            details.IsTextSelectionEnabled(true);
            technicalDetails.Content(details);
            muxa::AutomationProperties::SetName(technicalDetails,
                Localize("app.settings.widgets_technical_details"));
            content.Children().Append(technicalDetails);
        }

        muxc::ScrollViewer scroller;
        scroller.MaxHeight(560.0);
        scroller.VerticalScrollBarVisibility(
            muxc::ScrollBarVisibility::Auto);
        scroller.Content(content);
        dialog.Content(scroller);

        const auto result = co_await dialog.ShowAsync();
        if (activeDialog_ == dialog)
            activeDialog_ = nullptr;
        if (!closed_ && generation == navigation_.Generation() &&
            navigation_.Route() == route && completed)
        {
            completed(result == muxc::ContentDialogResult::Primary);
        }
    }
    catch (...)
    {
        activeDialog_ = nullptr;
        if (!closed_ && generation == navigation_.Generation() &&
            navigation_.Route() == route && completed)
        {
            completed(false);
        }
    }
}

winrt::fire_and_forget SettingsShell::ShowWidgetPermissionEditorAsync(
    std::uint64_t generation,
    SettingsRoute route,
    snowdesktop::winui::WidgetPermissionEditorRequest request,
    snowdesktop::winui::WidgetsPageActions::PermissionEditorCompletion
        completed)
{
    auto lifetime = get_strong();
    mux::DispatcherTimer nativeTimer;
    std::vector<std::function<void()>> nativeRevokers;
    struct NativeDialogCleanup
    {
        mux::DispatcherTimer timer;
        std::vector<std::function<void()>>& revokers;
        ~NativeDialogCleanup()
        {
            try { timer.Stop(); } catch (...) {}
            for (auto& revoke : revokers) { try { revoke(); } catch (...) {} }
        }
    } nativeCleanup{ nativeTimer, nativeRevokers };
    try
    {
        if (activeDialog_)
            activeDialog_.Hide();

        muxc::ContentDialog dialog;
        activeDialog_ = dialog;
        dialog.XamlRoot(XamlRoot());
        std::wstring title = Localize(
            "app.settings.widgets_manage_permissions");
        if (!request.packageName.empty())
            title += L" — " + request.packageName;
        dialog.Title(winrt::box_value(title));
        dialog.PrimaryButtonText(Localize("app.settings.apply"));
        if (request.canRevoke)
        {
            dialog.SecondaryButtonText(Localize(
                "app.settings.widgets_revoke_permissions"));
        }
        dialog.CloseButtonText(Localize("app.settings.cancel"));
        const bool reviewsNativeHelpers = !request.nativeHelpers.empty();
        dialog.DefaultButton(reviewsNativeHelpers ? muxc::ContentDialogButton::None : muxc::ContentDialogButton::Primary);

        muxc::StackPanel content;
        content.Spacing(8.0);
        content.MaxWidth(620.0);
        std::vector<std::pair<std::wstring, muxc::CheckBox>> editors;
        editors.reserve(request.permissions.size());
        const auto appendHeading = [&](const muxc::StackPanel& panel, std::string_view key) {
            muxc::TextBlock heading;
            heading.Text(Localize(key));
            heading.FontWeight(
                winrt::Windows::UI::Text::FontWeights::SemiBold());
            heading.TextWrapping(mux::TextWrapping::Wrap);
            panel.Children().Append(heading);
        };
        const auto appendPermission = [&](const auto& permission) {
            std::wstring label = permission.label;
            if (!permission.labelKey.empty())
                label = Localize(permission.labelKey);
            if (label.empty()) label = permission.id;
            muxc::CheckBox check;
            check.Content(winrt::box_value(label));
            check.IsChecked(permission.granted);
            check.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
            check.UseSystemFocusVisuals(true);
            muxa::AutomationProperties::SetName(check, label);
            content.Children().Append(check);
            editors.emplace_back(permission.id, check);
        };

        const bool hasRequired = std::any_of(request.permissions.begin(),
            request.permissions.end(), [](const auto& permission) {
                return permission.required;
            });
        if (hasRequired)
        {
            appendHeading(content,
                "app.widget_permission.permissions_required_heading");
            muxc::TextBlock notice;
            notice.Text(Localize(
                "app.settings.widgets_permission_required_notice"));
            notice.Opacity(0.72);
            notice.TextWrapping(mux::TextWrapping::Wrap);
            content.Children().Append(notice);
            for (const auto& permission : request.permissions)
                if (permission.required) appendPermission(permission);
        }
        const bool hasOptional = std::any_of(request.permissions.begin(),
            request.permissions.end(), [](const auto& permission) {
                return !permission.required;
            });
        if (hasOptional)
        {
            appendHeading(content,
                "app.widget_permission.permissions_optional_heading");
            for (const auto& permission : request.permissions)
                if (!permission.required) appendPermission(permission);
        }
        if (!request.declaredNetworkDomains.empty())
        {
            appendHeading(content, "app.widget_permission.domains_heading");
            for (const std::wstring& domain :
                 request.declaredNetworkDomains)
            {
                muxc::TextBlock item;
                item.Text(L"• " + domain);
                item.TextWrapping(mux::TextWrapping::Wrap);
                content.Children().Append(item);
            }
        }
        muxc::CheckBox nativeAcknowledgment;
        muxc::InfoBar nativeWarning{nullptr};
        constexpr auto nativeReviewDelay = std::chrono::seconds(10);
        const auto started = std::make_shared<std::chrono::steady_clock::time_point>();
        std::function<void()> updateNativeGate;
        if (reviewsNativeHelpers)
        {
            muxc::StackPanel nativeDetails;
            nativeDetails.Spacing(8.0);
            muxc::TextBlock identity;
            identity.Text(request.author + L" · " + request.version + L" · " + request.sourceId + L" · " + request.sourceExternalItemId);
            identity.TextWrapping(mux::TextWrapping::Wrap);
            identity.FontSize(12.0);
            identity.Margin({0.0, 8.0, 0.0, 4.0});
            nativeDetails.Children().Append(identity);
            for (const auto& helper : request.nativeHelpers)
            {
                muxc::StackPanel details;
                details.Spacing(8.0);
                details.Margin({0.0, 0.0, 0.0, 8.0});
                const auto appendExplanation = [&](std::string_view key, const std::wstring& value) {
                    muxc::StackPanel section;
                    section.Spacing(3.0);
                    appendHeading(section, key);
                    muxc::TextBlock text;
                    text.Text(value);
                    text.TextWrapping(mux::TextWrapping::Wrap);
                    text.IsTextSelectionEnabled(true);
                    section.Children().Append(text);
                    details.Children().Append(section);
                };
                appendExplanation("app.widget_permission.native_program", helper.path + L"\nSHA-256\n" + helper.sha256);
                appendExplanation("app.widget_permission.native_purpose", helper.purpose);
                appendExplanation("app.widget_permission.native_operations", helper.operations);
                appendExplanation("app.widget_permission.native_reason", helper.reason);
                appendExplanation("app.widget_permission.native_denied", helper.denied);
                nativeDetails.Children().Append(details);
            }
            content.Children().Append(nativeDetails);
            nativeWarning = muxc::InfoBar();
            nativeWarning.IsOpen(true);
            nativeWarning.IsClosable(false);
            nativeWarning.Severity(muxc::InfoBarSeverity::Warning);
            nativeWarning.Message(Localize("app.widget_permission.native_warning"));
            nativeWarning.Margin({0.0, 0.0, 0.0, 12.0});
            muxc::TextBlock acknowledgmentText;
            acknowledgmentText.Text(Localize("app.widget_permission.native_acknowledge"));
            acknowledgmentText.TextWrapping(mux::TextWrapping::Wrap);
            nativeAcknowledgment.Content(acknowledgmentText);
            nativeAcknowledgment.Margin({0.0, 12.0, 0.0, 0.0});
            nativeAcknowledgment.IsChecked(false);
            muxa::AutomationProperties::SetName(nativeAcknowledgment, Localize("app.widget_permission.native_acknowledge"));
            updateNativeGate = [this, dialog, editors, nativeDetails, nativeWarning, nativeAcknowledgment,
                nativeTimer, nativeReviewDelay, started] {
                const bool selected = std::any_of(editors.begin(), editors.end(), [](const auto& entry) {
                    const auto checked = entry.second.IsChecked();
                    return entry.first == L"native.execute" && checked && checked.Value();
                });
                const auto visibility = selected ? mux::Visibility::Visible : mux::Visibility::Collapsed;
                if (nativeDetails.Visibility() != visibility)
                {
                    nativeWarning.Visibility(visibility);
                    nativeDetails.Visibility(visibility);
                    nativeAcknowledgment.Visibility(visibility);
                }
                const auto now = std::chrono::steady_clock::now();
                if (!selected)
                {
                    *started = {};
                    const auto acknowledged = nativeAcknowledgment.IsChecked();
                    if (acknowledged && acknowledged.Value()) nativeAcknowledgment.IsChecked(false);
                }
                else if (nativeTimer.IsEnabled() && *started == std::chrono::steady_clock::time_point{})
                {
                    // The timer is enabled once the dialog opens.
                    *started = now;
                }
                const auto elapsed = *started == std::chrono::steady_clock::time_point{} ? 0LL :
                    std::chrono::duration_cast<std::chrono::seconds>(now - *started).count();
                const auto remaining = std::max(0LL, nativeReviewDelay.count() - elapsed);
                const auto acknowledged = nativeAcknowledgment.IsChecked();
                dialog.IsPrimaryButtonEnabled(!selected || (remaining == 0 && acknowledged && acknowledged.Value()));
                auto label = Localize("app.settings.apply");
                if (selected && remaining > 0)
                {
                    label = Localize("app.widget_permission.native_countdown");
                    const auto marker = label.find(L"%s");
                    if (marker != std::wstring::npos) label.replace(marker, 2, std::to_wstring(remaining));
                }
                dialog.PrimaryButtonText(label);
            };
            nativeTimer.Interval(std::chrono::milliseconds(200));
            const auto tick = nativeTimer.Tick([updateNativeGate](const auto&, const auto&) { updateNativeGate(); });
            nativeRevokers.push_back([nativeTimer, tick] { nativeTimer.Tick(tick); });
            const auto opened = dialog.Opened([nativeTimer, updateNativeGate](const auto&, const auto&) {
                nativeTimer.Start();
                updateNativeGate();
            });
            nativeRevokers.push_back([dialog, opened] { dialog.Opened(opened); });
            const auto observe = [&](muxc::CheckBox check) {
                const auto checked = check.Checked([updateNativeGate](const auto&, const auto&) { updateNativeGate(); });
                const auto unchecked = check.Unchecked([updateNativeGate](const auto&, const auto&) { updateNativeGate(); });
                nativeRevokers.push_back([check, checked, unchecked] { check.Checked(checked); check.Unchecked(unchecked); });
            };
            observe(nativeAcknowledgment);
            for (const auto& entry : editors) if (entry.first == L"native.execute") observe(entry.second);
            const auto clicked = dialog.PrimaryButtonClick([updateNativeGate, dialog](const auto&, const muxc::ContentDialogButtonClickEventArgs& args) {
                updateNativeGate();
                if (!dialog.IsPrimaryButtonEnabled()) args.Cancel(true);
            });
            nativeRevokers.push_back([dialog, clicked] { dialog.PrimaryButtonClick(clicked); });
            updateNativeGate();
        }
        muxc::ScrollViewer scroller;
        scroller.MaxHeight(reviewsNativeHelpers ? 420.0 : 560.0);
        scroller.VerticalScrollBarVisibility(
            muxc::ScrollBarVisibility::Auto);
        scroller.Content(content);
        if (reviewsNativeHelpers)
        {
            // The scroll indicator is overlaid on the viewport by WinUI.
            content.Margin({0.0, 0.0, 20.0, 0.0});
            scroller.HorizontalScrollMode(muxc::ScrollMode::Disabled);
            muxc::Grid layout;
            layout.MaxWidth(620.0);
            for (const auto unit : { mux::GridUnitType::Auto, mux::GridUnitType::Star, mux::GridUnitType::Auto })
            {
                muxc::RowDefinition row;
                row.Height({1.0, unit});
                layout.RowDefinitions().Append(row);
            }
            muxc::Grid::SetRow(scroller, 1);
            muxc::Grid::SetRow(nativeAcknowledgment, 2);
            layout.Children().Append(nativeWarning);
            layout.Children().Append(scroller);
            layout.Children().Append(nativeAcknowledgment);
            dialog.Content(layout);
        }
        else
            dialog.Content(scroller);

        const auto result = co_await dialog.ShowAsync();
        nativeTimer.Stop();
        if (activeDialog_ == dialog)
            activeDialog_ = nullptr;
        if (!closed_ && generation == navigation_.Generation() && navigation_.Route() == route)
            (void)navigationFeedback_.ConsumePackagePermissionEditor(true);
        ScheduleFocus();
        if (closed_ || generation != navigation_.Generation() ||
            navigation_.Route() != route || !completed)
            co_return;

        snowdesktop::winui::WidgetPermissionEditorResult answer;
        if (result == muxc::ContentDialogResult::Primary)
        {
            answer.action =
                snowdesktop::winui::WidgetPermissionEditorAction::Apply;
            if (reviewsNativeHelpers)
            {
                const auto checked = nativeAcknowledgment.IsChecked();
                answer.nativeAcknowledged = checked && checked.Value() &&
                    *started != std::chrono::steady_clock::time_point{} &&
                    std::chrono::steady_clock::now() - *started >= nativeReviewDelay;
            }
            for (const auto& [permissionId, check] : editors)
            {
                const auto checked = check.IsChecked();
                if (checked && checked.Value())
                    answer.grantedPermissions.push_back(permissionId);
            }
            const bool networkGranted = std::any_of(
                answer.grantedPermissions.begin(),
                answer.grantedPermissions.end(),
                [](const std::wstring& permission) {
                    return permission == L"network.http" ||
                        permission == L"network.internet";
                });
            if (networkGranted)
                answer.grantedNetworkDomains =
                    request.declaredNetworkDomains;
        }
        else if (result == muxc::ContentDialogResult::Secondary)
        {
            answer.action =
                snowdesktop::winui::WidgetPermissionEditorAction::Revoke;
        }
        completed(std::move(answer));
    }
    catch (...)
    {
        nativeTimer.Stop();
        activeDialog_ = nullptr;
        if (!closed_ && generation == navigation_.Generation() &&
            navigation_.Route() == route && completed)
            completed({});
    }
}

} // namespace winrt::SnowDesktop::implementation
