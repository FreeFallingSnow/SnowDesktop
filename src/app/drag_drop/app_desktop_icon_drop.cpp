#include "app/app.h"
#include "desktop/desktop_namespace_registry.h"
#include "drag_drop/external_drop_content.h"

#include <algorithm>

// Explorer transfers desktop objects as Shell identities. Bind those to the
// actual desktop inventory, never to a GUID parsed from an arbitrary filename.
bool DesktopApp::BeginSystemIconDrop(IDataObject* dataObject, POINT point, DWORD allowed)
{
    if (!dataObject || customDesktopVisible_ || generalSettings_.softwareDesktopEnabled ||
        exitRequested_ || reloading_ || !desktopItemsReady_ || !GetDesktopGrid()) return false;

    std::vector<DesktopItem*> selection;
    bool system = false;
    const bool matched = snowdesktop::external_drop_content::VisitDesktopSelection(
        dataObject, [&](PCIDLIST_ABSOLUTE pidl) {
            const auto it = std::ranges::find_if(items_, [&](const DesktopItem& item) {
                return item.absolutePidl.get() && snowdesktop::IsStandardDesktopIconClsid(item.desktopIconClsid) &&
                    ILIsEqual(pidl, item.absolutePidl.get());
            });
            DesktopItem* item = nullptr;
            if (it != items_.end())
            {
                item = &*it;
                system = true;
            }
            else
            {
                // Preserve mixed selections only when every other member is
                // an existing desktop file. Normal file drops keep their route.
                wchar_t path[32768]{};
                if (!SHGetPathFromIDListEx(pidl, path, static_cast<DWORD>(std::size(path)), GPFIDL_DEFAULT))
                    return false;
                const auto index = FindItemIndexByKey(path);
                if (index >= items_.size() || !items_[index].desktopIconClsid.empty()) return false;
                item = &items_[index];
            }
            if (std::ranges::find(selection, item) != selection.end()) return false;
            selection.push_back(item);
            return true;
        });
    if (!matched || !system) return false;

    if (dragSession_.HasContext()) EndDragSession();
    auto* grid = GetDesktopGrid();
    std::vector<std::shared_ptr<DesktopIcon>> adapters;
    std::vector<Item*> icons;
    for (auto* item : selection)
    {
        adapters.push_back(std::make_shared<DesktopIcon>(item, grid, this));
        icons.push_back(adapters.back().get());
    }
    auto sources = BuildDragSourceList(icons, grid);
    if (sources.entries.size() != icons.size()) return false;
    for (auto& entry : sources.entries) entry.retainedItem = adapters[entry.sourceIndex];
    ExternalDragSummary summary;
    summary.fileCount = static_cast<int>(icons.size());
    summary.allowedEffects = allowed;
    dragDropController_.BeginExternalDrag(summary);
    BeginDragSession(grid, std::move(icons), std::move(sources), point, point);
    dragSession_.SetVisualVisible(false); // Explorer owns the drag image.
    if (hwnd_) SetTimer(hwnd_, kNativeDragHoverRecoveryTimerId, kNativeDragHoverRecoveryIntervalMs, nullptr);
    return true;
}

DWORD DesktopApp::UpdateSystemIconDrop(POINT point, DWORD keys, DWORD allowed, bool commit)
{
    // A layout move is internal. Never report MOVE to the external source:
    // the Shell must not delete, move or materialize any object.
    const DWORD offered = allowed & dragDropController_.ExternalSummary().allowedEffects;
    const DWORD effect = (offered & DROPEFFECT_LINK) ? DROPEFFECT_LINK : offered & DROPEFFECT_COPY;
    if (!effect || !dragSession_.IsActive() || customDesktopVisible_ || generalSettings_.softwareDesktopEnabled)
        return DROPEFFECT_NONE;
    dragSession_.UpdatePoint(point);
    UpdateCollectionPopupDwell(point);
    UpdateCollectionGroupTabDwell(point);
    ResolveCurrentDragTargetAt(point, commit);
    auto* target = dragSession_.TargetContainer();
    const auto region = dragSession_.TargetRegion();
    const bool dock = dynamic_cast<DockContainer*>(target) != nullptr;
    const int mods = dock && region != HitRegion::Handoff && (keys & MK_CONTROL) ? MK_CONTROL : 0;
    dragSession_.UpdateActionFromMods(mods);
    const auto reject = [&] {
        HideDragHintWindow();
        dragSession_.UpdateTarget(nullptr, nullptr, HitRegion::None);
        return DROPEFFECT_NONE;
    };
    if (!target || region == HitRegion::None || region == HitRegion::Blocked) return reject();
    if (region == HitRegion::Handoff)
    {
        auto* slot = dragSession_.TargetSlot();
        auto* entry = slot ? dynamic_cast<DockEntryItem*>(slot->GetItem()) : nullptr;
        if (!dock || !entry || !IsLogicalDockEntryType(entry->GetEntryType())) return reject();
    }
    else if (!dock)
    {
        const auto preview = BuildDropPreviewList(dragSession_.SourceList(), target,
            dragSession_.TargetSlot(), region, mods, point);
        if (preview.targetKind != DropTargetKind::KeyedWidget || !preview.targetWidget ||
            preview.fileBacked || preview.landings.empty()) return reject();
    }
    if (!commit)
    {
        ShowDragHintWindow(point, GetCurrentDragTargetHint(mods, mods ? DROPEFFECT_COPY : DROPEFFECT_MOVE));
        return effect;
    }
    dragDropController_.EndExternalDrag();
    return CommitInternalDragRelease(point, mods, DROPEFFECT_MOVE | DROPEFFECT_COPY)
        ? effect : DROPEFFECT_NONE;
}

bool DesktopApp::CanReturnDesktopIcons(const DragSourceList& sources) const
{
    if (!IsStoredDragSource(sources) || !sources.hasDesktopIcons || sources.HasDesktopWidgetIcons())
        return false;
    bool system = false;
    for (const auto& entry : sources.entries)
    {
        if (entry.kind != DropSourceKind::DesktopIcon || entry.desktopKey.empty()) return false;
        if (snowdesktop::IsStandardDesktopIconClsid(entry.desktopKey)) system = true;
        else if (entry.protectedDesktopIcon || !AreDesktopContentPaths({entry.filePath})) return false;
    }
    return system;
}

bool DesktopApp::ReturnDesktopIcons(const DragSourceList& sources, POINT screenPoint)
{
    std::vector<std::wstring> keys, objects, files;
    for (const auto& entry : sources.entries)
    {
        keys.push_back(entry.desktopKey);
        if (snowdesktop::IsStandardDesktopIconClsid(entry.desktopKey))
            objects.push_back(L"::" + entry.desktopKey);
        else files.push_back(entry.filePath);
        if (entry.fromDock)
            std::erase_if(dockEntries_, [&](const DockEntry& pin) {
                return pin.type == DockEntryType::DesktopItem &&
                    _wcsicmp(pin.reference.c_str(), entry.dockReference.c_str()) == 0;
            });
    }
    RemoveDesktopKeysFromWidgets(keys);
    RequestLayoutSave();
    LayoutItems();
    if (!files.empty()) nativeDesktopDrops_.push_back({std::move(files), screenPoint});
    nextDesktopContentCheck_ = 0;
    ContinueDockContentMigration();
    PlaceNativeDropIcons(std::move(objects), screenPoint);
    return true;
}
