#include "widgets/lua_stack.h"
#include "app/widgets/bar_readout_settings.h"
#include "app/widgets/system_readout_placements.h"
#include "ui/input/private_pointer.h"
#include "ui/menu/keyboard_context_menu.h"
#include "app/app.h"
#include "app/widgets/native_widget_layer.h"
#include "layout/page_management_rules.h"
#include "layout/desktop_item_sort_rules.h"
#include "common/l10n.h"
#include "diagnostics/performance_trace.h"
#include "ui/preview/component_preview.h"
#include "ui/render/native_tooltip_preferences.h"
#include "ui/render/smooth_corner_geometry.h"
#include "widget/runtime/widget_engine.h"
#include "widget/view/widget_outline.h"
#include "common/utils.h"
#include "desktop/desktop_source.h"
#include "dock/dock_drop_model.h"
#include "dock/dock_separator.h"
#include "dock/dock_widget_regions.h"
#include "dock/merged_dock_presentation.h"
#include "system/status_bar/status_bar_monitor_visibility.h"
#include "system/status_bar/status_bar_presentation.h"
#include "system/status_bar/status_bar_view.h"
#include "widget/packages/widget_manifest_locale.h"
#include "widget/packages/widget_package.h"
#include "widget/packages/widget_size_rules.h"
#include "widget/preview/widget_preview_scene.h"
#include "widget/preview/widget_preset_preview.h"
#include "app/widgets/native_widget_creation.h"
#include "app/widgets/widget_grid_size.h"
#include "widget/settings/widget_engine_settings_backend.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "ui/menu/modern_menu.h"
#include "ui/menu/submenu_entrance.h"
#include "sort_menu.h"
#include "background_menu_order.h"
#include "ui/render/font_weight_rules.h"
#include "shell/shell_new_menu.h"
#include "navigation/search_match.h"
#include "widget/preview/widget_preview_stage.h"
#include "widget/runtime/widget_menu_catalogue.h"
#include "widget/packages/widget_package_image_cache.h"
#include "shell/shell_extension_catalogue.h"
#include "shell/shell_file_history.h"
#include "steam/steam_app_identity.h"

#include <shellapi.h>
#include <shlwapi.h>

#include <cmath>
#include <cstring>
#include <functional>
#include <numeric>
#include <unordered_map>
#include <utility>

// Grid adjustment and desktop-background context menus.

namespace
{

using snowdesktop::menu_icon::BuiltinIcon;
using snowdesktop::component_preview::ApplyKind;

struct NativeWidgetMenuEntry
{
    UINT command;
    UINT previewCommand;
    ApplyKind kind;
    const char* labelKey;
    const wchar_t* glyph;
    BuiltinIcon icon;
};

constexpr NativeWidgetMenuEntry kNativeWidgetMenuEntries[] = {
    {kContextAddCollectionWidget, kContextPreviewCollectionWidget, ApplyKind::Collection,
        "app.menu.collection", snowdesktop::menu_fluent_glyphs::kCollection, BuiltinIcon::Collection},
    {kContextAddFileCategoryWidget, kContextPreviewFileCategoryWidget, ApplyKind::FileCategories,
        "app.menu.file_categories", snowdesktop::menu_fluent_glyphs::kDesktopFiles, BuiltinIcon::DesktopFiles},
    {kContextAddFolderMappingWidget, kContextPreviewFolderMappingWidget, ApplyKind::FolderMapping,
        "app.menu.folder_mapping", snowdesktop::menu_fluent_glyphs::kFolderMapping, BuiltinIcon::FolderMapping},
    {kContextAddCollectionGroupWidget, kContextPreviewCollectionGroupWidget, ApplyKind::CollectionGroup,
        "app.menu.collection_group", snowdesktop::menu_fluent_glyphs::kCollectionGroup, BuiltinIcon::CollectionGroup},
    {kContextAddFileGroupWidget, kContextPreviewFileGroupWidget, ApplyKind::FileGroup,
        "app.menu.file_group", snowdesktop::menu_fluent_glyphs::kFileGroup, BuiltinIcon::FileGroup},
};

constexpr int kFontSizePresets[] = {10, 12, 14, 16, 18, 20, 22, 24};
constexpr int kFontWeightPercentPresets[] = {25, 50, 75, 100, 125, 150, 175};

constexpr UINT kFillGapsDefaultCommand = 41834;
constexpr UINT kFillGapsHorizontalCommand = 41835;
constexpr UINT kFillGapsVerticalCommand = 41836;
constexpr UINT kDesktopAutoArrangeCommand = 41837;
constexpr UINT kContextPageSettings = 41558;
constexpr UINT kContextOfficialWorkshopFilters = 41559;
constexpr UINT kContextOfficialWorkshopWidgets = 41560;
constexpr UINT kContextRecommendedWorkshopWidgets = 41561;
constexpr UINT kContextStorageSettings = 41562;

std::wstring WindowsDesktopSettingsValue(const wchar_t* registration, const wchar_t* name)
{
    wchar_t source[512]{};
    DWORD bytes = sizeof(source);
    if (RegGetValueW(HKEY_CLASSES_ROOT, registration, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
            nullptr, source, &bytes) != ERROR_SUCCESS) return {};
    return source;
}

bool TryOpenFilteredWorkshop(HWND owner, UINT command)
{
    std::wstring_view encodedTag;
    switch (command)
    {
    case kContextOfficialWorkshopWidgets:
        encodedTag = L"Official%20Widget";
        break;
    case kContextRecommendedWorkshopWidgets:
        encodedTag = L"Officially%20Recommended%20Widget";
        break;
    default:
        return false;
    }
    const auto url = snowdesktop::SnowDesktopSteamWorkshopBrowseClientUrl(encodedTag);
    ShellExecuteW(owner, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return true;
}

template<size_t N>
std::optional<int> FontPresetForCommand(UINT command, UINT first,
    const int (&presets)[N])
{
    for (const int value : presets)
        if (command == first + static_cast<UINT>(value)) return value;
    return std::nullopt;
}

std::wstring FontMenuValue(double value, const wchar_t* unit)
{
    wchar_t text[32]{};
    if (std::abs(value - std::round(value)) < 0.0001)
        swprintf_s(text, L"%.0f%ls", value, unit);
    else
        swprintf_s(text, L"%.1f%ls", value, unit);
    return text;
}

std::wstring SpacingPresetLabel(int percent, int currentPercent)
{
    auto label = std::to_wstring(percent) + L"%";
    if (percent == currentPercent)
    {
        label += L'\t';
        label += _LW("statusBar.menu.current");
    }
    return label;
}

std::wstring FontWeightMenuLabel(int weight)
{
    return std::wstring(_LW("app.settings.title_font_weight")) + L": " +
        FontMenuValue(snowdesktop::font_weight_rules::DisplayPercent(weight), L"%");
}

constexpr size_t kLuaWidgetMenuPageSize = 8;

using LuaWidgetMenuSource = snowdesktop::widget_menu::Source;

enum class LuaWidgetMenuFilter
{
    All,
    Builtin,
    Installed,
    Development,
};

using LuaWidgetMenuEntry = snowdesktop::widget_menu::Entry;

std::vector<LuaWidgetMenuEntry> BuildLuaWidgetMenuEntries()
{
    return WidgetEngine::ListAvailableMenuEntries();
}

std::optional<snowdesktop::WidgetBarPosition> GetWidgetMenuStatusPosition(
    const WidgetBarPresentation& presentation)
{
    using Position = snowdesktop::WidgetBarPosition;
    if (presentation.statusContent) return Position::StatusMixed;
    if (!presentation.statusGlyph.empty()) return Position::StatusLeading;
    return std::nullopt;
}

bool LuaWidgetMenuSourceMatches(
    LuaWidgetMenuSource source, LuaWidgetMenuFilter filter)
{
    switch (filter)
    {
    case LuaWidgetMenuFilter::Builtin:
        return source == LuaWidgetMenuSource::Builtin;
    case LuaWidgetMenuFilter::Installed:
        return source == LuaWidgetMenuSource::Installed;
    case LuaWidgetMenuFilter::Development:
        return source == LuaWidgetMenuSource::Development;
    case LuaWidgetMenuFilter::All:
    default:
        return true;
    }
}

std::vector<int> DockPreviewIconGroups(DockContainer& dock, std::span<const DockEntry> entries,
    std::span<const DockRunningAppInfo> running, const snowdesktop::dock_drop_model::Services& services)
{
    using Kind = DockContainer::KeyboardTarget::Kind;
    using snowdesktop::dock_folder_rules::EntryGroup;
    enum class Group { Start, Fixed, Running, Minimized, Frequent, Files };

    auto targets = dock.KeyboardTargets();
    std::erase_if(targets, [](const auto& target) {
        return target.kind == Kind::WidgetRegion || target.kind == Kind::WindowTitle;
    });
    const auto position = dock.Position();
    const bool vertical = position == DockPosition::Left || position == DockPosition::Right;
    std::ranges::stable_sort(targets, {}, [vertical](const auto& target) {
        return snowdesktop::DockWidgetAxisStart(target.bounds, vertical);
    });
    const auto groupOf = [&](const auto& target) {
        switch (target.kind)
        {
        case Kind::Start: return Group::Start;
        case Kind::Running:
            return target.index < running.size() && running[target.index].minimizedThumbnail
                ? Group::Minimized : Group::Running;
        case Kind::Frequent: return Group::Frequent;
        case Kind::Search: return Group::Files;
        default:
            return target.index < entries.size() &&
                snowdesktop::dock_drop_model::GroupOf(entries[target.index], services) == EntryGroup::Folder
                ? Group::Files : Group::Fixed;
        }
    };
    std::vector<int> groups;
    const DockContainer::KeyboardTarget* previous = nullptr;
    for (const auto& target : targets)
    {
        bool separator = !previous || groupOf(*previous) != groupOf(target);
        if (!separator && previous->kind == Kind::Entry && target.kind == Kind::Entry)
        {
            const auto [first, last] = std::minmax(previous->index, target.index);
            if (first < last && last < entries.size())
                separator = std::ranges::any_of(entries.subspan(first + 1, last - first - 1), [](const auto& entry) {
                    return entry.type == DockEntryType::Separator;
                });
        }
        if (separator) groups.push_back(1);
        else groups.back() = std::min(2, groups.back() + 1);
        previous = &target;
    }
    return groups;
}

std::optional<LuaWidgetMenuFilter> LuaWidgetMenuFilterForCommand(
    UINT command)
{
    switch (command)
    {
    case kContextAddLuaWidgetFilterAll:
        return LuaWidgetMenuFilter::All;
    case kContextAddLuaWidgetFilterBuiltin:
        return LuaWidgetMenuFilter::Builtin;
    case kContextAddLuaWidgetFilterInstalled:
        return LuaWidgetMenuFilter::Installed;
    case kContextAddLuaWidgetFilterDevelopment:
        return LuaWidgetMenuFilter::Development;
    default:
        return std::nullopt;
    }
}

std::vector<LuaWidgetMenuEntry> FilterLuaWidgetMenuEntries(
    const std::vector<LuaWidgetMenuEntry>& entries,
    const std::wstring& search, LuaWidgetMenuFilter filter)
{
    std::vector<LuaWidgetMenuEntry> filtered;
    for (const auto& entry : entries)
    {
        if (!LuaWidgetMenuSourceMatches(entry.source, filter))
            continue;
        if (!search.empty() &&
            !NameMatchesQuery(entry.searchText, search))
            continue;
        filtered.push_back(entry);
    }
    if (!search.empty())
    {
        std::ranges::stable_sort(filtered,
            [&](const auto& left, const auto& right) {
                const int leftName = NameSearchMatchRank(
                    left.displayName, search);
                const int rightName = NameSearchMatchRank(
                    right.displayName, search);
                const int leftRank = leftName < kNameSearchNoMatchRank
                    ? leftName
                    : NameSearchMatchRank(left.searchText, search);
                const int rightRank = rightName < kNameSearchNoMatchRank
                    ? rightName
                    : NameSearchMatchRank(right.searchText, search);
                return leftRank < rightRank;
            });
    }
    return filtered;
}

size_t LuaWidgetMenuPageCount(size_t widgetCount)
{
    return std::max<size_t>(
        1, (widgetCount + kLuaWidgetMenuPageSize - 1) /
            kLuaWidgetMenuPageSize);
}

std::vector<snowdesktop::modern_menu::Item> BuildAddWidgetMenuItems(
    const std::vector<LuaWidgetMenuEntry>& allLuaWidgets,
    const std::vector<LuaWidgetMenuEntry>& luaWidgets, size_t page,
    const std::wstring& search, LuaWidgetMenuFilter filter,
    bool workshopAvailable, std::wstring_view barFilter = {}, bool includeNativeWidgets = true)
{
    using snowdesktop::modern_menu::Item;

    std::vector<Item> items;
    const bool desktop = barFilter.empty();
    UINT inlineGroup = 1;
    auto appendWorkshopAction = [&]() {
        if (!workshopAvailable) return;
        items.push_back({ 0, L"", L"", false, false, true });
        Item workshop{ kContextOpenSteamWorkshop,
            _LW("app.settings.widgets_open_steam_workshop"),
            snowdesktop::menu_fluent_glyphs::kWorkshop, true };
        workshop.builtinIcon = BuiltinIcon::Workshop;
        workshop.inlineAction = true;
        workshop.inlinePrimary = true;
        workshop.inlineGroup = inlineGroup;
        items.push_back(std::move(workshop));

        Item filters{ kContextOfficialWorkshopFilters,
            _LW("app.menu.workshop_official_filters") };
        filters.inlineAction = true;
        filters.inlineGroup = inlineGroup;
        filters.compactInlineAction = true;
        filters.measureInlineAction = true;
        filters.children = {
            { kContextOfficialWorkshopWidgets, _LW("app.menu.workshop_view_official_widgets"),
                snowdesktop::menu_fluent_glyphs::kCompactGrid },
            { kContextRecommendedWorkshopWidgets, _LW("app.menu.workshop_view_recommended_widgets"),
                L"\uF70F" }, // star_20_regular
        };
        items.push_back(std::move(filters));
    };
    auto appendPair = [&](UINT command, UINT previewCommand,
                          const wchar_t* label, const wchar_t* glyph,
                          BuiltinIcon builtinIcon) {
        Item item;
        item.command = command;
        item.label = label;
        item.glyph = glyph;
        item.builtinIcon = builtinIcon;
        item.inlineAction = true;
        item.inlineGroup = inlineGroup;
        items.push_back(std::move(item));

        Item preview;
        preview.command = previewCommand;
        preview.label = _LW("app.menu.preview");
        preview.inlineAction = true;
        preview.inlineGroup = inlineGroup++;
        preview.compactInlineAction = true;
        items.push_back(std::move(preview));
    };
    if (includeNativeWidgets)
        for (const auto& entry : kNativeWidgetMenuEntries)
            appendPair(entry.command, entry.previewCommand, _LW(entry.labelKey), entry.glyph, entry.icon);

    if (desktop && allLuaWidgets.empty())
    {
        appendWorkshopAction();
        return items;
    }

    if (includeNativeWidgets) items.push_back({ 0, L"", L"", false, false, true });

    Item searchItem;
    searchItem.enabled = !allLuaWidgets.empty();
    searchItem.command = searchItem.enabled ? kContextAddLuaWidgetSearch : kContextBarAddWidgetFilterNote;
    searchItem.label = desktop ? std::wstring(_LW("app.settings.widgets_search_hint")) : std::wstring(barFilter);
    searchItem.glyph = L"\uF68F";
    searchItem.builtinIcon = BuiltinIcon::Search;
    searchItem.textInput = true;
    searchItem.inputText = search;
    items.push_back(std::move(searchItem));
    if (allLuaWidgets.empty())
    {
        items.push_back({kContextAddLuaWidgetEmpty, _LW("app.settings.widgets_filter_empty"), {}, false});
        return items;
    }

    const auto sourceCount = [&](LuaWidgetMenuSource source) {
        return static_cast<int>(std::ranges::count_if(allLuaWidgets,
            [source](const auto& entry) { return entry.source == source; }));
    };
    const int builtinCount = sourceCount(LuaWidgetMenuSource::Builtin);
    const int installedCount = sourceCount(LuaWidgetMenuSource::Installed);
    const int developmentCount = sourceCount(
        LuaWidgetMenuSource::Development);
    UINT filterGroup = inlineGroup++;
    const auto appendFilter = [&](UINT command, const wchar_t* label,
                                  int count, LuaWidgetMenuFilter itemFilter) {
        Item item;
        item.command = command;
        item.label = label;
        item.label += L" " + std::to_wstring(count);
        item.checked = filter == itemFilter;
        item.inlineAction = true;
        item.inlineGroup = filterGroup;
        item.horizontalScrollAction = true;
        items.push_back(std::move(item));
    };
    appendFilter(kContextAddLuaWidgetFilterAll,
        _LW("app.settings.widgets_filter_all"),
        static_cast<int>(allLuaWidgets.size()), LuaWidgetMenuFilter::All);
    if (builtinCount > 0)
        appendFilter(kContextAddLuaWidgetFilterBuiltin,
            _LW("app.settings.widgets_filter_builtin"), builtinCount,
            LuaWidgetMenuFilter::Builtin);
    if (installedCount > 0)
        appendFilter(kContextAddLuaWidgetFilterInstalled,
            _LW("app.settings.widgets_filter_installed"), installedCount,
            LuaWidgetMenuFilter::Installed);
    if (developmentCount > 0)
        appendFilter(kContextAddLuaWidgetFilterDevelopment,
            _LW("app.settings.widgets_filter_development"), developmentCount,
            LuaWidgetMenuFilter::Development);

    items.push_back({ 0, L"", L"", false, false, true });
    if (luaWidgets.empty())
    {
        Item empty;
        empty.command = kContextAddLuaWidgetEmpty;
        empty.label = _LW("app.settings.widgets_filter_empty");
        empty.glyph = snowdesktop::menu_fluent_glyphs::kCollectionGroup;
        empty.builtinIcon = BuiltinIcon::CollectionGroup;
        empty.enabled = false;
        items.push_back(std::move(empty));
        appendWorkshopAction();
        return items;
    }

    const size_t pageCount = LuaWidgetMenuPageCount(luaWidgets.size());
    page = std::min(page, pageCount - 1);
    const size_t first = page * kLuaWidgetMenuPageSize;
    const size_t last = std::min(
        luaWidgets.size(), first + kLuaWidgetMenuPageSize);
    for (size_t i = first; i < last; ++i)
    {
        Item item;
        item.command = kContextAddLuaWidgetFirst +
            static_cast<UINT>(i - first);
        item.label = luaWidgets[i].displayName;
        item.glyph = L"\uEE65";
        item.inlineAction = true;
        item.inlineGroup = inlineGroup;
        items.push_back(std::move(item));

        Item preview;
        preview.command = kContextPreviewLuaWidgetFirst +
            static_cast<UINT>(i - first);
        preview.label = _LW("app.menu.preview");
        preview.inlineAction = true;
        preview.inlineGroup = inlineGroup++;
        preview.compactInlineAction = true;
        items.push_back(std::move(preview));
    }

    if (pageCount > 1)
    {
        items.push_back({ 0, L"", L"", false, false, true });
        Item previous;
        previous.command = kContextAddLuaWidgetPreviousPage;
        previous.glyph = L"\uF15B";
        previous.enabled = page > 0;
        previous.inlineAction = true;
        previous.inlineGroup = inlineGroup;
        items.push_back(std::move(previous));

        Item status;
        status.command = kContextAddLuaWidgetPageStatus;
        status.label = _LFW("app.menu.lua_widgets_page",
            std::to_wstring(page + 1), std::to_wstring(pageCount));
        status.enabled = false;
        status.inlineAction = true;
        status.inlineGroup = inlineGroup;
        items.push_back(std::move(status));

        Item next;
        next.command = kContextAddLuaWidgetNextPage;
        next.glyph = L"\uF181";
        next.enabled = page + 1 < pageCount;
        next.inlineAction = true;
        next.inlineGroup = inlineGroup;
        items.push_back(std::move(next));
    }
    appendWorkshopAction();
    return items;
}

UINT AddCommandForPreviewCommand(UINT command)
{
    const auto native = std::ranges::find(kNativeWidgetMenuEntries, command, &NativeWidgetMenuEntry::previewCommand);
    if (native != std::end(kNativeWidgetMenuEntries)) return native->command;
    if (command >= kContextPreviewLuaWidgetFirst &&
        command < kContextPreviewLuaWidgetFirst +
            static_cast<UINT>(kLuaWidgetMenuPageSize))
    {
        return kContextAddLuaWidgetFirst +
            (command - kContextPreviewLuaWidgetFirst);
    }
    return 0;
}

class WidgetMenuPreview
{
public:
    using Model = snowdesktop::component_preview::Model;
    using ApplyHandler = snowdesktop::component_preview::Window::ApplyHandler;
    using BuildModel = std::function<Model(UINT, const std::wstring&)>;
    using HoverInfo = snowdesktop::modern_menu::HoverInfo;
    using Appearance = snowdesktop::modern_menu::Appearance;

    WidgetMenuPreview(HWND owner, UINT dpi, bool lightTheme, Appearance appearance,
        int submenuEffect, snowdesktop::UiAnimationScheduler& animationScheduler,
        BuildModel buildModel, ApplyHandler apply)
        : window({}, &animationScheduler),
          owner_(owner), dpi_(dpi), lightTheme_(lightTheme), appearance_(appearance),
          entrance_(snowdesktop::modern_menu::ResolveSubmenuEntranceSettings(submenuEffect)),
          buildModel_(std::move(buildModel)), apply_(std::move(apply))
    {
    }

    void OnHover(const HoverInfo& hover,
        const std::vector<LuaWidgetMenuEntry>& widgets, size_t page)
    {
        hover_ = hover;
        if (!window.IsOpen()) return;
        if (const Model* model = FindModel(hover.command, widgets, page))
            window.ScheduleShow(*model, hover);
        else
            window.CancelScheduledShow();
    }

    void ConfigureEscape(snowdesktop::modern_menu::Options& options)
    {
        options.dismissCompanionOnEscape = [this] {
            if (!window.IsOpen()) return false;
            window.Hide();
            return true;
        };
    }

    bool Activate(UINT command, const std::vector<LuaWidgetMenuEntry>& widgets,
        size_t page)
    {
        if (!AddCommandForPreviewCommand(command)) return false;
        if (const Model* model = FindModel(command, widgets, page))
            window.Show(*model, hover_, owner_, dpi_, lightTheme_, apply_, appearance_, entrance_);
        return true;
    }

    void Reset()
    {
        window.Hide();
        hover_ = {};
        cachedCommand_ = 0;
        cachedPackage_.clear();
        cachedModel_ = {};
    }

    snowdesktop::component_preview::Window window;

private:
    const Model* FindModel(UINT command,
        const std::vector<LuaWidgetMenuEntry>& widgets, size_t page)
    {
        const UINT addCommand = AddCommandForPreviewCommand(command);
        if (!addCommand) return nullptr;
        std::wstring packageId;
        if (addCommand >= kContextAddLuaWidgetFirst &&
            addCommand < kContextAddLuaWidgetFirst +
                static_cast<UINT>(kLuaWidgetMenuPageSize))
        {
            const size_t index = page * kLuaWidgetMenuPageSize +
                static_cast<size_t>(addCommand - kContextAddLuaWidgetFirst);
            if (index >= widgets.size()) return nullptr;
            packageId = widgets[index].packageId;
        }
        if (addCommand != cachedCommand_ || packageId != cachedPackage_)
        {
            cachedCommand_ = addCommand;
            cachedPackage_ = std::move(packageId);
            cachedModel_ = buildModel_(addCommand, cachedPackage_);
        }
        return &cachedModel_;
    }

    HWND owner_;
    UINT dpi_;
    bool lightTheme_;
    Appearance appearance_;
    snowdesktop::modern_menu::SubmenuEntranceSettings entrance_;
    BuildModel buildModel_;
    ApplyHandler apply_;
    HoverInfo hover_;
    UINT cachedCommand_ = 0;
    std::wstring cachedPackage_;
    Model cachedModel_;
};

bool IsAddWidgetMenuCommand(UINT command)
{
    if (AddCommandForPreviewCommand(command) != 0)
        return true;
    if (std::ranges::find(kNativeWidgetMenuEntries, command, &NativeWidgetMenuEntry::command) !=
        std::end(kNativeWidgetMenuEntries))
        return true;
    if (command >= kContextAddLuaWidgetFirst &&
        command < kContextAddLuaWidgetFirst +
            static_cast<UINT>(kLuaWidgetMenuPageSize))
        return true;
    switch (command)
    {
    case kContextAddLuaWidgetSearch:
    case kContextAddLuaWidgetFilterAll:
    case kContextAddLuaWidgetFilterBuiltin:
    case kContextAddLuaWidgetFilterInstalled:
    case kContextAddLuaWidgetFilterDevelopment:
    case kContextAddLuaWidgetPreviousPage:
    case kContextAddLuaWidgetNextPage:
        return true;
    default:
        return false;
    }
}

bool ReplaceAddWidgetSubmenu(
    std::vector<snowdesktop::modern_menu::Item>& rootItems,
    std::vector<snowdesktop::modern_menu::Item> replacement)
{
    for (auto& item : rootItems)
    {
        const bool isAddWidgetSubmenu = std::ranges::any_of(
            item.children, [](const auto& child) {
                return child.command == kContextAddCollectionWidget;
            });
        if (isAddWidgetSubmenu)
        {
            item.children = std::move(replacement);
            return true;
        }
    }
    return false;
}

} // namespace

bool DesktopApp::ApplyGridMenuAdjustment(UINT command)
{
    constexpr float monitorSizes[] = {15.f, 19.f, 24.f, 27.f, 34.f};
    auto isRecommendedCommand = [](UINT value) {
        return (value >= kContextGridRecommended169First &&
                value <= kContextGridRecommended169Last) ||
            (value >= kContextGridRecommended1610First &&
                value <= kContextGridRecommended1610Last);
    };
    auto recommendedDimensions = [&](UINT value) {
        const bool isSixteenTen = value >= kContextGridRecommended1610First;
        const UINT first = isSixteenTen
            ? kContextGridRecommended1610First
            : kContextGridRecommended169First;
        const size_t rangeIndex = static_cast<size_t>(value - first);
        return CalculateRecommendedGridDimensions(
            16, isSixteenTen ? 10 : 9,
            monitorSizes[rangeIndex]);
    };


    if (isRecommendedCommand(command))
    {
        const GridSpan recommended = recommendedDimensions(command);
        SetGridDimensions(recommended.columns, recommended.rows);
        return true;
    }
    switch (command)
    {
    case kContextGridAddRow: AdjustGridRows(1); return true;
    case kContextGridRemoveRow: AdjustGridRows(-1); return true;
    case kContextGridAddColumn: AdjustGridColumns(1); return true;
    case kContextGridRemoveColumn: AdjustGridColumns(-1); return true;
    default: return false;
    }

}

std::vector<snowdesktop::modern_menu::Item> DesktopApp::BuildGridAdjustmentMenuItems()
{
    struct MonitorSizeRange
    {
        const wchar_t* label;
        float representativeInches;
    };
    const MonitorSizeRange kMonitorSizeRanges[] = {
        { _LW("app.menu.monitor_1316"), 15.0f },
        { _LW("app.menu.monitor_1721"), 19.0f },
        { _LW("app.menu.monitor_2225"), 24.0f },
        { _LW("app.menu.monitor_2630"), 27.0f },
        { _LW("app.menu.monitor_31plus"), 34.0f },
    };

    using snowdesktop::modern_menu::Item;
    std::vector<Item> items;
    POINT clientPoint = lastContextMenuScreenPoint_;
    ScreenToClient(hwnd_, &clientPoint);
    const GridPage* page = GridPageFromPoint(clientPoint);
    std::wstring status = _LW("app.menu.grid_current_label");
    status += L"\t";
    status += std::to_wstring(page ? page->columns : 0);
    status += L" × ";
    status += std::to_wstring(page ? page->rows : 0);
    items.push_back({ 0, std::move(status), L"", false });
    items.push_back({ 0, L"", L"", false, false, true });
    items.push_back({ kContextGridAddRow,
        _LW("app.menu.add_row"), L"\uF109", page && page->rows < 50 });
    items.push_back({ kContextGridRemoveRow,
        _LW("app.menu.remove_row"), L"\uEBD0", page && page->rows > 1 });
    items.push_back({ kContextGridAddColumn,
        _LW("app.menu.add_col"), L"\uF109", page && page->columns < 50 });
    items.push_back({ kContextGridRemoveColumn,
        _LW("app.menu.remove_col"), L"\uEBD0", page && page->columns > 1 });
    items.push_back({ 0, L"", L"", false, false, true });

    auto appendRecommendedItem = [&](int aspectHeight,
        UINT firstCommand, const wchar_t* label) {
        Item parent;
        parent.label = label;
        parent.glyph = L"\uF462";
        for (size_t i = 0; i < std::size(kMonitorSizeRanges); ++i)
        {
            const GridSpan recommended = CalculateRecommendedGridDimensions(
                16, aspectHeight, kMonitorSizeRanges[i].representativeInches);
            std::wstring childLabel = kMonitorSizeRanges[i].label;
            childLabel += L"\t";
            childLabel += std::to_wstring(recommended.columns);
            childLabel += L" × ";
            childLabel += std::to_wstring(recommended.rows);
            Item child;
            child.command = firstCommand + static_cast<UINT>(i);
            child.label = std::move(childLabel);
            child.glyph = L"\uF462";
            if (page &&
                page->columns == recommended.columns &&
                page->rows == recommended.rows)
            {
                child.label += L" · ";
                child.label += _LW("statusBar.menu.current");
            }
            parent.children.push_back(std::move(child));
        }
        items.push_back(std::move(parent));
    };
    appendRecommendedItem(9, kContextGridRecommended169First,
        _LW("app.menu.recommend_169"));
    appendRecommendedItem(10, kContextGridRecommended1610First,
        _LW("app.menu.recommend_1610"));
    return items;
}

snowdesktop::component_preview::Bitmap
DesktopApp::RenderWidgetMenuPreview(
    const std::shared_ptr<snowdesktop::WidgetPreviewScene>& scene,
    const std::wstring& rootWidgetId,
    const std::unordered_map<std::string, std::string>& previewStorage,
    int width, int height, UINT dpi,
    const snowdesktop::component_preview::StagePlacement& stage,
    bool hovered, std::string_view creationPresetId, snowdesktop::WidgetBarPosition barPosition,
    bool dockVertical, HMONITOR barMonitor, int dockPadding)
{
    using snowdesktop::component_preview::Bitmap;
    Bitmap result;
    if (!scene || !d2dDevice_ || !dwriteFactory_ ||
        width <= 0 || height <= 0)
        return result;
    DesktopWidget* data = scene->FindWidget(rootWidgetId);
    if (!data) return result;
    result.width = width;
    result.height = height;

    ComPtr<ID2D1DeviceContext> context;
    if (FAILED(d2dDevice_->CreateDeviceContext(
            D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context)) || !context)
    {
        result = {};
        return result;
    }
    const D2D1_BITMAP_PROPERTIES1 targetProperties =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    ComPtr<ID2D1Bitmap1> target;
    const D2D1_SIZE_U size = D2D1::SizeU(
        static_cast<UINT32>(result.width),
        static_cast<UINT32>(result.height));
    if (FAILED(context->CreateBitmap(size, nullptr, 0,
            &targetProperties, &target)) || !target)
    {
        result = {};
        return result;
    }
    context->SetTarget(target.Get());
    const float renderDpi = static_cast<float>(
        dpi ? dpi : USER_DEFAULT_SCREEN_DPI);
    context->SetDpi(renderDpi, renderDpi);
    context->SetUnitMode(D2D1_UNIT_MODE_PIXELS);

    data->selected = false;
    const bool barPreview = barPosition != snowdesktop::WidgetBarPosition::Desktop;
    const bool dockPreview = snowdesktop::IsDockWidgetPosition(barPosition);
    const bool iconMode = data->singleCellIconMode && data->gridSpan.columns == 1 && data->gridSpan.rows == 1;
    const RECT desktopFrame = iconMode
        ? data->bounds : GetStandaloneWidgetFrameRect(*data);
    if (!barPreview && (IsRectEmptyRect(desktopFrame) ||
        desktopFrame.right - desktopFrame.left != width ||
        desktopFrame.bottom - desktopFrame.top != height))
        return {};
    std::unique_ptr<WidgetEngine> previewEngine;
    if (data->type == DesktopWidgetType::LuaScript)
    {
        previewEngine = std::make_unique<WidgetEngine>();
        if (barPreview && !data->barPlacement.choice.empty())
            previewEngine->SetBarChoiceProvider([choice = data->barPlacement.choice](const auto&) { return choice; });
        if (!previewEngine->InitPreview(context.Get(), dwriteFactory_.Get()) ||
            !previewEngine->EnsureWidgetPreviewLoaded(
                data->id, data->packageId, previewStorage))
            return {};
        if (!creationPresetId.empty())
        {
            const auto manifest = WidgetEngine::GetWidgetManifest(data->packageId);
            const auto preset = std::find_if(manifest.creationPresets.begin(),
                manifest.creationPresets.end(), [&](const auto& candidate) {
                    return candidate.id == creationPresetId;
                });
            if (preset == manifest.creationPresets.end()) return {};
            auto backend = snowdesktop::widget_runtime::
                CreateWidgetEngineSettingsBackend(*previewEngine);
            snowdesktop::widget_runtime::WidgetSettingsService reader(*backend);
            const auto loaded = reader.Load(data->id);
            if (!loaded.Succeeded() || !loaded.snapshot) return {};
            std::vector<snowdesktop::widget_runtime::WidgetSettingOrdinaryWrite> writes;
            std::unordered_map<std::string, std::string> values;
            std::string error;
            if (!snowdesktop::widget_runtime::NormalizeCreationPreset(
                    *preset, loaded.snapshot->fields, writes, values, error)) return {};
            auto effective = previewStorage;
            for (auto& [key, value] : values) effective[key] = std::move(value);
            reader.CloseAll();
            previewEngine->UnloadWidget(data->id);
            if (!previewEngine->EnsureWidgetPreviewLoaded(
                    data->id, data->packageId, effective)) return {};
        }
    }
    std::unique_ptr<Widget> widget;
    if (!barPreview) widget = CreateWidget(data, this);
    if ((!barPreview && !widget) || (barPreview && !previewEngine)) return {};

    const PersonalizationSettings globalAppearance = CurrentPersonalization();
    PersonalizationSettings stageAppearance = globalAppearance;
    bool customStyle = false;
    if (previewEngine && !barPreview)
    {
        customStyle = previewEngine->HasCustomStyle(data->id);
        if (customStyle)
        {
            const std::string follow = previewEngine->RuntimeGetStorageValue(
                data->id, "followPersonalization");
            if (follow == "1" || follow == "true")
                customStyle = false;
        }
        if (customStyle)
        {
            stageAppearance = PersonalizationSettings::DarkPreset();
            float bgR = 0.0f, bgG = 0.0f, bgB = 0.0f, alpha = 0.0f;
            float borderR = 0.0f, borderG = 0.0f, borderB = 0.0f;
            float borderAlpha = 0.0f;
            float borderWidth = 1.0f;
            bool edgeHighlightEnabled = false;
            float edgeHighlightWidth = kDefaultEdgeHighlightWidth;
            float edgeHighlightStrength =
                kDefaultEdgeHighlightStrength;
            float gradientEndA = stageAppearance.gradientEndA;
            bool glass = false, acrylic = false;
            if (previewEngine->ReadCustomColors(data->id,
                    bgR, bgG, bgB, alpha,
                    borderR, borderG, borderB, borderAlpha,
                    borderWidth, edgeHighlightEnabled,
                    edgeHighlightWidth, edgeHighlightStrength,
                    gradientEndA, glass, acrylic, &stageAppearance.panelGradient, &stageAppearance.edgeLight))
            {
                stageAppearance.widgetBorderWidth = borderWidth;
                stageAppearance.widgetEdgeHighlightEnabled =
                    edgeHighlightEnabled;
                stageAppearance.widgetEdgeHighlightWidth =
                    edgeHighlightWidth;
                stageAppearance.widgetEdgeHighlightStrength =
                    edgeHighlightStrength;
                stageAppearance.glassEnabled = glass;
                stageAppearance.acrylicEnabled = glass && acrylic;
            }
            stageAppearance.glassBlurRadius =
                globalAppearance.glassBlurRadius;
            stageAppearance.contentTheme = globalAppearance.contentTheme;
            const std::string storedTheme =
                previewEngine->RuntimeGetStorageValue(
                    data->id, "__contentTheme");
            if (storedTheme == "0" || storedTheme == "1")
                stageAppearance.contentTheme = storedTheme[0] - '0';
        }
    }
    context->BeginDraw();
    context->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    const RECT stageBounds{ 0, 0, width, height };
    if (!barPreview && !stage.transparent)
    {
        // Desktop icon entrances have no full-cell panel backdrop. Their
        // shared Dock renderer owns the icon material and its outline.
        ComPtr<ID2D1Factory> outlineFactory;
        context->GetFactory(&outlineFactory);
        const auto widgetOutline = !iconMode && previewEngine ?
            previewEngine->ResolveWidgetOutline(data->id, outlineFactory.Get(),
                ToD2DRect(stageBounds)).positioned : nullptr;
        snowdesktop::widget_preview::DrawStage(context.Get(), stageBounds,
            { stage.lightTheme, !iconMode && stageAppearance.glassEnabled,
                stageAppearance.glassBlurRadius,
                static_cast<float>(ScaleWidgetCu(
                    globalAppearance.cornerRadius, data->cellScale)) },
            { stage.canvasWidth, stage.canvasHeight,
                stage.offsetX, stage.offsetY }, stage.wallpaper, widgetOutline.Get());
        if (iconMode && iconBeautifySettings_.enabled && iconBeautifySettings_.glassEnabled)
        {
            const auto& outline = snowdesktop::icon_beautify::ShapeOutline(iconBeautifySettings_.shape);
            RECT icon = GetItemIconRect(desktopFrame);
            OffsetRect(&icon, -desktopFrame.left, -desktopFrame.top);
            ComPtr<ID2D1Factory> factory;
            context->GetFactory(&factory);
            ComPtr<ID2D1PathGeometry> clip;
            ComPtr<ID2D1GeometrySink> sink;
            if (!outline.empty() && factory && SUCCEEDED(factory->CreatePathGeometry(&clip)) &&
                SUCCEEDED(clip->Open(&sink)))
            {
                const auto point = [&](const snowdesktop::icon_beautify::ShapePoint& value) {
                    return D2D1::Point2F(icon.left + value.x * (icon.right - icon.left),
                        icon.top + value.y * (icon.bottom - icon.top));
                };
                sink->BeginFigure(point(outline.front()), D2D1_FIGURE_BEGIN_FILLED);
                for (size_t i = 1; i < outline.size(); ++i) sink->AddLine(point(outline[i]));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                if (SUCCEEDED(sink->Close()))
                {
                    context->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), nullptr);
                    snowdesktop::widget_preview::DrawStage(context.Get(), stageBounds,
                        {stage.lightTheme, true, iconBeautifySettings_.glassBlurRadius, 0.0f},
                        {stage.canvasWidth, stage.canvasHeight, stage.offsetX, stage.offsetY}, stage.wallpaper);
                    context->PopLayer();
                }
            }
        }
    }
    bool rendered = true;
    if (barPreview)
    {
        const UINT previewDpi = dpi ? dpi : USER_DEFAULT_SCREEN_DPI;
        const bool vertical = dockPreview && dockVertical;
        const int barLength = vertical ? height : width;
        const int crossSize = vertical ? width : height;
        const int crossPadding = dockPreview ? std::min(dockPadding, (crossSize - 1) / 2) : 0;
        const int thickness = crossSize - 2 * crossPadding;
        const bool merged = statusBar_ && statusBar_->MergesDock(barMonitor);
        const bool strip = !dockPreview || merged;
        const auto dockLayout = DockLayoutForMonitor(barMonitor);
        auto statusSettings = generalSettings_.statusBar;
        snowdesktop::system_readouts::SuppressMapped(statusSettings, widgets_);
        auto statusLayout = statusSettings.MonitorLayout(BarRoleForMonitor(barMonitor));
        const auto barAppearance = strip && statusBar_ ? statusBar_->AppearanceForMonitor(barMonitor) :
            dockPreview ? CurrentDockAppearance(barMonitor) : globalAppearance;
        const bool edgeAttached = strip || dockLayout.edgeAttached;
        const auto fill = edgeAttached ? snowdesktop::StatusBarFillAppearance(barAppearance) : barAppearance;
        const float scale = static_cast<float>(previewDpi) / USER_DEFAULT_SCREEN_DPI;
        const float statusScale = scale * (merged ? 1.f : statusLayout.scale);
        const float effectScale = strip ? statusScale : 1.f;
        const auto drawPanel = [&](RECT panel) {
            if (IsRectEmpty(&panel)) return;
            const LONG shortSide = std::min(panel.right - panel.left, panel.bottom - panel.top);
            const float radius = edgeAttached ? 0.f : std::min(barAppearance.cornerRadius, shortSide * 0.5f);
            if (stage.wallpaper && (fill.glassEnabled || fill.widgetAlpha < 1.f || fill.panelGradient.enabled))
            {
                ComPtr<ID2D1Factory> factory;
                context->GetFactory(&factory);
                const auto clip = snowdesktop::smooth_corners::Geometry(factory.Get(), ToD2DRect(panel), radius);
                if (radius <= 0.f || clip)
                {
                    if (clip) context->PushLayer(D2D1::LayerParameters(ToD2DRect(panel), clip.Get()), nullptr);
                    snowdesktop::widget_preview::DrawStage(context.Get(), panel,
                        {fill.contentTheme == 1, fill.glassEnabled, fill.glassBlurRadius, radius},
                        {stage.canvasWidth, stage.canvasHeight, stage.offsetX + static_cast<int>(panel.left),
                            stage.offsetY + static_cast<int>(panel.top)},
                        stage.wallpaper);
                    if (clip) context->PopLayer();
                }
            }
            DrawWidgetPanelBackground(context.Get(), panel, radius,
                D2D1::ColorF(fill.widgetBgR, fill.widgetBgG, fill.widgetBgB, fill.widgetAlpha),
                D2D1::ColorF(fill.widgetBorderR, fill.widgetBorderG, fill.widgetBorderB, fill.widgetBorderAlpha),
                false, fill.widgetBorderWidth * effectScale, &fill, false, 0, effectScale);
            if (edgeAttached)
                snowdesktop::DrawStatusBarEdge(context.Get(), panel, barAppearance, effectScale,
                    strip ? statusLayout.position : dockLayout.position);
        };

        const int contentTheme = barAppearance.contentTheme;
        using namespace snowdesktop;
        RECT targetBounds{};
        DockContainer* dock = nullptr;
        if (dockPreview || merged)
            for (const auto& container : containers_)
                if (auto* bar = dynamic_cast<DockContainer*>(container.get()); bar && bar->GetMonitor() == barMonitor)
                {
                    dock = bar;
                    break;
                }
        const auto dockGroups = dock ? DockPreviewIconGroups(*dock, dockEntries_, dockUnpinnedRunningApps_, DockDropServices())
            : std::vector<int>{};
        const float dockScale = ResolveDockScale(dockLayout, merged);
        const int spacing = std::max(1, static_cast<int>(std::lround(kDockSpacing * dockScale)));
        const int separatorGap = std::max(1, static_cast<int>(std::lround(kDockSeparatorGap * dockScale)));
        const int iconSize = std::max(1, merged ? static_cast<int>(std::lround(
            (crossSize - 2 * MergedDockVerticalPadding(crossSize, spacing)) *
            ClampMergedDockIconScale(dockLayout.mergedIconScale))) : crossSize - 2 * spacing);
        const auto& sampleIcons = scene->Items();
        const auto fitDockIcons = [&](int available) {
            auto groups = dockGroups;
            int iconCount = std::accumulate(groups.begin(), groups.end(), 0);
            const auto extent = [&] {
                if (groups.empty()) return 0;
                const int groupCount = static_cast<int>(groups.size());
                return 2 * spacing + iconCount * iconSize + (iconCount - groupCount) * spacing +
                    (groupCount - 1) * separatorGap;
            };
            while (!groups.empty() && (iconCount > static_cast<int>(sampleIcons.size()) || extent() > available))
            {
                auto longest = std::ranges::max_element(groups);
                if (*longest > 1) --*longest;
                else groups.pop_back();
                --iconCount;
            }
            const int length = extent();
            return std::pair{std::move(groups), length};
        };
        const auto drawDockIcons = [&](const std::vector<int>& groups, int axisStart) {
            const int cross = (crossSize - iconSize) / 2;
            const RECT iconCrossBounds = vertical ? RECT{cross, 0, cross + iconSize, 0}
                : RECT{0, cross, 0, cross + iconSize};
            int axis = axisStart + spacing;
            size_t itemIndex = 0;
            for (const int count : groups)
            {
                if (itemIndex)
                {
                    const float divider = axis + separatorGap * 0.5f;
                    DrawDockSeparator(context.Get(), vertical ? crossSize * 0.5f : divider,
                        vertical ? divider : crossSize * 0.5f, vertical, contentTheme == 1, 1.f);
                    axis += separatorGap;
                }
                for (int index = 0; index < count; ++index)
                {
                    if (index) axis += spacing;
                    if (const auto* item = scene->FindDesktopItem(sampleIcons[itemIndex].key))
                        DrawIconBitmap(context.Get(), GetTargetIconBitmap(context.Get(), item->iconBitmap, item->layoutKey),
                            DockWidgetAxisRect(iconCrossBounds, vertical, axis, axis + iconSize));
                    axis += iconSize;
                    ++itemIndex;
                }
            }
        };
        const auto& choice = data->barPlacement.choice;
        const bool readout = previewEngine->SupportsSystemReadout(data->id, choice);
        if (readout)
        {
            if (const auto* metric = StatusBarMetricForKey(choice))
            {
                // Preview VMs have no instance owner. Read the installed package's
                // preferences without creating a placement or changing its storage.
                const auto* manifest = widget_runtime::LoadedManifest(previewEngine.get(), data->id);
                const bool shared = widgetEngine_ && manifest && manifest->singleInstance && !manifest->instanceSettings.empty();
                const auto key = bar_readouts::ModeKey(*previewEngine, data->id, *metric->readout, dockPreview);
                statusLayout.*(metric->readout->layoutMember) = bar_readouts::ReadMode(
                    shared ? *widgetEngine_ : *previewEngine,
                    shared ? WidgetEngine::SingleInstanceId(manifest->packageId) : data->id,
                    *metric->readout, key, BarRoleForMonitor(barMonitor));
            }
        }
        if (dockPreview && !merged)
        {
            const int endPadding = std::min(crossPadding + std::max(1, (crossPadding + 1) / 2), barLength / 4);
            const int islandGap = vertical ? std::max(1, crossPadding / 2) : std::max(4, spacing);
            const int measured = readout ? DockReadout(dwriteFactory_.Get(), systemDataProvider_.get(), choice,
                statusSettings, statusLayout, previewDpi, thickness, nullptr, {}, {}, vertical) :
                previewEngine->MeasureWidgetDock(data->id, barMonitor, previewDpi, thickness, vertical);
            const int reservedWidget = std::max(1, std::min(measured, barLength / 2));
            const bool detached = !edgeAttached && !dockLayout.singleIsland;
            const int split = detached ? islandGap : 0;
            const auto [groups, appLength] = fitDockIcons(barLength - split - reservedWidget - 2 * endPadding);
            const int gap = appLength ? split : 0;
            const int length = std::clamp(measured, 0, barLength - 2 * endPadding - appLength - gap);
            const int widgetPanelLength = length + 2 * endPadding;
            const int total = widgetPanelLength + gap + appLength;
            const bool trailing = IsTrailingWidgetPosition(barPosition);
            const int centered = (barLength - total) / 2;
            const int widgetAxis = edgeAttached ? (trailing ? barLength - widgetPanelLength : 0)
                : centered + (trailing ? appLength + gap : 0);
            const int appsAxis = edgeAttached ? std::clamp((barLength - appLength) / 2,
                trailing ? 0 : widgetPanelLength, trailing ? barLength - widgetPanelLength - appLength : barLength - appLength)
                : centered + (trailing ? 0 : widgetPanelLength + gap);
            if (edgeAttached) drawPanel(stageBounds);
            else if (detached)
            {
                drawPanel(DockWidgetAxisRect(stageBounds, vertical, widgetAxis, widgetAxis + widgetPanelLength));
                drawPanel(DockWidgetAxisRect(stageBounds, vertical, appsAxis, appsAxis + appLength));
            }
            else drawPanel(DockWidgetAxisRect(stageBounds, vertical, centered, centered + total));

            RECT contentBounds = stageBounds;
            InflateRect(&contentBounds, vertical ? -crossPadding : 0, vertical ? 0 : -crossPadding);
            const int start = widgetAxis + endPadding;
            const RECT frame = DockWidgetAxisRect(contentBounds, vertical, start, start + length);
            rendered = length > 0 && (readout ? DockReadout(dwriteFactory_.Get(), systemDataProvider_.get(), choice,
                statusSettings, statusLayout, previewDpi, frame.bottom - frame.top, context.Get(), frame,
                D2D1::ColorF(contentTheme == 1 ? 0x202020 : 0xf4f4f4), vertical) > 0 :
                previewEngine->RenderWidgetDock(data->id, context.Get(), frame, barMonitor, previewDpi, vertical, contentTheme));
            targetBounds = frame;
            drawDockIcons(groups, appsAxis);
        }
        else
        {
            drawPanel(stageBounds);
            StatusBarSnapshot snapshot;
            SYSTEMTIME time{};
            GetLocalTime(&time);
            snapshot.clock = StatusBarClockText(time, statusSettings.clockShowSeconds);
            snapshot.notifications = status_bar_notification::Current();
            if (systemDataProvider_)
            {
                snapshot.cpu = systemDataProvider_->Cpu();
                snapshot.memory = systemDataProvider_->Memory();
                snapshot.gpu = systemDataProvider_->Gpu(true);
                snapshot.traffic = systemDataProvider_->NetworkTraffic();
                snapshot.network = systemDataProvider_->NetworkStatus();
                snapshot.audio = systemDataProvider_->AudioOutputVolume();
                snapshot.power = systemDataProvider_->Power();
                if (statusSettings.diskIo || (readout && choice == "diskIo")) snapshot.diskIo = systemDataProvider_->StorageIo();
                if (readout)
                {
                    snapshot.cpuTelemetry = systemDataProvider_->CpuTelemetry();
                    snapshot.gpuTelemetry = systemDataProvider_->GpuTelemetry();
                    snapshot.readoutPhase = GetTickCount64() / 3000;
                }
            }
            if (statusBar_)
                if (const auto tray = statusBar_->Tray()) snapshot.tray = tray->Current().icons;
            auto items = BuildStatusBarItems(statusSettings, snapshot, {}, &statusLayout);
            bool dockQuickSearch = false;
            if (merged)
            {
                for (auto& item : items)
                    if (item.action == StatusBarAction::MenuForegroundAppName) item.left = true;
                dockQuickSearch = dock && !IsRectEmptyRect(dock->GetSearchRect());
            }
            const auto monitors = BarWidgetMonitors(false);
            const int role = MonitorRoleMask(BarRoleForMonitor(barMonitor), gridPages_.size());
            const int availableRoles = BarWidgetAvailableRoles(monitors);
            const bool first = !monitors.empty() && barMonitor == monitors.front();
            std::erase_if(items, [&](const auto& item) {
                return !StatusBarItemMonitorVisible(statusSettings.itemMonitorVisibility, item.key, role, availableRoles, first);
            });
            const auto presentation = previewEngine->GetBarPresentation(data->id);
            const bool content = presentation && (dockPreview ? presentation->dock : presentation->statusContent);
            bool drewContent = false;
            StatusBarWidgetItem widgetItem;
            widgetItem.id = data->id;
            widgetItem.title = data->title;
            widgetItem.position = barPosition;
            if (content)
            {
                if (readout)
                {
                    widgetItem.systemReadout = choice;
                    if (const auto* metric = StatusBarMetricForKey(choice))
                        widgetItem.systemReadoutMode = static_cast<int>(statusLayout.*(metric->readout->layoutMember));
                }
                widgetItem.length = readout ? 1 : dockPreview
                    ? previewEngine->MeasureWidgetDock(data->id, barMonitor, previewDpi, thickness, false)
                    : previewEngine->MeasureWidgetStatusBar(data->id, barMonitor, previewDpi, thickness, merged);
                widgetItem.render = [&](ID2D1DeviceContext* target, RECT frame) {
                    drewContent = dockPreview
                        ? previewEngine->RenderWidgetDock(data->id, target, frame, barMonitor, previewDpi, false, contentTheme)
                        : previewEngine->RenderWidgetStatusBar(data->id, target, frame, barMonitor, previewDpi, contentTheme, merged);
                };
            }
            else if (presentation) widgetItem.glyph = presentation->statusGlyph;
            AppendStatusBarWidgetItems(items, {std::move(widgetItem)}, merged, statusSettings.metricOrder, statusSettings.leftOrder);
            if (readout)
            {
                ApplyWidgetReadouts(items, statusSettings, snapshot, statusLayout);
                drewContent = std::ranges::any_of(items, [&](const auto& item) {
                    return item.widget && item.widget->id == data->id && !item.readings.empty();
                });
            }
            ApplyStatusBarAppNameOrder(items, statusSettings.foregroundAppNameBefore, statusSettings.foregroundAppNameAfter, dockQuickSearch);
            const bool timeRight = statusSettings.timeNotificationRightAligned || merged;
            StatusBarDrawResources resources;
            StatusBarContentLayout layout;
            if (merged)
            {
                layout.mergedCenterWidthScalePercent = dockLayout.mergedCenterWidthScalePercent;
                int dockWidth = width / 3;
                if (layout.mergedCenterWidthScalePercent != kMergedCenterDefaultWidthScalePercent)
                {
                    const RECT center = MergedStatusBarCenter(width, height, statusScale, layout.mergedCenterWidthScalePercent);
                    dockWidth = center.right - center.left;
                }
                const int dockExtent = fitDockIcons(dockWidth).second;
                const int start = width / 2 - dockExtent / 2;
                layout.dockContent = RECT{start, 0, start + dockExtent, height};
            }
            const auto previewItem = std::ranges::find_if(items, [&](const auto& item) {
                return item.widget && item.widget->id == data->id;
            });
            if (SUCCEEDED(resources.PrepareText(dwriteFactory_.Get(), statusScale)) &&
                SUCCEEDED(ArrangeStatusBarContent(dwriteFactory_.Get(), resources.format.Get(), resources.readoutDigitAdvance,
                    items, width, height, statusScale, merged, timeRight, layout, dockQuickSearch)))
            {
                if (previewItem != items.end())
                {
                    // Bring the proposed component into view in an overflowing lane.
                    auto& lane = barPosition == WidgetBarPosition::DockTrailing ? layout.dockRight :
                        barPosition == WidgetBarPosition::StatusTrailing ? layout.statusRight : layout.left;
                    const LONG length = std::min(lane.viewport.right - lane.viewport.left,
                        previewItem->contentBounds.right - previewItem->contentBounds.left);
                    const LONG itemLeft = previewItem->contentBounds.left;
                    const LONG shift = itemLeft < lane.viewport.left ? itemLeft - lane.viewport.left :
                        std::max(0L, itemLeft + length - lane.viewport.right);
                    lane.offset = std::clamp(lane.offset + shift, 0L, lane.Maximum());
                }
            }
            rendered = SUCCEEDED(DrawStatusBarContent(context.Get(), dwriteFactory_.Get(), items,
                width, height, statusScale, barAppearance, {}, {}, false, 0, merged, timeRight,
                &layout, dockQuickSearch, nullptr, &resources)) && (content ? drewContent : presentation.has_value());
            if (previewItem != items.end()) targetBounds = previewItem->bounds;
            if (merged && !IsRectEmpty(&layout.dockCenter))
            {
                const int centerWidth = layout.dockCenter.right - layout.dockCenter.left;
                const auto [groups, dockExtent] = fitDockIcons(centerWidth);
                drawDockIcons(groups, layout.dockCenter.left + (centerWidth - dockExtent) / 2);
            }
        }
        if (rendered && !IsRectEmpty(&targetBounds))
        {
            const auto marker = ToD2DRect(targetBounds);
            const float inset = std::max(1.f, scale);
            const auto outline = D2D1::RectF(marker.left + inset, marker.top + inset,
                marker.right - inset, marker.bottom - inset);
            if (outline.right > outline.left && outline.bottom > outline.top)
                DrawD2DRoundedRectangle(context.Get(), outline, 4.f * scale, D2D1::ColorF(0, 0.f),
                    D2D1::ColorF(contentTheme == 1 ? 0x005FB8 : 0x75BEFF), std::max(1.5f, 1.5f * scale));
        }
        drawing_.Reset();
    }
    else
    {
        context->SetTransform(D2D1::Matrix3x2F::Translation(
            static_cast<float>(-desktopFrame.left),
            static_cast<float>(-desktopFrame.top)));
        snowdesktop::WidgetRenderOptions options;
        options.previewScene = scene.get();
        options.luaEngine = previewEngine.get();
        options.pointer = hovered
            ? (iconMode ? POINT{ (desktopFrame.left + desktopFrame.right) / 2,
                (desktopFrame.top + desktopFrame.bottom) / 2 }
                : POINT{ desktopFrame.left + 1, desktopFrame.top + 1 })
            : POINT{ -32000, -32000 };
        options.frame = desktopFrame;
        options.dpi = dpi ? dpi : USER_DEFAULT_SCREEN_DPI;
        options.interactive = true;
        options.registerBackdrop = false;
        // The preview samples its own backdrop and draws offscreen.
        snowdesktop::WidgetIconBackdrops previewIconBackdrops;
        const auto previousIconBackdrops = desktopWidgetIconBackdropsDrawing_;
        desktopWidgetIconBackdropsDrawing_ = &previewIconBackdrops;
        widget->DrawPreview(context.Get(), options.frame, options);
        desktopWidgetIconBackdropsDrawing_ = previousIconBackdrops;
    }
    const HRESULT drawResult = context->EndDraw();
    context->SetTransform(D2D1::Matrix3x2F::Identity());
    context->SetTarget(nullptr);
    for (const auto& sample : scene->Items())
    {
        if (DesktopItem* item = scene->FindDesktopItem(sample.key))
            EraseD2DIconCacheForBitmap(item->iconBitmap);
        if (FolderEntry* entry = scene->FindFolderEntry(sample.key))
            EraseD2DIconCacheForBitmap(entry->iconBitmap);
    }
    if (!rendered || FAILED(drawResult))
    {
        result = {};
        return result;
    }

    const D2D1_BITMAP_PROPERTIES1 readProperties =
        D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_CPU_READ |
                D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    ComPtr<ID2D1Bitmap1> readback;
    if (FAILED(context->CreateBitmap(size, nullptr, 0,
            &readProperties, &readback)) || !readback ||
        FAILED(readback->CopyFromBitmap(nullptr, target.Get(), nullptr)))
    {
        result = {};
        return result;
    }
    D2D1_MAPPED_RECT mapped{};
    if (FAILED(readback->Map(D2D1_MAP_OPTIONS_READ, &mapped)))
    {
        result = {};
        return result;
    }
    result.pixels.resize(static_cast<size_t>(result.width) * result.height);
    for (int y = 0; y < result.height; ++y)
    {
        std::memcpy(result.pixels.data() +
                static_cast<size_t>(y) * result.width,
            mapped.bits + static_cast<size_t>(y) * mapped.pitch,
            static_cast<size_t>(result.width) * sizeof(std::uint32_t));
    }
    readback->Unmap();
    return result;
}

snowdesktop::component_preview::Model
DesktopApp::BuildAddWidgetMenuPreview(
    UINT command, const std::wstring& packageId, std::optional<snowdesktop::WidgetBarPosition> barTarget, bool native)
{
    using snowdesktop::component_preview::Card;
    using snowdesktop::component_preview::Model;
    using snowdesktop::component_preview::ApplyKind;
    using snowdesktop::component_preview::Option;
    using snowdesktop::component_preview::OptionSetting;
    Model model;
    const bool desktop = !barTarget;
    if (desktop) model.resizeHint = _LW("app.widget_preview.resize_hint");
    model.applyLabel = _LW("app.widget_preview.add_to_desktop");

    POINT previewPoint = lastContextMenuScreenPoint_;
    ScreenToClient(hwnd_, &previewPoint);
    const GridPage* previewPage = GridPageFromPoint(previewPoint);
    GridCell previewCell = CellFromPoint(previewPoint);
    if (!previewPage)
    {
        previewPage = GetFirstPageGridPage();
        if (previewPage)
        {
            previewCell.pageId = previewPage->id;
            previewCell.column = 0;
            previewCell.row = 0;
        }
    }

    if (native) previewPage = nullptr;
    const PersonalizationSettings appearance = CurrentPersonalization();
    const HMONITOR previewMonitor = MonitorFromPoint(lastContextMenuScreenPoint_, MONITOR_DEFAULTTONEAREST);
    const auto nativeGrid = native && nativeWidgets_ ? nativeWidgets_->GridFor(previewMonitor)
        : snowdesktop::native_widgets::SizeGrid{};
    const int previewDpi = menuIconDpi_ ? static_cast<int>(menuIconDpi_) : USER_DEFAULT_SCREEN_DPI;
    const int minimumBarLength = MulDiv(200, previewDpi, 96);
    const int maximumBarLength = MulDiv(320, previewDpi, 96);
    const auto statusMonitors = packageId.empty() ? std::vector<HMONITOR>{} : BarWidgetMonitors(false);
    const auto dockMonitors = packageId.empty() ? std::vector<HMONITOR>{} : BarWidgetMonitors(true);
    struct BarPreviewGeometry
    {
        HMONITOR monitor = nullptr;
        RECT screen{};
        RECT bounds{};
        UINT dpi = USER_DEFAULT_SCREEN_DPI;
        bool vertical = false;
        bool merged = false;
        int padding = 0;
        int fallbackThickness = 0;
    };
    const auto barGeometry = [&](bool dock) {
        const auto& monitors = dock ? dockMonitors : statusMonitors;
        BarPreviewGeometry geometry;
        geometry.monitor = !monitors.empty() && std::ranges::find(monitors, previewMonitor) == monitors.end()
            ? monitors.front() : previewMonitor;
        MONITORINFO monitorInfo{sizeof(monitorInfo)};
        GetMonitorInfoW(geometry.monitor, &monitorInfo);
        geometry.screen = monitorInfo.rcMonitor;
        const POINT center{(geometry.screen.left + geometry.screen.right) / 2,
            (geometry.screen.top + geometry.screen.bottom) / 2};
        const auto* barPage = GridPageFromScreenPoint(center);
        geometry.dpi = barPage && barPage->dpiX ? barPage->dpiX : static_cast<UINT>(previewDpi);
        const auto dockLayout = DockLayoutForMonitor(geometry.monitor);
        const bool merged = statusBar_ && statusBar_->MergesDock(geometry.monitor);
        geometry.merged = merged;
        if (!dock || merged)
        {
            if (statusBar_)
            {
                if (const auto strip = statusBar_->MergedStripBounds(geometry.monitor))
                    geometry.bounds = *strip;
                else
                    for (const auto& rect : statusBar_->InputBounds())
                        if (MonitorFromRect(&rect, MONITOR_DEFAULTTONULL) == geometry.monitor)
                        {
                            geometry.bounds = rect;
                            break;
                        }
            }
            const auto statusLayout = generalSettings_.statusBar.MonitorLayout(BarRoleForMonitor(geometry.monitor));
            geometry.fallbackThickness = merged
                ? MulDiv(std::clamp(dockLayout.mergedBarHeight, 32, 96), static_cast<int>(geometry.dpi), 96)
                : static_cast<int>(std::lround(32.f * statusLayout.scale * geometry.dpi / 96.f));
            return geometry;
        }
        DockPosition position = dockLayout.position;
        for (const auto& container : containers_)
        {
            const auto* bar = dynamic_cast<const DockContainer*>(container.get());
            if (!bar || bar->GetMonitor() != geometry.monitor) continue;
            position = bar->Position();
            geometry.bounds = geometry.monitor == previewMonitor
                ? bar->GetVisualIslandBounds(previewPoint) : bar->RestingIslandBounds();
            if (!IsRectEmpty(&geometry.bounds)) OffsetRect(&geometry.bounds, virtualLeft_, virtualTop_);
            break;
        }
        geometry.vertical = position == DockPosition::Left || position == DockPosition::Right;
        const float scale = ResolveDockScale(dockLayout, false);
        const int spacing = std::max(1, static_cast<int>(std::lround(kDockSpacing * scale)));
        geometry.padding = std::max(1, spacing / 2);
        const int icon = barPage ? GetDockPageItemIconSize(*barPage) : MulDiv(kIconSize, static_cast<int>(geometry.dpi), 96);
        geometry.fallbackThickness = std::max(1, static_cast<int>(std::lround(icon * scale))) + 2 * spacing;
        return geometry;
    };
    const auto previewLength = [minimumBarLength, maximumBarLength](int length) {
        return length > 0 ? std::clamp(length, minimumBarLength, maximumBarLength) : maximumBarLength;
    };
    const std::wstring appearanceKey =
        std::to_wstring(menuIconDpi_) + L":" +
        std::to_wstring(menuLightTheme_) + L":" +
        std::to_wstring(appearance.widgetBgR) + L":" +
        std::to_wstring(appearance.widgetBgG) + L":" +
        std::to_wstring(appearance.widgetBgB) + L":" +
        std::to_wstring(appearance.widgetAlpha) + L":" +
        std::to_wstring(appearance.widgetBorderR) + L":" +
        std::to_wstring(appearance.widgetBorderG) + L":" +
        std::to_wstring(appearance.widgetBorderB) + L":" +
        std::to_wstring(appearance.widgetBorderAlpha) + L":" +
        std::to_wstring(appearance.widgetBorderWidth) + L":" +
        std::to_wstring(appearance.widgetEdgeHighlightEnabled) + L":" +
        std::to_wstring(appearance.widgetEdgeHighlightWidth) + L":" +
        std::to_wstring(appearance.widgetEdgeHighlightStrength) + L":" +
        Utf8ToWide(snowdesktop::EncodeEdgeLight(appearance.edgeLight)) + L":" +
        std::to_wstring(appearance.gradientEndA) + L":" +
        std::to_wstring(appearance.cornerRadius) + L":" +
        std::to_wstring(appearance.barHeight) + L":" +
        std::to_wstring(appearance.scrollableTitleBarOnTop) + L":" +
        std::to_wstring(appearance.categorizedTabHeight) + L":" +
        std::to_wstring(appearance.backgroundPreset) + L":" +
        std::to_wstring(appearance.glassEnabled) + L":" +
        std::to_wstring(appearance.acrylicEnabled) + L":" +
        std::to_wstring(appearance.glassBlurRadius) + L":" +
        std::to_wstring(appearance.contentTheme);
    auto makeScene = [&](bool applications = false) {
        auto scene = std::make_shared<snowdesktop::WidgetPreviewScene>();
        struct PreviewItemVisual
        {
            const wchar_t* glyph;
            std::uint32_t backgroundRgb;
        };
        static constexpr std::array<PreviewItemVisual, 12>
            applicationVisuals{
                PreviewItemVisual{ L"\uE855", 0x7A6B9B }, // music
                PreviewItemVisual{ L"\uF4F9", 0x4F7F7C }, // location
                PreviewItemVisual{ L"\uF489", 0x9A6B69 }, // image
                PreviewItemVisual{ L"\uF507", 0x5A74A8 }, // mail
                PreviewItemVisual{ L"\uE24F", 0x7A6B9B }, // calendar
                PreviewItemVisual{ L"\uF86F", 0x607B91 }, // weather
                PreviewItemVisual{ L"\uF56C", 0x9A784F }, // note
                PreviewItemVisual{ L"\uF472", 0x7A6B9B }, // headphones
                PreviewItemVisual{ L"\uE179", 0x5A74A8 }, // book
                PreviewItemVisual{ L"\uE233", 0x697986 }, // calculator
                PreviewItemVisual{ L"\uF255", 0x9A6B69 }, // camera
                PreviewItemVisual{ L"\uE6B2", 0x4F7F7C }, // globe
            };
        static constexpr std::array<PreviewItemVisual, 12> fileVisuals{
            PreviewItemVisual{ L"\uF379", 0x5A74A8 }, // document
            PreviewItemVisual{ L"\uF489", 0x9A6B69 }, // image
            PreviewItemVisual{ L"\uF3AD", 0x98645E }, // PDF
            PreviewItemVisual{ L"\uE644", 0x9A784F }, // folder
            PreviewItemVisual{ L"\uE54C", 0x5F7D6E }, // table
            PreviewItemVisual{ L"\uF489", 0x9A6B69 }, // image
            PreviewItemVisual{ L"\uE558", 0x697986 }, // text document
            PreviewItemVisual{ L"\uE644", 0x9A784F }, // folder
            PreviewItemVisual{ L"\uF56C", 0x697986 }, // note
            PreviewItemVisual{ L"\uF489", 0x9A6B69 }, // image
            PreviewItemVisual{ L"\uF444", 0x9A784F }, // food
            PreviewItemVisual{ L"\uF2C3", 0x4F7F7C }, // city
        };
        const std::wstring fileTitles[] = {
            _LW("app.widget_preview.item_travel_plans"),
            _LW("app.widget_preview.item_seaside_sunset"),
            _LW("app.widget_preview.item_reading_list"),
            _LW("app.widget_preview.item_weekend_photos"),
            _LW("app.widget_preview.item_home_budget"),
            _LW("app.widget_preview.item_favorite_cafe"),
            _LW("app.widget_preview.item_birthday_list"),
            _LW("app.widget_preview.item_travel_photos"),
            _LW("app.widget_preview.item_fitness_notes"),
            _LW("app.widget_preview.item_mountain_view"),
            _LW("app.widget_preview.item_restaurants"),
            _LW("app.widget_preview.item_city_lights"),
        };
        const std::wstring applicationTitles[] = {
            _LW("app.widget_preview.app_music"),
            _LW("app.widget_preview.app_maps"),
            _LW("app.widget_preview.app_photos"),
            _LW("app.widget_preview.app_mail"),
            _LW("app.widget_preview.app_calendar"),
            _LW("app.widget_preview.app_weather"),
            _LW("app.widget_preview.app_notes"),
            _LW("app.widget_preview.app_podcasts"),
            _LW("app.widget_preview.app_books"),
            _LW("app.widget_preview.app_calculator"),
            _LW("app.widget_preview.app_camera"),
            _LW("app.widget_preview.app_browser"),
        };
        for (int i = 0; i < 12; ++i)
        {
            const PreviewItemVisual& visual = applications
                ? applicationVisuals[static_cast<size_t>(i)]
                : fileVisuals[static_cast<size_t>(i)];
            snowdesktop::WidgetPreviewItem item;
            item.key = L"__preview_item_" + std::to_wstring(i);
            item.glyph = visual.glyph;
            item.title = applications
                ? applicationTitles[i] : fileTitles[i];
            item.categoryId = applications
                ? L"others"
                : (i % 2 == 0 ? L"documents" : L"images");
            item.dateGroup = i < 3 ? L"today" : L"earlier";
            item.directory = !applications && (i == 3 || i == 7);
            item.backgroundRgb = visual.backgroundRgb;
            scene->AddItem(std::move(item));
        }
        const int bitmapSize = previewPage
            ? std::max(64, GetGridPageItemIconSize(*previewPage) * 2)
            : 128;
        scene->PreparePlaceholderModels(
            bitmapSize, IsLightContentTheme());
        return scene;
    };

    auto fillItemKeys = [](DesktopWidget& widget,
        const snowdesktop::WidgetPreviewScene& scene, size_t count) {
        for (size_t i = 0;
             i < std::min(count, scene.Items().size()); ++i)
            widget.itemKeys.push_back(scene.Items()[i].key);
    };

    struct SingleCellPreviewSource
    {
        std::shared_ptr<snowdesktop::WidgetPreviewScene> scene;
        std::wstring rootId;
        std::unordered_map<std::string, std::string> storage;
    };
    std::vector<SingleCellPreviewSource> singleCellPreviewSources;
    auto addCard = [&](const char* titleKey, const char* descriptionKey,
                       const std::wstring& modeKey,
                       const std::shared_ptr<
                           snowdesktop::WidgetPreviewScene>& scene,
                       DesktopWidget root,
                       std::unordered_map<std::string, std::string>
                           storage = {}) {
        root.id = L"__component_preview_" + modeKey;
        root.selected = false;
        root.showTitle = true;
        if (native)
        {
            root.gridCell = {};
            root.cellScale = nativeGrid.scale;
            root.bounds = {0, 0, nativeGrid.Width(root.gridSpan.columns), nativeGrid.Height(root.gridSpan.rows)};
        }
        else if (previewPage)
        {
            root.gridSpan.columns = std::clamp(root.gridSpan.columns,
                1, std::max(1, previewPage->columns));
            root.gridSpan.rows = std::clamp(root.gridSpan.rows,
                1, std::max(1, previewPage->rows));
            root.gridCell = previewCell;
            root.gridCell.pageId = previewPage->id;
            root.gridCell.column = std::clamp(root.gridCell.column, 0,
                std::max(0, previewPage->columns - root.gridSpan.columns));
            root.gridCell.row = std::clamp(root.gridCell.row, 0,
                std::max(0, previewPage->rows - root.gridSpan.rows));
            root.cellScale = GetGridPageCuScale(*previewPage);
            root.bounds = GetGridRect(
                gridPages_, root.gridCell, root.gridSpan);
        }
        else
        {
            root.gridCell = {};
            root.cellScale = 1.0f;
            root.bounds = { 0, 0,
                std::max(1, root.gridSpan.columns) * kCellWidth,
                std::max(1, root.gridSpan.rows) * kMinCellHeight };
        }
        const RECT desktopFrame = GetStandaloneWidgetFrameRect(root);
        const std::wstring rootId = root.id;
        scene->AddWidget(std::move(root));
        Card card;
        card.title = _LW(titleKey);
        card.description = descriptionKey && *descriptionKey
            ? _LW(descriptionKey) : L"";
        const DesktopWidget* rootData = scene->FindWidget(rootId);
        card.columns = rootData
            ? std::max(1, rootData->gridSpan.columns) : 1;
        card.rows = rootData
            ? std::max(1, rootData->gridSpan.rows) : 1;
        card.previewWidth = std::max<LONG>(
            1, desktopFrame.right - desktopFrame.left);
        card.previewHeight = std::max<LONG>(
            1, desktopFrame.bottom - desktopFrame.top);
        card.lightStage = false;
        card.useDesktopWallpaperStage = true;
        card.sizeLabel = _LFW("app.widget_preview.size",
            std::to_wstring(card.columns), std::to_wstring(card.rows));
        card.cacheKey = modeKey + L":" + appearanceKey + L":" +
            (previewPage ? previewPage->id : L"fallback") + L":" +
            std::to_wstring(card.previewWidth) + L"x" +
            std::to_wstring(card.previewHeight) + L":" +
            std::to_wstring(rootData ? rootData->cellScale : 1.0f);
        card.render = [this, scene, rootId, storage](
                int width, int height, UINT dpi,
                const snowdesktop::component_preview::StagePlacement& stage,
                const snowdesktop::component_preview::ApplySettings& settings,
                bool hovered) {
            if (DesktopWidget* preview = scene->FindWidget(rootId))
            {
                preview->listMode = settings.listMode;
                preview->scrollContainerMode = settings.scrollContainerMode;
                preview->singleCellIconMode = settings.singleCellIconMode;
                preview->largeFolderTitleless =
                    settings.largeFolderTitleless;
                preview->dateHeaders = settings.dateHeaders;
                preview->showFileCategories = settings.showFileCategories;
                preview->showSearchBox = settings.showSearchBox;
                preview->privacyMode = settings.previewPrivacyMode;
                // Group layout belongs to its active child content view.
                // Keep the isolated preview fixture in the selected layout.
                if (preview->type == DesktopWidgetType::CollectionGroup ||
                    preview->type == DesktopWidgetType::FileGroup)
                    for (const auto& childId : preview->childWidgetIds)
                        if (auto* child = scene->FindWidget(childId))
                            child->listMode = settings.listMode;
            }
            return RenderWidgetMenuPreview(
                scene, rootId, storage, width, height, dpi, stage, hovered,
                settings.creationPresetId);
        };
        if (rootData)
        {
            switch (rootData->type)
            {
            case DesktopWidgetType::Collection:
                card.applySettings.kind = ApplyKind::Collection; break;
            case DesktopWidgetType::CollectionGroup:
                card.applySettings.kind = ApplyKind::CollectionGroup; break;
            case DesktopWidgetType::FileGroup:
                card.applySettings.kind = ApplyKind::FileGroup; break;
            case DesktopWidgetType::FileCategories:
                card.applySettings.kind = ApplyKind::FileCategories; break;
            case DesktopWidgetType::FolderMapping:
                card.applySettings.kind = ApplyKind::FolderMapping; break;
            case DesktopWidgetType::LuaScript:
                card.applySettings.kind = ApplyKind::LuaScript; break;
            default:
                break;
            }
            card.applySettings.packageId = rootData->packageId;
            card.applySettings.columns = card.columns;
            card.applySettings.rows = card.rows;
            card.applySettings.singleCellIconMode = rootData->singleCellIconMode;
            card.applySettings.listMode = rootData->listMode;
            card.applySettings.scrollContainerMode =
                rootData->scrollContainerMode;
            card.applySettings.largeFolderTitleless =
                rootData->largeFolderTitleless;
            card.applySettings.dateHeaders = rootData->dateHeaders;
            card.applySettings.showFileCategories =
                rootData->showFileCategories;
            card.applySettings.showSearchBox = rootData->showSearchBox;
        }
        singleCellPreviewSources.push_back({scene, rootId, storage});
        model.cards.push_back(std::move(card));
        return rootId;
    };
    const auto appendSingleCellPresets = [&]() {
        if (singleCellPreviewSources.empty() || model.cards.empty()) return;
        const auto source = singleCellPreviewSources.back();
        const auto* original = source.scene->FindWidget(source.rootId);
        if (!original) return;
        const DesktopWidget prototype = *original;
        const auto prototypeCard = model.cards.back();
        for (const bool iconMode : {false, true})
        {
            if (native && iconMode) continue;
            DesktopWidget singleCell = prototype;
            singleCell.id += iconMode ? L":single-icon" : L":single-component";
            singleCell.gridSpan = {1, 1};
            singleCell.singleCellIconMode = iconMode;
            if (previewPage)
                singleCell.bounds = GetGridRect(gridPages_, singleCell.gridCell, singleCell.gridSpan);
            else if (native) singleCell.bounds = {0, 0, nativeGrid.Width(1), nativeGrid.Height(1)};
            else singleCell.bounds = {0, 0, kCellWidth, kMinCellHeight};
            const RECT frame = iconMode ? singleCell.bounds : GetStandaloneWidgetFrameRect(singleCell);
            const auto id = singleCell.id;
            source.scene->AddWidget(std::move(singleCell));
            Card card = prototypeCard;
            card.title = _LW(iconMode ? "app.interact.single_cell_icon" : "app.widget_preview.single_cell_component");
            card.description.clear();
            card.columns = card.rows = 1;
            card.sizeLabel = _LFW("app.widget_preview.size", L"1", L"1");
            card.previewWidth = std::max<LONG>(1, frame.right - frame.left);
            card.previewHeight = std::max<LONG>(1, frame.bottom - frame.top);
            card.cacheKey += iconMode ? L":single-icon" : L":single-component";
            card.applySettings.columns = card.applySettings.rows = 1;
            card.applySettings.singleCellIconMode = iconMode;
            card.options.clear();
            card.render = [this, scene = source.scene, id, storage = source.storage](
                    int width, int height, UINT dpi,
                    const snowdesktop::component_preview::StagePlacement& stage,
                    const snowdesktop::component_preview::ApplySettings& settings, bool hovered) {
                if (auto* data = scene->FindWidget(id)) data->singleCellIconMode = settings.singleCellIconMode;
                return RenderWidgetMenuPreview(scene, id, storage, width, height, dpi, stage, hovered);
            };
            model.cards.push_back(std::move(card));
        }
    };
    auto option = [&](OptionSetting setting, const char* labelKey,
                      const char* offKey, const char* onKey) {
        Option value;
        value.setting = setting;
        value.label = _LW(labelKey);
        value.offLabel = _LW(offKey);
        value.onLabel = _LW(onKey);
        return value;
    };
    auto layoutOption = [&]() {
        return option(OptionSetting::ListMode,
            "app.widget_preview.setting_layout",
            "app.widget_preview.mode_icons",
            "app.widget_preview.mode_list");
    };
    auto collectionModeOption = [&]() {
        return option(OptionSetting::ScrollContainerMode,
            "app.widget_preview.setting_collection_mode",
            "app.widget_preview.mode_large_folder",
            "app.widget_preview.mode_scroll_container");
    };
    auto collectionTitlelessOption = [&]() {
        return option(OptionSetting::LargeFolderTitleless,
            "app.interact.large_folder_titleless",
            "app.interact.off",
            "app.interact.on");
    };

    switch (command)
    {
    case kContextAddCollectionWidget:
    {
        model.title = _LW("app.menu.collection");
        if (!native) model.introduction = _LW("app.widget_preview.collection_intro");
        auto scrollGridScene = makeScene(true);
        DesktopWidget scrollGrid;
        scrollGrid.type = DesktopWidgetType::Collection;
        scrollGrid.title = model.title;
        scrollGrid.gridSpan = { 3, 3 };
        fillItemKeys(scrollGrid, *scrollGridScene, 12);
        addCard("app.widget_preview.collection_scroll_grid",
            "app.widget_preview.collection_scroll_grid_hint",
            L"collection:scroll-grid", scrollGridScene,
            std::move(scrollGrid));
        model.cards.back().options = { collectionModeOption(),
            collectionTitlelessOption(), layoutOption() };
        appendSingleCellPresets();
        return model;
    }
    case kContextAddFileCategoryWidget:
    {
        model.title = _LW("app.menu.file_categories");
        model.introduction = _LW("app.widget_preview.file_categories_intro");
        auto gridScene = makeScene();
        DesktopWidget grid;
        grid.type = DesktopWidgetType::FileCategories;
        grid.title = model.title;
        grid.gridSpan = { 3, 3 };
        grid.activeCategoryId = L"documents";
        grid.showFileCategories = true;
        grid.showSearchBox = true;
        fillItemKeys(grid, *gridScene, 8);
        addCard("app.widget_preview.category_grid",
            "app.widget_preview.category_grid_hint", L"categories:grid",
            gridScene, std::move(grid));
        model.cards.back().options = {
            layoutOption(),
            option(OptionSetting::DateHeaders,
                "app.widget_preview.setting_date_headers",
                "app.widget_preview.setting_hide",
                "app.widget_preview.setting_show"),
            option(OptionSetting::ShowFileCategories,
                "app.widget_preview.setting_category_tabs",
                "app.widget_preview.setting_hide",
                "app.widget_preview.setting_show"),
            option(OptionSetting::ShowSearchBox,
                "app.widget_preview.setting_search_box",
                "app.widget_preview.setting_hide",
                "app.widget_preview.setting_show"),
        };
        appendSingleCellPresets();
        return model;
    }
    case kContextAddFolderMappingWidget:
    {
        model.title = _LW("app.menu.folder_mapping");
        model.introduction = _LW("app.widget_preview.folder_mapping_intro");
        auto addEntries = [](DesktopWidget& widget,
            const snowdesktop::WidgetPreviewScene& scene) {
            FILETIME now{};
            GetSystemTimeAsFileTime(&now);
            for (size_t i = 0; i < scene.Items().size(); ++i)
            {
                FolderEntry entry;
                entry.name = scene.Items()[i].title;
                entry.fullPath = scene.Items()[i].key;
                entry.isDirectory = scene.Items()[i].directory;
                entry.lastWriteTime = i < 3 ? now : FILETIME{};
                widget.folderEntries.push_back(std::move(entry));
            }
        };
        auto gridScene = makeScene();
        DesktopWidget grid;
        grid.type = DesktopWidgetType::FolderMapping;
        grid.title = model.title;
        grid.gridSpan = { 3, 3 };
        addEntries(grid, *gridScene);
        addCard("app.widget_preview.folder_grid",
            "app.widget_preview.folder_grid_hint", L"folder:grid",
            gridScene, std::move(grid));
        model.cards.back().options = {
            layoutOption(),
            option(OptionSetting::DateHeaders,
                "app.widget_preview.setting_date_headers",
                "app.widget_preview.setting_hide",
                "app.widget_preview.setting_show"),
            option(OptionSetting::ShowFileCategories,
                "app.widget_preview.setting_category_tabs",
                "app.widget_preview.setting_hide",
                "app.widget_preview.setting_show"),
            option(OptionSetting::ShowSearchBox,
                "app.widget_preview.setting_search_box",
                "app.widget_preview.setting_hide",
                "app.widget_preview.setting_show"),
        };
        appendSingleCellPresets();
        return model;
    }
    case kContextAddCollectionGroupWidget:
    {
        model.title = _LW("app.menu.collection_group");
        model.introduction = _LW("app.widget_preview.collection_group_intro");
        auto addGroupCard = [&]() {
            auto scene = makeScene(true);
            DesktopWidget first;
            first.id = L"__preview_collection_a";
            first.type = DesktopWidgetType::Collection;
            first.title = _LW("app.widget_preview.collection_a");
            fillItemKeys(first, *scene, 5);
            DesktopWidget second;
            second.id = L"__preview_collection_b";
            second.type = DesktopWidgetType::Collection;
            second.title = _LW("app.widget_preview.collection_b");
            for (size_t i = 3; i < scene->Items().size(); ++i)
                second.itemKeys.push_back(scene->Items()[i].key);
            scene->AddWidget(std::move(first));
            scene->AddWidget(std::move(second));
            DesktopWidget group;
            group.type = DesktopWidgetType::CollectionGroup;
            group.title = model.title;
            group.gridSpan = { 3, 3 };
            group.childWidgetIds = {
                L"__preview_collection_a", L"__preview_collection_b" };
            group.activeCategoryId = L"__preview_collection_a";
            addCard("app.widget_preview.group_grid",
                "app.widget_preview.group_grid_hint",
                L"collection-group:grid",
                scene, std::move(group));
        };
        addGroupCard();
        model.cards.back().options = {
            layoutOption(),
            option(OptionSetting::ShowSearchBox,
                "app.widget_preview.setting_search_box",
                "app.widget_preview.setting_hide",
                "app.widget_preview.setting_show"),
        };
        appendSingleCellPresets();
        return model;
    }
    case kContextAddFileGroupWidget:
    {
        model.title = _LW("app.menu.file_group");
        model.introduction = _LW("app.widget_preview.file_group_intro");
        auto addFileGroupCard = [&]() {
            auto scene = makeScene();
            DesktopWidget categories;
            categories.id = L"__preview_file_categories";
            categories.type = DesktopWidgetType::FileCategories;
            categories.title = _LW("app.widget_preview.desktop");
            categories.activeCategoryId = L"documents";
            fillItemKeys(categories, *scene, 8);
            DesktopWidget folder;
            folder.id = L"__preview_folder_source";
            folder.type = DesktopWidgetType::FolderMapping;
            folder.title = _LW("app.widget_preview.folder");
            for (const auto& item : scene->Items())
            {
                FolderEntry entry;
                entry.name = item.title;
                entry.fullPath = item.key;
                entry.isDirectory = item.directory;
                folder.folderEntries.push_back(std::move(entry));
            }
            scene->AddWidget(std::move(categories));
            scene->AddWidget(std::move(folder));
            DesktopWidget group;
            group.type = DesktopWidgetType::FileGroup;
            group.title = model.title;
            group.gridSpan = { 3, 3 };
            group.showFileCategories = true;
            group.showSearchBox = false;
            group.childWidgetIds = {
                L"__preview_file_categories", L"__preview_folder_source" };
            group.activeCategoryId = L"__preview_file_categories";
            addCard("app.widget_preview.source_grid",
                "app.widget_preview.source_grid_hint",
                L"file-group:grid",
                scene, std::move(group));
        };
        addFileGroupCard();
        model.cards.back().options = {
            layoutOption(),
            option(OptionSetting::DateHeaders,
                "app.widget_preview.setting_date_headers",
                "app.widget_preview.setting_hide",
                "app.widget_preview.setting_show"),
            option(OptionSetting::ShowFileCategories,
                "app.widget_preview.setting_category_tabs",
                "app.widget_preview.setting_hide",
                "app.widget_preview.setting_show"),
            option(OptionSetting::ShowSearchBox,
                "app.widget_preview.setting_search_box",
                "app.widget_preview.setting_hide",
                "app.widget_preview.setting_show"),
        };
        appendSingleCellPresets();
        return model;
    }
    default:
        break;
    }

    if (packageId.empty()) return model;
    const LuaWidgetManifest manifest =
        WidgetEngine::GetWidgetManifest(packageId);
    model.title = Utf8ToWide(manifest.name);
    if (model.title.empty()) model.title = packageId;
    model.introduction = Utf8ToWide(
        manifest.previewIntroduction.empty()
            ? manifest.description : manifest.previewIntroduction);
    std::vector<snowdesktop::widget::PreviewVariant> variants = manifest.previewVariants;
    if (variants.empty())
    {
        snowdesktop::widget::PreviewVariant variant;
        variant.id = "default";
        variant.title = WideToUtf8(_LW("app.widget_preview.default_mode"));
        variant.columns = manifest.defaultColumns;
        variant.rows = manifest.defaultRows;
        variant.aspectSize = manifest.defaultAspectSize;
        variants.push_back(std::move(variant));
    }
    auto presets = manifest.creationPresets;
    if (presets.empty()) presets.emplace_back();
    const auto barPresentation = [&]() -> std::optional<WidgetBarPresentation> {
        if (native || barTarget || manifest.extendsCollection || !d2dDevice_ || !dwriteFactory_) return {};
        ComPtr<ID2D1DeviceContext> context;
        if (FAILED(d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context)) || !context)
            return {};
        WidgetEngine engine;
        constexpr auto id = L"catalog-bar-preview";
        if (!engine.InitPreview(context.Get(), dwriteFactory_.Get()) ||
            !engine.EnsureWidgetPreviewLoaded(id, packageId, variants.front().storage)) return {};
        return engine.GetBarPresentation(id);
    }();
    const auto statusGeometry = barGeometry(false);
    const auto dockGeometry = barGeometry(true);
    for (const auto& variant : variants)
    {
        if (barTarget && &variant != &variants.front()) continue;
        for (const auto& preset : presets)
        {
            const bool needsDockIcons = barTarget ? snowdesktop::IsDockWidgetPosition(*barTarget) || statusGeometry.merged
                : barPresentation && (barPresentation->dock || statusGeometry.merged);
            auto scene = makeScene(needsDockIcons);
            DesktopWidget root;
            root.type = DesktopWidgetType::LuaScript;
            root.packageId = packageId;
            root.title = model.title;
            const auto size = snowdesktop::widget::SelectWidgetCreationSize(
                {manifest.defaultColumns, manifest.defaultRows, manifest.defaultAspectSize}, &variant, &preset);
            const auto span = snowdesktop::widget::ResolveWidgetSize(size,
                native ? snowdesktop::widget::NativeWidgetSizeMetrics() :
                    snowdesktop::widget::WidgetSizeMetricsForPage(previewPage, previewCell),
                manifest.minColumns, manifest.minRows, manifest.maxColumns, manifest.maxRows);
            root.gridSpan = {std::clamp(span.first, 1, 8), std::clamp(span.second, 1, 8)};
            const std::wstring title = !preset.id.empty()
                ? Utf8ToWide(preset.title)
                : (variant.title.empty() ? _LW("app.widget_preview.default_mode")
                                        : Utf8ToWide(variant.title));
            const std::wstring modeKey = L"lua:" + packageId + L":" +
                Utf8ToWide(variant.id) + L":" + Utf8ToWide(preset.id);
            const auto rootId = addCard("app.widget_preview.default_mode", nullptr, modeKey,
                scene, std::move(root), variant.storage);
            model.cards.back().title = title;
            model.cards.back().description = Utf8ToWide(variant.description);
            model.cards.back().applySettings.creationPresetId = preset.id;
            model.cards.back().applySettings.sizeVariantId = variant.id;
            if (&variant != &variants.front() || (!barTarget && !barPresentation)) continue;

            const Card baseCard = model.cards.back();
            if (!desktop) model.cards.pop_back();
            const auto appendBarPreset = [&](snowdesktop::WidgetBarPosition position, const char* label, const std::string& choice) {
                Card card = baseCard;
                if (!choice.empty())
                {
                    card.title = Utf8ToWide(snowdesktop::widget_l10n::TranslateManifest(
                        manifest.locales, "barChoice." + choice, choice));
                    card.applySettings.barChoice = choice;
                    card.cacheKey += L":choice:" + Utf8ToWide(choice);
                }
                const bool dock = snowdesktop::IsDockWidgetPosition(position);
                const auto& geometry = dock ? dockGeometry : statusGeometry;
                const RECT barBounds = geometry.bounds;
                const bool vertical = geometry.vertical;
                const bool visible = !IsRectEmpty(&barBounds);
                const RECT extent = visible ? barBounds : geometry.screen;
                const int width = extent.right - extent.left;
                const int height = extent.bottom - extent.top;
                const int thickness = std::max(1, visible ? (vertical ? width : height) : geometry.fallbackThickness);
                const int length = dock && !geometry.merged ? previewLength(vertical ? height : width)
                    : std::clamp(width, minimumBarLength, MulDiv(460, previewDpi, 96));
                card.previewWidth = vertical ? thickness : length;
                card.previewHeight = vertical ? length : thickness;
                if (visible)
                {
                    const POINT center{(barBounds.left + barBounds.right) / 2,
                        (barBounds.top + barBounds.bottom) / 2};
                    const POINT focus = PtInRect(&barBounds, lastContextMenuScreenPoint_)
                        ? lastContextMenuScreenPoint_ : center;
                    const auto origin = [](LONG axisCenter, LONG size, LONG first, LONG last) {
                        return std::clamp(axisCenter - size / 2, first, std::max(first, last - size));
                    };
                    const LONG left = origin(vertical ? center.x : focus.x, card.previewWidth,
                        geometry.screen.left, geometry.screen.right);
                    const LONG top = origin(vertical ? focus.y : center.y, card.previewHeight,
                        geometry.screen.top, geometry.screen.bottom);
                    card.barBackdropBounds = RECT{left, top, left + card.previewWidth, top + card.previewHeight};
                }
                card.useDesktopWallpaperStage = card.barBackdropBounds.has_value();
                if (label)
                {
                    card.title += L" · ";
                    card.title += _LW(label);
                }
                card.sizeLabel.clear();
                card.cacheKey += (dock ? L":dock:" : L":status-bar:") +
                    std::to_wstring(card.previewWidth) + L"x" + std::to_wstring(card.previewHeight) +
                    L":" + std::to_wstring(geometry.padding) + L":" + std::to_wstring(geometry.dpi) +
                    (geometry.merged ? L":merged" : L"");
                card.render = [this, scene, rootId, storage = variant.storage, geometry](
                    int width, int height, UINT, const snowdesktop::component_preview::StagePlacement& stage,
                    const snowdesktop::component_preview::ApplySettings& settings, bool hovered) {
                    if (auto* root = scene->FindWidget(rootId)) root->barPlacement.choice = settings.barChoice;
                    return RenderWidgetMenuPreview(scene, rootId, storage, width, height, geometry.dpi, stage,
                        hovered, settings.creationPresetId, settings.barPosition, geometry.vertical,
                        geometry.monitor, geometry.padding);
                };
                card.applyLabel = _LW("app.menu.add_widget");
                card.applySettings.barPosition = position;
                if (desktop && position != snowdesktop::WidgetBarPosition::StatusMixed)
                {
                    card.options.push_back({OptionSetting::BarSide,
                        _LW("app.settings.dock_position"),
                        _LW(vertical ? "app.dock.top" : "app.dock.left"),
                        _LW(vertical ? "app.dock.bottom" : "app.dock.right")});
                }
                model.cards.push_back(std::move(card));
            };
            const auto appendBar = [&](snowdesktop::WidgetBarPosition position, const char* label) {
                if (manifest.barChoices.empty()) return appendBarPreset(position, label, {});
                const bool dock = snowdesktop::IsDockWidgetPosition(position);
                for (const auto& choice : manifest.barChoices)
                {
                    if (std::ranges::any_of(widgets_, [&](const auto& existing) {
                        if (existing.packageId != packageId) return false;
                        const auto& placed = snowdesktop::lua_stack::Placement(widgets_, existing);
                        const auto& key = existing.barPlacement.choice;
                        return placed.OnBar() && snowdesktop::IsDockWidgetPosition(placed.position) == dock &&
                            (key.empty() ? manifest.barChoices.front() : key) == choice;
                    })) continue;
                    appendBarPreset(position, label, choice);
                }
            };
            if (barTarget)
                appendBar(*barTarget, snowdesktop::IsDockWidgetPosition(*barTarget) ? "settings.nav.dock" : "settings.nav.statusBar");
            else
            {
                const auto statusPosition = GetWidgetMenuStatusPosition(*barPresentation);
                if (statusPosition && !statusMonitors.empty())
                    appendBar(*statusPosition, "settings.nav.statusBar");
                if (barPresentation->dock && !dockMonitors.empty())
                    appendBar(snowdesktop::WidgetBarPosition::DockLeading, "settings.nav.dock");
            }
        }
    }

    return model;
}

void DesktopApp::AppendBarAddWidgetMenu(HMENU menu)
{
    HMENU child = CreatePopupMenu();
    if (!child) return;
    AppendMenuW(child, MF_STRING | MF_GRAYED, kContextAddLuaWidgetEmpty, _LW("app.settings.widgets_filter_empty"));
    MENUITEMINFOW item{sizeof(item)};
    item.fMask = MIIM_ID | MIIM_STRING | MIIM_SUBMENU;
    item.wID = kContextBarAddWidgetMenu;
    std::wstring label = _LW("app.menu.add_widget");
    item.dwTypeData = label.data();
    item.hSubMenu = child;
    if (!InsertMenuItemW(menu, static_cast<UINT>(GetMenuItemCount(menu)), TRUE, &item))
    {
        DestroyMenu(child);
        return;
    }
    SetMenuItemIcon(menu, kContextBarAddWidgetMenu, L"\uF136", MenuIconFont::FluentRegular, BuiltinIcon::Widgets);
}

UINT DesktopApp::ShowBarWidgetContextMenu(HMENU menu, POINT screenPoint, HWND owner,
    AddWidgetSurface surface, HMONITOR monitor, bool placeOutsideDock,
    std::function<bool(UINT, std::vector<snowdesktop::modern_menu::Item>&)> keepOpen,
    std::function<void()>& applyWidget, snowdesktop::modern_menu::ExitReason* exitReason,
    const std::function<void(snowdesktop::modern_menu::Options&)>& configure,
    const snowdesktop::shell_extensions::Request* shellRequest,
    const std::function<void(UINT, std::vector<snowdesktop::modern_menu::Item>&)>& prepareSubmenu,
    const RECT* capturedTraySurface)
{
    using namespace snowdesktop;
    using component_preview::ApplySettings;
    std::vector<LuaWidgetMenuEntry> allLuaWidgets, luaWidgets;
    std::unordered_map<std::wstring, widget_menu::BarTargets> barPositions;
    std::wstring search;
    LuaWidgetMenuFilter filter = LuaWidgetMenuFilter::All;
    size_t page = 0;
    bool cataloguePublished = false;
    bool allowDock = false;
    const bool nativeLayer = surface == AddWidgetSurface::NativeDesktop || surface == AddWidgetSurface::NativeTray;
    const auto barFilter = nativeLayer ? std::wstring{} : surface == AddWidgetSurface::MergedBar
        ? std::wstring(_LW("app.menu.widget_merged_bar_filter"))
        : _LFW("app.menu.widget_bar_filter", _LW(surface == AddWidgetSurface::Dock
            ? "app.settings.dock_bar" : "settings.nav.statusBar"));
    const auto buildItems = [&] {
        const bool storage = nativeLayer && NativeStorageActive();
        auto items = BuildAddWidgetMenuItems(allLuaWidgets, luaWidgets, page, search, filter,
            nativeLayer && WidgetEngine::IsSteamWorkshopBridgeAvailable(), barFilter, allowDock || storage);
        if (nativeLayer && !storage)
        {
            modern_menu::Item open{kContextStorageSettings, _LW("app.menu.enable_storage_widgets"),
                menu_fluent_glyphs::kCollection, true};
            open.builtinIcon = BuiltinIcon::Collection;
            if (!items.empty() && !items.front().separator)
                items.insert(items.begin(), modern_menu::Item{0, L"", L"", false, false, true});
            items.insert(items.begin(), std::move(open));
        }
        return items;
    };
    POINT widgetPoint = screenPoint;
    MONITORINFO info{sizeof(info)};
    if (GetMonitorInfoW(monitor, &info))
    {
        widgetPoint.x = std::clamp(widgetPoint.x, info.rcMonitor.left, info.rcMonitor.right - 1);
        widgetPoint.y = std::clamp(widgetPoint.y, info.rcMonitor.top, info.rcMonitor.bottom - 1);
    }
    std::optional<ApplySettings> selected;
    WidgetMenuPreview preview(nativeLayer ? owner : hwnd_, menuIconDpi_, menuLightTheme_,
        static_cast<modern_menu::Appearance>(menuAppearanceStyle_),
        generalSettings_.contextMenuSubmenuEffect, uiAnimationScheduler_,
        [&](UINT command, const std::wstring& packageId) {
            if (nativeLayer)
            {
                lastContextMenuScreenPoint_ = widgetPoint;
                return BuildAddWidgetMenuPreview(command, packageId, std::nullopt, true);
            }
            if (packageId.empty() && allowDock)
            {
                lastContextMenuScreenPoint_ = widgetPoint;
                auto model = BuildAddWidgetMenuPreview(command);
                model.applyLabel = _LW("app.menu.add_widget");
                model.resizeHint.clear();
                return model;
            }
            const auto target = barPositions.find(packageId);
            if (target == barPositions.end()) return component_preview::Model{};
            lastContextMenuScreenPoint_ = widgetPoint;
            component_preview::Model model;
            if (target->second.status)
                model = BuildAddWidgetMenuPreview(command, packageId, target->second.status);
            if (target->second.dock)
            {
                auto dock = BuildAddWidgetMenuPreview(command, packageId, WidgetBarPosition::DockLeading);
                if (model.Empty()) return dock;
                for (auto& card : dock.cards) model.cards.push_back(std::move(card));
            }
            return model;
        },
        [&](const ApplySettings& settings) {
            selected = settings;
            if (settings.kind != ApplyKind::LuaScript)
                selected->barPosition = WidgetBarPosition::DockLeading;
            modern_menu::DismissActive();
        });
    const auto isAvailable = [&](bool dock) {
        const auto monitors = BarWidgetMonitors(dock);
        return std::ranges::find(monitors, monitor) != monitors.end();
    };
    const auto prepare = [&](UINT command, std::vector<modern_menu::Item>& children) {
        if (command != kContextBarAddWidgetMenu)
        {
            if (prepareSubmenu) prepareSubmenu(command, children);
            return;
        }
        if (cataloguePublished) return;
        performance::Scope trace("widget.menu", "catalogue.read");
        allowDock = !nativeLayer && surface != AddWidgetSurface::StatusBar && isAvailable(true);
        const bool allowStatus = !nativeLayer && surface != AddWidgetSurface::Dock && isAvailable(false);
        if (nativeLayer)
        {
            allLuaWidgets = BuildLuaWidgetMenuEntries();
            std::erase_if(allLuaWidgets, [](const auto& entry) {
                return WidgetEngine::GetWidgetManifest(entry.packageId).extendsCollection;
            });
        }
        else if (widgetEngine_ && (allowDock || allowStatus))
            for (const auto& row : widgetEngine_->BarMenuEntries())
            {
                auto targets = row.targets;
                const auto& choices = WidgetEngine::GetWidgetManifest(row.menu.packageId).barChoices;
                const auto full = [&](bool dock) {
                    return !choices.empty() && std::ranges::all_of(choices, [&](const auto& choice) {
                        return std::ranges::any_of(widgets_, [&](const auto& entry) {
                            const auto& placed = entry.barPlacement;
                            return entry.packageId == row.menu.packageId && placed.OnBar() &&
                                IsDockWidgetPosition(placed.position) == dock &&
                                (placed.choice.empty() ? choices.front() : placed.choice) == choice;
                        });
                    });
                };
                if (targets.status && full(false)) targets.status.reset();
                if (targets.dock && full(true)) targets.dock = false;
                if (!allowStatus) targets.status.reset();
                targets.dock = targets.dock && allowDock;
                if (targets.status || targets.dock)
                {
                    barPositions.emplace(row.menu.packageId, targets);
                    allLuaWidgets.push_back(row.menu);
                }
            }
        luaWidgets = allLuaWidgets;
        children = buildItems();
        cataloguePublished = true;
        if (allowDock || (nativeLayer && NativeStorageActive()) || !luaWidgets.empty()) preview.window.PrefetchDesktopWallpaperBackdrop(hwnd_, widgetPoint);
    };
    const auto refresh = [&](std::vector<modern_menu::Item>& items) {
        preview.Reset();
        modern_menu::VisitItems(items, [&](auto& item) {
            if (item.command == kContextBarAddWidgetMenu) item.children = buildItems();
        });
    };
    const UINT command = ShowModernMenu(menu, screenPoint, owner, placeOutsideDock,
        surface == AddWidgetSurface::NativeTray, capturedTraySurface,
        [&](UINT choice, auto& items) {
            if (preview.Activate(choice, luaWidgets, page)) return true;
            if (const auto nextFilter = LuaWidgetMenuFilterForCommand(choice))
            {
                filter = *nextFilter;
                page = 0;
                luaWidgets = FilterLuaWidgetMenuEntries(allLuaWidgets, search, filter);
            }
            else if (choice == kContextAddLuaWidgetPreviousPage && page > 0) --page;
            else if (choice == kContextAddLuaWidgetNextPage && page + 1 < LuaWidgetMenuPageCount(luaWidgets.size())) ++page;
            else return keepOpen && keepOpen(choice, items);
            refresh(items);
            return true;
        },
        [&](const auto& hover) { preview.OnHover(hover, luaWidgets, page); },
        [&](UINT input, const std::wstring& text, auto& items) {
            if (input != kContextAddLuaWidgetSearch) return;
            search = text;
            page = 0;
            luaWidgets = FilterLuaWidgetMenuEntries(allLuaWidgets, search, filter);
            refresh(items);
        }, shellRequest, [&] { return preview.window.Handle(); }, false, 0, 0,
        prepare, false, exitReason, [&](auto& options) {
            if (configure) configure(options);
            preview.ConfigureEscape(options);
        });
    preview.window.Close();
    if (nativeLayer && command == kContextStorageSettings)
    {
        applyWidget = [this] {
            ShowSettingsWindow(SettingsRoute::ForPage(SettingsPage::DesktopContentStorage, "desktopContentStorage.widgets"));
        };
        return command;
    }
    if (!selected && (allowDock || (nativeLayer && NativeStorageActive())))
    {
        const auto native = std::ranges::find(kNativeWidgetMenuEntries, command, &NativeWidgetMenuEntry::command);
        if (native != std::end(kNativeWidgetMenuEntries))
        {
            selected = NativeWidgetCreationDefaults(native->kind);
            selected->barPosition = WidgetBarPosition::DockLeading;
        }
    }
    if (!selected && command >= kContextAddLuaWidgetFirst &&
        command < kContextAddLuaWidgetFirst + static_cast<UINT>(kLuaWidgetMenuPageSize))
    {
        const size_t index = page * kLuaWidgetMenuPageSize + command - kContextAddLuaWidgetFirst;
        if (index < luaWidgets.size())
        {
            const auto& packageId = luaWidgets[index].packageId;
            if (const auto target = barPositions.find(packageId); nativeLayer || target != barPositions.end())
            {
                auto& settings = selected.emplace();
                settings.kind = component_preview::ApplyKind::LuaScript;
                settings.packageId = packageId;
                if (!nativeLayer) settings.barPosition = target->second.status.value_or(WidgetBarPosition::DockLeading);
                WidgetEngine::GetWidgetDefaultSpan(packageId, settings.columns, settings.rows);
            }
        }
    }
    if (nativeLayer && selected)
        selected->barPosition = WidgetBarPosition::NativeDesktop;
    if (nativeLayer && (command == kContextOpenSteamWorkshop ||
        command == kContextOfficialWorkshopWidgets || command == kContextRecommendedWorkshopWidgets))
        applyWidget = [this, owner, command] {
            if (!TryOpenFilteredWorkshop(owner, command)) (void)OpenSteamWorkshop();
        };
    else if (selected)
        applyWidget = [this, widgetPoint, settings = std::move(*selected)] {
            ApplyWidgetPreviewSettings(widgetPoint, settings);
        };
    return command;
}

void DesktopApp::ShowAddWidgetMenu(POINT screenPoint)
{
    lastContextMenuScreenPoint_ = screenPoint;
    PrepareMenuIconsForPoint(screenPoint);
    const auto allLuaWidgets = BuildLuaWidgetMenuEntries();
    const bool workshopAvailable = WidgetEngine::IsSteamWorkshopBridgeAvailable();
    std::wstring luaSearch;
    LuaWidgetMenuFilter luaFilter = LuaWidgetMenuFilter::All;
    auto luaWidgets = FilterLuaWidgetMenuEntries(
        allLuaWidgets, luaSearch, luaFilter);
    size_t luaPage = 0;
    auto items = BuildAddWidgetMenuItems(
        allLuaWidgets, luaWidgets, luaPage, luaSearch, luaFilter,
        workshopAvailable);
    std::optional<snowdesktop::component_preview::ApplySettings> previewApply;
    WidgetMenuPreview preview(hwnd_, menuIconDpi_, menuLightTheme_,
        static_cast<snowdesktop::modern_menu::Appearance>(menuAppearanceStyle_),
        generalSettings_.contextMenuSubmenuEffect, uiAnimationScheduler_,
        [&](UINT command, const std::wstring& packageId) {
            return BuildAddWidgetMenuPreview(command, packageId);
        },
        [&](const auto& settings) {
            previewApply = settings;
            snowdesktop::modern_menu::DismissActive();
        });

    preview.window.PrefetchDesktopWallpaperBackdrop(hwnd_, screenPoint);

    snowdesktop::modern_menu::Options options;
    options.owner = hwnd_;
    options.zOrderCompanion = [&]() { return preview.window.Handle(); };
    preview.ConfigureEscape(options);
    options.anchor = screenPoint;
    options.dpi = menuIconDpi_;
    options.lightTheme = menuLightTheme_;
    options.appearance = static_cast<
        snowdesktop::modern_menu::Appearance>(menuAppearanceStyle_);
    ConfigureModernMenuEventPump(options);
    options.onCommand = [&](UINT command, auto& currentItems) {
        if (preview.Activate(command, luaWidgets, luaPage)) return true;
        if (const auto selectedFilter =
            LuaWidgetMenuFilterForCommand(command))
        {
            luaFilter = *selectedFilter;
            luaPage = 0;
            luaWidgets = FilterLuaWidgetMenuEntries(
                allLuaWidgets, luaSearch, luaFilter);
            preview.Reset();
            currentItems = BuildAddWidgetMenuItems(allLuaWidgets,
                luaWidgets, luaPage, luaSearch, luaFilter,
                workshopAvailable);
            return true;
        }
        const size_t pageCount = LuaWidgetMenuPageCount(luaWidgets.size());
        if (command == kContextAddLuaWidgetPreviousPage && luaPage > 0)
            --luaPage;
        else if (command == kContextAddLuaWidgetNextPage &&
            luaPage + 1 < pageCount)
            ++luaPage;
        else
            return false;
        preview.Reset();
        currentItems = BuildAddWidgetMenuItems(allLuaWidgets,
            luaWidgets, luaPage, luaSearch, luaFilter,
            workshopAvailable);
        return true;
    };
    options.onTextChanged = [&](UINT command, const std::wstring& text,
                                auto& currentItems) {
        if (command != kContextAddLuaWidgetSearch)
            return;
        luaSearch = text;
        luaPage = 0;
        luaWidgets = FilterLuaWidgetMenuEntries(
            allLuaWidgets, luaSearch, luaFilter);
        preview.Reset();
        currentItems = BuildAddWidgetMenuItems(allLuaWidgets,
            luaWidgets, luaPage, luaSearch, luaFilter,
            workshopAvailable);
    };
    options.onHover = [&](const snowdesktop::modern_menu::HoverInfo& hover) {
        preview.OnHover(hover, luaWidgets, luaPage);
    };

    RestoreInteractionInputFocus();
    const UINT command = snowdesktop::modern_menu::Show(items, options).command;
    preview.window.Close();
    ClearMenuIcons();
    RestoreDesktopWindowLayer();

    if (previewApply)
    {
        ApplyWidgetPreviewSettings(screenPoint, *previewApply);
        return;
    }

    if (command >= kContextAddLuaWidgetFirst &&
        command < kContextAddLuaWidgetFirst +
            static_cast<UINT>(kLuaWidgetMenuPageSize))
    {
        const size_t index = luaPage * kLuaWidgetMenuPageSize +
            static_cast<size_t>(command - kContextAddLuaWidgetFirst);
        if (index < luaWidgets.size())
            AddLuaWidgetAt(screenPoint, luaWidgets[index].packageId);
        RestoreInteractionInputFocus();
        return;
    }

    if (TryOpenFilteredWorkshop(hwnd_, command))
        return;

    switch (command)
    {
    case kContextAddCollectionWidget:
        AddCollectionWidgetAt(screenPoint); break;
    case kContextAddCollectionGroupWidget:
        AddCollectionGroupWidgetAt(screenPoint); break;
    case kContextAddFileGroupWidget:
        AddFileGroupWidgetAt(screenPoint); break;
    case kContextAddFileCategoryWidget:
        AddFileCategoryWidgetAt(screenPoint); break;
    case kContextAddFolderMappingWidget:
        AddFolderMappingWidgetAt(screenPoint); break;
    case kContextOpenSteamWorkshop:
        (void)OpenSteamWorkshop();
        return;
    default:
        break;
    }
    RestoreInteractionInputFocus();
}

/**
 * @brief 显示桌面背景右键菜单。
 *        在屏幕坐标处弹出菜单，包含粘贴、新建、刷新、排序方式、
 *        行列调整、添加组件、图标间距等选项。菜单项均带图标。
 *        选中 Lua 组件或间距预设时直接处理，其余通过命令 ID 分发。
 * @param screenPoint 菜单弹出的屏幕坐标。
 */
void DesktopApp::ShowBackgroundContextMenu(POINT screenPoint)
{
    if (!snowdesktop::modern_menu::KeyboardContextMenu::Pending() &&
        (snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000))
    {
        ShowDesktopBackgroundContextMenu(screenPoint);
        return;
    }
    lastContextMenuScreenPoint_ = screenPoint;
    PrepareMenuIconsForPoint(screenPoint);

    HMENU menu = CreatePopupMenu();
    AppendClipboardMenuActions(menu);
    AppendMenuW(menu, MF_STRING, kContextRefreshCommand, _LW("app.menu.refresh"));
    AppendFileHistoryMenu(menu);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kContextMoreCommand, _LW("app.menu.more_options"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // A stable host ID lets lazy preparation replace only this cascade's
    // children. Keep the original Shell handler alive through invocation.
    const std::wstring newItemDirectory = snowdesktop::desktop_source::Directory();
    std::unique_ptr<snowdesktop::ShellNewMenu> shellNewMenu;
    AppendShellNewSubmenu(menu, newItemDirectory);

    HMENU sortMenu = snowdesktop::sort_menu::Create(
        [](const char* key) { return _LW(key); });
    if (sortMenu)
    {
        AppendMenuW(sortMenu, MF_STRING, kFillGapsDefaultCommand, _LW("app.menu.sort_fill_gaps"));
        AppendMenuW(sortMenu, MF_STRING, kFillGapsHorizontalCommand, _LW("app.menu.sort_fill_horizontal"));
        AppendMenuW(sortMenu, MF_STRING, kFillGapsVerticalCommand, _LW("app.menu.sort_fill_vertical"));
        AppendMenuW(sortMenu, MF_SEPARATOR, 0, nullptr);
        std::wstring autoArrangeLabel = _LW("app.menu.auto_arrange");
        autoArrangeLabel += L'\t';
        autoArrangeLabel += _LW(desktopAutoArrangeMode_ ? "app.interact.on" : "app.interact.off");
        AppendMenuW(sortMenu, MF_STRING, kDesktopAutoArrangeCommand, autoArrangeLabel.c_str());
        if (desktopAutoArrangeMode_)
        {
            for (const auto& row : snowdesktop::sort_menu::kRows)
                if (row.mode == *desktopAutoArrangeMode_)
                    CheckMenuItem(sortMenu, desktopAutoArrangeAscending_ ? row.ascendingCommand : row.descendingCommand,
                        MF_BYCOMMAND | MF_CHECKED);
            if (*desktopAutoArrangeMode_ == snowdesktop::desktop_item_sort_rules::kFillGapsHorizontal)
                CheckMenuItem(sortMenu, kFillGapsHorizontalCommand, MF_BYCOMMAND | MF_CHECKED);
            else if (*desktopAutoArrangeMode_ == snowdesktop::desktop_item_sort_rules::kFillGapsVertical)
                CheckMenuItem(sortMenu, kFillGapsVerticalCommand, MF_BYCOMMAND | MF_CHECKED);
        }
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sortMenu), _LW("app.menu.sort_by"));
    }

    POINT clientPoint = screenPoint;
    ScreenToClient(hwnd_, &clientPoint);
    const GridPage* gridPage = GridPageFromPoint(clientPoint);
    const NewItemTarget newItemTarget{NewItemTarget::Surface::Desktop, CellFromPoint(clientPoint), {}};

    const auto gridAdjustmentLabel = [](const GridPage* page) {
        return _LFW("app.menu.grid_adjust", std::to_wstring(page ? page->columns : 0),
            std::to_wstring(page ? page->rows : 0));
    };
    const auto appendGridAdjustment = [&](HMENU parent) -> HMENU {
        HMENU adjustment = CreatePopupMenu();
        if (!adjustment) return nullptr;
        const auto appendGridItems = [&](auto&& self, HMENU target, const auto& items) -> void {
            for (const auto& item : items)
            {
                if (item.separator) { AppendMenuW(target, MF_SEPARATOR, 0, nullptr); continue; }
                UINT_PTR id = item.command;
                UINT flags = MF_STRING | (item.enabled ? 0 : MF_GRAYED) | (item.checked ? MF_CHECKED : 0);
                if (!item.children.empty())
                {
                    HMENU child = CreatePopupMenu();
                    if (!child) continue;
                    self(self, child, item.children);
                    id = reinterpret_cast<UINT_PTR>(child); flags |= MF_POPUP;
                }
                AppendMenuW(target, flags, id, item.label.c_str());
                if (!item.glyph.empty()) SetMenuItemIcon(target, id, item.glyph.c_str(), MenuIconFont::FluentRegular);
            }
        };
        appendGridItems(appendGridItems, adjustment, BuildGridAdjustmentMenuItems());
        const auto id = reinterpret_cast<UINT_PTR>(adjustment);
        if (!AppendMenuW(parent, MF_POPUP, id, gridAdjustmentLabel(gridPage).c_str()))
        {
            DestroyMenu(adjustment);
            return nullptr;
        }
        SetMenuItemIcon(parent, id, L"\uF00A");
        return adjustment;
    };
    HMENU gridAdjustmentMenu = nullptr, pageGridAdjustmentMenu = nullptr;
    HMENU spacingMenu = nullptr, fontSizeMenu = nullptr, listFontSizeMenu = nullptr, fontWeightMenu = nullptr;
    HMENU displaySettingsMenu = CreatePopupMenu();
    if (displaySettingsMenu)
    {
        gridAdjustmentMenu = appendGridAdjustment(displaySettingsMenu);

        spacingMenu = CreatePopupMenu();
        if (spacingMenu)
        {
            const int presets[] = { 10, 25, 50, 70, 80, 90, 100, 110, 120, 130, 150, 200 };
            const int currentSpacingPercent = static_cast<int>(
                std::round(iconSpacingScale_ * 100.0f));
            for (int pct : presets)
            {
                AppendMenuW(spacingMenu, MF_STRING,
                    kContextSpacingPresetFirst + static_cast<UINT>(pct),
                    SpacingPresetLabel(pct, currentSpacingPercent).c_str());
            }
            AppendMenuW(spacingMenu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(spacingMenu, MF_STRING, kContextSpacingIncrease, _LW("app.menu.inc_spacing"));
            AppendMenuW(spacingMenu, MF_STRING, kContextSpacingDecrease, _LW("app.menu.dec_spacing"));
            const std::wstring spacingLabel = _LFW("app.menu.layout_spacing_pct",
                std::to_wstring(currentSpacingPercent));
            AppendMenuW(displaySettingsMenu, MF_POPUP,
                reinterpret_cast<UINT_PTR>(spacingMenu), spacingLabel.c_str());
            SetMenuItemIcon(displaySettingsMenu, reinterpret_cast<UINT_PTR>(spacingMenu), L"");
            SetMenuItemIcon(spacingMenu, kContextSpacingIncrease, L"");
            SetMenuItemIcon(spacingMenu, kContextSpacingDecrease, L"");
        }

        fontSizeMenu = CreatePopupMenu();
        if (fontSizeMenu)
        {
            for (const int size : kFontSizePresets)
            {
                const auto label = FontMenuValue(size, L" cu");
                const UINT flags = MF_STRING |
                    (itemFontSizeCu_ == static_cast<float>(size) ? MF_CHECKED : 0);
                AppendMenuW(fontSizeMenu, flags,
                    kContextFontSizePresetFirst + static_cast<UINT>(size), label.c_str());
            }
            const std::wstring fontSizeLabel = _LFW("app.menu.title_font_size_cu",
                FontMenuValue(itemFontSizeCu_, L""));
            AppendMenuW(displaySettingsMenu, MF_POPUP,
                reinterpret_cast<UINT_PTR>(fontSizeMenu), fontSizeLabel.c_str());
            SetMenuItemIcon(displaySettingsMenu, reinterpret_cast<UINT_PTR>(fontSizeMenu), L"");
        }

        listFontSizeMenu = CreatePopupMenu();
        if (listFontSizeMenu)
        {
            for (const int size : kFontSizePresets)
            {
                const auto label = FontMenuValue(size, L" cu");
                const UINT flags = MF_STRING |
                    (listItemFontSizeCu_ == static_cast<float>(size) ? MF_CHECKED : 0);
                AppendMenuW(listFontSizeMenu, flags,
                    kContextListFontSizePresetFirst + static_cast<UINT>(size), label.c_str());
            }
            const std::wstring fontSizeLabel = _LFW(
                "app.menu.list_font_size_cu",
                FontMenuValue(listItemFontSizeCu_, L""));
            AppendMenuW(displaySettingsMenu, MF_POPUP,
                reinterpret_cast<UINT_PTR>(listFontSizeMenu),
                fontSizeLabel.c_str());
            SetMenuItemIcon(displaySettingsMenu,
                reinterpret_cast<UINT_PTR>(listFontSizeMenu), L"");
        }

        fontWeightMenu = CreatePopupMenu();
        if (fontWeightMenu)
        {
            for (const int percent : kFontWeightPercentPresets)
            {
                const auto label = FontMenuValue(percent, L"%");
                const UINT flags = MF_STRING |
                    (itemFontWeight_ == snowdesktop::font_weight_rules::FromPercent(percent)
                        ? MF_CHECKED : 0);
                AppendMenuW(fontWeightMenu, flags,
                    kContextFontWeightPresetFirst + static_cast<UINT>(percent), label.c_str());
            }
            const auto weightLabel = FontWeightMenuLabel(itemFontWeight_);
            AppendMenuW(displaySettingsMenu, MF_POPUP,
                reinterpret_cast<UINT_PTR>(fontWeightMenu), weightLabel.c_str());
            SetMenuItemIcon(displaySettingsMenu, reinterpret_cast<UINT_PTR>(fontWeightMenu), L"");
        }

        AppendMenuW(displaySettingsMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(displaySettingsMenu, MF_STRING,
            kContextDisplayAppearanceMore,
            _LW("app.menu.more_appearance_options"));
        SetMenuItemIcon(displaySettingsMenu,
            kContextDisplayAppearanceMore, L"");

        AppendMenuW(menu, MF_POPUP,
            reinterpret_cast<UINT_PTR>(displaySettingsMenu), _LW("app.menu.display_settings"));
        SetMenuItemIcon(menu, reinterpret_cast<UINT_PTR>(displaySettingsMenu), L"",
            MenuIconFont::BuiltinFluentFromLegacy, BuiltinIcon::Display);
    }

    // The root does not need the component catalogue. Refresh/validate it only
    // when Add Widget opens, retaining one fresh snapshot for this menu session.
    std::vector<LuaWidgetMenuEntry> allLuaWidgets;
    bool luaWidgetCatalogueLoaded = false;
    bool workshopAvailable = false;
    std::wstring luaSearch;
    LuaWidgetMenuFilter luaFilter = LuaWidgetMenuFilter::All;
    auto luaWidgets = FilterLuaWidgetMenuEntries(
        allLuaWidgets, luaSearch, luaFilter);
    size_t luaPage = 0;
    HMENU widgetMenu = CreatePopupMenu();
    if (widgetMenu)
    {
        const auto widgetItems =
            BuildAddWidgetMenuItems(allLuaWidgets, luaWidgets, luaPage,
                luaSearch, luaFilter, workshopAvailable);
        for (const auto& item : widgetItems)
        {
            if (item.separator)
            {
                AppendMenuW(widgetMenu, MF_SEPARATOR, 0, nullptr);
                continue;
            }
            UINT flags = item.enabled
                ? MF_STRING : MF_STRING | MF_GRAYED;
            if (item.checked) flags |= MF_CHECKED;
            AppendMenuW(widgetMenu, flags, item.command,
                item.label.c_str());
            if (item.textInput)
            {
                SetMenuItemTextInput(
                    widgetMenu, item.command, item.inputText);
            }
            if (item.inlineAction)
            {
                SetMenuItemInlineAction(widgetMenu, item.command,
                    item.inlineGroup, item.compactInlineAction,
                    item.horizontalScrollAction);
            }
        }
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(widgetMenu), _LW("app.menu.add_widget"));
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // ── 条件：分页导航 ──
    const GridPage* clickedPage = GridPageFromPoint(clientPoint);
    std::wstring clickedPageId = clickedPage ? clickedPage->id : L"";
    std::wstring clickedMonitorId = clickedPage ? clickedPage->monitorId : L"";
    std::wstring firstPageId = savedPageIds_.empty() ? L"" : savedPageIds_[0];
    bool isFirstPage = !clickedPageId.empty() && clickedPageId == firstPageId;
    int maxOff = MaxPageOffset();
    const size_t monitorCount = gridPages_.size();
    // 单物理屏同时承担首屏和末屏，也应提供末屏的分页导航菜单。
    const bool showPageManagement = !generalSettings_.contextMenuHidePageManagement;
    const bool showPageNavigation = showPageManagement &&
        (!isFirstPage || monitorCount == 1);

    // ── 首屏/末屏锁定开关（持久化、互斥，仅多屏时显示） ──
    HMENU pinPageMenu = nullptr;
    if (showPageManagement && monitorCount >= 2)
    {
        pinPageMenu = CreatePopupMenu();
        if (pinPageMenu)
        {
            UINT fFlags = MF_STRING;
            if (!firstPageMonitorId_.empty() && firstPageMonitorId_ == clickedMonitorId)
                fFlags |= MF_CHECKED;
            AppendMenuW(pinPageMenu, fFlags, kContextPinFirstPage, _LW("app.menu.page_pin_first"));

            UINT lFlags = MF_STRING;
            if (!lastPageMonitorId_.empty() && lastPageMonitorId_ == clickedMonitorId)
                lFlags |= MF_CHECKED;
            AppendMenuW(pinPageMenu, lFlags, kContextPinLastPage, _LW("app.menu.page_pin_last"));

            AppendMenuW(menu, MF_POPUP,
                reinterpret_cast<UINT_PTR>(pinPageMenu), _LW("app.menu.page_pin_both"));
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }

    HMENU jumpMenu = nullptr;
    if (showPageNavigation)
    {
        jumpMenu = CreatePopupMenu();
        if (jumpMenu)
        {
            const auto clickedPageIt = std::ranges::find(savedPageIds_, clickedPageId);
            const int clickedPageIdx = clickedPageIt == savedPageIds_.end()
                ? 0 : static_cast<int>(clickedPageIt - savedPageIds_.begin());
            // 计算当前所有显示器上显示的页面索引
            std::vector<size_t> monitorOrder = BuildMonitorRenderOrder();
            std::unordered_set<int> pagesOnMonitors;
            for (size_t mi = 0; mi < monitorOrder.size(); ++mi)
            {
                int displayIdx = static_cast<int>(mi);
                if (mi == monitorOrder.size() - 1)
                    displayIdx += pageOffset_;
                if (displayIdx < static_cast<int>(savedPageIds_.size()))
                    pagesOnMonitors.insert(displayIdx);
            }


            for (int i = 0; static_cast<size_t>(i) < savedPageIds_.size(); ++i)
            {
                if (!PageIsNavigable(savedPageIds_[i]) && !pagesOnMonitors.contains(i)) continue;
                std::wstring label = snowdesktop::page_management::MenuLabel(GetPageDisplayName(i));
                UINT flags = MF_STRING;
                if (pagesOnMonitors.contains(i))
                    flags |= MF_GRAYED;
                if (i == clickedPageIdx)
                    flags |= MF_CHECKED;
                AppendMenuW(jumpMenu, flags,
                    kContextPageJumpFirst + static_cast<UINT>(i), label.c_str());
            }
        }

        const bool hasPreviousPage = pageOffset_ > 0;
        const bool hasNextPage = pageOffset_ < maxOff;
        if (hasPreviousPage || hasNextPage || jumpMenu)
        {
            using snowdesktop::background_menu_order::kPageNavigationHeading;
            AppendMenuW(menu, MF_STRING | MF_GRAYED, kPageNavigationHeading,
                _LW("app.menu.page_navigation"));
            SetMenuItemIcon(menu, kPageNavigationHeading, L"\uF18D", MenuIconFont::FluentRegular);
            SetMenuItemInlineAction(menu, kPageNavigationHeading, kPageNavigationHeading,
                false, false, false, true);

            const auto appendArrow = [this, menu](UINT command, bool available,
                const wchar_t* label, const wchar_t* glyph) {
                AppendMenuW(menu, MF_STRING | (available ? MF_ENABLED : MF_GRAYED),
                    command, available ? label : L"");
                if (available)
                    SetMenuItemIcon(menu, command, glyph, MenuIconFont::FluentRegular);
                SetMenuItemInlineAction(menu, command, kPageNavigationHeading);
            };
            appendArrow(kContextPagePrev, hasPreviousPage, _LW("app.menu.prev_page"), L"\uF15B");
            appendArrow(kContextPageNext, hasNextPage, _LW("app.menu.next_page"), L"\uF181");

            if (jumpMenu)
            {
                const auto jumpId = reinterpret_cast<UINT_PTR>(jumpMenu);
                AppendMenuW(menu, MF_POPUP, jumpId, _LW("app.menu.goto_page"));
                SetMenuItemInlineAction(menu, jumpId, kPageNavigationHeading);
            }
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        }
    }

    const auto pageSnapshot = CapturePageLayoutSnapshot();
    const auto renamedPage = std::ranges::find(pageSnapshot.pages, clickedPageId,
        &snowdesktop::PageLayoutEntry::id);
    std::wstring pageNameDraft = renamedPage != pageSnapshot.pages.end()
        ? renamedPage->name : std::wstring{};
    HMENU pageMenu = showPageManagement ? CreatePopupMenu() : nullptr;
    if (pageMenu)
    {
        AppendMenuW(pageMenu, MF_STRING, kContextPageAdd, _LW("app.menu.add_page"));
        HMENU renameMenu = CreatePopupMenu();
        if (renameMenu)
        {
            const auto title = snowdesktop::page_management::MenuLabel(
                GetPageDisplayName(static_cast<int>(renamedPage - pageSnapshot.pages.begin())));
            AppendMenuW(renameMenu, MF_STRING | MF_GRAYED, 0, title.c_str());
            AppendMenuW(renameMenu, MF_STRING, kContextPageNameInput, _LW("settings.pages.nameHint"));
            AppendMenuW(renameMenu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(renameMenu, MF_STRING, kContextPageRename, _LW("settings.pages.saveName"));
            AppendMenuW(renameMenu, MF_STRING, kContextPageRenameCancel, _LW("app.settings.cancel"));
            SetMenuItemTextInput(renameMenu, kContextPageNameInput, pageNameDraft);
            SetMenuItemInlineAction(renameMenu, kContextPageRename, 1);
            SetMenuItemInlineAction(renameMenu, kContextPageRenameCancel, 1);
            AppendMenuW(pageMenu, MF_POPUP | (pageSnapshot.editable &&
                renamedPage != pageSnapshot.pages.end() ? 0 : MF_GRAYED),
                reinterpret_cast<UINT_PTR>(renameMenu), _LW("app.menu.rename_page"));
            SetMenuItemIcon(pageMenu, reinterpret_cast<UINT_PTR>(renameMenu),
                L"\uF3DD", MenuIconFont::FluentRegular);
        }
        AppendMenuW(pageMenu, MF_STRING | (pageSnapshot.editable &&
            savedPageIds_.size() > std::max<std::size_t>(1, gridPages_.size()) ? 0 : MF_GRAYED),
            kContextPageDelete, _LW("app.menu.delete_page"));
        AppendMenuW(pageMenu, MF_SEPARATOR, 0, nullptr);
        pageGridAdjustmentMenu = appendGridAdjustment(pageMenu);
        AppendMenuW(pageMenu, MF_STRING, kContextPageSettings, _LW("settings.nav.pages"));
        SetMenuItemIcon(pageMenu, kContextPageSettings, L"\uF013");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(pageMenu), _LW("app.menu.pages"));
        // Table Multiple 24 Regular, the outline used by Settings pages.svg.
        SetMenuItemIcon(menu, reinterpret_cast<UINT_PTR>(pageMenu),
            snowdesktop::menu_fluent_glyphs::kPages, MenuIconFont::FluentRegular);
        SetMenuItemIcon(pageMenu, kContextPageAdd, L"\uF067",
            MenuIconFont::BuiltinFluentFromLegacy, BuiltinIcon::AddPage);
        SetMenuItemIcon(pageMenu, kContextPageDelete, L"\uF2ED");
    }
    if (showPageManagement)
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    using snowdesktop::modern_menu::Appearance;
    const bool win11Icons = !snowdesktop::modern_menu::appearance_rules::IsWin10Style(
        static_cast<Appearance>(menuAppearanceStyle_));
    const auto appendWindowsSettings = [&](UINT command, const wchar_t* registration, const wchar_t* glyph,
        BuiltinIcon icon, const wchar_t* title, wchar_t accessKey) {
        std::wstring label(title);
        label += L" (&";
        label += accessKey;
        label += L')';
        if (!AppendMenuW(menu, MF_STRING, command, label.c_str())) return;
        if (!win11Icons)
        {
            snowdesktop::shell_extensions::Entry artwork;
            snowdesktop::shell_extensions::LoadMenuCommandIcon(artwork, WindowsDesktopSettingsValue(registration, L"Icon"));
            if (!artwork.pixels.empty())
            {
                const auto width = static_cast<std::uint32_t>(artwork.width);
                SetMenuItemImage(menu, command, {std::move(artwork.pixels), width,
                    static_cast<std::uint32_t>(artwork.height), width * 4});
                return;
            }
        }
        SetMenuItemIcon(menu, command, glyph, MenuIconFont::FluentRegular,
            win11Icons ? icon : BuiltinIcon::None);
    };
    const int beforeWindowsSettings = GetMenuItemCount(menu);
    appendWindowsSettings(kContextWindowsDisplaySettings, L"DesktopBackground\\shell\\Display",
        snowdesktop::menu_fluent_glyphs::kWindowsDisplaySettings, BuiltinIcon::WindowsDisplaySettings,
        _LW("app.menu.display_settings"), L'D');
    appendWindowsSettings(kContextWindowsPersonalization, L"DesktopBackground\\shell\\Personalize",
        snowdesktop::menu_fluent_glyphs::kWindowsPersonalization, BuiltinIcon::WindowsPersonalization,
        _LW("settings.nav.personalization"), L'R');
    if (GetMenuItemCount(menu) > beforeWindowsSettings)
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kContextSettingsCommand, _LW("app.menu.settings"));

    SetMenuItemIcon(menu, kContextNewMenu,
        snowdesktop::menu_fluent_glyphs::kNewItem,
        MenuIconFont::FluentRegular, BuiltinIcon::NewItem);
    SetMenuItemIcon(menu, kContextRefreshCommand, L"",
        MenuIconFont::BuiltinFluentFromLegacy, BuiltinIcon::Refresh);
    SetMenuItemQuickAction(menu, kContextRefreshCommand);
    SetMenuItemIcon(menu, kContextMoreCommand,
        snowdesktop::menu_fluent_glyphs::kMoreOptions,
        MenuIconFont::FluentRegular);
    if (sortMenu)
    {
        SetMenuItemIcon(menu, reinterpret_cast<UINT_PTR>(sortMenu),
            snowdesktop::menu_fluent_glyphs::kSort,
            MenuIconFont::FluentRegular, BuiltinIcon::Sort);
        snowdesktop::sort_menu::SetIcons(sortMenu,
            [this](HMENU target, UINT commandId, const wchar_t* glyph) {
                SetMenuItemIcon(target, commandId, glyph, MenuIconFont::FluentRegular);
            });
        SetMenuItemIcon(sortMenu, kFillGapsDefaultCommand,
            snowdesktop::menu_fluent_glyphs::kCompactGrid, MenuIconFont::FluentRegular);
        SetMenuItemInlineAction(sortMenu, kFillGapsDefaultCommand, kFillGapsDefaultCommand, false, false, true);
        SetMenuItemInlineAction(sortMenu, kFillGapsHorizontalCommand, kFillGapsDefaultCommand, true, false, true);
        SetMenuItemInlineAction(sortMenu, kFillGapsVerticalCommand, kFillGapsDefaultCommand, true, false, true);
        SetMenuItemIcon(sortMenu, kDesktopAutoArrangeCommand,
            snowdesktop::menu_fluent_glyphs::kSort, MenuIconFont::FluentRegular);
    }
    if (widgetMenu)
    {
        SetMenuItemIcon(menu, reinterpret_cast<UINT_PTR>(widgetMenu),
            L"\uF136", MenuIconFont::FluentRegular, BuiltinIcon::Widgets);
        SetMenuItemIcon(widgetMenu, kContextAddCollectionWidget,
            snowdesktop::menu_fluent_glyphs::kCollection,
            MenuIconFont::FluentRegular, BuiltinIcon::Collection);
        SetMenuItemIcon(widgetMenu, kContextAddCollectionGroupWidget,
            snowdesktop::menu_fluent_glyphs::kCollectionGroup,
            MenuIconFont::FluentRegular, BuiltinIcon::CollectionGroup);
        SetMenuItemIcon(widgetMenu, kContextAddFileGroupWidget,
            snowdesktop::menu_fluent_glyphs::kFileGroup,
            MenuIconFont::FluentRegular, BuiltinIcon::FileGroup);
        SetMenuItemIcon(widgetMenu, kContextAddFileCategoryWidget,
            snowdesktop::menu_fluent_glyphs::kDesktopFiles,
            MenuIconFont::FluentRegular, BuiltinIcon::DesktopFiles);
        SetMenuItemIcon(widgetMenu, kContextAddFolderMappingWidget,
            snowdesktop::menu_fluent_glyphs::kFolderMapping,
            MenuIconFont::FluentRegular, BuiltinIcon::FolderMapping);
        SetMenuItemIcon(widgetMenu, kContextAddLuaWidgetSearch,
            L"\uF68F", MenuIconFont::FluentRegular, BuiltinIcon::Search);
        SetMenuItemIcon(widgetMenu, kContextAddLuaWidgetEmpty,
            snowdesktop::menu_fluent_glyphs::kCollectionGroup,
            MenuIconFont::FluentRegular, BuiltinIcon::CollectionGroup);
        for (UINT i = 0; i < kLuaWidgetMenuPageSize; ++i)
        {
            SetMenuItemIcon(widgetMenu, kContextAddLuaWidgetFirst + i,
                L"\uEE65",
                MenuIconFont::FluentRegular);
        }
        SetMenuItemIcon(widgetMenu, kContextAddLuaWidgetPreviousPage,
            L"\uF15B", MenuIconFont::FluentRegular);
        SetMenuItemIcon(widgetMenu, kContextAddLuaWidgetNextPage,
            L"\uF181", MenuIconFont::FluentRegular);
        SetMenuItemIcon(widgetMenu, kContextOpenSteamWorkshop,
            snowdesktop::menu_fluent_glyphs::kWorkshop,
            MenuIconFont::FluentRegular, BuiltinIcon::Workshop);
    }
    if (pinPageMenu)
    {
        SetMenuItemIcon(menu, reinterpret_cast<UINT_PTR>(pinPageMenu), L"",
            MenuIconFont::BuiltinFluentFromLegacy, BuiltinIcon::Pin);
    }
    SetMenuItemIcon(menu, kContextSettingsCommand, L"",
        MenuIconFont::BuiltinFluentFromLegacy, BuiltinIcon::Settings);
    RestoreInteractionInputFocus();
    bool wallpaperPrefetchStarted = false;
    std::optional<snowdesktop::component_preview::ApplySettings> previewApply;
    WidgetMenuPreview preview(hwnd_, menuIconDpi_, menuLightTheme_,
        static_cast<snowdesktop::modern_menu::Appearance>(menuAppearanceStyle_),
        generalSettings_.contextMenuSubmenuEffect, uiAnimationScheduler_,
        [&](UINT command, const std::wstring& packageId) {
            return BuildAddWidgetMenuPreview(command, packageId);
        },
        [&](const auto& settings) {
            previewApply = settings;
            snowdesktop::modern_menu::DismissActive();
        });
    auto changeLuaWidgetPage = [&](UINT command, auto& rootItems) {
        if (preview.Activate(command, luaWidgets, luaPage)) return true;
        if (const auto selectedFilter =
            LuaWidgetMenuFilterForCommand(command))
        {
            luaFilter = *selectedFilter;
            luaPage = 0;
            luaWidgets = FilterLuaWidgetMenuEntries(
                allLuaWidgets, luaSearch, luaFilter);
            preview.Reset();
            return ReplaceAddWidgetSubmenu(rootItems,
                BuildAddWidgetMenuItems(allLuaWidgets, luaWidgets,
                    luaPage, luaSearch, luaFilter, workshopAvailable));
        }
        const size_t pageCount = LuaWidgetMenuPageCount(luaWidgets.size());
        if (command == kContextAddLuaWidgetPreviousPage && luaPage > 0)
            --luaPage;
        else if (command == kContextAddLuaWidgetNextPage &&
            luaPage + 1 < pageCount)
            ++luaPage;
        else
            return false;
        preview.Reset();
        return ReplaceAddWidgetSubmenu(rootItems,
            BuildAddWidgetMenuItems(allLuaWidgets, luaWidgets,
                luaPage, luaSearch, luaFilter, workshopAvailable));
    };
    auto searchLuaWidgets = [&](UINT command, const std::wstring& text,
                                auto& rootItems) {
        if (command == kContextPageNameInput)
        {
            pageNameDraft = text;
            return;
        }
        if (command != kContextAddLuaWidgetSearch)
            return;
        luaSearch = text;
        luaPage = 0;
        luaWidgets = FilterLuaWidgetMenuEntries(
            allLuaWidgets, luaSearch, luaFilter);
        preview.Reset();
        ReplaceAddWidgetSubmenu(rootItems,
            BuildAddWidgetMenuItems(allLuaWidgets, luaWidgets,
                luaPage, luaSearch, luaFilter, workshopAvailable));
    };
    snowdesktop::NativeTooltip actionTooltip;
    actionTooltip.SetMenuFeedback(true);
    auto showActionTooltip = [&](const char* key, std::wstring body, RECT anchor) {
        actionTooltip.Configure(snowdesktop::modern_menu::ActiveRootWindow(), dcompDevice_.Get(),
            dwriteFactory_.Get(), snowdesktop::NativeTooltipAppearance());
        actionTooltip.SetTarget(key, std::move(body), anchor, snowdesktop::NativeTooltipPlacement::Below);
    };
    auto onMenuHover = [&](const snowdesktop::modern_menu::HoverInfo& hover) {
        if (hover.command == kFileUndoCommand || hover.command == kFileRedoCommand)
        {
            const bool redo = hover.command == kFileRedoCommand;
            const auto description = shellFileOperationWorker_.DescribeHistory(redo);
            if (CanApplyFileHistory(redo) && !description.items.empty())
            {
                const bool rename = description.kind == snowdesktop::file_history::Entry::Kind::Rename;
                std::wstring body;
                if (rename)
                {
                    const auto& [from, to] = description.items.front();
                    const auto before = std::filesystem::path(from).filename().wstring();
                    const auto after = std::filesystem::path(to).filename().wstring();
                    body = redo ? _LFW("app.fileHistory.redoRename", before, after) :
                        _LFW("app.fileHistory.undoRename", before, after);
                }
                else
                {
                    std::wstring paths;
                    if (description.count > 1) paths = L"(" + std::to_wstring(description.count) + L") ";
                    for (size_t index = 0; index < description.items.size(); ++index)
                    {
                        if (index) paths += L"; ";
                        paths += description.items[index].first;
                    }
                    if (description.count > description.items.size()) paths += L"; …";
                    body = redo ? _LFW("app.fileHistory.redoDelete", paths) :
                        _LFW("app.fileHistory.undoDelete", paths);
                }
                showActionTooltip(redo ? "file_history.redo" : "file_history.undo",
                    std::move(body), hover.itemScreenRect);
            }
            else actionTooltip.Hide();
        }
        else actionTooltip.Hide();
        if (!wallpaperPrefetchStarted &&
            IsAddWidgetMenuCommand(hover.command))
        {
            const POINT capturePoint{
                (hover.popupScreenRect.left +
                    hover.popupScreenRect.right) / 2,
                (hover.popupScreenRect.top +
                    hover.popupScreenRect.bottom) / 2,
            };
            preview.window.PrefetchDesktopWallpaperBackdrop(
                hwnd_, capturePoint);
            wallpaperPrefetchStarted = true;
        }
        preview.OnHover(hover, luaWidgets, luaPage);
    };
    const auto applyFontPreset = [&](UINT command) {
        if (const auto size = FontPresetForCommand(command,
                kContextFontSizePresetFirst, kFontSizePresets))
            SetItemFontSize(static_cast<float>(*size));
        else if (const auto listSize = FontPresetForCommand(command,
                kContextListFontSizePresetFirst, kFontSizePresets))
            SetListItemFontSize(static_cast<float>(*listSize));
        else if (const auto percent = FontPresetForCommand(command,
                kContextFontWeightPresetFirst, kFontWeightPercentPresets))
            SetItemFontWeight(static_cast<DWRITE_FONT_WEIGHT>(
                snowdesktop::font_weight_rules::FromPercent(*percent)));
        else
            return false;
        return true;
    };
    const auto changeDisplaySetting = [&](UINT command, auto& rootItems) {
        bool handled = ApplyGridMenuAdjustment(command);
        if (applyFontPreset(command)) handled = true;
        if (command >= kContextSpacingPresetFirst && command <= kContextSpacingPresetFirst + 200)
        { SetIconSpacing(static_cast<float>(command - kContextSpacingPresetFirst) / 100.f); handled = true; }
        else switch (command)
        {
        case kContextSpacingIncrease: AdjustIconSpacing(.1f); handled = true; break;
        case kContextSpacingDecrease: AdjustIconSpacing(-.1f); handled = true; break;
        default: break;
        }
        if (!handled) return changeLuaWidgetPage(command, rootItems);
        const int spacing = static_cast<int>(std::round(iconSpacingScale_ * 100.f));
        POINT point = lastContextMenuScreenPoint_; ScreenToClient(hwnd_, &point);
        const auto* currentPage = GridPageFromPoint(point);
        const auto gridItems = BuildGridAdjustmentMenuItems();
        snowdesktop::modern_menu::VisitItems(rootItems, [&](auto& item) {
            if (item.command != 0 &&
                (item.command == static_cast<UINT>(reinterpret_cast<UINT_PTR>(gridAdjustmentMenu)) ||
                 item.command == static_cast<UINT>(reinterpret_cast<UINT_PTR>(pageGridAdjustmentMenu))))
            {
                item.label = gridAdjustmentLabel(currentPage);
                snowdesktop::modern_menu::UpdateItemStates(item.children, gridItems);
            }
            if (item.command == static_cast<UINT>(reinterpret_cast<UINT_PTR>(spacingMenu))) item.label = _LFW("app.menu.layout_spacing_pct", std::to_wstring(spacing));
            if (item.command == static_cast<UINT>(reinterpret_cast<UINT_PTR>(fontSizeMenu))) item.label = _LFW("app.menu.title_font_size_cu", FontMenuValue(itemFontSizeCu_, L""));
            if (item.command == static_cast<UINT>(reinterpret_cast<UINT_PTR>(listFontSizeMenu))) item.label = _LFW("app.menu.list_font_size_cu", FontMenuValue(listItemFontSizeCu_, L""));
            if (item.command == static_cast<UINT>(reinterpret_cast<UINT_PTR>(fontWeightMenu))) item.label = FontWeightMenuLabel(itemFontWeight_);
            if (item.command >= kContextSpacingPresetFirst && item.command <= kContextSpacingPresetFirst + 200)
                item.label = SpacingPresetLabel(static_cast<int>(item.command - kContextSpacingPresetFirst), spacing);
            if (const auto size = FontPresetForCommand(item.command, kContextFontSizePresetFirst, kFontSizePresets))
                item.checked = itemFontSizeCu_ == static_cast<float>(*size);
            if (const auto size = FontPresetForCommand(item.command, kContextListFontSizePresetFirst, kFontSizePresets))
                item.checked = listItemFontSizeCu_ == static_cast<float>(*size);
            if (const auto percent = FontPresetForCommand(item.command, kContextFontWeightPresetFirst, kFontWeightPercentPresets))
                item.checked = itemFontWeight_ == snowdesktop::font_weight_rules::FromPercent(*percent);
        });
        return true;
    };
    snowdesktop::shell_extensions::Request shellRequest;
    const auto extensionDirectory = snowdesktop::desktop_source::Directory();
    if (!extensionDirectory.empty()) shellRequest.paths.push_back(extensionDirectory);
    shellRequest.background = true;
    shellRequest.context = snowdesktop::shell_extensions::Context::Desktop;
    shellRequest.extended = !snowdesktop::modern_menu::KeyboardContextMenu::Pending() &&
        (snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000) != 0;
    auto prepareWidgetSubmenu = [&](UINT submenuCommand,
        std::vector<snowdesktop::modern_menu::Item>& children) {
        if (submenuCommand == kContextNewMenu)
        {
            PrepareShellNewSubmenu(shellNewMenu, newItemDirectory, children, newItemTarget);
            return;
        }
        if (!widgetMenu || luaWidgetCatalogueLoaded ||
            submenuCommand != static_cast<UINT>(
                reinterpret_cast<UINT_PTR>(widgetMenu)))
            return;
        allLuaWidgets = BuildLuaWidgetMenuEntries();
        workshopAvailable = WidgetEngine::IsSteamWorkshopBridgeAvailable();
        luaWidgets = FilterLuaWidgetMenuEntries(
            allLuaWidgets, luaSearch, luaFilter);
        children = BuildAddWidgetMenuItems(allLuaWidgets, luaWidgets,
            luaPage, luaSearch, luaFilter, workshopAvailable);
        luaWidgetCatalogueLoaded = true;
    };
    snowdesktop::background_menu_order::Mark(menu);
    UINT command = ShowModernMenu(menu, screenPoint, hwnd_,
        false, false, nullptr, changeDisplaySetting,
        onMenuHover, searchLuaWidgets, &shellRequest,
        [&]() {
            const HWND window = preview.window.Handle();
            return IsWindowVisible(window) || !actionTooltip.Visible()
                ? window : actionTooltip.Window();
        }, false,
        kContextPageRename, kContextPageRenameCancel,
        prepareWidgetSubmenu, false, nullptr,
        [&](auto& options) { preview.ConfigureEscape(options); });
    actionTooltip.Close();
    preview.window.Close();

    if (sortMenu) DestroyMenu(sortMenu);
    if (widgetMenu) DestroyMenu(widgetMenu);
    if (displaySettingsMenu) DestroyMenu(displaySettingsMenu);
    if (pinPageMenu) DestroyMenu(pinPageMenu);
    if (jumpMenu) DestroyMenu(jumpMenu);
    DestroyMenu(menu);
    newMenuContextMenu_.Reset();
    ClearMenuIcons();

    if (previewApply)
    {
        RestoreDesktopWindowLayer();
        ApplyWidgetPreviewSettings(screenPoint, *previewApply);
        return;
    }

    if (applyFontPreset(command))
    {
        RestoreDesktopWindowLayer();
        RestoreInteractionInputFocus();
        return;
    }
    if (TryOpenFilteredWorkshop(hwnd_, command))
    {
        RestoreDesktopWindowLayer();
        return;
    }
    bool needsDesktopFocus = true;
    if (shellNewMenu && shellNewMenu->Contains(command))
    {
        InvokeNewMenuCommand(shellNewMenu->Context(), command, newItemDirectory);
        RequestShellRefresh();
        RestoreDesktopWindowLayer();
        RestoreInteractionInputFocus();
        return;
    }
    if (const auto sort = snowdesktop::sort_menu::ResolveCommand(command))
    {
        SortIcons(sort->mode, sort->ascending);
    }
    else if (command == kFillGapsHorizontalCommand)
    {
        SortIcons(snowdesktop::desktop_item_sort_rules::kFillGapsHorizontal, true);
    }
    else if (command == kFillGapsDefaultCommand || command == kFillGapsVerticalCommand)
    {
        SortIcons(snowdesktop::desktop_item_sort_rules::kFillGapsVertical, true);
    }
    else if (command == kDesktopAutoArrangeCommand)
    {
        ToggleDesktopAutoArrange();
    }
    else if (command >= kContextAddLuaWidgetFirst &&
        command < kContextAddLuaWidgetFirst +
            static_cast<UINT>(kLuaWidgetMenuPageSize))
    {
        const size_t index = luaPage * kLuaWidgetMenuPageSize +
            static_cast<size_t>(command - kContextAddLuaWidgetFirst);
        if (index < luaWidgets.size())
            AddLuaWidgetAt(screenPoint, luaWidgets[index].packageId);
    }
    else if (command >= kContextSpacingPresetFirst &&
        command <= kContextSpacingPresetFirst + 200)
    {
        SetIconSpacing(
            static_cast<float>(command - kContextSpacingPresetFirst) / 100.0f);
    }
    else if (command >= kContextPageJumpFirst && command <= kContextPageJumpLast)
    {
        int pageIdx = static_cast<int>(command - kContextPageJumpFirst);
        if (pageIdx >= 0 && static_cast<size_t>(pageIdx) < savedPageIds_.size())
        {
            int visiblePageCount = static_cast<int>(std::min(savedPageIds_.size(), gridPages_.size()));
            int targetOffset = pageIdx - (visiblePageCount - 1);
            JumpToPageOffset(targetOffset);
        }
    }
    else
    {
        switch (command)
        {
        case kFileUndoCommand: QueueFileHistory(false); break;
        case kFileRedoCommand: QueueFileHistory(true); break;
        case kContextRefreshCommand: ReloadItems(); break;
        case kContextSpacingIncrease: AdjustIconSpacing(+0.1f); break;
        case kContextSpacingDecrease: AdjustIconSpacing(-0.1f); break;
        case kContextPinFirstPage: ToggleFirstPagePin(screenPoint); break;
        case kContextPinLastPage:  ToggleLastPagePin(screenPoint);  break;
        case kContextAddCollectionWidget: AddCollectionWidgetAt(screenPoint); break;
        case kContextAddCollectionGroupWidget: AddCollectionGroupWidgetAt(screenPoint); break;
        case kContextAddFileGroupWidget: AddFileGroupWidgetAt(screenPoint); break;
        case kContextAddFileCategoryWidget: AddFileCategoryWidgetAt(screenPoint); break;
        case kContextAddFolderMappingWidget: AddFolderMappingWidgetAt(screenPoint); break;
        case kContextOpenSteamWorkshop:
            needsDesktopFocus = false;
            (void)OpenSteamWorkshop();
            break;
        case kContextNewMenu:
            ShowNewMenuAndInvoke(screenPoint, newItemDirectory, false, newItemTarget);
            RequestShellRefresh();
            break;
        case kContextPasteCommand:
            PasteClipboardToDesktop();
            break;
        case kContextMoreCommand:
            needsDesktopFocus = false;
            ShowDesktopBackgroundContextMenu(screenPoint);
            break;
        case kContextSettingsCommand:
            needsDesktopFocus = false;
            ShowSettingsWindow(); break;
        case kContextWindowsDisplaySettings:
        case kContextWindowsPersonalization:
            needsDesktopFocus = false;
            ShellExecuteW(ShellDialogOwnerHwnd(), L"open",
                command == kContextWindowsDisplaySettings ? L"ms-settings:display" : L"ms-settings:personalization",
                nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case kContextDisplayAppearanceMore:
            needsDesktopFocus = false;
            ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(
                snowdesktop::SettingsPage::Personalization));
            break;
        case kContextPagePrev: NavigatePageOffset(-1); break;
        case kContextPageNext: NavigatePageOffset(1); break;
        case kContextPageAdd: AddNewPage(); break;
        case kContextPageSettings:
            needsDesktopFocus = false;
            ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(
                snowdesktop::SettingsPage::DesktopPages));
            break;
        case kContextPageRename:
        {
            const auto result = RenamePage(pageSnapshot.revision, clickedPageId, pageNameDraft);
            if (!result.Succeeded())
                snowdesktop::operation_feedback::ShowMessageBox(controlHwnd_ ? controlHwnd_ : hwnd_,
                    result.status == snowdesktop::PageLayoutOperationStatus::Stale
                        ? _LW("settings.pages.status.stale")
                        : (result.message.empty() ? _LW("settings.pages.status.failed") : result.message.c_str()),
                    _LW("app.menu.rename_page"), MB_OK | MB_ICONWARNING);
            break;
        }
        case kContextPageDelete:
            if (CapturePageLayoutSnapshot().revision == pageSnapshot.revision)
                ConfirmPageRemoval(clickedPageId, screenPoint);
            break;
        default:
        {
            ExternalSlotDestination destination;
            destination.preview.targetKind = DropTargetKind::Desktop;
            destination.preview.anchorCell = newItemTarget.cell;
            destination.preview.action = DropAction::Copy;
            HandleClipboardMenuCommand(command, destination);
            break;
        }
        }
    }
    RestoreDesktopWindowLayer();
    if (needsDesktopFocus)
        RestoreInteractionInputFocus();
}

/**
 * @brief 显示桌面图标（文件/快捷方式）的右键菜单。
 *        包含打开、重命名、剪切、复制、删除及"展开更多选项"。
 *        仅在选中项为文件系统项时可操作（非系统图标如此电脑等）。
 *        剪切/复制通过 IDataObject 与 OLE 剪贴板交互。
 * @param screenPoint 菜单弹出的屏幕坐标。
 * @param itemIndex   当前右键点击的桌面项索引。
 */
