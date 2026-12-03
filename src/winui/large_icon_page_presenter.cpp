#include "pch.h"
#include <cmath>
#include <algorithm>
#include "common/json_value.h"
#include "common/l10n.h"
#include "large_icon_page_presenter.h"
#include "icon_library_page_presenter.h"
#include "settings_presenter_controls.h"
#include "appearance_sections.h"
#include "panel_gradient_editor.h"
#include "edge_light_editor.h"
#include "icons/large_icon_config.h"
#include "icons/large_icon_config_codec.h"
#include "icons/large_icon_settings_rules.h"
#include "icons/large_icon_preset_rules.h"
#include "icons/large_icon_edit_rules.h"
#include "icons/large_icon_title_measure.h"
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.System.h>
#include <unordered_map>

namespace snowdesktop::winui
{
namespace x = winrt::Microsoft::UI::Xaml;
namespace c = x::Controls;
namespace m = x::Media;
using Field = large_icon_settings_rules::Field;

struct LargeIconPagePresenter::Impl : std::enable_shared_from_this<Impl>
{
    std::function<std::wstring(std::string_view)> localize;
    x::Style style{nullptr};
    LargeIconSettingsAction action;
    IconLibraryAction iconLibrary;
    std::function<void()> cancelLibraryPicker;
    std::function<void()> nameChanged;
    LargeIconSettingsSnapshot snapshot;
    std::wstring headingName;
    LargeIconConfig draft;
    LargeIconConfig savedDraft;
    std::vector<std::string> fields;
    c::StackPanel root, editors, feedback;
    c::ContentControl editorHost;
    c::InfoBar status;
    x::DispatcherTimer timer;
    presenter_controls::CoalescedPreviewTimer<LargeIconConfig> previews;
    std::shared_ptr<PanelGradientEditor> gradient;
    std::shared_ptr<EdgeLightEditor> edge;
    std::vector<std::function<void()>> synchronize, visibility;
    struct RestoreAction
    {
        std::function<void(Impl&)> apply;
        std::function<bool(const LargeIconConfig&)> differs;
    };
    std::vector<std::function<void(const LargeIconConfig&)>> refreshRestores;
    struct FocusEntry { x::FrameworkElement target{nullptr}; Field field = Field::Always; };
    std::unordered_map<std::string, FocusEntry> focusTargets;
    std::unordered_map<std::string, bool> expansionState;
    std::vector<std::pair<std::string, c::Expander>> disclosures;
    std::vector<std::pair<c::StackPanel, double>> sharedRows;
    std::vector<std::pair<c::Grid, double>> rowIndents;
    std::array<c::Image, 2> coverImages;
    std::array<c::TextBlock, 2> coverLabels;
    std::array<std::wstring, 2> coverPaths;
    bool active = false, sending = false, syncing = false, dirty = false;
    Microsoft::WRL::ComPtr<IDWriteFactory> titleFonts;

    std::wstring L(std::string_view key) const { return localize ? localize(key) : std::wstring{}; }
    template<class T> std::string FieldName(T LargeIconConfig::* member) const
    {
        std::string result;
        VisitLargeIconFields(draft, [&](const char* name, const auto& value) {
            if constexpr (std::is_same_v<T, std::remove_cvref_t<decltype(value)>>)
                if (&value == &(draft.*member)) result = name;
        });
        return result;
    }
    template<class T> void Mark(T LargeIconConfig::* member)
    {
        const auto name = FieldName(member);
        if (std::find(fields.begin(), fields.end(), name) == fields.end()) fields.push_back(name);
    }
    template<class T> bool Mixed(T LargeIconConfig::* member) const
    {
        const auto name = FieldName(member);
        return std::find(snapshot.mixedFields.begin(), snapshot.mixedFields.end(), name) != snapshot.mixedFields.end() &&
            std::find(fields.begin(), fields.end(), name) == fields.end();
    }
    static winrt::Windows::UI::Color Color(unsigned rgb)
    { return {255, static_cast<uint8_t>(rgb >> 16), static_cast<uint8_t>(rgb >> 8), static_cast<uint8_t>(rgb)}; }
    LargeIconConfig Defaults() const
    {
        LargeIconConfig result; JsonValue json;
        if (ParseJson(snapshot.defaultConfig, json)) DecodeLargeIconConfig(json, result);
        result.effect = snapshot.anyFill ? 3 : large_icon_preset_rules::DefaultEffect(draft);
        return result;
    }
    bool Supported(int direction)
    {
        if (!titleFonts) DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(titleFonts.GetAddressOf()));
        return large_icon_render_rules::CanSelectTitleDirection(draft, direction, snapshot.frameWidth, snapshot.frameHeight,
            snapshot.imageWidth, snapshot.imageHeight, snapshot.unitScale,
            large_icon_render_rules::MeasureTitleText(titleFonts.Get(), draft, snapshot.name, snapshot.unitScale,
                snapshot.frameWidth, snapshot.frameHeight));
    }
    void Reload()
    {
        JsonValue json;
        if (ParseJson(snapshot.config, json)) DecodeLargeIconConfig(json, draft);
        large_icon_preset_rules::PrepareForEditing(draft, snapshot.accent, snapshot.hasEdgeColor, snapshot.edgeColor);
        savedDraft = draft; fields.clear();
        if (gradient) gradient->SetValue(draft.gradient, true);
    }
    void Sync()
    {
        syncing = true;
        headingName = snapshot.itemCount > 1 ? L("largeIcon.batchName") : snapshot.name;
        status.Message(L(snapshot.error));
        status.IsOpen(!snapshot.error.empty());
        feedback.Visibility(snapshot.error.empty() && snapshot.itemCount <= 1
            ? x::Visibility::Collapsed : x::Visibility::Visible);
        editorHost.IsEnabled(snapshot.available && snapshot.editable && snapshot.error != "largeIcon.stale");
        for (auto& fn : synchronize) fn();
        for (auto& fn : visibility) fn();
        const auto defaults = Defaults();
        for (const auto& refresh : refreshRestores) refresh(defaults);
        for (const auto& [panel, indent] : sharedRows)
            presenter_controls::UpdateSettingsSubrows(panel, indent);
        for (const auto& [row, indent] : rowIndents)
            row.Padding({16.0 + indent, 8.0, 16.0, 8.0});
        if (gradient) gradient->SetValue(draft.gradient);
        if (edge) edge->SetValue(draft.edgeLight);
        for (int i = 0; i < 2; ++i)
        {
            const auto& path = i == 0 ? snapshot.landscapePath : snapshot.portraitPath;
            const auto& source = i == 0 ? snapshot.landscapeSource : snapshot.portraitSource;
            if (coverPaths[i] != path)
            {
                coverPaths[i] = path;
                if (path.empty()) coverImages[i].Source(nullptr);
                else coverImages[i].Source(m::Imaging::BitmapImage(winrt::Windows::Foundation::Uri(path)));
            }
            coverLabels[i].Text(source.empty() ? L(snapshot.loading ? "largeIcon.loading" : "largeIcon.unavailable") :
                L(source == "original" ? "largeIcon.source.original" : source == "local" ? "largeIcon.source.local" :
                    source == "steam-local" ? "largeIcon.source.steam-local" : source == "steam-online" ? "largeIcon.source.steam-online" :
                    source == "epic-local" ? "largeIcon.source.epic-local" : source == "epic-online" ? "largeIcon.source.epic-online" :
                    "largeIcon.source.cache"));
        }
        syncing = false;
    }
    void Preview()
    {
        if (!active || !snapshot.available || !snapshot.editable) return;
        dirty = true; Sync(); previews.Queue(draft);
    }
    bool Send(std::string operation)
    {
        if (!action || sending) return false;
        if (operation != "preview" && operation != "status") previews.Cancel();
        sending = true;
        const auto oldRevision = snapshot.revision;
        const auto oldError = snapshot.error;
        const auto oldGameCover = snapshot.gameCoverContent;
        const auto oldName = snapshot.name;
        const auto oldCount = snapshot.itemCount;
        const bool wasDirty = dirty;
        for (const auto& name : large_icon_edit_rules::ChangedFields(savedDraft, draft))
            if (std::find(fields.begin(), fields.end(), name) == fields.end()) fields.push_back(name);
        try { snapshot = action({snapshot.key, snapshot.session, snapshot.revision, operation, EncodeLargeIconConfig(draft), {}, fields}); }
        catch (...) { snapshot.succeeded = false; snapshot.error = "largeIcon.unavailable"; }
        sending = false;
        if (snapshot.succeeded && operation == "preview") dirty = true;
        if (snapshot.succeeded && (operation == "commit" || operation == "cancel" || operation == "read")) { dirty = false; Reload(); }
        if (!snapshot.available || !snapshot.editable || snapshot.error == "largeIcon.stale") { previews.Cancel(); dirty = false; Reload(); }
        if (operation == "status" && snapshot.succeeded)
        {
            if (snapshot.revision != oldRevision) { dirty = false; Reload(); }
            else if (wasDirty && snapshot.editable && snapshot.available) dirty = true;
            if (snapshot.error.empty() && (oldError == "largeIcon.saveFailed" || oldError == "largeIcon.invalid"))
                snapshot.error = oldError;
        }
        if (oldGameCover != snapshot.gameCoverContent || oldCount != snapshot.itemCount) Build();
        else Sync();
        if ((snapshot.name != oldName || snapshot.itemCount != oldCount) && nameChanged) nameChanged();
        return snapshot.succeeded;
    }
    void Cancel()
    {
        if (dirty) { Send("cancel"); Reload(); Sync(); }
    }
    void ChooseLibrary()
    {
        if (!iconLibrary || !active || !snapshot.available || !snapshot.editable) return;
        if (dirty && !Send("commit")) return;
        const auto key = snapshot.key; const auto session = snapshot.session, revision = snapshot.revision;
        const auto selected = IsLargeIconFill(draft) ? draft.imageAssetId : draft.foregroundImageAssetId;
        const auto weak = weak_from_this();
        // Keep this editor/session alive; the modal picker shares the library
        // grid without navigating away or serializing unfinished UI controls.
        timer.Stop();
        cancelLibraryPicker = IconLibraryPagePresenter::Pick(root.XamlRoot(), localize, iconLibrary, selected,
            [weak, key, session, revision](std::string id) {
                const auto self = weak.lock();
                if (!self || !self->active || self->snapshot.key != key || self->snapshot.session != session) return;
                if (!id.empty())
                {
                    try { self->snapshot = self->action({key, session, revision, "library", {}, winrt::to_hstring(id).c_str(), {}}); }
                    catch (...) { self->snapshot.error = "iconLibrary.unavailable"; }
                    self->dirty = false; self->Reload(); self->Sync();
                }
                self->timer.Start();
            }, snapshot.name);
    }
    void Track(const x::FrameworkElement& element, Field field)
    {
        visibility.push_back([this, element, field] {
            const bool supported = field != Field::GameCover || snapshot.gameCoverContent == draft.content;
            element.Visibility(supported && large_icon_settings_rules::Visible(field, draft, snapshot.hasEdgeColor) ? x::Visibility::Visible : x::Visibility::Collapsed);
        });
    }
    void RegisterTarget(std::string id, const x::FrameworkElement& target, Field field)
    {
        focusTargets.insert_or_assign(std::move(id), FocusEntry{target, field});
    }
    void RegisterVisibleAlias(const char* id, const x::FrameworkElement& target, Field field)
    {
        const auto previous = focusTargets.find(id);
        if (previous != focusTargets.end() &&
            large_icon_settings_rules::Visible(previous->second.field, draft, snapshot.hasEdgeColor) &&
            !large_icon_settings_rules::Visible(field, draft, snapshot.hasEdgeColor)) return;
        RegisterTarget(id, target, field);
    }
    x::FrameworkElement FocusTarget(std::string_view id,
        SettingsFocusPrerequisite* prerequisite, bool reveal)
    {
        if (prerequisite) *prerequisite = {};
        const auto unavailable = [&] {
            if (prerequisite)
                *prerequisite = {"settings.search.prerequisite.unavailable", {}};
        };
        if (!snapshot.available || !snapshot.editable)
        {
            unavailable();
            return status.IsOpen() ? status.as<x::FrameworkElement>() : root.as<x::FrameworkElement>();
        }
        auto entry = focusTargets.find(std::string(id));
        if (entry == focusTargets.end()) return nullptr;
        // Object links never select a different mode or overwrite a field
        // just to reveal the requested editor.
        for (int depth = 0; depth < 4; ++depth)
        {
            const auto field = entry->second.field;
            if (field == Field::GameCover && !snapshot.gameCoverContent)
            {
                unavailable();
                return root;
            }
            const bool visible = large_icon_settings_rules::Visible(field, draft, snapshot.hasEdgeColor);
            const bool enabled = large_icon_settings_rules::Enabled(
                field, draft, snapshot.hasEdgeColor, snapshot.accent != 0);
            if (visible && enabled) break;
            const char* parent = "largeIcon.backgroundStyle";
            const char* messageKey = "settings.search.prerequisite.choice";
            const bool fill = IsLargeIconFill(draft);
            const bool custom = draft.backgroundStyle == 9;
            switch (field)
            {
            case Field::FillImage: case Field::GameCover:
                if (fill) parent = "largeIcon.fillSource";
                break;
            case Field::Crop:
                if (fill) parent = "largeIcon.fit";
                break;
            case Field::Custom:
                messageKey = "settings.search.prerequisite.customAppearance";
                break;
            case Field::Gradient: case Field::Solid:
                if (custom) parent = "largeIcon.defaultBackground";
                else messageKey = "settings.search.prerequisite.customAppearance";
                break;
            case Field::Blur:
                if (custom) parent = "largeIcon.material";
                else messageKey = "settings.search.prerequisite.customAppearance";
                break;
            case Field::Border: case Field::Edge:
                if (custom)
                {
                    parent = field == Field::Border ? "largeIcon.border" : "largeIcon.edgeHighlight";
                    messageKey = "settings.search.prerequisite.enable";
                }
                else messageKey = "settings.search.prerequisite.customAppearance";
                break;
            case Field::ForegroundImage:
                if (!fill) parent = "largeIcon.foregroundSource";
                break;
            case Field::ForegroundPosition:
                if (!fill) parent = "largeIcon.effect";
                break;
            case Field::ManualTitle:
                if (!fill)
                {
                    if (draft.effect != 2) parent = "largeIcon.effect";
                    else
                    {
                        parent = "largeIcon.autoTitleColor";
                        messageKey = "settings.search.prerequisite.disable";
                    }
                }
                break;
            case Field::Title:
                if (!fill) parent = "largeIcon.effect";
                break;
            case Field::Tilt: case Field::Zoom: case Field::Glow: case Field::Shine:
                parent = "largeIcon.effect";
                break;
            case Field::Radius:
                if (draft.shape > 1) parent = "largeIcon.shape";
                else
                {
                    parent = "largeIcon.followComponentRadius";
                    messageKey = "settings.search.prerequisite.disable";
                }
                break;
            case Field::RadiusFollow: case Field::FlagDirection: case Field::RegularHexagon:
                parent = "largeIcon.shape"; break;
            default: break;
            }
            const auto ancestor = focusTargets.find(parent);
            if (ancestor == focusTargets.end() || ancestor == entry)
            {
                unavailable();
                return root;
            }
            if (prerequisite) *prerequisite = {messageKey, L(parent)};
            entry = ancestor;
        }
        if (!large_icon_settings_rules::Visible(entry->second.field, draft, snapshot.hasEdgeColor) ||
            !large_icon_settings_rules::Enabled(entry->second.field, draft, snapshot.hasEdgeColor, snapshot.accent != 0))
        {
            unavailable();
            return root;
        }
        // Crop position can also be disabled because the source has no excess
        // image area. Keep the row's existing explanation; there is no on/off
        // prerequisite that can honestly be suggested for that geometry.
        if (const auto control = entry->second.target.try_as<c::Control>();
            control && !control.IsEnabled())
            unavailable();
        if (reveal) AppearanceSections::RevealWithin(root, entry->second.target);
        return entry->second.target;
    }
    c::StackPanel Group(const char* key, Field field = Field::Always)
    {
        c::StackPanel group; group.Spacing(8); group.HorizontalAlignment(x::HorizontalAlignment::Stretch);
        c::TextBlock heading; heading.Text(L(key)); heading.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        c::Border card; card.Style(style); card.HorizontalAlignment(x::HorizontalAlignment::Stretch);
        c::StackPanel content; content.Spacing(0); content.HorizontalAlignment(x::HorizontalAlignment::Stretch);
        card.Padding({0, 0, 0, 0});
        card.Child(content); group.Children().Append(heading); group.Children().Append(card);
        sharedRows.emplace_back(content, 0);
        editors.Children().Append(group); Track(group, field); return content;
    }
    void Row(c::StackPanel panel, const char* key, const x::UIElement& control,
        RestoreAction reset, Field field = Field::Always, int level = 0,
        bool compact = false)
    {
        c::Grid editor; editor.ColumnSpacing(8);
        c::ColumnDefinition value; value.Width(x::GridLengthHelper::FromValueAndType(1, x::GridUnitType::Star));
        c::ColumnDefinition button; button.Width(x::GridLengthHelper::Auto());
        editor.ColumnDefinitions().Append(value); editor.ColumnDefinitions().Append(button); editor.Children().Append(control);
        c::Button restore;
        presenter_controls::ConfigureRestoreDefaultButton(restore, L("app.settings.restore_default") + L" · " + L(key));
        c::Grid::SetColumn(restore, 1); editor.Children().Append(restore);
        std::weak_ptr<Impl> weak = shared_from_this();
        restore.Click([weak, apply = std::move(reset.apply)](auto const&, auto const&) {
            if (auto self = weak.lock()) apply(*self);
        });
        refreshRestores.push_back([restore, differs = std::move(reset.differs)](const auto& defaults) {
            restore.IsEnabled(differs(defaults));
        });
        presenter_controls::SettingRow row; row.Initialize(editor);
        if (compact)
        {
            row.SetCompactEditor();
            row.SetControlAlignment(x::HorizontalAlignment::Right);
        }
        row.SetText(L(key)); row.root.MinHeight(52);
        double indent = 16. * level;
        for (const auto& [sharedPanel, baseIndent] : sharedRows)
            if (sharedPanel == panel) { indent += baseIndent; break; }
        presenter_controls::StyleSettingsSubrow(row.root, false, indent);
        rowIndents.emplace_back(row.root, indent);
        x::Automation::AutomationProperties::SetName(control, L(key));
        panel.Children().Append(row.root); Track(row.root, field);
        const std::string id = key;
        focusTargets.try_emplace(id, FocusEntry{control.as<x::FrameworkElement>(), field});
        visibility.push_back([this, row, field, id]() mutable {
            bool enabled = large_icon_settings_rules::Enabled(field, draft, snapshot.hasEdgeColor, snapshot.accent != 0);
            std::wstring help;
            if (field == Field::ForegroundPosition && !enabled) help = L("largeIcon.positionEffectHelp");

            if (id == "largeIcon.direction" && !Supported(draft.autoTitleDirection ? 2 : draft.titleDirection)) help = L("largeIcon.titleUnavailable");
            if (id == "largeIcon.autoTitleColor" && (draft.backgroundStyle >= -1 || (draft.backgroundStyle == -3 && draft.defaultBackground != 0))) help = L("largeIcon.themeTextHelp");
            if (field == Field::Crop)
            {
                const auto geometry = large_icon_render_rules::ResolveContent(draft, snapshot.frameWidth, snapshot.frameHeight,
                    snapshot.imageWidth, snapshot.imageHeight, snapshot.unitScale, false, 0);
                enabled = id == "largeIcon.positionX" ? snapshot.imageWidth > geometry.sourceWidth + .01 : snapshot.imageHeight > geometry.sourceHeight + .01;
                if (!enabled) help = L("largeIcon.noCropRoom");
            }
            row.SetText(L(id), std::move(help)); row.SetEnabled(enabled);
        });
    }
    template<class T> RestoreAction Reset(T LargeIconConfig::* member)
    {
        return {[member](Impl& self) {
            self.Mark(member);
            const auto defaults = self.Defaults();
            if constexpr (std::is_same_v<T, int>)
                if (member == &LargeIconConfig::backgroundStyle)
                {
                    if (large_icon_preset_rules::ApplyBackground(self.draft, defaults.backgroundStyle, self.snapshot.editable,
                            self.snapshot.hasEdgeColor, self.snapshot.accent, self.snapshot.edgeColor)) self.Send("commit");
                    return;
                }
            self.draft.*member = defaults.*member;
            if constexpr (std::is_same_v<T, bool>)
            {
                if (member == &LargeIconConfig::themeColor && self.draft.themeColor) self.draft.themeGradient = false;
                if (member == &LargeIconConfig::themeGradient && self.draft.themeGradient) self.draft.themeColor = false;
            }
            if constexpr (std::is_same_v<T, int>)
                if (member == &LargeIconConfig::titleDirection)
                { self.draft.autoTitleDirection = defaults.autoTitleDirection; self.Mark(&LargeIconConfig::autoTitleDirection); }
            if constexpr (std::is_same_v<T, double>)
                if (member == &LargeIconConfig::radiusPercent) { self.draft.radius = defaults.radius; self.Mark(&LargeIconConfig::radius); }
            self.Send("commit");
        }, [this, member](const LargeIconConfig& defaults) {
            if constexpr (std::is_same_v<T, int>)
            {
                if (member == &LargeIconConfig::backgroundStyle)
                {
                    auto restored = draft;
                    return large_icon_preset_rules::ApplyBackground(restored, defaults.backgroundStyle,
                        snapshot.editable, snapshot.hasEdgeColor, snapshot.accent, snapshot.edgeColor) &&
                        (Mixed(member) || restored != draft);
                }
                if (member == &LargeIconConfig::titleDirection &&
                    (Mixed(&LargeIconConfig::autoTitleDirection) ||
                        draft.autoTitleDirection != defaults.autoTitleDirection))
                    return true;
            }
            if constexpr (std::is_same_v<T, double>)
                if (member == &LargeIconConfig::radiusPercent &&
                    (Mixed(&LargeIconConfig::radius) || draft.radius != defaults.radius))
                    return true;
            if constexpr (std::is_same_v<T, bool>)
            {
                if (member == &LargeIconConfig::themeColor && defaults.themeColor &&
                    (Mixed(&LargeIconConfig::themeGradient) || draft.themeGradient))
                    return true;
                if (member == &LargeIconConfig::themeGradient && defaults.themeGradient &&
                    (Mixed(&LargeIconConfig::themeColor) || draft.themeColor))
                    return true;
            }
            return Mixed(member) || draft.*member != defaults.*member;
        }};
    }
    template<class T> double NumericValue(T LargeIconConfig::* member) const
    {
        if constexpr (std::is_same_v<T, double>)
            if (member == &LargeIconConfig::radiusPercent)
                return large_icon_render_rules::RadiusPercent(draft, snapshot.frameWidth, snapshot.frameHeight, snapshot.unitScale);
        return static_cast<double>(draft.*member);
    }
    template<class T> void Slider(c::StackPanel panel, const char* key, T LargeIconConfig::* member,
        double min, double max, double step = 1, double factor = 1, const wchar_t* unit = L"",
        Field field = Field::Always, int level = 0)
    {
        c::Grid pair; pair.ColumnSpacing(8);
        const bool gridSpan = [&] {
            if constexpr (std::is_same_v<T, int>)
                return member == &LargeIconConfig::columns || member == &LargeIconConfig::rows;
            else return false;
        }();
        for (int i = 0; i < 3; ++i)
        {
            c::ColumnDefinition column;
            column.Width(i == 0 ? x::GridLengthHelper::FromValueAndType(1, x::GridUnitType::Star) :
                i == 1 ? x::GridLengthHelper::FromValueAndType(presenter_controls::kSettingNumberWidth, x::GridUnitType::Pixel) : x::GridLengthHelper::Auto());
            pair.ColumnDefinitions().Append(column);
        }
        c::Slider slider; slider.Minimum(min); slider.Maximum(max); slider.StepFrequency(step);
        slider.VerticalAlignment(x::VerticalAlignment::Center);
        c::NumberBox number; number.Minimum(min); number.Maximum(max); number.SmallChange(step);
        number.SpinButtonPlacementMode(c::NumberBoxSpinButtonPlacementMode::Compact);
        c::TextBlock suffix; suffix.Text(unit); suffix.VerticalAlignment(x::VerticalAlignment::Center);
        c::Grid::SetColumn(number, 1); c::Grid::SetColumn(suffix, 2);
        pair.Children().Append(slider); pair.Children().Append(number); pair.Children().Append(suffix);
        if (gridSpan)
        {
            slider.Visibility(x::Visibility::Collapsed);
            pair.ColumnDefinitions().GetAt(0).Width(x::GridLengthHelper::FromValueAndType(0, x::GridUnitType::Pixel));
            pair.HorizontalAlignment(x::HorizontalAlignment::Right);
            number.AcceptsExpression(false);
        }
        x::Automation::AutomationProperties::SetName(slider, L(key)); x::Automation::AutomationProperties::SetName(number, L(key));
        std::weak_ptr<Impl> weak = shared_from_this();
        const auto change = [weak, member, min, max, step, factor](auto const&, auto const& args) {
            if (auto self = weak.lock(); self && !self->syncing && std::isfinite(args.NewValue()))
            {
                const double n = presenter_controls::QuantizeNumericValue(args.NewValue(), min, max, step);
                self->draft.*member = static_cast<T>(n / factor); self->Mark(member); self->Preview();
            }
        };
        slider.ValueChanged(change); number.ValueChanged(change);
        const auto commit = [weak](auto const&, auto const&) {
            if (auto self = weak.lock(); self && self->active && !self->syncing && self->dirty) self->Send("commit");
        };
        slider.PointerReleased(commit); slider.PointerCaptureLost(commit); slider.KeyUp(commit); slider.LostFocus(commit);
        number.KeyUp(commit); number.LostFocus(commit);
        synchronize.push_back([this, slider, number, member, factor] {
            const auto value = NumericValue(member) * factor; slider.Value(value);
            number.PlaceholderText(L("largeIcon.mixed"));
            presenter_controls::SyncNumberBoxValue(number, Mixed(member) ? std::numeric_limits<double>::quiet_NaN() : value);
        });
        Row(panel, key, pair, Reset(member), field, level, gridSpan);
        RegisterVisibleAlias(key, number, field);
        RegisterTarget("largeIcon." + FieldName(member), number, field);
    }
    void Toggle(c::StackPanel panel, const char* key, bool LargeIconConfig::* member, Field field, int level)
    {
        c::ToggleSwitch input; input.MinWidth(0); input.HorizontalAlignment(x::HorizontalAlignment::Right);
        x::Automation::AutomationProperties::SetName(input, L(key));
        c::Grid editor;
        editor.HorizontalAlignment(x::HorizontalAlignment::Right);
        c::StackPanel mixedEditor;
        mixedEditor.Spacing(4);
        c::TextBlock mixedLabel;
        mixedLabel.Text(L("largeIcon.mixed"));
        mixedLabel.FontSize(12);
        mixedLabel.HorizontalAlignment(x::HorizontalAlignment::Right);
        mixedEditor.Children().Append(mixedLabel);
        c::StackPanel choices;
        choices.Orientation(c::Orientation::Horizontal);
        choices.Spacing(presenter_controls::kSettingControlGap);
        c::Button allOn, allOff;
        allOn.Content(winrt::box_value(L("largeIcon.allOn")));
        allOff.Content(winrt::box_value(L("largeIcon.allOff")));
        x::Automation::AutomationProperties::SetName(allOn, L(key) + L" · " + L("largeIcon.allOn"));
        x::Automation::AutomationProperties::SetName(allOff, L(key) + L" · " + L("largeIcon.allOff"));
        choices.Children().Append(allOn); choices.Children().Append(allOff);
        mixedEditor.Children().Append(choices);
        editor.Children().Append(input); editor.Children().Append(mixedEditor);
        std::weak_ptr<Impl> weak = shared_from_this();
        const auto apply = [weak, member](bool value) {
            if (auto self = weak.lock(); self && !self->syncing)
            {
                self->draft.*member = value;
                self->Mark(member);
                if (member == &LargeIconConfig::themeColor && value) self->draft.themeGradient = false;
                if (member == &LargeIconConfig::themeGradient && value) self->draft.themeColor = false;
                self->Send("commit");
            }
        };
        allOn.Click([apply](const auto&, const auto&) { apply(true); });
        allOff.Click([apply](const auto&, const auto&) { apply(false); });
        input.Toggled([weak, member, input](auto const&, auto const&) {
            if (auto self = weak.lock(); self && !self->syncing)
            {
                self->draft.*member = input.IsOn();
                self->Mark(member);
                if (member == &LargeIconConfig::themeColor && input.IsOn()) self->draft.themeGradient = false;
                if (member == &LargeIconConfig::themeGradient && input.IsOn()) self->draft.themeColor = false;
                self->Send("commit");
            }
        });
        synchronize.push_back([this, input, member, mixedEditor, allOn, allOff, field, id = std::string(key)] {
            const bool mixed = Mixed(member);
            const bool restoreSwitchFocus = !mixed &&
                (allOn.FocusState() != x::FocusState::Unfocused || allOff.FocusState() != x::FocusState::Unfocused);
            const bool restoreMixedFocus = mixed && input.FocusState() != x::FocusState::Unfocused;
            input.IsOn(draft.*member);
            input.Visibility(mixed ? x::Visibility::Collapsed : x::Visibility::Visible);
            mixedEditor.Visibility(mixed ? x::Visibility::Visible : x::Visibility::Collapsed);
            const x::FrameworkElement target = mixed ? allOn.as<x::FrameworkElement>() : input.as<x::FrameworkElement>();
            RegisterTarget(id, target, field);
            RegisterTarget("largeIcon." + FieldName(member), target, field);
            if (restoreSwitchFocus) input.Focus(x::FocusState::Programmatic);
            else if (restoreMixedFocus) allOn.Focus(x::FocusState::Programmatic);
        });
        Row(panel, key, editor, Reset(member), field, level, true);
    }
    void Choice(c::StackPanel panel, const char* key, int LargeIconConfig::* member,
        std::initializer_list<std::pair<int, const char*>> options, Field field = Field::Always, int level = 0)
    {
        c::ComboBox input; input.HorizontalAlignment(x::HorizontalAlignment::Right); input.MinWidth(200);
        std::vector<int> values;
        for (const auto& [value, text] : options)
        {
            c::ComboBoxItem item; item.Content(winrt::box_value(L(text))); input.Items().Append(item); values.push_back(value);
            if (value == 1 && (member == &LargeIconConfig::content || member == &LargeIconConfig::foregroundContent))
                synchronize.push_back([this, item, member] {
                    const auto& asset = member == &LargeIconConfig::content ? draft.imageAssetId : draft.foregroundImageAssetId;
                    item.Content(winrt::box_value(L(asset.empty() ? "largeIcon.image" : "iconLibrary.title")));
                });
            if (member == &LargeIconConfig::titleDirection)
                visibility.push_back([this, item, value] { item.IsEnabled(Supported(value)); });
            if (member == &LargeIconConfig::effect && value == 2)
                visibility.push_back([this, item] { item.IsEnabled(!IsLargeIconFill(draft) && !snapshot.anyFill); });
            if (member == &LargeIconConfig::backgroundStyle)
                visibility.push_back([this, item, value] {
                    item.Visibility(large_icon_preset_rules::BackgroundVisible(value, snapshot.hasEdgeColor, draft) ? x::Visibility::Visible : x::Visibility::Collapsed);
                });
        }
        std::weak_ptr<Impl> weak = shared_from_this();
        input.SelectionChanged([weak, member, input, values](auto const&, auto const&) {
            if (auto self = weak.lock(); self && !self->syncing)
            {
                const int index = input.SelectedIndex(); if (index < 0 || index >= static_cast<int>(values.size())) return;
                if (member == &LargeIconConfig::titleDirection && !self->Supported(values[index])) return;
                if (member == &LargeIconConfig::effect && values[index] == 2 && (IsLargeIconFill(self->draft) || self->snapshot.anyFill)) return;
                if (member == &LargeIconConfig::titleDirection)
                {
                    self->draft.autoTitleDirection = values[index] == 2;
                    if (values[index] != 2) self->draft.titleDirection = values[index];
                }
                else if (member == &LargeIconConfig::backgroundStyle)
                {
                    if (!large_icon_preset_rules::ApplyBackground(self->draft, values[index], self->snapshot.editable,
                        self->snapshot.hasEdgeColor, self->snapshot.accent, self->snapshot.edgeColor)) return;
                }
                else if (member == &LargeIconConfig::effect)
                {
                    if (!large_icon_preset_rules::ApplyEffect(self->draft, values[index], self->snapshot.editable)) return;
                }
                else self->draft.*member = values[index];
                self->Mark(member);
                if (member == &LargeIconConfig::titleDirection) self->Mark(&LargeIconConfig::autoTitleDirection);
                self->Send("commit");
            }
        });
        synchronize.push_back([this, input, member, values] {
            const int value = member == &LargeIconConfig::titleDirection && draft.autoTitleDirection ? 2 :
                member == &LargeIconConfig::effect && IsLargeIconFill(draft) && draft.effect == 2 ? 0 : draft.*member;
            const auto found = std::find(values.begin(), values.end(), value);
            input.PlaceholderText(L("largeIcon.mixed"));
            const bool mixed = Mixed(member) || (member == &LargeIconConfig::titleDirection && Mixed(&LargeIconConfig::autoTitleDirection));
            input.SelectedIndex(mixed || found == values.end() ? -1 : static_cast<int>(found - values.begin()));
        });
        Row(panel, key, input, Reset(member), field, level);
        RegisterTarget("largeIcon." + FieldName(member), input, field);
    }
    void ColorPicker(c::StackPanel panel, const char* key, unsigned LargeIconConfig::* member, Field field, int level)
    {
        c::Button button; button.HorizontalAlignment(x::HorizontalAlignment::Right);
        c::StackPanel content; content.Orientation(c::Orientation::Horizontal); content.Spacing(8);
        c::Border swatch; swatch.Width(20); swatch.Height(20); swatch.CornerRadius({4, 4, 4, 4});
        c::TextBlock label; content.Children().Append(swatch); content.Children().Append(label); button.Content(content);
        c::ColorPicker picker; picker.IsAlphaEnabled(false); c::Flyout flyout;
        c::StackPanel body; body.Spacing(8); body.Children().Append(picker); flyout.Content(body); button.Flyout(flyout);
        std::weak_ptr<Impl> weak = shared_from_this();
        flyout.Opening([weak, body, picker, member](auto const&, auto const&) {
            body.Children().Clear(); body.Children().Append(picker);
            if (auto self = weak.lock()) self->ColorShortcuts(body, picker, [weak, member](unsigned value) {
                if (auto owner = weak.lock()) { owner->draft.*member = value; owner->Mark(member); owner->Preview(); }
            });
        });
        picker.ColorChanged([weak, member](auto const&, auto const& args) {
            if (auto self = weak.lock(); self && !self->syncing)
            { const auto color = args.NewColor(); self->draft.*member = color.R << 16 | color.G << 8 | color.B; self->Mark(member); self->Preview(); }
        });
        flyout.Closed([weak](auto const&, auto const&) { if (auto self = weak.lock(); self && self->dirty) self->Send("commit"); });
        const auto weakFlyout = winrt::make_weak(flyout);
        picker.KeyDown([weak, weakFlyout](auto const&, auto const& args) {
            if (args.Key() == winrt::Windows::System::VirtualKey::Escape)
                if (auto self = weak.lock())
                {
                    self->Cancel(); args.Handled(true);
                    if (auto live = weakFlyout.get()) live.Hide();
                }
        });
        synchronize.push_back([this, picker, swatch, label, member] {
            const auto color = Color(draft.*member); picker.Color(color); swatch.Background(m::SolidColorBrush(color));
            wchar_t text[8]; swprintf_s(text, L"#%06X", draft.*member); label.Text(Mixed(member) ? L("largeIcon.mixed") : std::wstring(text));
        });
        Row(panel, key, button, Reset(member), field, level, true);
        RegisterTarget("largeIcon." + FieldName(member), button, field);
    }
    void Action(c::StackPanel panel, const char* key, const char* label, std::function<void(Impl&)> callback, Field field, int level)
    {
        c::Button button; button.Content(winrt::box_value(L(label))); button.HorizontalAlignment(x::HorizontalAlignment::Right);
        std::weak_ptr<Impl> weak = shared_from_this();
        button.Click([weak, callback](auto const&, auto const&) { if (auto self = weak.lock()) callback(*self); });
        presenter_controls::SettingRow row; row.Initialize(button); row.SetText(L(key));
        row.SetControlAlignment(x::HorizontalAlignment::Right);
        bool shared = false;
        for (const auto& [sharedPanel, baseIndent] : sharedRows)
            if (sharedPanel == panel)
            {
                const double indent = baseIndent + level * 16.;
                presenter_controls::StyleSettingsSubrow(row.root, false, indent);
                rowIndents.emplace_back(row.root, indent);
                shared = true;
                break;
            }
        if (!shared) presenter_controls::StyleSettingsCard(row.root);
        panel.Children().Append(row.root); Track(row.root, field);
        focusTargets.try_emplace(key, FocusEntry{button, field});
        if (field == Field::FillImage) RegisterTarget("largeIcon.fillImport", button, field);
        if (field == Field::ForegroundImage) RegisterTarget("largeIcon.foregroundImport", button, field);
    }
    void ColorShortcuts(c::StackPanel panel, c::ColorPicker picker, std::function<void(unsigned)> selected = {})
    {
        const auto add = [&](const char* key, unsigned value) {
            c::Button button; button.Content(winrt::box_value(L(key)));
            button.HorizontalAlignment(x::HorizontalAlignment::Stretch);
            button.Click([picker, value, selected](auto const&, auto const&) { picker.Color(Color(value)); if (selected) selected(value); });
            panel.Children().Append(button);
        };
        if (snapshot.hasEdgeColor) add("largeIcon.useIconBackground", snapshot.edgeColor);
        if (snapshot.accent) add("largeIcon.useIconTheme", snapshot.accent);
    }
    c::StackPanel Section(c::StackPanel parent, const char* key, Field field, bool collapsible = true)
    {
        c::StackPanel body; body.Spacing(0);
        sharedRows.emplace_back(body, 16);
        c::TextBlock title; title.Text(L(key)); title.TextWrapping(x::TextWrapping::Wrap);
        title.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        if (collapsible)
        {
            c::Expander disclosure;
            disclosure.Padding({0, 0, 0, 0});
            disclosure.Header(title); disclosure.Content(body);
            disclosure.HorizontalAlignment(x::HorizontalAlignment::Stretch);
            disclosure.HorizontalContentAlignment(x::HorizontalAlignment::Stretch);
            disclosure.IsExpanded(expansionState.contains(key) && expansionState.at(key));
            parent.Children().Append(disclosure); Track(disclosure, field);
            disclosures.emplace_back(key, disclosure);
            return body;
        }
        c::StackPanel section; section.Spacing(4);
        title.Margin({16, 12, 16, 4});
        section.Children().Append(title);
        section.Children().Append(body);
        parent.Children().Append(section); Track(section, field); return body;
    }
    void FillKind(c::StackPanel panel)
    {
        c::ComboBox input; input.MinWidth(200); input.HorizontalAlignment(x::HorizontalAlignment::Right);
        for (auto key : {"largeIcon.solidBackground", "largeIcon.gradientBackground"})
        { c::ComboBoxItem item; item.Content(winrt::box_value(L(key))); input.Items().Append(item); }
        std::weak_ptr<Impl> weak = shared_from_this();
        input.SelectionChanged([weak, input](auto const&, auto const&) {
            if (auto self = weak.lock(); self && !self->syncing && input.SelectedIndex() >= 0)
            { self->draft.gradient.enabled = input.SelectedIndex() == 1; self->Mark(&LargeIconConfig::gradient); self->Send("commit"); }
        });
        synchronize.push_back([this, input] {
            input.PlaceholderText(L("largeIcon.mixed"));
            input.SelectedIndex(Mixed(&LargeIconConfig::gradient) ? -1 : draft.gradient.enabled ? 1 : 0);
        });
        Row(panel, "largeIcon.defaultBackground", input, {
            [](auto& self) { self.draft.gradient.enabled = false; self.Mark(&LargeIconConfig::gradient); self.Send("commit"); },
            [this](const auto&) { return draft.gradient.enabled || Mixed(&LargeIconConfig::gradient); }
        }, Field::Custom);
    }
    void Build()
    {
        for (const auto& [key, disclosure] : disclosures)
            expansionState.insert_or_assign(key, disclosure.IsExpanded());
        disclosures.clear(); sharedRows.clear(); rowIndents.clear(); focusTargets.clear();
        if (edge) edge->Close();
        syncing = true; synchronize.clear(); visibility.clear(); refreshRestores.clear();
        root.Children().Clear(); editors.Children().Clear(); feedback.Children().Clear();
        root.Spacing(24); editors.Spacing(24); feedback.Spacing(8);
        root.HorizontalAlignment(x::HorizontalAlignment::Stretch); editors.HorizontalAlignment(x::HorizontalAlignment::Stretch);
        editorHost.HorizontalAlignment(x::HorizontalAlignment::Stretch); editorHost.HorizontalContentAlignment(x::HorizontalAlignment::Stretch);
        feedback.Children().Append(status);
        root.Children().Append(feedback); editorHost.Content(editors); root.Children().Append(editorHost);
        if (snapshot.itemCount > 1)
        {
            c::TextBlock hint; auto text = L("largeIcon.batchHint");
            if (const auto position = text.find(L"{count}"); position != std::wstring::npos)
                text.replace(position, 7, std::to_wstring(snapshot.itemCount));
            hint.Text(text); hint.TextWrapping(x::TextWrapping::Wrap);
            c::Border batchCard; batchCard.Style(style); batchCard.Child(hint);
            feedback.Children().InsertAt(0, batchCard);
        }
        auto bg = Group("largeIcon.backgroundSection");
        Choice(bg, "largeIcon.backgroundStyle", &LargeIconConfig::backgroundStyle,
            {{-4,"largeIcon.platePreset"},{-2,"largeIcon.fill"},{-1,"largeIcon.follow"},
             {0,"app.settings.dark"},{1,"app.settings.light"},{6,"app.settings.dark_glass"},{7,"app.settings.light_glass"},
             {10,"app.settings.dark_acrylic"},{11,"app.settings.light_acrylic"},{9,"app.settings.custom"}});
        auto size = Group("largeIcon.contentSize");
        Choice(size, "largeIcon.shape", &LargeIconConfig::shape,
            {{0,"largeIcon.shape.roundedRectangle"},{1,"largeIcon.shape.roundedSquare"},
             {2,"largeIcon.shape.circle"},{3,"largeIcon.shape.flag"},
             {4,"largeIcon.shape.diamond"},{5,"largeIcon.shape.hexagon"}});
        Choice(size, "largeIcon.flagDirection", &LargeIconConfig::flagDirection,
            {{0,"largeIcon.flagDirection.right"},{1,"largeIcon.flagDirection.left"},
             {2,"largeIcon.flagDirection.up"},{3,"largeIcon.flagDirection.down"}}, Field::FlagDirection);
        Toggle(size, "largeIcon.regularHexagon", &LargeIconConfig::regularHexagon, Field::RegularHexagon, 0);
        Slider(size, "largeIcon.columns", &LargeIconConfig::columns, 1, std::max(1, snapshot.maxColumns));
        Slider(size, "largeIcon.rows", &LargeIconConfig::rows, 1, std::max(1, snapshot.maxRows));
        Toggle(size, "largeIcon.followComponentRadius", &LargeIconConfig::followComponentRadius, Field::RadiusFollow, 0);
        Slider(size, "largeIcon.radius", &LargeIconConfig::radiusPercent, 0, 100, 1, 1, L"%", Field::Radius, 1);
        if (snapshot.gameCoverContent)
            Choice(bg, "largeIcon.fillSource", &LargeIconConfig::content,
                {{0,"largeIcon.original"},{1,"largeIcon.image"},{snapshot.gameCoverContent,
                    snapshot.gameCoverContent == kLargeIconEpicCover ? L10N_KEY("largeIcon.epic") : L10N_KEY("largeIcon.steam")}}, Field::Fill, 1);
        else Choice(bg, "largeIcon.fillSource", &LargeIconConfig::content, {{0,"largeIcon.original"},{1,"largeIcon.image"}}, Field::Fill, 1);
        Action(bg, "largeIcon.image", "largeIcon.import", [](auto& self) { self.Send("import"); }, Field::FillImage, 2);
        Action(bg, "iconLibrary.choose", "iconLibrary.choose", [](auto& self) { self.ChooseLibrary(); }, Field::FillImage, 2);
        Slider(bg, "largeIcon.fillScale", &LargeIconConfig::fillScale, 25, 300, 1, 100, L"%", Field::Fill, 1);
        auto imageDetails = Section(bg, "largeIcon.imageDetails", Field::Fill);
        Choice(imageDetails, "largeIcon.fit", &LargeIconConfig::fit, {{1,"largeIcon.cover"},{0,"largeIcon.contain"}}, Field::Fill);
        Slider(imageDetails, "largeIcon.positionX", &LargeIconConfig::focusX, 0, 100, 1, 100, L"%", Field::Crop, 1);
        Slider(imageDetails, "largeIcon.positionY", &LargeIconConfig::focusY, 0, 100, 1, 100, L"%", Field::Crop, 1);
        Choice(imageDetails, "largeIcon.orientation", &LargeIconConfig::steamOrientation,
            {{0,"largeIcon.auto"},{1,"largeIcon.landscape"},{2,"largeIcon.portrait"}}, Field::GameCover, 2);
        c::StackPanel gallery; gallery.Orientation(c::Orientation::Horizontal); gallery.Spacing(12); gallery.HorizontalAlignment(x::HorizontalAlignment::Right);
        for (int i = 0; i < 2; ++i)
        {
            coverImages[i] = c::Image{}; coverLabels[i] = c::TextBlock{}; coverPaths[i].clear();
            c::StackPanel asset; asset.Spacing(4); coverImages[i].Width(120); coverImages[i].Height(80); coverImages[i].Stretch(m::Stretch::Uniform);
            coverLabels[i].FontSize(12); coverLabels[i].TextWrapping(x::TextWrapping::Wrap); coverLabels[i].MaxWidth(120);
            c::Button choose; choose.Content(winrt::box_value(L(i == 0 ? "largeIcon.landscape" : "largeIcon.portrait")));
            std::weak_ptr<Impl> weak = shared_from_this();
            choose.Click([weak, i](auto const&, auto const&) { if (auto self = weak.lock()) { self->draft.steamOrientation = i + 1; self->Mark(&LargeIconConfig::steamOrientation); self->Send("commit"); } });
            visibility.push_back([this, choose, i] { choose.IsEnabled(!(i == 0 ? snapshot.landscapePath : snapshot.portraitPath).empty()); });
            asset.Children().Append(coverImages[i]); asset.Children().Append(coverLabels[i]); asset.Children().Append(choose); gallery.Children().Append(asset);
        }
        imageDetails.Children().Append(gallery); Track(gallery, Field::GameCover);
        Toggle(imageDetails, "largeIcon.localOnly", &LargeIconConfig::localOnly, Field::GameCover, 1);
        Action(imageDetails, "largeIcon.refresh", "largeIcon.refresh", [](auto& self) { self.Send("refresh"); }, Field::GameCover, 1);
        c::TextBlock fillHeading; fillHeading.Text(L("largeIcon.colorAndFill"));
        fillHeading.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold()); fillHeading.Margin({16,12,16,4});
        bg.Children().Append(fillHeading); Track(fillHeading, Field::Custom);
        FillKind(bg);
        ColorPicker(bg, "largeIcon.manualColor", &LargeIconConfig::manualColor, Field::Solid, 0);
        Slider(bg, "largeIcon.opacity", &LargeIconConfig::opacity, 0, 100, 1, 100, L"%", Field::Solid);
        std::weak_ptr<Impl> weak = shared_from_this();
        gradient = PanelGradientEditor::Create(localize, [weak](const auto& value, bool commit) {
            if (auto self = weak.lock(); self && !self->syncing) { self->draft.gradient = value; self->Mark(&LargeIconConfig::gradient); if (commit) self->Send("commit"); else self->Preview(); }
        }, true, [weak](auto panel, auto picker) { if (auto self = weak.lock()) self->ColorShortcuts(panel, picker); }, true);
        gradient->SetValue(draft.gradient); bg.Children().Append(gradient->Content()); Track(gradient->Content(), Field::Gradient);
        Slider(bg, "largeIcon.gradientOpacity", &LargeIconConfig::gradientOpacity, 0, 100, 1, 100, L"%", Field::Gradient);
        auto material = Section(bg, "largeIcon.material", Field::Custom);
        Choice(material, "largeIcon.material", &LargeIconConfig::material,
            {{0,"largeIcon.plain"},{1,"largeIcon.glass"},{2,"largeIcon.acrylic"}}, Field::Custom);
        Slider(material, "app.settings.blur_radius", &LargeIconConfig::blurRadius, 4, 48, 1, 1, L"", Field::Blur, 1);
        auto edges = Section(bg, "largeIcon.borderAndHighlight", Field::Custom);
        Toggle(edges, "largeIcon.border", &LargeIconConfig::border, Field::Custom, 0);
        ColorPicker(edges, "largeIcon.borderColor", &LargeIconConfig::borderColor, Field::Border, 1);
        Slider(edges, "largeIcon.borderOpacity", &LargeIconConfig::borderOpacity, 0, 100, 1, 100, L"%", Field::Border, 1);
        Slider(edges, "largeIcon.borderWidth", &LargeIconConfig::borderWidth, .5, 4, .05, 1, L"", Field::Border, 1);
        Toggle(edges, "largeIcon.edgeHighlight", &LargeIconConfig::edgeHighlight, Field::Custom, 0);
        Slider(edges, "largeIcon.edgeStrength", &LargeIconConfig::edgeStrength, 0, 100, 1, 100, L"%", Field::Edge, 1);
        Slider(edges, "largeIcon.edgeWidth", &LargeIconConfig::edgeWidth, .5, 4, .05, 1, L"", Field::Edge, 1);
        edge = EdgeLightEditor::Create(localize, [weak](auto const& light, bool commit) {
            if (auto self = weak.lock(); self && !self->syncing) { self->draft.edgeLight = light; self->Mark(&LargeIconConfig::edgeLight); if (commit) self->Send("commit"); else self->Preview(); }
        });
        edges.Children().Append(edge->Content()); Track(edge->Content(), Field::Edge);
        auto text = Section(bg, "appearance.text", Field::Custom, false);
        Choice(text, "app.settings.text_color", &LargeIconConfig::componentTheme,
            {{0,"app.settings.light"},{1,"app.settings.dark"}}, Field::Custom);
        auto icon = Group("largeIcon.foreground", Field::Foreground);
        Choice(icon, "largeIcon.foregroundSource", &LargeIconConfig::foregroundContent, {{0,"largeIcon.original"},{1,"largeIcon.image"}}, Field::Foreground);
        Action(icon, "largeIcon.image", "largeIcon.import", [](auto& self) { self.Send("import"); }, Field::ForegroundImage, 1);
        Action(icon, "iconLibrary.choose", "iconLibrary.choose", [](auto& self) { self.ChooseLibrary(); }, Field::ForegroundImage, 1);
        Slider(icon, "largeIcon.iconSize", &LargeIconConfig::contentScale, 10, 100, 1, 100, L"%", Field::Foreground);
        Slider(icon, "largeIcon.positionX", &LargeIconConfig::iconX, 0, 100, 1, 100, L"%", Field::ForegroundPosition);
        Slider(icon, "largeIcon.positionY", &LargeIconConfig::iconY, 0, 100, 1, 100, L"%", Field::ForegroundPosition);
        auto effects = Group("largeIcon.effectsSection");
        Choice(effects, "largeIcon.effect", &LargeIconConfig::effect,
            {{0,"largeIcon.noEffect"},{1,"largeIcon.tilt"},{2,"largeIcon.dynamicTitle"},
             {3,"largeIcon.zoom"},{4,"largeIcon.edgeGlow"},{5,"largeIcon.shine"}});
        Slider(effects, "largeIcon.amplitude", &LargeIconConfig::amplitude, 0, 100, 1, 50, L"%", Field::Tilt, 1);
        Slider(effects, "largeIcon.zoomAmount", &LargeIconConfig::zoomAmount, 0, 10, 1, 100, L"%", Field::Zoom, 1);
        Slider(effects, "largeIcon.amplitude", &LargeIconConfig::glowStrength, 0, 100, 1, 100, L"%", Field::Glow, 1);
        Slider(effects, "largeIcon.amplitude", &LargeIconConfig::shineStrength, 0, 100, 1, 100, L"%", Field::Shine, 1);
        Slider(effects, "largeIcon.shineDuration", &LargeIconConfig::shineDurationMs, 150, 1500, 50, 1, L"ms", Field::Shine, 1);
        Choice(effects, "largeIcon.direction", &LargeIconConfig::titleDirection, {{2,"largeIcon.auto"},{0,"largeIcon.left"},{1,"largeIcon.up"}}, Field::Title, 1);
        Slider(effects, "largeIcon.titleSize", &LargeIconConfig::revealTitleSize, 8, 72, 1, 1, L"", Field::Title, 1);
        Slider(effects, "largeIcon.titleWeight", &LargeIconConfig::titleWeight, 100, 900, 100, 1, L"", Field::Title, 1);
        Toggle(effects, "largeIcon.autoTitleColor", &LargeIconConfig::autoTitleColor, Field::Title, 1);
        ColorPicker(effects, "largeIcon.titleColor", &LargeIconConfig::titleColor, Field::ManualTitle, 2);
        auto visibilitySettings = Group("largeIcon.visibility");
        Toggle(visibilitySettings, "app.interact.hover_only", &LargeIconConfig::showOnHoverOnly, Field::Always, 0);
        Toggle(visibilitySettings, "app.interact.keep_when_hidden", &LargeIconConfig::keepWhenDesktopHidden, Field::Always, 0);
        Action(editors, "largeIcon.retry", "largeIcon.retry", [](auto& self) { self.Send("commit"); }, Field::Always, 0);
        const auto retry = editors.Children().GetAt(editors.Children().Size() - 1).as<x::FrameworkElement>();
        visibility.push_back([this, retry] { retry.Visibility(snapshot.error == "largeIcon.saveFailed" ? x::Visibility::Visible : x::Visibility::Collapsed); });
        Sync();
    }
};
LargeIconPagePresenter::LargeIconPagePresenter(std::function<std::wstring(std::string_view)> localize,
    x::Style style, LargeIconSettingsAction action, std::function<void()> nameChanged, IconLibraryAction iconLibrary) : impl_(std::make_shared<Impl>())
{
    impl_->localize = std::move(localize); impl_->style = style; impl_->action = std::move(action);
    impl_->iconLibrary = std::move(iconLibrary);
    impl_->nameChanged = std::move(nameChanged);
    impl_->status.Severity(c::InfoBarSeverity::Error);
    impl_->status.IsClosable(false);
    impl_->status.IsOpen(false);
    impl_->status.IsTabStop(true);
    impl_->status.UseSystemFocusVisuals(true);
    presenter_controls::BindInfoBarVisibility(impl_->status);
    std::weak_ptr<Impl> weak = impl_;
    impl_->previews.Initialize([weak](const LargeIconConfig&) {
        if (auto self = weak.lock(); self && self->active && self->snapshot.editable) self->Send("preview");
    });
    impl_->root.KeyDown([weak](auto const&, auto const& args) {
        if (args.Key() == winrt::Windows::System::VirtualKey::Escape)
            if (auto self = weak.lock(); self && self->dirty) { self->Cancel(); args.Handled(true); }
    });
    impl_->timer.Interval(std::chrono::seconds(1));
    impl_->timer.Tick([weak](auto const&, auto const&) { if (auto self = weak.lock(); self && self->active) self->Send("status"); });
}
LargeIconPagePresenter::~LargeIconPagePresenter() { Deactivate(); impl_->previews.Close(); }
c::StackPanel LargeIconPagePresenter::Content() const { return impl_->root; }
x::FrameworkElement LargeIconPagePresenter::FocusTarget(std::string_view focusId,
    SettingsFocusPrerequisite* prerequisite, bool reveal) const
{
    if (prerequisite) *prerequisite = {};
    return impl_->FocusTarget(focusId, prerequisite, reveal);
}
std::wstring_view LargeIconPagePresenter::NameForKey(std::wstring_view key) const
{ return impl_->active && impl_->snapshot.key == key ? std::wstring_view(impl_->headingName) : std::wstring_view{}; }
void LargeIconPagePresenter::Activate(std::wstring key)
{
    if (impl_->active && impl_->snapshot.key == key) return;
    Deactivate(); impl_->snapshot = {}; impl_->snapshot.key = std::move(key); impl_->active = true;
    impl_->Send("read"); impl_->Reload(); impl_->Build(); impl_->timer.Start();
}
void LargeIconPagePresenter::Deactivate()
{
    if (auto cancel = std::exchange(impl_->cancelLibraryPicker, {})) cancel();
    impl_->timer.Stop();
    if (impl_->active) { if (impl_->gradient) impl_->gradient->Flush(); if (impl_->edge) impl_->edge->Flush(); if (impl_->dirty) impl_->Send("commit"); impl_->Send("cancel"); }
    impl_->active = false;
}
void LargeIconPagePresenter::RefreshLocalizedText() { if (impl_->active) { if (impl_->gradient) impl_->gradient->Flush(); if (impl_->edge) impl_->edge->Flush(); impl_->Build(); } }
}
