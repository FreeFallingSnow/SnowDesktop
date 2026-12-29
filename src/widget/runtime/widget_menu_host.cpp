#include "widget/storage/widget_storage_runtime.h"
#include "widget/runtime/widget_engine.h"
#include "platform/application_version.h"
#include "widget/runtime/widget_lua_binding_context.h"
#include "widget/view/widget_render_host_context.h"
#include "widget/view/widget_surface_host.h"
#include "widget/view/widget_host_input_support.h"
#include "widget/preview/widget_preview_context.h"
#include "common/utils.h"
#include "common/l10n.h"
#include "widget/runtime/widget_menu_catalogue.h"
#include "widget/packages/widget_package_host.h"
#include "widget/packages/widget_package_manager.h"
#include "widget/packages/widget_script_manifest.h"
#include "widget/data/widget_resource_lua.h"
#include "widget/api/widget_api_registry.h"
#include "widget/view/widget_interaction_lua_value.h"
#include "diagnostics/performance_trace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

using snowdesktop::widget_runtime::TestResourceHandle;
using snowdesktop::widget_runtime::LuaResourceType;
using snowdesktop::widget_runtime::PushInteractionValue;
using snowdesktop::widget_runtime::GetWidgetPackageManager;

static bool PushProtectedMenuField(lua_State* state, int tableIndex,
    const char* field, std::chrono::steady_clock::time_point deadline,
    std::string& error)
{
    // Menu descriptors are user-owned tables. Preserve __index/string
    // conversion semantics, but keep their errors and execution budget inside
    // Lua while native item/vector owners remain on the calling C++ stack.
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    if (remaining.count() <= 0)
    {
        error = "Widget menu descriptor execution quota exceeded";
        return false;
    }
    struct FieldArguments
    {
        const char* name;
        std::chrono::milliseconds remaining;
    } arguments{field, remaining};
    return snowdesktop::lua_runtime::ProtectedHostCall(state,
        +[](lua_State* inner) {
            const auto* input = static_cast<FieldArguments*>(lua_touserdata(inner, 1));
            lua_pushcfunction(inner, +[](lua_State* fieldState) {
                const auto* fieldInput = static_cast<FieldArguments*>(lua_touserdata(fieldState, 2));
                lua_getfield(fieldState, 1, fieldInput->name);
                if (lua_type(fieldState, -1) == LUA_TNUMBER)
                    (void)lua_tolstring(fieldState, -1, nullptr);
                return 1;
            });
            lua_pushvalue(inner, 2);
            lua_pushvalue(inner, 1);
            if (snowdesktop::lua_runtime::ProtectedCall(inner, 2, 1,
                    snowdesktop::lua_runtime::kDefaultInstructionBudget, input->remaining) != LUA_OK)
                return lua_error(inner);
            return 1;
        }, &arguments, 1, error, tableIndex);
}

static bool ReadMenuItemVisibility(lua_State* state, std::string_view surface,
    bool& visible, std::string& error)
{
    if (lua_isnil(state, -1)) return true;
    constexpr std::array<std::string_view, 7> surfaces{
        "desktop", "statusBar", "dock", "panel", "dialog", "popover", "floating"};
    const auto invalid = [&] {
        error = "Widget menu visibleOn must be a dense array of unique surface names";
        return false;
    };
    if (!lua_istable(state, -1)) return invalid();
    const int table = lua_absindex(state, -1);
    const auto length = lua_rawlen(state, table);
    if (length > surfaces.size()) return invalid();

    snowdesktop::lua_runtime::StackGuard stackGuard(state);
    std::size_t count = 0;
    unsigned seen = 0;
    visible = false;
    lua_pushnil(state);
    while (lua_next(state, table))
    {
        if (!lua_isinteger(state, -2) || lua_type(state, -1) != LUA_TSTRING)
            return invalid();
        const auto index = lua_tointeger(state, -2);
        if (index < 1 || index > static_cast<lua_Integer>(length))
            return invalid();
        std::size_t nameLength = 0;
        const char* name = lua_tolstring(state, -1, &nameLength);
        const std::string_view value{name, nameLength};
        const auto found = std::find(surfaces.begin(), surfaces.end(), value);
        if (found == surfaces.end()) return invalid();
        const unsigned bit = 1u << static_cast<unsigned>(found - surfaces.begin());
        if (seen & bit) return invalid();
        seen |= bit;
        visible = visible || value == surface;
        ++count;
        lua_pop(state, 1);
    }
    if (count != length) return invalid();
    return true;
}

std::vector<LuaWidgetMenuItem> WidgetEngine::GetContextMenu(
    const std::wstring& widgetId, int x, int y,
    std::string_view surface, bool componentScopeOnly,
    const LuaWidgetMenuItem* refreshTarget, HMONITOR barMonitor, std::string* collectionItem,
    std::optional<RECT>* collectionItemAnchor)
{
    if (collectionItem) collectionItem->clear();
    if (collectionItemAnchor) collectionItemAnchor->reset();
    std::vector<LuaWidgetMenuItem> result;
    int idx = FindWidget(widgetId);
    if (idx < 0) return result;
    auto& w = widgets_[idx];
    lua_State* state = w.state;
    if (!state) return result;
    const std::string normalizedSurface =
        NormalizeWidgetSurface(surface);
    const bool floating = snowdesktop::widget_runtime::IsFloatingSurface(normalizedSurface);
    const auto layer = w.floating.find(normalizedSurface);
    if (floating && (layer == w.floating.end() || layer->second.window.closing ||
        (refreshTarget && refreshTarget->floatingGeneration != layer->second.window.generation))) return result;
    LuaWidget::BarFrame* barFrame = nullptr;
    if (normalizedSurface == "dock" || normalizedSurface == "statusBar")
    {
        if (refreshTarget) barMonitor = refreshTarget->barMonitor;
        auto& frames = normalizedSurface == "dock" ? w.dockFrames : w.statusBarFrames;
        const auto frame = frames.find(barMonitor);
        if (frame == frames.end()) return result;
        barFrame = &frame->second;
    }

        auto& interactionRegions =
            barFrame ? barFrame->regions : InteractionRegionsForSurface(w, surface);
        std::string targetKey;
        const snowdesktop::widget_runtime::InteractionAction* requestActionPointer;
        if (refreshTarget)
        {
            if (w.runtimeToken != refreshTarget->runtimeToken) return result;
            targetKey = refreshTarget->targetKey;
            const auto* region = interactionRegions.Find(targetKey);
            if (!region || !region->enabled) return result;
            requestActionPointer = interactionRegions.FindAction(targetKey, "contextMenu");
            if (!requestActionPointer || requestActionPointer->id != refreshTarget->bindingId ||
                requestActionPointer->value != refreshTarget->contextValue ||
                (requestActionPointer->contextMenuScope ==
                    snowdesktop::widget_runtime::InteractionAction::ContextMenuScope::Element) !=
                    refreshTarget->elementContext)
                return result;
        }
        else
        {
            requestActionPointer = interactionRegions.ContextMenuActionAt(
                static_cast<float>(x), static_cast<float>(y),
                componentScopeOnly, &targetKey);
        }
        if (!requestActionPointer || targetKey.empty()) return result;
        const auto requestAction = *requestActionPointer;
        WidgetExecutionContextGuard contextGuard(d2dState_, widgetId);
        const WidgetBarSurfaceContext bar = barFrame
            ? WidgetBarSurfaceContext{barMonitor, barFrame->dpi, barFrame->vertical,
                &barFrame->regions, barFrame->contentTheme}
            : WidgetBarSurfaceContext{};
        WidgetSurfaceScope surfaceScope(d2dState_,
            normalizedSurface.c_str(), false, {}, barFrame ? &bar : nullptr);
        snowdesktop::lua_runtime::StackGuard stackGuard(state);
        SetWidgetRectContext(d2dState_, barFrame ? barFrame->bounds : BoundsForSurface(w, surface));
        bool invoked = false;
        std::string error;
        const bool pickMember = collectionItem && !componentScopeOnly && !refreshTarget && surface == "desktop" &&
            w.nativeCollectionAttached && w.manifest.extendsCollection &&
            WidgetDeclaresFeature(w, "collection.renderer.itemMenu");
        struct MenuRequestArguments
        {
            const snowdesktop::widget_runtime::InteractionAction* action;
            const std::string* targetKey;
            std::string_view surface;
            bool pickMember;
            int x, y;
        } arguments{&requestAction, &targetKey, floating ? std::string_view("floating") : surface, pickMember, x, y};
        if (!snowdesktop::lua_runtime::ProtectedHostCall(state,
                +[](lua_State* inner) {
                    const auto& input = *static_cast<MenuRequestArguments*>(lua_touserdata(inner, 1));
                    lua_createtable(inner, 0, 6);
                    lua_pushlstring(inner, input.action->id.data(), input.action->id.size());
                    lua_setfield(inner, -2, "id");
                    PushInteractionValue(inner, input.action->value);
                    lua_setfield(inner, -2, "value");
                    lua_pushlstring(inner, input.targetKey->data(), input.targetKey->size());
                    lua_setfield(inner, -2, "targetKey");
                    lua_pushlstring(inner, input.surface.data(), input.surface.size());
                    lua_setfield(inner, -2, "surface");
                    lua_pushliteral(inner, "pointer");
                    lua_setfield(inner, -2, "source");
                    lua_pushstring(inner, input.action->contextMenuScope ==
                        snowdesktop::widget_runtime::InteractionAction::ContextMenuScope::Component
                            ? "component" : "element");
                    lua_setfield(inner, -2, "scope");
                    if (input.pickMember)
                    {
                        lua_pushinteger(inner, input.x); lua_setfield(inner, -2, "x");
                        lua_pushinteger(inner, input.y); lua_setfield(inner, -2, "y");
                    }
                    return 1;
                }, &arguments, 1, error))
        {
            RuntimeRecordError(widgetId, error);
            return result;
        }
        const auto pushContext = +[](lua_State* lifecycleState) {
            (void)lua_WidgetContext(lifecycleState);
        };
        if (!w.lifecycle.Menu(state, w.ref, pushContext, -1,
                invoked, error))
        {
            if (!error.empty()) RuntimeRecordError(widgetId, error);
            return result;
        }
        if (!invoked) return result;
        if (!lua_istable(state, -1))
        {
            if (!lua_isnil(state, -1))
                RuntimeRecordError(widgetId,
                    "Widget menu callback must return ui.menu(...) or nil");
            return result;
        }

        constexpr std::size_t kMaxMenuDescriptors = 64;
        constexpr int kMaxSubmenuDepth = 3;
        std::unordered_set<std::string> ids;
        std::size_t descriptorCount = 0;
        std::string menuError;
        const auto descriptorDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
        const auto pushField = [&](int index, const char* field) {
            return PushProtectedMenuField(state, index, field, descriptorDeadline, menuError);
        };
        if (pickMember)
        {
            if (!pushField(-1, "collectionItem"))
            {
                RuntimeRecordError(widgetId, menuError);
                return result;
            }
            if (lua_type(state, -1) == LUA_TSTRING)
            {
                size_t length = 0;
                const auto* value = lua_tolstring(state, -1, &length);
                const std::string_view requested(value, length);
                const auto& items = w.collectionPresentation.items;
                const auto item = std::find_if(items.begin(), items.end(),
                    [&](const auto& entry) { return entry.available && entry.reference == requested; });
                if (item == items.end()) return result;
                *collectionItem = item->reference;
                lua_pop(state, 1);
                if (collectionItemAnchor && WidgetDeclaresFeature(w, "collection.renderer.itemMenuAnchor") &&
                    pushField(-1, "collectionItemAnchor") && lua_istable(state, -1) && lua_rawlen(state, -1) == 4)
                {
                    std::array<double, 4> bounds{};
                    for (size_t i = 0; i < bounds.size(); ++i)
                    {
                        lua_rawgeti(state, -1, static_cast<lua_Integer>(i + 1));
                        const bool number = lua_type(state, -1) == LUA_TNUMBER;
                        bounds[i] = lua_tonumber(state, -1);
                        lua_pop(state, 1);
                        if (!number || !std::isfinite(bounds[i]) || std::abs(bounds[i]) > 32768.0) return result;
                    }
                    if (bounds[0] < bounds[2] && bounds[1] < bounds[3])
                        *collectionItemAnchor = RECT{static_cast<LONG>(std::floor(bounds[0])),
                            static_cast<LONG>(std::floor(bounds[1])), static_cast<LONG>(std::ceil(bounds[2])),
                            static_cast<LONG>(std::ceil(bounds[3]))};
                }
                return result;
            }
            lua_pop(state, 1);
        }
        std::function<bool(int, int, std::vector<LuaWidgetMenuItem>&)>
            parseMenuItems;
        parseMenuItems = [&](int tableIndex, int depth,
                             std::vector<LuaWidgetMenuItem>& output) {
            tableIndex = lua_absindex(state, tableIndex);
            const std::size_t count = lua_rawlen(state, tableIndex);
            if (count > kMaxMenuDescriptors - descriptorCount)
            {
                menuError = "Widget menu exceeds the 64 descriptor limit";
                return false;
            }
            for (std::size_t itemIndex = 1; itemIndex <= count; ++itemIndex)
            {
                lua_rawgeti(state, tableIndex,
                    static_cast<lua_Integer>(itemIndex));
                if (!lua_istable(state, -1))
                {
                    menuError = "Widget menu items must be descriptor tables";
                    return false;
                }
                ++descriptorCount;

                bool visible = true;
                if (!pushField(-1, "visibleOn") ||
                    !ReadMenuItemVisibility(state, floating ? std::string_view("floating") : normalizedSurface, visible, menuError))
                    return false;
                lua_pop(state, 1);

                LuaWidgetMenuItem item;
                if (!pushField(-1, "type")) return false;
                item.separator = lua_isstring(state, -1) &&
                    std::strcmp(lua_tostring(state, -1), "separator") == 0;
                lua_pop(state, 1);
                if (item.separator)
                {
                    if (visible && !output.empty() && !output.back().separator)
                        output.push_back(std::move(item));
                    lua_pop(state, 1);
                    continue;
                }

                if (!pushField(-1, "id")) return false;
                if (lua_isstring(state, -1))
                    item.actionId = lua_tostring(state, -1);
                lua_pop(state, 1);
                if (!pushField(-1, "label")) return false;
                if (lua_isstring(state, -1))
                    item.label = lua_tostring(state, -1);
                lua_pop(state, 1);
                if (!pushField(-1, "icon")) return false;
                if (lua_isstring(state, -1))
                    item.icon = lua_tostring(state, -1);
                lua_pop(state, 1);
                if (!pushField(-1, "iconFont")) return false;
                if (lua_isstring(state, -1))
                    item.iconFont = lua_tostring(state, -1);
                lua_pop(state, 1);
                if (!pushField(-1, "image")) return false;
                if (!lua_isnil(state, -1))
                {
                    if (!snowdesktop::lua_runtime::ProtectedHostCall(state,
                            +[](lua_State* inner) {
                                auto* resource = TestResourceHandle(inner, 2);
                                lua_pushlightuserdata(inner, resource);
                                return 1;
                            }, nullptr, 1, menuError, -1)) return false;
                    const auto* handle = static_cast<const snowdesktop::widget_runtime::LuaResourceHandle*>(
                        lua_touserdata(state, -1));
                    lua_pop(state, 1);
                    if (!handle || handle->type != LuaResourceType::Image ||
                        snowdesktop::widget_runtime::
                            IsWidgetRuntimeImageToken(handle->name))
                    {
                        menuError =
                            "Widget menu image must be a package resource.image handle";
                        return false;
                    }
                    item.imageResourceName = handle->name;
                }
                lua_pop(state, 1);
                if (!item.icon.empty() && !item.imageResourceName.empty())
                {
                    menuError =
                        "Widget menu items cannot combine icon and image";
                    return false;
                }
                if (!pushField(-1, "enabled")) return false;
                item.enabled = lua_isnil(state, -1) ||
                    lua_toboolean(state, -1) != 0;
                lua_pop(state, 1);
                if (!pushField(-1, "checked")) return false;
                item.checked = lua_toboolean(state, -1) != 0;
                lua_pop(state, 1);
                if (!pushField(-1, "keepOpen")) return false;
                item.keepOpen = lua_isboolean(state, -1) && lua_toboolean(state, -1);
                lua_pop(state, 1);
                if (item.label.empty() || item.label.size() > 512)
                {
                    menuError =
                        "Widget menu item labels must contain 1..512 UTF-8 bytes";
                    return false;
                }

                if (!pushField(-1, "children")) return false;
                const bool hasChildren = lua_istable(state, -1);
                if (!hasChildren && !lua_isnil(state, -1))
                {
                    menuError = "Widget menu children must be an array table";
                    return false;
                }
                if (hasChildren)
                {
                    if (!item.actionId.empty() || item.keepOpen)
                    {
                        menuError =
                            "Widget submenu parents cannot declare id or keepOpen";
                        return false;
                    }
                    if (depth >= kMaxSubmenuDepth)
                    {
                        menuError = "Widget menu exceeds three submenu levels";
                        return false;
                    }
                    if (lua_rawlen(state, -1) == 0)
                    {
                        menuError = "Widget submenu children cannot be empty";
                        return false;
                    }
                    if (!parseMenuItems(-1, depth + 1, item.children))
                        return false;
                    lua_pop(state, 1);
                }
                else
                {
                    lua_pop(state, 1);
                    if (item.actionId.empty() ||
                        item.actionId.size() > 128 ||
                        !ids.insert(item.actionId).second)
                    {
                        menuError =
                            "Widget menu leaf IDs must be unique and contain 1..128 UTF-8 bytes";
                        return false;
                    }
                    item.elementContext =
                        requestAction.contextMenuScope ==
                        snowdesktop::widget_runtime::InteractionAction::
                            ContextMenuScope::Element;
                    item.targetKey = targetKey;
                    item.bindingId = requestAction.id;
                    item.surface = normalizedSurface;
                    item.contextValue = requestAction.value;
                    item.runtimeToken = w.runtimeToken;
                    if (floating) item.floatingGeneration = layer->second.window.generation;
                    item.barMonitor = barMonitor;
                }
                if (visible && (!hasChildren || !item.children.empty()))
                    output.push_back(std::move(item));
                lua_pop(state, 1);
            }
            if (!output.empty() && output.back().separator) output.pop_back();
            return true;
        };
        if (!parseMenuItems(-1, 0, result))
        {
            result.clear();
            RuntimeRecordError(widgetId, menuError);
        }
        if (snowdesktop::widget_api::ConsumeTransientStateDirty(state))
            RuntimeInvalidateHost(widgetId);
    return result;
}

bool WidgetEngine::InvokeMenu(const std::wstring& widgetId,
    const LuaWidgetMenuItem& menuItem, const LuaWidgetBarPopupAnchor* popupAnchor)
{
    const int index = FindWidget(widgetId);
    if (index < 0) return false;
    auto& widget = widgets_[index];
    LuaWidget::BarFrame* barFrame = nullptr;
    if (snowdesktop::widget_runtime::IsFloatingSurface(menuItem.surface))
    {
        const auto* layer = GetFloating(widgetId, menuItem.surface, menuItem.floatingGeneration);
        if (!layer || layer->window.closing || !layer->window.visible) return false;
    }
    if (menuItem.surface == "dock" || menuItem.surface == "statusBar")
    {
        auto& frames = menuItem.surface == "dock" ? widget.dockFrames : widget.statusBarFrames;
        const auto frame = frames.find(menuItem.barMonitor);
        if (frame == frames.end()) return false;
        barFrame = &frame->second;
    }
    auto& interactionRegions = barFrame
        ? barFrame->regions : InteractionRegionsForSurface(widget, menuItem.surface);
    if (menuItem.actionId.empty() ||
        !snowdesktop::widget_runtime::IsWidgetMenuSelectionCurrent(
            interactionRegions, menuItem.targetKey,
            menuItem.runtimeToken, widget.runtimeToken))
        return false;
    if (menuItem.keepOpen)
    {
        const auto* region = interactionRegions.Find(menuItem.targetKey);
        const auto* action = interactionRegions.FindAction(menuItem.targetKey, "contextMenu");
        if (!region || !region->enabled || !action || action->id != menuItem.bindingId ||
            action->value != menuItem.contextValue ||
            (action->contextMenuScope ==
                snowdesktop::widget_runtime::InteractionAction::ContextMenuScope::Element) !=
                menuItem.elementContext)
            return false;
    }
    snowdesktop::widget_runtime::WidgetTrustedGestureScope gestureScope(
        trustedGestureState_, true);
    WidgetExecutionContextGuard contextGuard(d2dState_, widgetId);
    const WidgetBarSurfaceContext bar = barFrame
        ? WidgetBarSurfaceContext{menuItem.barMonitor, barFrame->dpi, barFrame->vertical,
            &barFrame->regions, barFrame->contentTheme, popupAnchor}
        : WidgetBarSurfaceContext{};
    WidgetSurfaceScope surfaceScope(d2dState_, menuItem.surface.c_str(), false, {},
        barFrame ? &bar : nullptr);
    if (barFrame) SetWidgetRectContext(d2dState_, barFrame->bounds);
    return InvokeLifecycleEvent(widget, "action",
        [&menuItem](lua_State* eventState) {
            lua_pushlstring(eventState, menuItem.actionId.data(),
                menuItem.actionId.size());
            lua_setfield(eventState, -2, "id");
            PushInteractionValue(eventState, menuItem.contextValue);
            lua_setfield(eventState, -2, "value");
            lua_pushlstring(eventState, menuItem.targetKey.data(),
                menuItem.targetKey.size());
            lua_setfield(eventState, -2, "targetKey");
            lua_pushliteral(eventState, "contextMenu");
            lua_setfield(eventState, -2, "source");
            lua_pushlstring(eventState, menuItem.surface.data(),
                menuItem.surface.size());
            lua_setfield(eventState, -2, "surface");
            lua_pushboolean(eventState, 1);
            lua_setfield(eventState, -2, "trustedGesture");
        });
}

namespace
{
using namespace snowdesktop::widget_menu;

// Compatibility-only packages remain resolvable by old layouts and backups.
// Only discovery consults this list. A restored layout unlocks the package.
constexpr std::string_view kClassicMonitor = "7d6803f2-63fd-428d-b947-6e07437ead2a";
constexpr auto kClassicMonitorUsed = "__host.builtinUsed.7d6803f2-63fd-428d-b947-6e07437ead2a";
}

bool WidgetEngine::IsLegacyBuiltinHidden(const snowdesktop::widget::InstalledPackage& package)
{
    return package.builtin && package.manifest.id == kClassicMonitor &&
        !snowdesktop::widget_runtime::ReadStorage().contains(kClassicMonitorUsed);
}

void WidgetEngine::RememberBuiltinUse(const std::wstring& packageId)
{
    using namespace snowdesktop::widget_runtime;
    if (WideToUtf8(packageId) != kClassicMonitor || HasStorageOverlay()) return;
    if (ActiveStorage().try_emplace(kClassicMonitorUsed, "1").second) SaveStorageFile();
}

namespace
{
std::vector<Entry> BuildMenuRows(const snowdesktop::widget::InstalledPackageCatalog& packages,
    const std::string& language)
{
    static thread_local Catalogue catalogue;
    auto rows = catalogue.Build(*packages, language,
        [](const snowdesktop::widget::InstalledPackage& package) {
            const auto manifest = snowdesktop::widget_runtime::ReadWidgetScriptManifest(
                (package.root / Utf8ToWide(package.manifest.entry)).wstring(), package.root);
            return snowdesktop::widget_menu::Metadata{
                Utf8ToWide(package.manifest.id),
                Utf8ToWide(manifest.name),
                Utf8ToWide(manifest.description),
                Utf8ToWide(manifest.publisher),
                snowdesktop::widget::MeetsWidgetMinimumHostVersion(
                    snowdesktop::ApplicationVersion(), manifest.minHostVersion),
                manifest.hasManifest};
        });
    for (const auto& package : *packages)
        if (package.active && WidgetEngine::IsLegacyBuiltinHidden(package))
            std::erase_if(rows, [&](const Entry& entry) { return entry.packageId == Utf8ToWide(package.manifest.id); });
    return rows;
}

std::optional<BarCatalogue::Key> ReadBarKey(const snowdesktop::widget::InstalledPackage& package,
    const BarCatalogue& state)
{
    const auto entry = package.root / Utf8ToWide(package.manifest.entry);
    std::error_code error;
    const auto scriptTime = std::filesystem::last_write_time(entry, error);
    if (error) return {};
    const auto manifestTime = std::filesystem::last_write_time(package.root / L"widget.json", error);
    if (error) return {};
    return BarCatalogue::Key{entry, scriptTime, manifestTime, package.manifest.version,
        package.sha256, state.language, package.development ? state.catalog : nullptr};
}

void PrepareBarRows(BarCatalogue& state, snowdesktop::widget::InstalledPackageCatalog catalog,
    std::string language)
{
    snowdesktop::performance::Scope trace("widget.catalogue", "bar.index.prepare");
    state.pending.clear();
    state.entries.clear();
    state.next = 0;
    state.catalog = std::move(catalog);
    state.language = std::move(language);
    std::unordered_map<std::wstring, const snowdesktop::widget::InstalledPackage*> packages;
    for (const auto& package : *state.catalog)
        if (package.active && package.enabled)
            packages.emplace(Utf8ToWide(package.manifest.id), &package);
    std::erase_if(state.known, [&](const auto& row) { return !packages.contains(row.first); });
    for (auto& entry : BuildMenuRows(state.catalog, state.language))
    {
        const auto package = packages.find(entry.packageId);
        if (package == packages.end()) continue;
        auto key = ReadBarKey(*package->second, state);
        const auto known = state.known.find(entry.packageId);
        if (key && known != state.known.end() && known->second.key == *key)
        {
            const auto& targets = known->second.targets;
            if (targets.dock || targets.status)
                state.entries.push_back({std::move(entry), targets});
        }
        else
            state.pending.push_back({std::move(entry), package->second, std::move(key)});
    }
}
}

snowdesktop::widget_menu::BarCatalogue::~BarCatalogue() = default;

// Menu metadata is shared across the component pickers. The bar picker reads
// the published index while the standalone desktop picker can refresh metadata.
std::vector<snowdesktop::widget_menu::Entry> WidgetEngine::ListAvailableMenuEntries()
{
    std::string refreshError;
    if (!RefreshWidgetPackages(refreshError))
        OutputDebugStringW((L"Widget catalog refresh failed: " +
            Utf8ToWide(refreshError) + L"\n").c_str());
    return BuildMenuRows(SnapshotWidgetPackageCatalog(), Locale::Instance().GetEffectiveLanguage());
}

const std::vector<snowdesktop::widget_menu::BarEntry>& WidgetEngine::BarMenuEntries() const
{
    static const std::vector<snowdesktop::widget_menu::BarEntry> empty;
    return barMenuCatalogue_ ? barMenuCatalogue_->entries : empty;
}

bool WidgetEngine::MaintainBarMenuCatalogue()
{
    using namespace snowdesktop::widget_menu;
    if (previewOnly_ || !d2dContext_ || !dwriteFactory_) return false;
    if (!barMenuCatalogue_) barMenuCatalogue_ = std::make_unique<BarCatalogue>();
    auto& state = *barMenuCatalogue_;
    auto catalog = SnapshotWidgetPackageCatalog();
    auto language = Locale::Instance().GetEffectiveLanguage();
    if (state.catalog != catalog || state.language != language)
        PrepareBarRows(state, std::move(catalog), std::move(language));
    if (state.next >= state.pending.size())
    {
        state.engine.reset();
        return false;
    }

    snowdesktop::performance::Scope trace("widget.catalogue", "bar.index.probe");
    if (!state.engine)
    {
        ComPtr<ID2D1Device> device;
        d2dContext_->GetDevice(&device);
        ComPtr<ID2D1DeviceContext> context;
        if (!device || FAILED(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context))) return false;
        auto engine = std::make_unique<WidgetEngine>();
        if (!engine->InitPreview(context.Get(), dwriteFactory_.Get())) return false;
        state.engine = std::move(engine);
    }
    auto& row = state.pending[state.next++];
    const auto manifest = GetWidgetManifest(row.menu.packageId);
    const std::unordered_map<std::string, std::string> emptyStorage;
    const auto& storage = manifest.previewVariants.empty() ? emptyStorage : manifest.previewVariants.front().storage;
    constexpr auto instance = L"catalog-bar-filter";
    const bool loaded = !manifest.extendsCollection &&
        state.engine->EnsureWidgetPreviewLoaded(instance, row.menu.packageId, storage);
    BarTargets targets;
    if (loaded)
        if (const auto presentation = state.engine->GetBarPresentation(instance))
        {
            targets.dock = presentation->dock;
            if (presentation->statusContent)
                targets.status = snowdesktop::WidgetBarPosition::StatusMixed;
            else if (!presentation->statusGlyph.empty())
                targets.status = snowdesktop::WidgetBarPosition::StatusLeading;
        }
    state.engine->UnloadWidget(instance);
    if (row.key && (loaded || manifest.extendsCollection) && ReadBarKey(*row.package, state) == row.key)
        state.known.insert_or_assign(row.menu.packageId, BarCatalogue::Known{*row.key, targets});
    if (targets.dock || targets.status)
    {
        const auto position = std::ranges::lower_bound(state.entries, row.menu.packageId, {},
            [](const BarEntry& entry) -> const auto& { return entry.menu.packageId; });
        state.entries.insert(position, BarEntry{std::move(row.menu), targets});
    }
    if (state.next < state.pending.size()) return true;
    state.pending.clear();
    state.next = 0;
    state.engine.reset();
    return false;
}
