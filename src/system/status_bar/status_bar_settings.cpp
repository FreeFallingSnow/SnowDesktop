#include "status_bar_settings.h"
#include "dock/bar_monitor_overrides_storage.h"
#include "theme/surface_theme.h"
#include "system/controls/system_quick_controls.h"
#include "common/json_value.h"
#include "common/utils.h"
#include "dock/dock_fullscreen_policy.h"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <set>
#include <sstream>
#include <utility>

namespace snowdesktop
{
namespace
{
bool ValidStatusBarReadoutMode(StatusBarReadoutMode mode, const StatusBarReadoutField& field)
{
    return mode >= StatusBarReadoutMode::Adaptive && static_cast<int>(mode) < field.ChoiceCount();
}
}

void NormalizeStatusBarSettings(StatusBarSettings& value)
{
    // Earlier development builds accepted side bars. Retain their other
    // preferences while migrating unsupported positions to the top edge.
    if (value.position != DockPosition::Bottom && value.position != DockPosition::Top)
        value.position = DockPosition::Top;
    value.monitorScope = static_cast<DockMonitorScope>(std::clamp(static_cast<int>(value.monitorScope), 0, 2));
    value.edgeRevealGesture = value.edgeRevealGesture == 0 ? 0 : 1;
    dock_fullscreen::NormalizeApplications(value.summonOnlyWhenMaximizedApps, StatusBarSettings::MaxApplications);
    value.scale = std::isfinite(value.scale) ? std::clamp(value.scale, .75f, 3.0f) : 1.0f;
    for (auto* monitor : {&value.lastMonitorOverride, &value.otherMonitorOverride})
    {
        if (monitor->position && *monitor->position != DockPosition::Bottom && *monitor->position != DockPosition::Top)
            monitor->position = DockPosition::Top;
        if (monitor->scale)
            monitor->scale = std::isfinite(*monitor->scale) ? std::clamp(*monitor->scale, .75f, 3.f) : 1.f;
        if (monitor->edgeRevealGesture)
            monitor->edgeRevealGesture = *monitor->edgeRevealGesture == 0 ? 0 : 1;
        for (const auto* field : kStatusBarReadoutFields)
        {
            auto& mode = monitor->*(field->overrideMember);
            if (mode && !ValidStatusBarReadoutMode(*mode, *field)) mode.reset();
        }
    }
    const StatusBarSettings defaults;
    using WidgetKeyFilter = bool (*)(std::string_view) noexcept;
    const auto normalizeOrder = [](auto& items, const auto& supported, WidgetKeyFilter widgetKey = nullptr) {
        std::vector<std::string> result;
        auto widgetSlots = kMaxStatusBarOrderEntries - supported.size();
        for (const auto& item : items)
        {
            if (std::find(result.begin(), result.end(), item) != result.end()) continue;
            if (std::find(supported.begin(), supported.end(), item) != supported.end())
                result.push_back(item);
            else if (widgetKey && widgetSlots && widgetKey(item))
            {
                result.push_back(item);
                --widgetSlots;
            }
        }
        for (const auto& item : supported)
            if (std::find(result.begin(), result.end(), item) == result.end()) result.push_back(item);
        items = std::move(result);
    };
    normalizeOrder(value.leftOrder, defaults.leftOrder, IsStatusBarLeadingWidgetKey);
    normalizeOrder(value.rightOrder, defaults.rightOrder);
    normalizeOrder(value.metricOrder, defaults.metricOrder, IsStatusBarMetricWidgetKey);
    const auto validAppNameAnchor = [&](std::string_view key) {
        return std::ranges::find(defaults.leftOrder, key) != defaults.leftOrder.end() ||
            std::ranges::find(defaults.metricOrder, key) != defaults.metricOrder.end() ||
            IsStatusBarLeadingWidgetKey(key) || IsStatusBarMetricWidgetKey(key);
    };
    for (auto* anchor : {&value.foregroundAppNameBefore, &value.foregroundAppNameAfter})
        if (!anchor->empty() && !validAppNameAnchor(*anchor)) anchor->clear();
    if (value.foregroundAppNameAfter == value.foregroundAppNameBefore)
        value.foregroundAppNameAfter.clear();
    for (const auto& field : kStatusBarItemMonitorVisibilityFields)
    {
        int& selection = value.itemMonitorVisibility.*(field.member);
        if (selection <= 0 || selection > kAllBarMonitorRoles)
            selection = kAllBarMonitorRoles;
    }
    for (const auto* field : kStatusBarReadoutFields)
    {
        auto& mode = value.*(field->member);
        if (!ValidStatusBarReadoutMode(mode, *field)) mode = StatusBarReadoutMode::Adaptive;
    }
    if (value.gpuAdapterId.size() > 64 || std::any_of(value.gpuAdapterId.begin(), value.gpuAdapterId.end(), [](char ch) {
        return !((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-');
    })) value.gpuAdapterId.clear();
    // Quick controls are opted into through the control-center visibility
    // editor. Never append a supported-but-missing control: new controls stay
    // hidden instead of appearing in every existing layout.
    const auto normalizeQuickOrder = [](std::vector<std::string>& items) {
        std::vector<std::string> result;
        for (const auto& item : items)
            if (FindSystemQuickControl(item) && std::find(result.begin(), result.end(), item) == result.end())
                result.push_back(item);
        items = std::move(result);
    };
    normalizeQuickOrder(value.quickControlOrder);
    std::vector<std::string> hidden;
    for (const auto& id : value.hiddenQuickControls)
        if (FindSystemQuickControl(id) && std::find(hidden.begin(), hidden.end(), id) == hidden.end()) hidden.push_back(id);
    value.hiddenQuickControls = std::move(hidden);
    for (auto* items : { &value.pinnedTrayItems, &value.trayOrder })
    {
        std::vector<std::string> normalized;
        for (const auto& item : *items)
            if (!item.empty() && item.size() <= 4096 && normalized.size() < 512 &&
                std::find(normalized.begin(), normalized.end(), item) == normalized.end())
                normalized.push_back(item);
        *items = std::move(normalized);
    }
    std::set<std::string> assigned(value.pinnedTrayItems.begin(), value.pinnedTrayItems.end());
    std::set<int> panelIds;
    std::size_t assignedCount = 0;
    std::vector<TrayPanelSettings> panels;
    for (auto& panel : value.trayPanels)
    {
        if (panel.id <= 0 || panel.id > kMaxTrayPanelId || !panelIds.insert(panel.id).second) continue;
        std::erase_if(panel.items, [&](const std::string& item) {
            if (item.empty() || item.size() > 4096 || assignedCount >= kMaxGroupedTrayItems ||
                !assigned.insert(item).second)
                return true;
            ++assignedCount;
            return false;
        });
        if (!panel.items.empty()) panels.push_back(std::move(panel));
    }
    value.trayPanels = std::move(panels);
}

bool DecodeStatusBarSettings(const JsonValue& input, StatusBarSettings& output)
{
    if (!input.IsObject()) return false;
    StatusBarSettings value;
    if (!ReadBarMonitorOverride(input, "lastMonitorOverride", value.lastMonitorOverride) ||
        !ReadBarMonitorOverride(input, "otherMonitorOverride", value.otherMonitorOverride) ||
        !DecodeBarMonitorThemes(input, "lastMonitorThemes", value.lastMonitorThemes, true) ||
        !DecodeBarMonitorThemes(input, "otherMonitorThemes", value.otherMonitorThemes, true))
        return false;
    bool valid = true;
    for (const auto* monitor : {&value.lastMonitorOverride, &value.otherMonitorOverride})
        for (const auto* field : kStatusBarReadoutFields)
        {
            const auto& mode = monitor->*(field->overrideMember);
            if (mode && !ValidStatusBarReadoutMode(*mode, *field)) valid = false;
        }
    int sceneVersion = 1;
    if (const auto* version = input.Find("sceneRulesVersion"))
    {
        if (!version->IsNumber() || (version->number != 1 &&
            version->number != 2 && version->number != 3)) return false;
        sceneVersion = static_cast<int>(version->number);
    }
    VisitStatusBarFlags([&](const char* key, auto member) {
        if (const auto* field = input.Find(key))
        {
            if (!field->IsBoolean()) valid = false;
            else value.*member = field->boolean;
        }
    });
    for (const auto* field : kStatusBarReadoutFields)
        if (const auto* stored = input.Find(field->key))
        {
            if (!stored->IsNumber() || stored->number < 0 || stored->number >= field->ChoiceCount() ||
                std::floor(stored->number) != stored->number) valid = false;
            else value.*(field->member) = static_cast<StatusBarReadoutMode>(static_cast<int>(stored->number));
        }
    if (const auto* field = input.Find("gpuAdapterId"))
    {
        if (!field->IsString()) return false;
        value.gpuAdapterId = field->string;
    }
    if (const auto* field = input.Find("foregroundAppNameBefore"))
    {
        if (!field->IsString()) return false;
        value.foregroundAppNameBefore = field->string;
    }
    if (const auto* field = input.Find("foregroundAppNameAfter"))
    {
        if (!field->IsString()) return false;
        value.foregroundAppNameAfter = field->string;
    }
    if (const auto* field = input.Find("position"))
    {
        if (!field->IsNumber() || field->number < 0 || field->number > 3 ||
            std::floor(field->number) != field->number) return false;
        value.position = static_cast<DockPosition>(static_cast<int>(field->number));
    }
    if (const auto* field = input.Find("monitorScope"))
    {
        if (!field->IsNumber() || field->number < 0 || field->number > 2 ||
            std::floor(field->number) != field->number) return false;
        value.monitorScope = static_cast<DockMonitorScope>(static_cast<int>(field->number));
    }
    if (const auto* field = input.Find("monitorVisibility"))
    {
        if (!field->IsNumber() || field->number < 0 || field->number > kAllBarMonitorRoles ||
            std::floor(field->number) != field->number) return false;
        value.monitorVisibility = static_cast<int>(field->number);
    }
    if (const auto* scopes = input.Find("itemMonitorVisibility"))
    {
        if (!scopes->IsObject()) return false;
        for (const auto& field : kStatusBarItemMonitorVisibilityFields)
        {
            const auto* selection = scopes->Find(field.key);
            if (!selection) continue;
            if (!selection->IsNumber() || selection->number < 1 || selection->number > kAllBarMonitorRoles ||
                std::floor(selection->number) != selection->number) return false;
            value.itemMonitorVisibility.*(field.member) = static_cast<int>(selection->number);
        }
    }
    if (const auto* field = input.Find("scale"))
    {
        if (!field->IsNumber() || !std::isfinite(field->number)) return false;
        value.scale = static_cast<float>(field->number);
    }
    if (const auto* field = input.Find("edgeRevealGesture"))
    {
        if (!field->IsNumber() || (field->number != 0 && field->number != 1)) return false;
        value.edgeRevealGesture = static_cast<int>(field->number);
    }
    if (const auto* field = input.Find("theme"))
        valid = DecodeSurfaceTheme(*field, value.theme, true) && valid;
    VisitStatusBarStoredAppearanceRules([&](const char* key, auto member) {
        if (sceneVersion < 3 && member == &StatusBarSettings::appWindow) return;
        if (const auto* field = input.Find(key))
        {
            if (!field->IsObject()) { valid = false; return; }
            auto& rule = value.*member;
            if (const auto* enabled = field->Find("enabled"))
            {
                if (!enabled->IsBoolean()) valid = false;
                else rule.enabled = enabled->boolean;
            }
            if (const auto* theme = field->Find("theme"))
                valid = DecodeSurfaceTheme(*theme, rule.theme, true) && valid;
        }
    });
    if (sceneVersion < 3 && value.noWindow.enabled)
    {
        // The old default applied to displays with windows whenever the
        // maximized rule did not win. Preserve both appearances on upgrade.
        value.appWindow = {true, value.theme};
        value.theme = value.noWindow.theme;
    }
    const auto readList = [&](const JsonValue& object, const char* key, auto& list) {
        if (const auto* field = object.Find(key))
        {
            if (!field->IsArray() || field->array.size() > 512) { valid = false; return; }
            list.clear();
            for (const auto& item : field->array)
                if (!item.IsString() || item.string.size() > 4096) valid = false;
                else list.push_back(item.string);
        }
    };
    if (const auto* apps = input.Find("summonOnlyWhenMaximizedApps"))
    {
        if (!apps->IsArray() || apps->array.size() > StatusBarSettings::MaxApplications) return false;
        for (const auto& path : apps->array)
        {
            if (!path.IsString() || path.string.size() > 32767 * 3) return false;
            value.summonOnlyWhenMaximizedApps.push_back(Utf8ToWide(path.string));
        }
    }
    readList(input, "pinnedTrayItems", value.pinnedTrayItems);
    readList(input, "trayOrder", value.trayOrder);
    if (const auto* horizontal = input.Find("trayHorizontalScroll"))
    {
        if (!horizontal->IsBoolean()) return false;
        value.trayHorizontalScroll = horizontal->boolean;
    }
    if (const auto* panels = input.Find("trayPanels"))
    {
        if (!panels->IsArray() || panels->array.size() > kMaxTrayPanelId) return false;
        for (const auto& entry : panels->array)
        {
            if (!entry.IsObject()) return false;
            const auto* id = entry.Find("id");
            const auto* horizontal = entry.Find("horizontalScroll");
            const auto* items = entry.Find("items");
            if (!id || !id->IsNumber() || id->number < 1 || id->number > kMaxTrayPanelId ||
                std::floor(id->number) != id->number || !horizontal || !horizontal->IsBoolean() || !items)
                return false;
            TrayPanelSettings panel{static_cast<int>(id->number), horizontal->boolean, {}};
            readList(entry, "items", panel.items);
            value.trayPanels.push_back(std::move(panel));
        }
    }
    readList(input, "quickControlOrder", value.quickControlOrder);
    // The intermediate VPN try build appended "vpn" to every saved quick-control
    // order automatically and never let the management page add it, while the
    // current schema stops writing "vpnControls". Migrate such legacy files back
    // to the default-hidden state; an order from a current-schema file (no
    // "vpnControls" key) lists "vpn" only after the user added it there.
    if (input.Find("vpnControls")) std::erase(value.quickControlOrder, std::string("vpn"));
    readList(input, "hiddenQuickControls", value.hiddenQuickControls);
    readList(input, "leftOrder", value.leftOrder);
    readList(input, "rightOrder", value.rightOrder);
    readList(input, "metricOrder", value.metricOrder);
    if (!input.Find("processorPower"))
        value.processorPower = (value.cpu && value.cpuPower) || (value.gpu && value.gpuPower);
    for (const auto* field : kStatusBarReadoutFields)
        if (input.Find(field->key) || value.lastMonitorOverride.*(field->overrideMember) ||
            value.otherMonitorOverride.*(field->overrideMember))
            value.pendingReadoutModes = true;
    // 1.0.22.0 moves counter placements to the layout and modes to widget storage.
    // Retain each legacy input until its destination has been saved.
    value.pendingReadoutMigration = std::ranges::any_of(kStatusBarMetricFields,
        [&](const auto& field) { return value.*(field.enabled); });
    NormalizeStatusBarSettings(value);
    if (valid) output = std::move(value);
    return valid;
}

std::string EncodeStatusBarSettings(StatusBarSettings value)
{
    NormalizeStatusBarSettings(value);
    const auto theme = EncodeSurfaceTheme(value.theme, true);
    if (theme.empty()) return {};
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text << "{\"sceneRulesVersion\":3,\"position\":" << static_cast<int>(value.position)
         << ",\"monitorScope\":" << static_cast<int>(value.monitorScope)
         << ",\"edgeRevealGesture\":" << value.edgeRevealGesture
         << ",\"scale\":" << value.scale << ",\"theme\":" << theme;
    if (value.monitorVisibility != kDefaultBarMonitorVisibility)
        text << ",\"monitorVisibility\":" << value.monitorVisibility;
    text << ",\"itemMonitorVisibility\":{";
    for (const auto& field : kStatusBarItemMonitorVisibilityFields)
    {
        if (&field != kStatusBarItemMonitorVisibilityFields) text << ',';
        text << '"' << field.key << "\":" << value.itemMonitorVisibility.*(field.member);
    }
    text << '}';
    text << ",\"lastMonitorOverride\":";
    if (!value.pendingReadoutModes)
        for (const auto* field : kStatusBarReadoutFields)
        {
            (value.lastMonitorOverride.*(field->overrideMember)).reset();
            (value.otherMonitorOverride.*(field->overrideMember)).reset();
        }
    WriteBarMonitorOverride(text, value.lastMonitorOverride);
    text << ",\"otherMonitorOverride\":";
    WriteBarMonitorOverride(text, value.otherMonitorOverride);
    const auto lastMonitorThemes = EncodeBarMonitorThemes(value.lastMonitorThemes, true);
    const auto otherMonitorThemes = EncodeBarMonitorThemes(value.otherMonitorThemes, true);
    if (lastMonitorThemes.empty() || otherMonitorThemes.empty()) return {};
    text << ",\"lastMonitorThemes\":" << lastMonitorThemes << ",\"otherMonitorThemes\":" << otherMonitorThemes;
    bool valid = true;
    VisitStatusBarStoredAppearanceRules([&](const char* key, auto member) {
        const auto& rule = value.*member;
        const auto encoded = EncodeSurfaceTheme(rule.theme, true);
        if (encoded.empty()) { valid = false; return; }
        text << ",\"" << key << "\":{\"enabled\":" << (rule.enabled ? "true" : "false")
             << ",\"theme\":" << encoded << '}';
    });
    if (!valid) return {};
    VisitStatusBarFlags([&](const char* key, auto member) {
        if (!value.pendingReadoutMigration && StatusBarMetricForKey(key)) return;
        text << ",\"" << key << "\":" << (value.*member ? "true" : "false");
    });
    if (value.pendingReadoutModes)
        for (const auto* field : kStatusBarReadoutFields)
            text << ",\"" << field->key << "\":" << static_cast<int>(value.*(field->member));
    if (!value.gpuAdapterId.empty()) text << ",\"gpuAdapterId\":\"" << value.gpuAdapterId << '"';
    if (!value.foregroundAppNameBefore.empty())
        text << ",\"foregroundAppNameBefore\":" << std::quoted(value.foregroundAppNameBefore);
    if (!value.foregroundAppNameAfter.empty())
        text << ",\"foregroundAppNameAfter\":" << std::quoted(value.foregroundAppNameAfter);
    const auto writeList = [&](const char* key, const auto& list) {
        text << ",\"" << key << "\":[";
        bool first = true;
        for (const auto& item : list)
        {
            if (!first) text << ',';
            first = false;
            text << '"';
            for (const unsigned char c : item)
            {
                if (c == '"' || c == '\\') text << '\\' << static_cast<char>(c);
                else if (c < 0x20)
                {
                    constexpr char hex[] = "0123456789abcdef";
                    text << "\\u00" << hex[c >> 4] << hex[c & 15];
                }
                else text << static_cast<char>(c);
            }
            text << '"';
        }
        text << ']';
    };
    if (!value.summonOnlyWhenMaximizedApps.empty())
    {
        std::vector<std::string> apps;
        for (const auto& path : value.summonOnlyWhenMaximizedApps) apps.push_back(WideToUtf8(path));
        writeList("summonOnlyWhenMaximizedApps", apps);
    }
    writeList("pinnedTrayItems", value.pinnedTrayItems);
    writeList("trayOrder", value.trayOrder);
    text << ",\"trayHorizontalScroll\":" << (value.trayHorizontalScroll ? "true" : "false")
         << ",\"trayPanels\":[";
    bool firstPanel = true;
    for (const auto& panel : value.trayPanels)
    {
        if (!firstPanel) text << ',';
        firstPanel = false;
        text << "{\"id\":" << panel.id << ",\"horizontalScroll\":"
             << (panel.horizontalScroll ? "true" : "false");
        writeList("items", panel.items);
        text << '}';
    }
    text << ']';
    writeList("quickControlOrder", value.quickControlOrder);
    writeList("hiddenQuickControls", value.hiddenQuickControls);
    writeList("leftOrder", value.leftOrder);
    writeList("rightOrder", value.rightOrder);
    writeList("metricOrder", value.metricOrder);
    text << '}';
    return text.str();
}
}
