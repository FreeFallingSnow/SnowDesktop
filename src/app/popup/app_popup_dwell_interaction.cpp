#include "ui/input/private_pointer.h"
#include "ui/menu/keyboard_context_menu.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "theme/personalization.h"
#include "common/l10n.h"
#include "diagnostics/diagnostic_log.h"
#include "common/utils.h"
#include "app/dock/persistent_dock_host.h"
#include "app/menus/sort_menu.h"
#include "app/menus/background_menu_order.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "ui/menu/right_click_contract.h"
#include "shell/shell_new_menu.h"
#include "categorized_popup_scope.h"

// Collection/file-group dwell activation and popup tab switching.
namespace
{
// Captured metadata identifies internal sources without dereferencing stale
// items. External source turnover must reset dwell at the OLE Enter boundary;
// hover tracking never extracts IDataObject content to identify a source.
std::wstring DwellSourceIdentity(const DragSourceList& sources, bool external)
{
    std::wstring result = external ? L"external" : L"internal";
    const auto append = [&result](std::wstring_view value) {
        result += L":" + std::to_wstring(value.size()) + L":";
        result.append(value);
    };
    append(sources.originWidgetId);
    append(std::to_wstring(static_cast<int>(sources.SourceSurfaceKind())));
    for (const auto& entry : sources.entries)
    {
        append(std::to_wstring(static_cast<int>(entry.kind)));
        append(entry.widgetId);
        append(ToUpperInvariant(entry.desktopKey));
        append(ToUpperInvariant(entry.filePath));
        append(ToUpperInvariant(entry.dockReference));
    }
    return result;
}

std::wstring GroupTabDwellTargetIdentity(WidgetContainer* view, std::wstring_view tab)
{
    const auto* data = view ? view->GetWidgetData() : nullptr;
    if (!data) return {};
    std::wstring result = std::to_wstring(data->id.size()) + L":" + data->id;
    // Inner category IDs are shared between sources. Their actual target is
    // the current hosted child as well as the parent FileGroup and category.
    if (auto* group = dynamic_cast<FileGroup*>(view); group && tab.starts_with(L"category:"))
    {
        const auto source = group->GetActiveSourceId();
        result += L":" + std::to_wstring(source.size()) + L":" + source;
    }
    return result;
}
}

void DesktopApp::CancelPopupHover(bool suppressUntilLeave)
{
    if (suppressUntilLeave) popupHoverController_.SuppressUntilLeave();
    else popupHoverController_.Reset();
    if (popupHoverTimerArmed_ && hwnd_)
        KillTimer(hwnd_, kPopupHoverTimerId);
    popupHoverTimerArmed_ = false;
}

void DesktopApp::UpdatePopupHover(POINT point, bool allowOpen)
{
    UpdatePopupCloseOnMouseLeave(point);
    if (!personalizationSettings_.popupHoverOpen &&
        !personalizationSettings_.groupTabHoverSwitch &&
        !personalizationSettings_.categoryTabHoverSwitch)
    {
        CancelPopupHover();
        return;
    }
    const HWND dialogOwner = ShellDialogOwnerHwnd();
    if (mouseDown_ || dragSession_.HasContext() ||
        dragDropController_.IsTransportActive() ||
        widgetAction_ != WidgetAction::None || largeIconGesture_ ||
        middleButtonWidgetMove_ || detailColumnResizeActive_ ||
        luaWidgetPanelMouseDown_ || renameController_.IsActive() || snowdesktop::private_pointer::Capture() ||
        HasActiveContextMenuSession() ||
        (dialogOwner && !IsWindowEnabled(dialogOwner)) ||
        ((snowdesktop::private_pointer::AsyncKeyState(VK_LBUTTON) | snowdesktop::private_pointer::AsyncKeyState(VK_RBUTTON) |
            snowdesktop::private_pointer::AsyncKeyState(VK_MBUTTON)) & 0x8000))
    {
        CancelPopupHover(true);
        return;
    }
    if (quickNavigation_->open || !luaWidgetPanelRequest_.widgetId.empty() ||
        IsPointInUsageGuide(point))
    {
        CancelPopupHover();
        return;
    }

    // Timer delivery must use the current native hit surface, not a stored
    // coordinate beneath another window. The dispatcher also samples this,
    // but keep the activation boundary safe for other callers.
    if (allowOpen && !TryGetDesktopHoverPointFromCursor(point))
    {
        CancelPopupHover();
        return;
    }
    const auto armHoverTimer = [this] {
        if (popupHoverController_.Pending() && !popupHoverTimerArmed_ && hwnd_)
            popupHoverTimerArmed_ = SetTimer(hwnd_, kPopupHoverTimerId,
                kPopupHoverPollIntervalMs, nullptr) != 0;
    };
    const auto trackTab = [this, point, allowOpen, &armHoverTimer](
        ScrollingItemWidget* view, bool inPopup) {
        if (!view) return false;
        DesktopWidget* owner = view->GetWidgetData();
        if (!owner) return false;
        DesktopWidget* targetData = owner;
        std::wstring targetId;
        std::wstring activeId = owner->activeCategoryId;
        bool groupTab = false;
        auto* collectionGroup = dynamic_cast<CollectionGroup*>(view);
        auto* fileGroup = dynamic_cast<FileGroup*>(view);
        if (collectionGroup)
        {
            groupTab = true;
            targetId = collectionGroup->CategoryIdAtPoint(point);
            activeId = collectionGroup->GetActiveCollectionId();
        }
        else if (fileGroup)
        {
            targetId = fileGroup->SourceIdAtPoint(point);
            groupTab = !targetId.empty();
            if (groupTab) activeId = fileGroup->GetActiveSourceId();
            else
            {
                auto* source = fileGroup->GetActiveSourceContainer();
                targetData = source ? source->GetWidgetData() : nullptr;
                if (!targetData) return false;
                targetId = fileGroup->CategoryIdAtPoint(point);
                activeId = targetData->activeCategoryId;
            }
        }
        else if (owner->type == DesktopWidgetType::FileCategories ||
            owner->type == DesktopWidgetType::FolderMapping)
            targetId = view->CategoryIdAtPoint(point);
        if (targetId.empty() || targetId == activeId ||
            !(groupTab ? personalizationSettings_.groupTabHoverSwitch :
                personalizationSettings_.categoryTabHoverSwitch))
            return false;
        if (groupTab && std::find(owner->childWidgetIds.begin(),
                owner->childWidgetIds.end(), targetId) == owner->childWidgetIds.end())
            return false;

        // Only IDs, never labels or pointers, survive between samples. Include
        // the parent/source and active member so rebuilding a group or changing
        // its source cannot spend another tab's accumulated dwell time.
        std::wstring token = groupTab ? L"group-tab" : L"category-tab";
        const auto appendId = [&token](const std::wstring& id) {
            token += L":" + std::to_wstring(id.size()) + L":" + id;
        };
        appendId(owner->id);
        appendId(targetData->id);
        appendId(owner->gridCell.pageId);
        appendId(owner->activeCategoryId);
        appendId(activeId);
        appendId(targetId);
        token += L":" + std::to_wstring(pageMutationRevision_) +
            L":" + std::to_wstring(pageOffset_) + (inPopup ? L":popup:" : L":desktop:") +
            std::to_wstring(inPopup ? floatingPopupMouseHookGeneration_ : 0);
        const DWORD now = GetTickCount();
        const DWORD delayMs = static_cast<DWORD>(NormalizeTabHoverDelayMs(
            personalizationSettings_.tabHoverDelayMs));
        popupHoverController_.Track(token, now);
        if (!allowOpen || !popupHoverController_.Consume(now, delayMs))
        {
            armHoverTimer();
            return true;
        }
        CancelPopupHover(true);
        targetData->activeCategoryId = targetId;
        targetData->scrollOffset = 0;
        owner->scrollOffset = 0;
        if (collectionGroup) collectionGroup->InvalidateFilterCache();
        else if (fileGroup) fileGroup->InvalidateHostedView();
        else if (auto* categories = dynamic_cast<FileCategories*>(view))
            categories->InvalidateCategoryCache();
        else if (auto* folder = dynamic_cast<FolderMapping*>(view))
            folder->InvalidateFilterCache();
        else view->InvalidateSlots();
        if (inPopup)
        {
            popupScrollOffset_ = 0;
            ResetCollectionPopupAnimationCache();
        }
        RequestLayoutSave();
        InvalidateRect(hwnd_, nullptr, FALSE);
        PresentDesktopPointerUpdate();
        InvalidateFloatingDockWindow(true);
        return true;
    };
    if (IsPointOccludedByOpenPopup(point))
    {
        if (IsCollectionPopupInteractive())
        {
            const auto* widget = GetOpenPopupWidget();
            auto* view = GetCategorizedPopupView();
            if (widget && view)
            {
                CategorizedPopupScope scope(view,
                    GetCategorizedPopupFrame(GetCollectionPopupRect(*widget)));
                if (trackTab(view, true)) return;
            }
        }
        CancelPopupHover();
        return; // Popup surfaces always occlude desktop tabs and openers.
    }

    // Keep stable source identities across model rebuilds; indices are resolved
    // again for every sample, including timer delivery. Different monitors must
    // complete their own dwell even when displaying the same Dock entry.
    std::wstring token;
    size_t widgetIndex = static_cast<size_t>(-1);
    size_t folderIndex = static_cast<size_t>(-1);
    const auto widgetPopupOpen = [this](size_t index) {
        if (index >= widgets_.size()) return false;
        const auto& widget = widgets_[index];
        return widget.type == DesktopWidgetType::FolderMapping
            ? dockFolderPopupOpen_ && dockFolderPopupMappingWidgetId_ == widget.id
            : !dockFolderPopupOpen_ && popupWidgetIndex_ == index;
    };
    bool alreadyOpen = false;
    if (DockContainer* dock = GetDockContainerAtPoint(point))
    {
        DockEntryItem* item = dock->ContainsInteractivePoint(point)
            ? dock->EntryAtPoint(point) : nullptr;
        if (personalizationSettings_.popupHoverOpen &&
            item && item->GetEntryIndex() < dockEntries_.size())
        {
            const size_t index = item->GetEntryIndex();
            const DockEntry& entry = dockEntries_[index];
            PersistentDockHost* host = FindPersistentDockHost(dock);
            const std::wstring source = std::to_wstring(static_cast<int>(entry.type)) +
                L":" + ToUpperInvariant(entry.reference);
            if (IsLogicalDockEntryType(entry.type))
            {
                widgetIndex = FindWidgetIndexById(entry.reference);
                alreadyOpen = widgetPopupOpen(widgetIndex);
            }
            else if (IsFolderDockEntry(entry))
            {
                folderIndex = index;
                alreadyOpen = dockFolderPopupOpen_ && dockFolderPopupSourceId_ == source;
            }
            if (widgetIndex < widgets_.size() || folderIndex < dockEntries_.size())
            {
                token = L"dock:" + std::to_wstring(
                    reinterpret_cast<std::uintptr_t>(host ? host->hwnd : hwnd_)) +
                    L":" + source;
                alreadyOpen = alreadyOpen && collectionPopupDockHost_ == host;
            }
        }
    }
    else if (HitTestStandaloneWidgetIndex(point) >= widgets_.size())
    {
        for (auto it = containers_.rbegin(); it != containers_.rend(); ++it)
        {
            if (desktopIconsHidden_ && !IsRetainedContainer(it->get())) continue;
            auto* container = dynamic_cast<WidgetContainer*>(it->get());
            if (!container) continue;
            const WidgetHit hit = container->HitTestWidget(point);
            if (hit == WidgetHit::None) continue;
            if ((hit == WidgetHit::CategoryTab || hit == WidgetHit::SourceTab) &&
                trackTab(dynamic_cast<ScrollingItemWidget*>(container), false)) return;
            const DesktopWidget* widget = container->GetWidgetData();
            // Single-cell native widgets share the collection expand hit with click handling.
            if (personalizationSettings_.popupHoverOpen && widget &&
                hit == WidgetHit::CollectionOpenBtn)
            {
                widgetIndex = FindWidgetIndexById(widget->id);
                if (widgetIndex < widgets_.size())
                {
                    token = L"widget:" + widget->id;
                    alreadyOpen = widgetPopupOpen(widgetIndex) && !popupAnchoredToDock_;
                }
            }
            break; // Never hover-open a widget through another component.
        }
    }
    const DWORD now = GetTickCount();
    popupHoverController_.Track(token, now);
    if (token.empty())
    {
        CancelPopupHover();
        return;
    }
    if (alreadyOpen && IsCollectionPopupInteractive())
    {
        CancelPopupHover(true);
        return;
    }
    const DWORD delayMs = static_cast<DWORD>(NormalizePopupHoverDelayMs(
        personalizationSettings_.popupHoverDelayMs));
    if (allowOpen && popupHoverController_.IsReady(now, delayMs))
    {
        snowdesktop::popup_animation_rules::OpenAfterClose(
            popupAnimation_, IsCollectionPopupHostedByFloatingWindow(),
            [this] {
                pendingCollectionPopupOpen_.reset();
                BeginCollectionPopupClose(false);
            },
            [this, now, delayMs, folderIndex, widgetIndex, point] {
                if (!popupHoverController_.Consume(now, delayMs)) return;
                CancelPopupHover(true);
                HideDockWindowPreview();
                if (folderIndex < dockEntries_.size()) OpenDockFolderPopupAt(folderIndex, point);
                else if (widgetIndex < widgets_.size()) OpenCollectionPopupAt(widgetIndex, point);
                PresentDesktopPointerUpdate();
                InvalidateFloatingDockWindow(true);
            });
        return;
    }
    armHoverTimer();
}

void DesktopApp::TraceCollectionPopupDwell(
    const wchar_t* stage, const wchar_t* hit,
    POINT point, size_t candidate)
{
    (void)stage;
    (void)hit;
    (void)point;
    (void)candidate;

    // The target drag paths have now been verified on the desktop. Keep the
    // diagnostic body available for a future investigation, but do not pay
    // its formatting or file-I/O cost during normal collection dwell.
#if 0
    if (!dragSession_.IsActive() &&
        !dragDropController_.IsTransportActive() &&
        popupDwellController_.IsIdle())
        return;

    const DragSourceList& sourceList =
        dragSession_.SourceList();
    const wchar_t* transport =
        dragDropController_.IsSelfDragActive()
        ? L"self-ole"
        : dragDropController_.IsExternalDragActive()
            ? L"external-ole" : L"native";
    wchar_t signature[768]{};
    swprintf_s(
        signature,
        L"stage=%ls transport=%ls active=%d entries=%llu desktop=%d folder=%d external=%d widget=%d collectionGroup=%d fileGroup=%d suppressed=%d hit=%ls candidate=%llu armed=%d observed=%d popup=%llu",
        stage, transport,
        dragSession_.IsActive() ? 1 : 0,
        static_cast<unsigned long long>(
            sourceList.entries.size()),
        sourceList.hasDesktopIcons ? 1 : 0,
        sourceList.hasFolderEntries ? 1 : 0,
        sourceList.hasExternalFiles ? 1 : 0,
        sourceList.hasWidgets ? 1 : 0,
        sourceList.hasCollectionGroupEntries ? 1 : 0,
        sourceList.hasFileGroupEntries ? 1 : 0,
        SuppressDesktopWidgetDragTargets() ? 1 : 0,
        hit,
        static_cast<unsigned long long>(candidate),
        collectionPopupDwellTimerArmed_ ? 1 : 0,
        collectionPopupDwellTimerObserved_ ? 1 : 0,
        static_cast<unsigned long long>(popupWidgetIndex_));

    const DWORD now = GetTickCount();
    if (collectionPopupDwellTraceSignature_ == signature &&
        now - collectionPopupDwellTraceTick_ < 1000)
        return;
    collectionPopupDwellTraceSignature_ = signature;
    collectionPopupDwellTraceTick_ = now;

    wchar_t message[896]{};
    swprintf_s(
        message,
        L"Collection dwell trace: %ls point=(%ld,%ld) mouseDown=%d capture=%p",
        signature, point.x, point.y,
        mouseDown_ ? 1 : 0, snowdesktop::private_pointer::Capture());
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Menus, message);
#endif
}

bool DesktopApp::CanCurrentDragUseCollectionPopup() const
{
    const DragSourceList& sourceList =
        dragSession_.SourceList();
    return snowdesktop::dock_drop_rules::
        CanUseCollectionPopup(
            dragSession_.IsActive(),
            dragDropController_.IsExternalDragActive(),
            sourceList.Empty(),
            sourceList.hasWidgets,
            sourceList.hasCollectionGroupEntries,
            sourceList.hasFileGroupEntries);
}

void DesktopApp::EnsureCollectionPopupDwellTimerArmed()
{
    if (collectionPopupDwellTimerArmed_ ||
        !hwnd_ || !IsWindow(hwnd_))
        return;
#if 0
    collectionPopupDwellTimerObserved_ = false;
#endif
    collectionPopupDwellTimerArmed_ =
        SetTimer(
            hwnd_, kCollectionPopupDwellTimerId,
            kCollectionPopupDwellIntervalMs, nullptr) != 0;
#if 0
    TraceCollectionPopupDwell(
        collectionPopupDwellTimerArmed_
            ? L"timer-armed" : L"timer-arm-failed",
        L"candidate", lastMousePoint_,
        popupDwellController_.Candidate());
#endif
}

void DesktopApp::CancelCollectionPopupDwell()
{
    if (!collectionPopupDwellTimerArmed_ &&
        popupDwellController_.IsIdle() &&
        collectionPopupDwellWidgetId_.empty() && collectionPopupDwellSourceIdentity_.empty())
        return;
    popupDwellController_.Reset();
    collectionPopupDwellWidgetId_.clear();
    collectionPopupDwellSourceIdentity_.clear();
    const bool wasArmed = collectionPopupDwellTimerArmed_;
    collectionPopupDwellTimerArmed_ = false;
#if 0
    collectionPopupDwellTimerObserved_ = false;
#endif
    if (wasArmed && hwnd_ && IsWindow(hwnd_))
        KillTimer(hwnd_, kCollectionPopupDwellTimerId);
}

void DesktopApp::EnsureCollectionGroupTabDwellTimerArmed()
{
    if (collectionGroupTabDwellTimerArmed_ ||
        !hwnd_ || !IsWindow(hwnd_))
        return;
    collectionGroupTabDwellTimerArmed_ =
        SetTimer(
            hwnd_, kCollectionGroupTabDwellTimerId,
            kCollectionGroupTabDwellIntervalMs, nullptr) != 0;
}

void DesktopApp::CancelCollectionGroupTabDwell()
{
    if (!collectionGroupTabDwellTimerArmed_ &&
        collectionGroupTabDwellWidgetIndex_ ==
            static_cast<size_t>(-1) &&
        collectionGroupTabDwellId_.empty() &&
        collectionGroupTabDwellWidgetId_.empty() && collectionGroupTabDwellSourceIdentity_.empty() &&
        collectionGroupTabDwellTick_ == 0)
        return;
    collectionGroupTabDwellWidgetIndex_ =
        static_cast<size_t>(-1);
    collectionGroupTabDwellId_.clear();
    collectionGroupTabDwellWidgetId_.clear();
    collectionGroupTabDwellSourceIdentity_.clear();
    collectionGroupTabDwellTick_ = 0;
    const bool wasArmed =
        collectionGroupTabDwellTimerArmed_;
    collectionGroupTabDwellTimerArmed_ = false;
    if (wasArmed && hwnd_ && IsWindow(hwnd_))
    {
        KillTimer(
            hwnd_, kCollectionGroupTabDwellTimerId);
    }
}

void DesktopApp::UpdateCollectionPopupDwell(POINT point)
{
    UpdatePopupCloseOnMouseLeave(point);
    lastMousePoint_ = point;
    if (UpdateFolderPreviewDragDwell(point))
    {
        CancelCollectionPopupDwell();
        return;
    }
    if (!CanCurrentDragUseCollectionPopup())
    {
        TraceCollectionPopupDwell(
            L"blocked-eligibility", L"unchecked",
            point);
        CancelCollectionPopupDwell();
        return;
    }
    if (SuppressDesktopWidgetDragTargets())
    {
        TraceCollectionPopupDwell(
            L"blocked-suppressed", L"unchecked",
            point);
        CancelCollectionPopupDwell();
        return;
    }

    // The popup is rendered above Dock and desktop widgets. Do not let its
    // contents start a dwell timer for an opener tile hidden underneath it.
    if (popupDwellController_.CancelIfOccluded(
            IsPointInsideOpenPopup(point)))
    {
        TraceCollectionPopupDwell(
            L"blocked-popup", L"foreground-popup",
            point);
        CancelCollectionPopupDwell();
        return;
    }

    size_t hoveredCollection = static_cast<size_t>(-1);
    const wchar_t* hoverHit = L"none";
    DockContainer* hoveredDock =
        GetDockContainerAtPoint(point);
    if (hoveredDock)
    {
        hoverHit = L"dock-gap";
        if (DockEntryItem* entry =
                hoveredDock->EntryAtPoint(point);
            entry)
        {
            hoverHit = L"dock-other-entry";
            if (IsLogicalDockEntryType(entry->GetEntryType()))
            {
                hoverHit = L"dock-collection";
                hoveredCollection =
                    FindWidgetIndexById(entry->GetReference());
            }
        }
    }

    for (auto& c : containers_)
    {
        if (hoveredDock) break;
        if (desktopIconsHidden_ &&
            !IsRetainedContainer(c.get()))
            continue;
        const auto* storage = dynamic_cast<WidgetContainer*>(c.get());
        const auto* data = storage ? storage->GetWidgetData() : nullptr;
        if (!data) continue;
        const bool rendered = data->HasCollectionRenderer() && !storage->UsesNativeDragPresentation();
        auto* collection = dynamic_cast<Collection*>(c.get());
        if (!rendered && !collection) continue;

        const RECT collectionBounds = storage->GetBounds();
        if (!IsRectEmptyRect(collectionBounds) &&
            PtInRect(&collectionBounds, point))
            hoverHit = L"desktop-collection-frame";

        const RECT opener = rendered ? GetStandaloneWidgetFrameRect(*data) : collection->GetAllButtonRect();
        if (!PtInRect(&opener, point))
            continue;
        // A rendered collection uses its visible face as the opener. Respect
        // occlusion and custom outlines just as a press on that face would.
        const size_t standalone = HitTestStandaloneWidgetIndex(point);
        if (standalone < widgets_.size())
        {
            if (&widgets_[standalone] != data) continue;
            hoveredCollection = standalone;
        }
        else if (!rendered)
            hoveredCollection = FindWidgetIndexById(data->id);
        else
            continue;
        hoverHit = rendered ? L"desktop-rendered-collection" : L"desktop-collection-opener";
        break;
    }

    const bool samePopupSource =
        hoveredCollection < widgets_.size() && (dockFolderPopupOpen_ ?
            widgets_[hoveredCollection].id == dockFolderPopupMappingWidgetId_ : hoveredCollection == popupWidgetIndex_) &&
        collectionPopupDockHost_ ==
            FindPersistentDockHost(hoveredDock);
    if (hoveredCollection >= widgets_.size() || samePopupSource)
    {
        TraceCollectionPopupDwell(
            samePopupSource
                ? L"blocked-same-popup" : L"sample",
            hoverHit, point, hoveredCollection);
        CancelCollectionPopupDwell();
        return;
    }

    DWORD now = GetTickCount();
    const auto sourceIdentity = DwellSourceIdentity(dragSession_.SourceList(), dragDropController_.IsExternalDragActive());
    if (collectionPopupDwellWidgetId_ != widgets_[hoveredCollection].id ||
        collectionPopupDwellSourceIdentity_ != sourceIdentity)
        popupDwellController_.Reset();
    collectionPopupDwellWidgetId_ = widgets_[hoveredCollection].id;
    collectionPopupDwellSourceIdentity_ = sourceIdentity;
    const bool candidateChanged =
        popupDwellController_.Track(
            hoveredCollection, now);
    EnsureCollectionPopupDwellTimerArmed();
    TraceCollectionPopupDwell(
        candidateChanged
            ? L"candidate-track" : L"candidate-hold",
        hoverHit, point, hoveredCollection);
    if (candidateChanged)
        return;

    TryOpenDwellCollectionPopup(now);
}

/**
 * @brief 尝试在停留时间达标后打开集合弹窗
 * @param now 当前时间（毫秒）
 * @return 是否成功打开了弹窗
 */
bool DesktopApp::TryOpenDwellCollectionPopup(DWORD now,
    const CollectionPopupRequestPresenter& presenter)
{
    if (!CanCurrentDragUseCollectionPopup() ||
        SuppressDesktopWidgetDragTargets())
    {
        TraceCollectionPopupDwell(
            L"timer-blocked-eligibility", L"candidate",
            lastMousePoint_,
            popupDwellController_.Candidate());
        CancelCollectionPopupDwell();
        return false;
    }
    // Recheck at timer delivery so a candidate captured before another popup
    // opened cannot replace it through the foreground popup.
    if (popupDwellController_.CancelIfOccluded(
            IsPointInsideOpenPopup(lastMousePoint_)))
    {
        TraceCollectionPopupDwell(
            L"timer-blocked-popup", L"candidate",
            lastMousePoint_,
            popupDwellController_.Candidate());
        CancelCollectionPopupDwell();
        return false;
    }
    const size_t candidate =
        popupDwellController_.Candidate();
    if (candidate >= widgets_.size() || collectionPopupDwellWidgetId_.empty() ||
        widgets_[candidate].id != collectionPopupDwellWidgetId_ ||
        collectionPopupDwellSourceIdentity_ != DwellSourceIdentity(dragSession_.SourceList(), dragDropController_.IsExternalDragActive()))
    {
        TraceCollectionPopupDwell(
            L"timer-invalid-candidate", L"candidate",
            lastMousePoint_, candidate);
        CancelCollectionPopupDwell();
        return false;
    }
    if (desktopIconsHidden_ &&
        !widgets_[candidate].keepWhenDesktopHidden)
    {
        TraceCollectionPopupDwell(
            L"timer-hidden-candidate", L"candidate",
            lastMousePoint_, candidate);
        CancelCollectionPopupDwell();
        return false;
    }
    DockContainer* candidateDock =
        GetDockContainerAtPoint(lastMousePoint_);
    const bool samePopupSource =
        (dockFolderPopupOpen_ ? widgets_[candidate].id == dockFolderPopupMappingWidgetId_ : candidate == popupWidgetIndex_) &&
        collectionPopupDockHost_ ==
            FindPersistentDockHost(candidateDock);
    if (samePopupSource ||
        (!widgets_[candidate].HasCollectionRenderer() && widgets_[candidate].type != DesktopWidgetType::Collection &&
         widgets_[candidate].type != DesktopWidgetType::FileCategories))
    {
        TraceCollectionPopupDwell(
            samePopupSource
                ? L"timer-same-popup"
                : L"timer-wrong-widget-type",
            L"candidate", lastMousePoint_, candidate);
        CancelCollectionPopupDwell();
        return false;
    }
    if (!popupDwellController_.IsReady(
            now, kCollectionPopupDwellDelayMs))
        return false;

    // Keep the outgoing pixels and native completion token alive. The dwell
    // timer stays armed while closing, and each poll rechecks the current drag
    // and candidate instead of queuing an open into the close callback.
    return snowdesktop::popup_animation_rules::OpenAfterClose(
        popupAnimation_, IsCollectionPopupHostedByFloatingWindow(),
        [this] {
            pendingCollectionPopupOpen_.reset();
            BeginCollectionPopupClose(false);
        },
        [this, candidate, &presenter] {
            TraceCollectionPopupDwell(
                L"open-ready", L"candidate",
                lastMousePoint_, candidate);
            CancelCollectionPopupDwell();
            if (presenter) presenter(candidate, lastMousePoint_);
            else if (collectionPopupRequestPresenter_) collectionPopupRequestPresenter_(candidate, lastMousePoint_);
            else
            {
                OpenCollectionPopupAt(candidate, lastMousePoint_);
                UpdateWindow(hwnd_);
            }
        });
}

void DesktopApp::UpdateCollectionGroupTabDwell(
    POINT point)
{
    auto clearDwell = [&]() {
        CancelCollectionGroupTabDwell();
    };

    const DragSourceList& sourceList =
        dragSession_.SourceList();
    // External OLE sessions deliberately have no internal source bindings.
    const bool externalDrag =
        dragDropController_.IsExternalDragActive();
    if (!dragSession_.IsActive() ||
        !(externalDrag || sourceList.hasDesktopIcons ||
          sourceList.hasFolderEntries ||
          sourceList.hasExternalFiles) ||
        sourceList.hasCollectionGroupEntries ||
        sourceList.hasFileGroupEntries)
    {
        clearDwell();
        return;
    }

    if (IsPointInsideOpenPopup(point) && !GetGroupPopupView())
    {
        clearDwell();
        return;
    }

    size_t hoveredGroup = static_cast<size_t>(-1);
    std::wstring hoveredId;
    WidgetContainer* hoveredView = nullptr;
    for (auto it = containers_.rbegin();
        it != containers_.rend(); ++it)
    {
        if (desktopIconsHidden_ &&
            !IsRetainedContainer(it->get()))
            continue;
        DesktopWidget* data = nullptr;
        std::wstring id;
        if (auto* group =
                dynamic_cast<CollectionGroup*>(it->get());
            group && (externalDrag || sourceList.hasDesktopIcons))
        {
            id = group->CategoryIdAtPoint(point);
            if (id.empty() ||
                id == group->GetActiveCollectionId())
                continue;
            data = group->GetWidgetData();
        }
        else if (auto* fileGroup =
                     dynamic_cast<FileGroup*>(it->get()))
        {
            const std::wstring sourceId =
                fileGroup->SourceIdAtPoint(point);
            if (!sourceId.empty() &&
                sourceId != fileGroup->GetActiveSourceId())
            {
                id = L"source:" + sourceId;
            }
            else
            {
                const std::wstring categoryId =
                    fileGroup->CategoryIdAtPoint(point);
                ScrollingItemWidget* active =
                    fileGroup->GetActiveSourceContainer();
                DesktopWidget* activeData = active
                    ? active->GetWidgetData() : nullptr;
                if (categoryId.empty() ||
                    (activeData &&
                     activeData->activeCategoryId ==
                        categoryId))
                    continue;
                id = L"category:" + categoryId;
            }
            data = fileGroup->GetWidgetData();
        }
        else
        {
            continue;
        }
        if (!data) continue;
        for (size_t i = 0; i < widgets_.size(); ++i)
        {
            if (&widgets_[i] != data) continue;
            hoveredGroup = i;
            hoveredView = dynamic_cast<WidgetContainer*>(it->get());
            hoveredId = std::move(id);
            break;
        }
        if (hoveredGroup < widgets_.size())
            break;
    }

    if (hoveredGroup >= widgets_.size() ||
        hoveredId.empty())
    {
        clearDwell();
        return;
    }

    const auto sourceIdentity = DwellSourceIdentity(sourceList, externalDrag);
    const auto targetIdentity = GroupTabDwellTargetIdentity(hoveredView, hoveredId);
    if (collectionGroupTabDwellWidgetIndex_ !=
            hoveredGroup ||
        collectionGroupTabDwellId_ != hoveredId ||
        collectionGroupTabDwellWidgetId_ != targetIdentity ||
        collectionGroupTabDwellSourceIdentity_ != sourceIdentity)
    {
        collectionGroupTabDwellWidgetIndex_ =
            hoveredGroup;
        collectionGroupTabDwellId_ =
            std::move(hoveredId);
        collectionGroupTabDwellWidgetId_ = targetIdentity;
        collectionGroupTabDwellSourceIdentity_ = sourceIdentity;
        collectionGroupTabDwellTick_ =
            GetTickCount();
    }
    EnsureCollectionGroupTabDwellTimerArmed();
}

bool DesktopApp::TryActivateCollectionGroupTab(
    DWORD now)
{
    if (!dragSession_.IsActive() ||
        collectionGroupTabDwellWidgetIndex_ >=
            widgets_.size() ||
        collectionGroupTabDwellId_.empty() || collectionGroupTabDwellWidgetId_.empty() ||
        collectionGroupTabDwellSourceIdentity_ != DwellSourceIdentity(dragSession_.SourceList(), dragDropController_.IsExternalDragActive()))
    {
        CancelCollectionGroupTabDwell();
        return false;
    }
    DesktopWidget& data =
        widgets_[collectionGroupTabDwellWidgetIndex_];
    const bool collectionGroup =
        data.type == DesktopWidgetType::CollectionGroup;
    const bool fileGroup =
        data.type == DesktopWidgetType::FileGroup;
    if (!collectionGroup && !fileGroup)
    {
        CancelCollectionGroupTabDwell();
        return false;
    }

    WidgetContainer* groupedContainer = nullptr;
    for (auto& container : containers_)
    {
        auto* candidate =
            dynamic_cast<WidgetContainer*>(
                container.get());
        if (candidate &&
            candidate->GetWidgetData() == &data)
        {
            groupedContainer = candidate;
            break;
        }
    }
    if (!groupedContainer || GroupTabDwellTargetIdentity(groupedContainer, collectionGroupTabDwellId_) != collectionGroupTabDwellWidgetId_)
    {
        CancelCollectionGroupTabDwell();
        return false;
    }

    if (now - collectionGroupTabDwellTick_ < kCollectionGroupTabDwellDelayMs)
        return false;
    if (IsPointInsideOpenPopup(lastMousePoint_) && !GetGroupPopupView())
    {
        CancelCollectionGroupTabDwell();
        return false;
    }

    bool activated = false;
    if (collectionGroup)
    {
        auto* group =
            dynamic_cast<CollectionGroup*>(
                groupedContainer);
        const std::wstring id =
            collectionGroupTabDwellId_;
        if (group &&
            group->CategoryIdAtPoint(lastMousePoint_) == id &&
            std::find(data.childWidgetIds.begin(),
                data.childWidgetIds.end(), id) !=
                data.childWidgetIds.end())
        {
            data.activeCategoryId = id;
            data.scrollOffset = 0;
            group->InvalidateFilterCache();
            activated = true;
        }
    }
    else
    {
        auto* group =
            dynamic_cast<FileGroup*>(groupedContainer);
        constexpr std::wstring_view sourcePrefix =
            L"source:";
        constexpr std::wstring_view categoryPrefix =
            L"category:";
        if (group &&
            collectionGroupTabDwellId_.starts_with(
                sourcePrefix))
        {
            const std::wstring id =
                collectionGroupTabDwellId_.substr(
                    sourcePrefix.size());
            if (group->SourceIdAtPoint(lastMousePoint_) == id &&
                std::find(data.childWidgetIds.begin(),
                    data.childWidgetIds.end(), id) !=
                    data.childWidgetIds.end())
            {
                data.activeCategoryId = id;
                data.scrollOffset = 0;
                group->InvalidateHostedView();
                activated = true;
            }
        }
        else if (group &&
                 collectionGroupTabDwellId_.starts_with(
                    categoryPrefix))
        {
            const std::wstring id =
                collectionGroupTabDwellId_.substr(
                    categoryPrefix.size());
            ScrollingItemWidget* active =
                group->GetActiveSourceContainer();
            DesktopWidget* activeData = active
                ? active->GetWidgetData() : nullptr;
            if (activeData &&
                group->CategoryIdAtPoint(lastMousePoint_) == id)
            {
                activeData->activeCategoryId = id;
                data.scrollOffset = 0;
                group->InvalidateHostedView();
                activated = true;
            }
        }
    }
    if (!activated)
    {
        CancelCollectionGroupTabDwell();
        return false;
    }
    CancelCollectionGroupTabDwell();
    cachedDropPreview_ = {};
    cachedDropPreviewPoint_ = {-1, -1};
    dragSession_.InvalidateStaticScene();
    RequestLayoutSave();
    InvalidateRect(hwnd_, nullptr, FALSE);

    int mods = 0;
    if (snowdesktop::private_pointer::AsyncKeyState(VK_CONTROL) & 0x8000)
        mods |= MK_CONTROL;
    if (snowdesktop::private_pointer::AsyncKeyState(VK_MENU) & 0x8000)
        mods |= MK_ALT;
    if (snowdesktop::private_pointer::AsyncKeyState(VK_SHIFT) & 0x8000)
        mods |= MK_SHIFT;
    RefreshDragTargetAt(lastMousePoint_, mods);
    return true;
}

// ── Collection popup ─────────────────────────────────────────

/**
 * @brief 在替换 Dock 文件夹弹窗前，将活动拖拽来源提升为稳定快照。
 *
 * Dock 文件夹弹窗使用临时 Widget、Container 和 Item 包装器。悬停打开
 * 另一个 Dock 弹窗时这些对象会被销毁，因此必须先复制被拖拽条目并一次性
 * 重绑定 DragSession 中的全部运行时指针。
 */
void DesktopApp::
ShowDockFolderPopupContextMenu(
    POINT screenPoint,
    std::optional<size_t> memberIndex)
{
    if (!dockFolderPopupOpen_) return;

    PrepareMenuIconsForPoint(screenPoint);

    const bool itemMenu =
        memberIndex &&
        *memberIndex <
            dockFolderPopupWidget_.
                folderEntries.size();
    const std::vector<std::wstring>
        selectedPaths =
            GetSelectedFolderEntryPaths();
    POINT clientPoint = screenPoint;
    ScreenToClient(hwnd_, &clientPoint);
    const bool singleSelection =
        selectedPaths.size() == 1;
    const bool hasSelection =
        !selectedPaths.empty();
    bool administratorLaunchSelected = false;
    for (const auto& path : selectedPaths)
    {
        if (snowdesktop::ShellLaunchWorker::
                PathRequestsAdministrator(path))
        {
            administratorLaunchSelected = true;
            break;
        }
    }
    const bool canOpen =
        hasSelection && !administratorLaunchSelected;

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    auto quickNavigationFavorite =
        singleSelection
        ? CreateQuickNavigationFavoriteFromPath(
            selectedPaths.front(),
            (memberIndex &&
                *memberIndex <
                    dockFolderPopupWidget_.folderEntries.size())
                ? dockFolderPopupWidget_.folderEntries[*memberIndex].DisplayName()
                : std::wstring{})
        : QuickNavigationFavorite{};
    if (singleSelection)
    {
        const DWORD attributes =
            GetFileAttributesW(selectedPaths.front().c_str());
        quickNavigationFavorite.type =
            attributes != INVALID_FILE_ATTRIBUTES &&
                (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
            ? QuickNavigationFavoriteType::Folder
            : QuickNavigationFavoriteType::File;
    }
    HMENU sortMenu = nullptr;
    const std::wstring newItemDirectory = dockFolderPopupWidget_.sourceFolderPath;
    const NewItemTarget newItemTarget{NewItemTarget::Surface::FolderPopup, {}, dockFolderPopupSourceId_};
    std::unique_ptr<snowdesktop::ShellNewMenu> shellNewMenu;
    const auto clipboardTarget = itemMenu ? std::nullopt : CaptureWidgetPasteDestination(dockFolderPopupWidget_, true);

    if (itemMenu)
    {
        AppendMenuW(
            menu,
            canOpen
                ? MF_STRING
                : MF_STRING | MF_GRAYED,
            kContextOpenCommand,
            _LW("app.menu.open"));
        if (canOpen && singleSelection)
            AppendFolderPreviewOpenMenuItem(menu, clientPoint, selectedPaths.front());
        AppendMenuW(
            menu,
            hasSelection
                ? MF_STRING
                : MF_STRING | MF_GRAYED,
            kContextCopyPathCommand,
            _LW("app.menu.copy_path"));
        AppendMenuW(
            menu,
            singleSelection &&
                    snowdesktop::
                        item_location::
                            CanReveal(
                                selectedPaths.front())
                ? MF_STRING
                : MF_STRING | MF_GRAYED,
            kContextRevealLocationCommand,
            _LW(
                "app.menu.open_file_location"));
        AppendQuickNavigationFavoriteMenuItem(
            menu, quickNavigationFavorite);
        AppendMenuW(
            menu, MF_SEPARATOR,
            0, nullptr);
        AppendMenuW(
            menu,
            singleSelection &&
                    IsAdministratorRunnablePath(
                        selectedPaths.front())
                ? MF_STRING
                : MF_STRING | MF_GRAYED,
            kContextRunAsAdministratorCommand,
            _LW("app.menu.run_as_administrator"));
        AppendMenuW(
            menu,
            singleSelection
                ? MF_STRING
                : MF_STRING | MF_GRAYED,
            kContextPropertiesCommand,
            _LW("app.menu.properties"));
        if (singleSelection) AppendWebsiteIconMenu(menu, selectedPaths.front());
        if (singleSelection) AppendIconOverrideMenu(menu, selectedPaths.front());
        AppendMenuW(
            menu, MF_SEPARATOR,
            0, nullptr);
        AppendMenuW(
            menu,
            singleSelection
                ? MF_STRING
                : MF_STRING | MF_GRAYED,
            kContextRenameCommand,
            _LW("app.menu.rename"));
        AppendMenuW(
            menu, MF_SEPARATOR,
            0, nullptr);
        AppendMenuW(
            menu,
            hasSelection
                ? MF_STRING
                : MF_STRING | MF_GRAYED,
            kContextCutCommand,
            _LW("app.menu.cut"));
        AppendMenuW(
            menu,
            hasSelection
                ? MF_STRING
                : MF_STRING | MF_GRAYED,
            kContextCopyCommand,
            _LW("app.menu.copy"));
        AppendMenuW(
            menu,
            hasSelection
                ? MF_STRING
                : MF_STRING | MF_GRAYED,
            kContextDeleteCommand,
            _LW("app.settings.delete"));
        AppendMenuW(
            menu, MF_SEPARATOR,
            0, nullptr);
        AppendMenuW(
            menu,
            hasSelection
                ? MF_STRING
                : MF_STRING | MF_GRAYED,
            kContextMoreCommand,
            _LW(
                "app.menu.more_options"));
    }
    else
    {
        AppendDockFolderPopupDisplayMenu(menu);
        if (folderPreview_) AppendFileHistoryMenu(menu);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        if (clipboardTarget) AppendClipboardMenuActions(menu);
        AppendShellNewSubmenu(menu, newItemDirectory, dockFolderPopupAvailable_);
        AppendMenuW(
            menu,
            dockFolderPopupAvailable_
                ? MF_STRING
                : MF_STRING | MF_GRAYED,
            kContextMoreCommand,
            _LW("app.menu.more_options"));
        AppendMenuW(
            menu, MF_SEPARATOR,
            0, nullptr);

        sortMenu = snowdesktop::sort_menu::Create(
            [](const char* key) { return _LW(key); }, dockFolderPopupWidget_.dateHeaders, dockFolderPopupWidget_.dateSortAscending);
        if (sortMenu)
        {
            if (folderPreview_ && !dockFolderPopupWidget_.dateHeaders)
                for (const auto& row : snowdesktop::sort_menu::kRows)
                    if (row.mode == dockFolderPopupWidget_.folderSortMode)
                        CheckMenuItem(sortMenu, dockFolderPopupWidget_.folderSortAscending
                            ? row.ascendingCommand : row.descendingCommand, MF_BYCOMMAND | MF_CHECKED);
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sortMenu), _LW("app.menu.sort_by"));
        }
    }

    SetMenuItemIcon(menu, kContextOpenCommand, L"\uF08E");
    SetMenuItemIcon(menu, kContextRevealLocationCommand, L"\uF07C");
    SetMenuItemIcon(menu, kContextCopyPathCommand,
        snowdesktop::menu_fluent_glyphs::kCopy,
        MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, kContextRunAsAdministratorCommand,
        snowdesktop::menu_fluent_glyphs::kShield,
        MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, kContextPropertiesCommand,
        snowdesktop::menu_fluent_glyphs::kInfo,
        MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, kContextRenameCommand, L"\uF044");
    SetMenuItemIcon(menu, kContextCutCommand, L"\uF0C4");
    SetMenuItemIcon(menu, kContextCopyCommand, L"\uF0C5");
    SetMenuItemIcon(menu, kContextDeleteCommand, L"\uF2ED");
    SetMenuItemQuickAction(menu, kContextRenameCommand);
    SetMenuItemQuickAction(menu, kContextCutCommand);
    SetMenuItemQuickAction(menu, kContextCopyCommand);
    SetMenuItemQuickAction(menu, kContextDeleteCommand);
    SetMenuItemIcon(menu, kContextNewMenu,
        snowdesktop::menu_fluent_glyphs::kNewItem,
        MenuIconFont::FluentRegular,
        snowdesktop::menu_icon::BuiltinIcon::NewItem);
    SetMenuItemIcon(menu, kContextMoreCommand,
        snowdesktop::menu_fluent_glyphs::kMoreOptions,
        MenuIconFont::FluentRegular);
    if (sortMenu)
    {
        SetMenuItemIcon(
            menu,
            reinterpret_cast<UINT_PTR>(
                sortMenu),
            snowdesktop::menu_fluent_glyphs::kSort,
            MenuIconFont::FluentRegular);
        snowdesktop::sort_menu::SetIcons(sortMenu,
            [this](HMENU target, UINT commandId, const wchar_t* glyph) {
                SetMenuItemIcon(target, commandId, glyph, MenuIconFont::FluentRegular);
            });
    }

    RestoreInteractionInputFocus();
    snowdesktop::shell_extensions::Request shellRequest;
    if (itemMenu)
        shellRequest.paths = selectedPaths;
    else if (dockFolderPopupAvailable_)
        shellRequest.paths.push_back(dockFolderPopupWidget_.sourceFolderPath);
    shellRequest.background = !itemMenu;
    shellRequest.extended = !snowdesktop::modern_menu::KeyboardContextMenu::Pending() &&
        (snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000) != 0;
    const auto prepareNewSubmenu = [&](UINT submenuCommand,
        std::vector<snowdesktop::modern_menu::Item>& children) {
        if (submenuCommand == kContextNewMenu)
            PrepareShellNewSubmenu(shellNewMenu, newItemDirectory, children, newItemTarget);
    };
    if (!itemMenu) snowdesktop::background_menu_order::Mark(menu);
    const UINT command = ShowModernMenu(
        menu, screenPoint, hwnd_, false, false, nullptr, {}, {}, {}, &shellRequest,
        {}, false, 0, 0, prepareNewSubmenu);
    DestroyMenu(menu);
    ClearMenuIcons();

    if (shellNewMenu && shellNewMenu->Contains(command))
    {
        InvokeNewMenuCommand(shellNewMenu->Context(), command, newItemDirectory);
        RestoreDesktopWindowLayer();
        if (!renameController_.IsActive()) RestoreInteractionInputFocus();
        RequestFolderRefresh({newItemDirectory});
        return;
    }
    if (!itemMenu && ExecuteDockFolderPopupDisplayCommand(command))
    {
        RestoreDesktopWindowLayer();
        RestoreInteractionInputFocus();
        return;
    }
    if (selectedPaths.size() == 1 && ExecuteIconOverrideMenu(command, selectedPaths.front())) return;
    if (const auto sort = snowdesktop::sort_menu::ResolveCommand(command))
        SortDockFolderPopupContents(sort->mode, sort->ascending);

    switch (command)
    {
    case kFileUndoCommand:
    case kFileRedoCommand:
        if (!QueueFileHistory(command == kFileRedoCommand)) MessageBeep(MB_ICONWARNING);
        break;
    case kContextFolderPreviewOpen:
        if (singleSelection) TryFolderPreviewDoubleClick(clientPoint, 0, selectedPaths.front());
        return;
    case kContextOpenCommand:
        if (!canOpen)
            break;
        for (const auto& path :
             GetSelectedFolderEntryPaths())
            LaunchPathWithShortcutPolicy(hwnd_, path);
        break;
    case kContextRevealLocationCommand:
        if (selectedPaths.size() == 1)
            snowdesktop::item_location::
                Reveal(
                    hwnd_,
                    selectedPaths.front());
        break;
    case kContextCopyPathCommand:
        CopyPathsToClipboard(selectedPaths);
        break;
    case kContextFavoriteQuickNavigationCommand:
        if (!ToggleQuickNavigationFavorite(
                quickNavigationFavorite))
            MessageBeep(MB_ICONWARNING);
        break;
    case kContextRunAsAdministratorCommand:
        if (selectedPaths.size() == 1 &&
            IsAdministratorRunnablePath(selectedPaths.front()))
            RunPathAsAdministratorAfterMenu(
                selectedPaths.front());
        break;
    case kContextPropertiesCommand:
        if (selectedPaths.size() == 1)
            ShowPathProperties(selectedPaths.front());
        break;
    case kContextFetchWebsiteIconCommand:
        if (singleSelection) FetchWebsiteIcon(selectedPaths.front());
        break;
    case kContextRenameCommand:
        if (singleSelection)
        {
            size_t selectedIndex =
                static_cast<size_t>(-1);
            for (size_t i = 0;
                i <
                    dockFolderPopupWidget_.
                        folderEntries.size();
                ++i)
            {
                if (dockFolderPopupWidget_.
                        folderEntries[i].
                            selected)
                {
                    selectedIndex = i;
                    break;
                }
            }
            if (selectedIndex <
                dockFolderPopupWidget_.
                    folderEntries.size())
                BeginRenameDockFolderPopupEntry(
                    selectedIndex);
        }
        break;
    case kContextCutCommand:
        CopyCutSelectedFolderEntries(
            true);
        break;
    case kContextCopyCommand:
        CopyCutSelectedFolderEntries(
            false, L"folder_popup_menu");
        break;
    case kContextDeleteCommand:
        DeleteSelectedFolderEntries(
            false);
        break;
    case kContextMoreCommand:
        if (itemMenu &&
            hasSelection)
        {
            ShowShellItemContextMenuForPaths(
                selectedPaths,
                screenPoint);
            break;
        }
        ShowShellContextMenuForPath(
            dockFolderPopupWidget_.
                sourceFolderPath,
            screenPoint);
        RequestShellRefresh();
        break;
    case kContextNewMenu:
        ShowNewMenuAndInvoke(screenPoint, newItemDirectory, false, newItemTarget);
        RequestFolderRefresh({newItemDirectory});
        break;
    default:
        if (clipboardTarget) HandleClipboardMenuCommand(command, *clipboardTarget);
        break;
    }
    RestoreDesktopWindowLayer();
    if (snowdesktop::right_click_contract::
            ShouldRestoreInteractionFocusAfterMenu(
                false, renameController_.IsActive()))
        RestoreInteractionInputFocus();
}
