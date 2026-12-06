#include "app/app.h"

#include "app/shell/shell_icon_request.h"
#include "common/constants.h"
#include "common/l10n.h"
#include "dock/dock_tray_rules.h"
#include "dock/dock_tray_targets.h"
#include "platform/runtime_module_policy.h"
#include "system/tray/tray_service.h"
#include "ui/input/private_pointer.h"
#include "ui/input/text_input_state.h"
#include "ui/menu/menu_fluent_glyphs.h"

#include <algorithm>
#include <shlwapi.h>
#include <type_traits>

namespace
{
namespace rules = snowdesktop::dock_tray;
namespace tray = snowdesktop::tray;
namespace menu = snowdesktop::modern_menu;

constexpr UINT kLaunchCommand = 1;
constexpr UINT kFirstAccount = 2;
constexpr UINT kAccountContext = 0x40000000;
constexpr size_t kMaxAccountLabelLength = 160;

struct DeleteBitmap
{
    void operator()(HBITMAP bitmap) const { DeleteObject(bitmap); }
};
using TrayMenuBitmap = std::unique_ptr<std::remove_pointer_t<HBITMAP>, DeleteBitmap>;

TrayMenuBitmap TrayBitmap(const tray::Icon& icon)
{
    if (!icon.width || !icon.height || icon.width > 64 || icon.height > 64 ||
        icon.pixels.size() != static_cast<size_t>(icon.width) * icon.height) return {};
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = static_cast<LONG>(icon.width);
    info.bmiHeader.biHeight = -static_cast<LONG>(icon.height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* pixels = nullptr;
    TrayMenuBitmap bitmap(CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0));
    if (!bitmap || !pixels) return {};
    std::copy(icon.pixels.begin(), icon.pixels.end(), static_cast<std::uint32_t*>(pixels));
    return bitmap;
}

std::wstring AccountLabel(const tray::Icon& target, const std::wstring& fallback)
{
    const auto& text = target.tip.empty() ? fallback : target.tip;
    // Normalize source line endings and tabs before laying out the menu label.
    std::wstring label;
    for (wchar_t character : text)
    {
        if (character == L'\r' || character == L'\n' || character == L'\t')
        {
            if (!label.empty() && label.back() != L' ') label += L' ';
        }
        else label += character;
    }
    if (label.empty()) label = fallback;
    if (label.size() > kMaxAccountLabelLength)
    {
        label.resize(snowdesktop::text_input::SnapBoundary(label, kMaxAccountLabelLength - 1));
        label += L'\u2026';
    }
    return label;
}

std::wstring NativeMenuLabel(std::wstring_view label)
{
    std::wstring escaped;
    for (const auto character : label)
    {
        if (character == L'&') escaped += L'&';
        escaped += character;
    }
    return escaped;
}

menu::RootPlacement PlacementBesideDock(DockPosition position)
{
    switch (position)
    {
    case DockPosition::Top: return menu::RootPlacement::BelowAnchorRect;
    case DockPosition::Left: return menu::RootPlacement::RightOfAnchorRect;
    case DockPosition::Right: return menu::RootPlacement::LeftOfAnchorRect;
    default: return menu::RootPlacement::AboveAnchorRect;
    }
}

POINT Center(const RECT& rect)
{
    return {rect.left + (rect.right - rect.left) / 2, rect.top + (rect.bottom - rect.top) / 2};
}
}

std::shared_ptr<tray::Service> DesktopApp::EnsureDockTrayService()
{
    if (!dockTrayService_ && statusBar_) dockTrayService_ = statusBar_->Tray();
    if (!dockTrayService_) dockTrayService_ = std::make_shared<tray::Service>();
    if (statusBar_) statusBar_->SetSharedTray(dockTrayService_);
    return dockTrayService_;
}

size_t DesktopApp::DockTrayTargetCount(size_t itemIndex)
{
    if (!dockTrayService_ || itemIndex >= items_.size() ||
        GetDockWindowVisualState(itemIndex) != DockWindowVisualState::Closed) return 0;
    const auto identity = ResolveDockAppIdentity(itemIndex);
    return rules::CollectTargets(dockTrayService_->Current(), dockSettings_.trayApplications,
        identity.executablePath, identity.validatedPayloadPaths).size();
}

bool DesktopApp::IsDockCollectionPopup() const
{
    if (!popupAnchoredToDock_ || dockFolderPopupOpen_ || !IsCollectionPopupInteractive()) return false;
    const auto type = GetOpenPopupWidget()->type;
    return type == DesktopWidgetType::Collection || type == DesktopWidgetType::CollectionGroup;
}

bool DesktopApp::IsDockCollectionLaunchSource(std::uint32_t generation) const
{
    return (IsDockCollectionPopup() && generation == floatingPopupMouseHookGeneration_) ||
        dockCollectionMouseLeaveGeneration_ == generation;
}

bool DesktopApp::TryActivateDockCollectionTray(size_t itemIndex, POINT point, bool closeAfterLaunch,
    std::optional<std::uint32_t> collectionGeneration)
{
    const auto generation = collectionGeneration.value_or(floatingPopupMouseHookGeneration_);
    if (!IsDockCollectionLaunchSource(generation) || itemIndex >= items_.size() || !dockTrayService_ ||
        !generalSettings_.dockEnabled || exitRequested_) return false;
    const auto& item = items_[itemIndex];
    const auto* extension = PathFindExtensionW(item.parsingName.c_str());
    if (!item.desktopIconClsid.empty() || !extension ||
        (_wcsicmp(extension, L".exe") != 0 && _wcsicmp(extension, L".lnk") != 0)) return false;

    const auto key = DockItemWindowKey(item);
    const auto path = item.parsingName;
    const auto sourceKey = snowdesktop::dock_refresh_cache::SourceKey(key, path);
    const auto stamp = snowdesktop::shell_icon_request::Stamp(item);
    const POINT screenPoint{point.x + virtualLeft_, point.y + virtualTop_};
    const auto lookup = dockAppIdentityCache_.Read(sourceKey, stamp);
    if (lookup.value && lookup.sameSourceVersion)
        return TryActivateDockTray(*lookup.value, itemIndex, {}, screenPoint, closeAfterLaunch, generation);
    const auto snapshot = dockTrayService_->Current();
    // A path rule can name the launcher while the icon belongs to its payload.
    const bool mayMatchPayload = std::ranges::any_of(dockSettings_.trayApplications, [](const auto& rule) {
        return rule.enabled && rule.matchPath;
    });
    if (!snapshot.connected || std::ranges::none_of(snapshot.icons, [&](const auto& icon) {
        const auto* rule = rules::FindRule(dockSettings_.trayApplications, icon.application);
        return (mayMatchPayload || (rule && rule->enabled)) &&
            !(icon.state & NIS_HIDDEN) && icon.callback && icon.identity.window && icon.identity.process;
    })) return false;

    const auto interaction = selectionController_.InteractionRevision();
    return dockIdentityWork_.Submit(L"dock-tray-collection:" + std::to_wstring(generation) + L":" +
        std::to_wstring(interaction) + L":" + sourceKey,
        [path] { return ReadDockAppIdentity(path); },
        [this, key, path, stamp, sourceKey, ticket = lookup.ticket, generation, interaction, screenPoint, closeAfterLaunch]
        (DockAppIdentity identity) {
            const size_t index = FindItemIndexByKey(key);
            if (index >= items_.size() || items_[index].parsingName != path ||
                snowdesktop::shell_icon_request::Stamp(items_[index]) != stamp) return;
            const bool identityCurrent = dockAppIdentityCache_.Publish(sourceKey, ticket, identity);
            if (exitRequested_ || !IsDockCollectionLaunchSource(generation) ||
                interaction != selectionController_.InteractionRevision() || HasActiveContextMenuSession()) return;
            // Refresh can retire the identity cache independently of this
            // launch request. The current item still has a normal Shell open.
            if (identityCurrent && TryActivateDockTray(identity, index, {}, screenPoint, closeAfterLaunch, generation))
                return;
            if (LaunchDesktopItem(index) && closeAfterLaunch &&
                IsDockCollectionPopup() && generation == floatingPopupMouseHookGeneration_)
            {
                ClearSelection();
                CloseCollectionPopup();
            }
        }, hwnd_, kBackgroundShellReadyMessage);
}

tray::ActivationDelivery DesktopApp::ActivateDockTrayTarget(const tray::Icon& target, const DockAppIdentity& identity,
    size_t itemIndex, RECT anchor, bool context, bool animateDockLaunch)
{
    const auto service = dockTrayService_;
    if (exitRequested_ || !generalSettings_.dockEnabled || !service ||
        !rules::IsCurrentTarget(service->Current(), target)) return tray::ActivationDelivery::None;
    const auto* current = rules::TargetRule(dockSettings_.trayApplications, identity.executablePath,
        target.application, identity.validatedPayloadPaths);
    if (!current || !current->enabled) return tray::ActivationDelivery::None;
    const POINT point = Center(anchor);
    if (context)
    {
        const HWND owner = ShellLaunchOwnerHwnd();
        if (!service->Activate(target.key, tray::Activation::RightDown, point, {owner, owner}, anchor, target.identity))
            return tray::ActivationDelivery::None;
        return service->Activate(target.key, tray::Activation::RightUp, point, {owner, owner}, anchor, target.identity)
            ? tray::ActivationDelivery::Complete : tray::ActivationDelivery::Partial;
    }
    const auto delivery = service->ActivatePrimary(target.key, current->doubleClick, point, {}, anchor, target.identity);
    if (delivery == tray::ActivationDelivery::Complete)
    {
        if (animateDockLaunch) StartDockLaunchBounce(itemIndex);
        RecordDockItemUsage(itemIndex);
    }
    return delivery;
}

bool DesktopApp::TryActivateDockTray(const DockAppIdentity& identity, size_t itemIndex,
    std::optional<RECT> dockAnchor, std::optional<POINT> collectionPoint, bool closeCollectionAfterLaunch,
    std::optional<std::uint32_t> collectionGeneration)
{
    const bool directDockItem = !collectionPoint;
    const auto generation = collectionGeneration.value_or(floatingPopupMouseHookGeneration_);
    const auto* rule = rules::FindRule(dockSettings_.trayApplications, identity.executablePath);
    if (itemIndex >= items_.size() || !generalSettings_.dockEnabled || exitRequested_ || !rule || !rule->enabled ||
        !snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Tray)) return false;
    if (directDockItem && GetDockWindowVisualState(itemIndex) != DockWindowVisualState::Closed)
        return false;
    if (IsDockAppClosePending(identity)) return true;
    const auto service = EnsureDockTrayService();
    const auto snapshot = service->Current();
    const auto targets = rules::CollectTargets(snapshot, dockSettings_.trayApplications,
        identity.executablePath, identity.validatedPayloadPaths);
    if (targets.empty()) return false;

    RECT anchor = dockAnchor.value_or(RECT{});
    DockContainer* dock = nullptr;
    if (directDockItem)
    {
        const POINT anchorCenter = Center(anchor);
        const POINT sourcePoint = !IsRectEmpty(&anchor)
            ? POINT{anchorCenter.x - virtualLeft_, anchorCenter.y - virtualTop_} : lastMousePoint_;
        dock = GetDockContainerAtPoint(sourcePoint);
        if (IsRectEmpty(&anchor) && dock)
        {
            RECT bounds{};
            if (auto* entry = dock->EntryAtPoint(sourcePoint)) bounds = entry->GetBounds();
            else if (auto* frequent = dock->FrequentItemAtPoint(sourcePoint)) bounds = frequent->GetBounds();
            if (!IsRectEmpty(&bounds))
            {
                anchor = dock->GetElementVisualRect(bounds, sourcePoint);
                OffsetRect(&anchor, virtualLeft_, virtualTop_);
            }
        }
        DismissDockWindowPreviewUntilLeave();
    }
    const bool hasDockAnchor = directDockItem && !IsRectEmpty(&anchor);
    if (IsRectEmpty(&anchor))
    {
        POINT point{};
        if (collectionPoint) point = *collectionPoint;
        else snowdesktop::private_pointer::CursorPosition(&point);
        anchor = {point.x, point.y, point.x + 1, point.y + 1};
    }
    const auto closeAfterLaunch = [&](bool accepted) {
        if (accepted && closeCollectionAfterLaunch && IsDockCollectionPopup() &&
            generation == floatingPopupMouseHookGeneration_)
        {
            ClearSelection();
            CloseCollectionPopup();
        }
    };
    if (targets.size() == 1)
    {
        const auto delivery = ActivateDockTrayTarget(targets.front(), identity, itemIndex, anchor, false, directDockItem);
        closeAfterLaunch(delivery == tray::ActivationDelivery::Complete);
        return delivery != tray::ActivationDelivery::None;
    }

    const auto itemKey = DockItemWindowKey(items_[itemIndex]);
    const auto launchPath = items_[itemIndex].parsingName;
    const auto stamp = snowdesktop::shell_icon_request::Stamp(items_[itemIndex]);
    const auto fallback = items_[itemIndex].name.empty() ? rules::ExecutableName(identity.executablePath) : items_[itemIndex].name;

    const POINT point = Center(anchor);
    const HMENU accountMenu = CreatePopupMenu();
    if (!accountMenu) return false;
    DismissActiveContextMenuForPopupTransition();
    CancelPopupHover(true);
    PrepareMenuIconsForPoint(point);
    std::vector<TrayMenuBitmap> bitmaps;
    bitmaps.reserve(targets.size());
    for (size_t index = 0; index < targets.size(); ++index)
    {
        const auto& target = targets[index];
        const UINT command = kFirstAccount + static_cast<UINT>(index);
        const auto label = NativeMenuLabel(AccountLabel(target, fallback));
        if (!AppendMenuW(accountMenu, MF_STRING, command, label.c_str())) continue;
        bitmaps.push_back(TrayBitmap(target));
        if (bitmaps.back())
        {
            MENUITEMINFOW image{sizeof(image)};
            image.fMask = MIIM_BITMAP;
            image.hbmpItem = bitmaps.back().get();
            SetMenuItemInfoW(accountMenu, command, FALSE, &image);
        }
    }
    AppendMenuW(accountMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(accountMenu, MF_STRING, kLaunchCommand, _LW("settings.dock.trayLaunch"));
    SetMenuItemIcon(accountMenu, kLaunchCommand, snowdesktop::menu_fluent_glyphs::kNewItem,
        MenuIconFont::FluentRegular);
    service->RefreshNativeTooltips();

    const auto placement = hasDockAnchor
        ? PlacementBesideDock(dock ? dock->Position() :
            DockLayoutForMonitor(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST)).position)
        : menu::RootPlacement::Default;
    RECT contextAnchor{};
    const UINT command = ShowModernMenu(accountMenu, point, hwnd_, [&](menu::Options& options) {
        options.rootPlacement = placement;
        options.anchorRect = anchor;
        options.centerOnAnchorRect = hasDockAnchor;
        options.requirePrimaryPress = true;
        options.wrappedRootLabels = menu::Options::WrappedLabels{360, 3};
        options.secondaryCommand = [&](UINT selected, RECT bounds) -> UINT {
            if (selected < kFirstAccount) return 0;
            contextAnchor = bounds;
            return selected | kAccountContext;
        };
        // Refresh the text in place, keeping each command tied to its original
        // icon identity even if Explorer adds, removes or reorders tray icons.
        options.pollItems = [&, revision = snapshot.revision, nextCheck = ULONGLONG{}]
            (const std::vector<menu::Item>& items, bool canApply) mutable -> std::optional<std::vector<menu::Item>> {
            const auto now = GetTickCount64();
            if (!canApply || now < nextCheck) return {};
            nextCheck = now + 120;
            const auto updated = service->Current();
            if (updated.revision == revision) return {};
            revision = updated.revision;
            const auto currentTargets = rules::CollectTargets(updated, dockSettings_.trayApplications,
                identity.executablePath, identity.validatedPayloadPaths);
            auto rows = items;
            for (auto& row : rows)
            {
                if (row.command < kFirstAccount || row.command - kFirstAccount >= targets.size()) continue;
                const auto& original = targets[row.command - kFirstAccount];
                const auto current = std::ranges::find_if(currentTargets, [&](const auto& target) {
                    return target.key == original.key && tray::SameFocusIdentity(target.identity, original.identity);
                });
                row.enabled = current != currentTargets.end();
                if (row.enabled) row.label = AccountLabel(*current, fallback);
            }
            if (rows == items) return {};
            return rows;
        };
        options.pollItemsFinished = [] { return false; };
    });
    DestroyMenu(accountMenu);
    ClearMenuIcons();

    if (!command || exitRequested_ || (!directDockItem && !IsDockCollectionLaunchSource(generation))) return true;
    const size_t currentItem = FindItemIndexByKey(itemKey);
    if (currentItem >= items_.size() || items_[currentItem].parsingName != launchPath ||
        snowdesktop::shell_icon_request::Stamp(items_[currentItem]) != stamp) return true;
    if (command == kLaunchCommand)
    {
        closeAfterLaunch(LaunchDesktopItem(currentItem, directDockItem, false));
        return true;
    }
    const bool context = (command & kAccountContext) != 0;
    const UINT selected = command & ~kAccountContext;
    if (selected < kFirstAccount || selected - kFirstAccount >= targets.size()) return true;
    if (!context && directDockItem && GetDockWindowVisualState(currentItem) != DockWindowVisualState::Closed)
        ActivateOrToggleDockItem(currentItem);
    else
    {
        const auto delivery = ActivateDockTrayTarget(targets[selected - kFirstAccount], identity,
            currentItem, context ? contextAnchor : anchor, context, directDockItem);
        if (!context)
        {
            const bool accepted = delivery == tray::ActivationDelivery::None
                ? LaunchDesktopItem(currentItem, directDockItem, false)
                : delivery == tray::ActivationDelivery::Complete;
            closeAfterLaunch(accepted);
        }
    }
    return true;
}
