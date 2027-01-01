#include "ui/render/app_font.h"
#include "dock.h"

#include "app/app.h"
#include "ui/render/d2d_color_text.h"
#include "ui/render/game_mode_mask.h"
#include "app/navigation/quick_navigation_state.h"
#include "app/dock/persistent_dock_host.h"
#include "dock/dock_appbar.h"
#include "app/dock/dock_running_drag_state.h"
#include "common/constants.h"
#include "common/utils.h"
#include "dock/dock_folder_rules.h"
#include "dock/dock_drop_model.h"
#include "dock/dock_launch_animation.h"
#include "dock/dock_magnification.h"
#include "dock/dock_separator.h"
#include "dock/dock_settings.h"
#include "dock/dock_stack_indicator.h"
#include "dock/dock_window_preview.h"
#include "dock/dock_window_thumbnail.h"
#include "dock/merged_dock_presentation.h"
#include "drag_drop/drag_hint_rules.h"
#include "system/status_bar/status_bar_appearance.h"
#include "system/status_bar/status_bar_layout.h"
#include "widget/preview/widget_preview_stage.h"
#include "settings/animation_settings.h"
#include "slot.h"
#include "common/l10n.h"
#include "layout/item_location.h"
#include "layout/scroll_anchor.h"
#include "ui/render/icon_backdrop_clip.h"
#include "ui/render/bar_widget_placement_frame.h"
#include "ui/render/scroll_content_clip.h"
#include "ui/render/smooth_corner_geometry.h"
#include "ui/render/ui_animation_scheduler.h"
#include "widget/runtime/widget_engine.h"
#include "widgets/lua_stack.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>
#include <ranges>
#include <shlwapi.h>
#include <span>
#include <utility>

namespace
{
constexpr LONG kDockTooltipWorkAreaMargin = 6;

std::optional<std::array<POINT, 4>> DockIconHoverBridge(
    const RECT& before, const RECT& after, bool vertical, int maxGap, const RECT& hoverBand,
    bool connectPaintedGap)
{
    if (IsRectEmpty(&before) || IsRectEmpty(&after)) return std::nullopt;
    if (vertical)
    {
        const LONG gap = after.top - before.bottom;
        if (gap < 0 || gap > maxGap ||
            std::max(before.left, after.left) >= std::min(before.right, after.right))
            return std::nullopt;
        const LONG top = std::max(hoverBand.top, before.top);
        const LONG bottom = std::min(hoverBand.bottom, after.bottom);
        if (top < bottom && hoverBand.left < hoverBand.right)
            return std::array<POINT, 4>{{{hoverBand.left, top}, {hoverBand.right, top},
                {hoverBand.right, bottom}, {hoverBand.left, bottom}}};
        if (!connectPaintedGap || gap == 0) return std::nullopt;
        return std::array<POINT, 4>{{
            {before.left, before.bottom}, {before.right, before.bottom},
            {after.right, after.top}, {after.left, after.top}}};
    }
    const LONG gap = after.left - before.right;
    if (gap < 0 || gap > maxGap ||
        std::max(before.top, after.top) >= std::min(before.bottom, after.bottom))
        return std::nullopt;
    const LONG left = std::max(hoverBand.left, before.left);
    const LONG right = std::min(hoverBand.right, after.right);
    if (left < right && hoverBand.top < hoverBand.bottom)
        return std::array<POINT, 4>{{{left, hoverBand.top}, {right, hoverBand.top},
            {right, hoverBand.bottom}, {left, hoverBand.bottom}}};
    if (!connectPaintedGap || gap == 0) return std::nullopt;
    return std::array<POINT, 4>{{
        {before.right, before.top}, {after.left, after.top},
        {after.left, after.bottom}, {before.right, before.bottom}}};
}

float ThumbnailSlotUnits(float iconFraction)
{
    return 1.0f + iconFraction *
        (snowdesktop::dock_window_thumbnail::kHorizontalCardAspectRatio - 1.0f);
}

int FitMergedTitlePlateInset(int wanted, int cellHeight, int iconSize, int spacing)
{
    const int outerGap = std::max(1, spacing / 4);
    return std::clamp((cellHeight - iconSize) / 2 - outerGap, 0, wanted);
}

float RunningItemSlotUnits(const DockRunningAppInfo& running, float iconFraction, float presence)
{
    const float units = running.minimizedThumbnail ? ThumbnailSlotUnits(iconFraction) : 1.0f;
    return units * presence;
}

RECT DockAxisCell(const RECT& bounds, bool vertical, int pitch, int spacing,
    int separatorGap, int scrollOffset, const snowdesktop::dock_entry_removal::AxisGroup& offset,
    float begin, float amount)
{
    using snowdesktop::dock_running_animation::AxisLength;
    const int start = spacing / 2 + AxisLength(offset.begin + begin, pitch) +
        AxisLength(offset.gaps, separatorGap) - scrollOffset;
    const int length = AxisLength(begin + amount, pitch) - AxisLength(begin, pitch);
    if (vertical)
        return {bounds.left, bounds.top + start, bounds.right, bounds.top + start + length};
    return {bounds.left + start, bounds.top, bounds.left + start + length, bounds.bottom};
}

size_t SortableFileEnd(const std::vector<DockEntry>* entries, bool freeOrder)
{
    namespace model = snowdesktop::dock_drop_model;
    return entries ? model::SortableEnd(*entries, freeOrder, model::IsRecycleBinEntry) : 0;
}

bool IsDockFrequentDrag(const std::vector<Item*>& items)
{
    return !items.empty() && dynamic_cast<const DockFrequentItem*>(items.front()) != nullptr;
}

const DragSourceEntry* DraggedSeparator(const DragSourceList& sources)
{
    if (sources.entries.size() != 1) return nullptr;
    const auto& source = sources.entries.front();
    return source.fromDock && source.dockEntryType == DockEntryType::Separator ? &source : nullptr;
}

struct DockSeparatorMove
{
    size_t source;
    size_t boundary;
    LONG width;

    void Shift(RECT& rect, size_t index, bool vertical) const
    {
        LONG offset = 0;
        if (index > source && index < boundary) offset = -width;
        if (index >= boundary && index < source) offset = width;
        if (offset) OffsetRect(&rect, vertical ? 0 : offset, vertical ? offset : 0);
    }
};

std::optional<DockSeparatorMove> PreviewSeparatorMove(const DragSourceEntry* drag,
    const std::vector<DockEntry>& entries, snowdesktop::dock_folder_rules::InsertRange range,
    size_t boundary, LONG width)
{
    if (!drag) return std::nullopt;
    for (size_t i = range.begin; i < range.end && i < entries.size(); ++i)
        if (entries[i].type == DockEntryType::Separator && entries[i].reference == drag->dockReference)
            return DockSeparatorMove{i, boundary, width};
    return std::nullopt;
}

int FitScrollMagnificationShift(int leadingGrowth, int trailingGrowth,
    int offset, int maximum)
{
    // Use the hidden distance to absorb growth while there is room to scroll.
    // At an endpoint, grow inward so the end item remains inside the clip.
    const int leading = std::max(0, leadingGrowth - offset);
    const int trailing = std::max(0, trailingGrowth - (maximum - offset));
    if (leading == 0 || trailing == 0) return leading - trailing;
    // A lane with only a few pixels of overflow can need room at both ends.
    const float progress = static_cast<float>(offset) / static_cast<float>(maximum);
    return static_cast<int>(std::lround(std::lerp(
        static_cast<float>(leading), -static_cast<float>(trailing), progress)));
}

float DockPreviewScale(const RECT& base, const RECT& visual, int iconSize)
{
    return static_cast<float>(snowdesktop::dock_magnification::
        IconSizeForVisualRect(base, visual, iconSize)) / static_cast<float>(std::max(1, iconSize));
}

struct DockHandoffPreview
{
    RECT bounds;
    float scale;
};

DockHandoffPreview GetDockHandoffPreview(const DockContainer& dock, const Slot& slot,
    POINT pointer, int iconSize, POINT desktopOrigin)
{
    const RECT base = slot.GetBounds();
    RECT bounds = dock.GetElementVisualRect(base, pointer);
    const float scale = DockPreviewScale(base, bounds, iconSize);
    if (IsRectEmpty(&bounds)) return {{}, scale};

    const LONG inset = std::min(static_cast<LONG>(std::ceil(6.0f * scale)),
        (bounds.bottom - bounds.top - 1) / 2);
    InflateRect(&bounds, 0, -inset);
    MONITORINFO monitor{sizeof(monitor)};
    if (GetMonitorInfoW(dock.GetMonitor(), &monitor))
    {
        OffsetRect(&monitor.rcMonitor, -desktopOrigin.x, -desktopOrigin.y);
        const LONG padding = static_cast<LONG>(std::ceil(scale)) + 1;
        InflateRect(&monitor.rcMonitor, -padding, -padding);
        IntersectRect(&bounds, &bounds, &monitor.rcMonitor);
    }
    return {bounds, scale};
}

float DockInsertionAxis(const RECT& before, const RECT& after, bool vertical, float padding, float fallback)
{
    const float end = static_cast<float>(vertical ? before.bottom : before.right);
    const float start = static_cast<float>(vertical ? after.top : after.left);
    if (!IsRectEmpty(&before)) return IsRectEmpty(&after) ? end + padding : (end + start) * .5f;
    return IsRectEmpty(&after) ? fallback : start - padding;
}

D2D1_ROUNDED_RECT DockInsertionIndicator(
    const RECT& base, const RECT& visual, float axis, bool vertical, int iconSize)
{
    const float scale = DockPreviewScale(base, visual, iconSize);
    const float center = vertical
        ? static_cast<float>(visual.left + visual.right) / 2.0f : static_cast<float>(visual.top + visual.bottom) / 2.0f;
    const float length = static_cast<float>(std::max(0L,
        (vertical ? base.right - base.left : base.bottom - base.top) - 20)) * scale;
    const float radius = 2.0f * scale;
    const D2D1_RECT_F line = vertical
        ? D2D1::RectF(center - length / 2, axis - radius, center + length / 2, axis + radius)
        : D2D1::RectF(axis - radius, center - length / 2, axis + radius, center + length / 2);
    return D2D1::RoundedRect(line, radius, radius);
}
}

DockRunningItem::DockRunningItem(
    DesktopApp* app, Container* container, size_t runningIndex)
    : app_(app), container_(container), runningIndex_(runningIndex)
{
    if (app_ && runningIndex < app_->dockUnpinnedRunningApps_.size())
        identityKey_ = app_->dockUnpinnedRunningApps_[runningIndex].identityKey;
}

size_t DockRunningItem::GetRunningIndex() const
{
    if (!app_) return static_cast<size_t>(-1);
    const auto& apps = app_->dockUnpinnedRunningApps_;
    if (runningIndex_ < apps.size() && apps[runningIndex_].identityKey == identityKey_)
        return runningIndex_;
    const auto found = std::find_if(apps.begin(), apps.end(), [&](const auto& app) {
        return app.identityKey == identityKey_;
    });
    return found == apps.end() ? static_cast<size_t>(-1) :
        static_cast<size_t>(found - apps.begin());
}

std::wstring DockRunningItem::GetTitle() const
{
    const size_t index = GetRunningIndex();
    if (!app_ || index >= app_->dockUnpinnedRunningApps_.size())
        return L"";
    const DockRunningAppInfo& running =
        app_->dockUnpinnedRunningApps_[index];
    if (!running.presence.Interactive()) return L"";
    if (!app_->generalSettings_.demoModeEnabled ||
        !app_->demoIdentityAssetsAvailable_)
        return running.title;
    const std::wstring_view identity = running.identityKey.empty()
        ? std::wstring_view(running.executablePath)
        : std::wstring_view(running.identityKey);
    return app_->GetDemoIdentityTitle(identity);
}

std::wstring DockRunningItem::GetPath() const
{
    const size_t index = GetRunningIndex();
    return app_ && index < app_->dockUnpinnedRunningApps_.size() &&
        app_->dockUnpinnedRunningApps_[index].presence.Interactive()
        ? app_->dockUnpinnedRunningApps_[index].executablePath : L"";
}

HBITMAP DockRunningItem::GetIconBitmap() const
{
    const size_t index = GetRunningIndex();
    return app_ && index < app_->dockUnpinnedRunningApps_.size()
        ? app_->dockUnpinnedRunningApps_[index].iconBitmap : nullptr;
}

RECT DockRunningItem::GetBounds() const { return bounds_; }
void DockRunningItem::SetBounds(RECT bounds) { bounds_ = bounds; }

bool DockRunningItem::IsSelected() const
{
    return false;
}

void DockRunningItem::SetSelected(bool selected)
{
    const size_t index = GetRunningIndex();
    if (app_ && index < app_->dockUnpinnedRunningApps_.size())
        app_->dockUnpinnedRunningApps_[index].selected = false;
    (void)selected;
}

Container* DockRunningItem::GetContainer() const { return container_; }

void DockRunningItem::Draw(ID2D1DeviceContext* context, RECT rect, int state)
{
    const size_t index = GetRunningIndex();
    if (app_ && index < app_->dockUnpinnedRunningApps_.size())
    {
        const auto* dock = dynamic_cast<const DockContainer*>(container_);
        const auto& running = app_->dockUnpinnedRunningApps_[index];
        const auto titles = dock ? dock->RunningTitleGroup(index) : DockContainer::WindowTitleGroup{};
        const RECT icon = titles.Visible() ? dock->DrawWindowTitleGroup(context, bounds_, rect, titles) : rect;
        const auto* drag = app_->dockRunningDrag_.get();
        const bool dragVisual = drag && drag->visual.get() == this;
        const int iconSize = dock ? dock->GetElementIconSize(bounds_, rect) : dragVisual ? drag->visualIconSize : 0;
        app_->DrawDockRunningApp(context, running, icon, state,
            iconSize, dock ? dock->GetMonitor() : dragVisual ? drag->visualMonitor : nullptr,
            dock ? dock->RunningItemPresence(running) : running.presence.Amount());
    }
}

std::wstring DockRunningItem::GetIdentityKey() const
{
    return identityKey_;
}

DockFrequentItem::DockFrequentItem(
    DesktopApp* app, Container* container, size_t itemIndex)
    : app_(app), container_(container), itemIndex_(itemIndex) {}

std::wstring DockFrequentItem::GetTitle() const
{
    if (!app_ || itemIndex_ >= app_->items_.size())
        return L"";
    const DesktopItem& item = app_->items_[itemIndex_];
    if (!app_->ShouldUseDemoIdentity(item))
        return item.name;
    const std::wstring_view identity = item.layoutKey.empty()
        ? std::wstring_view(item.parsingName)
        : std::wstring_view(item.layoutKey);
    return app_->GetDemoIdentityTitle(identity);
}

std::wstring DockFrequentItem::GetPath() const
{
    return app_ && itemIndex_ < app_->items_.size()
        ? app_->items_[itemIndex_].parsingName : L"";
}

HBITMAP DockFrequentItem::GetIconBitmap() const
{
    return app_ && itemIndex_ < app_->items_.size()
        ? app_->items_[itemIndex_].iconBitmap : nullptr;
}

RECT DockFrequentItem::GetBounds() const { return bounds_; }
void DockFrequentItem::SetBounds(RECT bounds) { bounds_ = bounds; }

bool DockFrequentItem::IsSelected() const
{
    return app_ && itemIndex_ < app_->items_.size() &&
        app_->GetDockWindowVisualState(itemIndex_) ==
            DockWindowVisualState::Closed &&
        app_->items_[itemIndex_].selected;
}

void DockFrequentItem::SetSelected(bool selected)
{
    if (!app_ || itemIndex_ >= app_->items_.size())
        return;
    app_->items_[itemIndex_].selected =
        selected &&
        app_->GetDockWindowVisualState(itemIndex_) ==
            DockWindowVisualState::Closed;
}

Container* DockFrequentItem::GetContainer() const { return container_; }

void DockFrequentItem::Draw(ID2D1DeviceContext* context, RECT rect, int state)
{
    if (!app_ || itemIndex_ >= app_->items_.size()) return;
    DockEntry entry{ DockEntryType::DesktopItem,
        app_->items_[itemIndex_].layoutKey, true };
    const auto* dock = dynamic_cast<const DockContainer*>(container_);
    app_->DrawDockEntry(context, entry, rect, state,
        dock ? dock->GetElementIconSize(bounds_, rect) : 0, nullptr, nullptr, dock ? dock->GetMonitor() : nullptr);
}

ComPtr<IDataObject> DockFrequentItem::CreateDataObject()
{
    if (!app_ || itemIndex_ >= app_->items_.size()) return nullptr;
    DesktopIcon icon(&app_->items_[itemIndex_], container_, app_);
    return icon.CreateDataObject();
}

DockEntryItem::DockEntryItem(DesktopApp* app, Container* container, size_t entryIndex)
    : app_(app), container_(container), entryIndex_(entryIndex) {}

bool DockEntryItem::CanStartDrag() const
{
    const auto* entry = Entry();
    // Recycle Bin can still be dragged back to the desktop in grouped order.
    return entry && (entry->type != DockEntryType::QuickSearch || app_->dockSettings_.freeItemOrder);
}

const DockEntry* DockEntryItem::Entry() const
{
    return app_ && entryIndex_ < app_->dockEntries_.size()
        ? &app_->dockEntries_[entryIndex_] : nullptr;
}

DockEntryType DockEntryItem::GetEntryType() const
{
    const DockEntry* entry = Entry();
    return entry ? entry->type : DockEntryType::DesktopItem;
}

std::wstring DockEntryItem::GetReference() const
{
    const DockEntry* entry = Entry();
    return entry ? entry->reference : L"";
}

std::wstring DockEntryItem::GetTitle() const
{
    const DockEntry* entry = Entry();
    if (!entry || !app_) return L"";
    if (entry->type == DockEntryType::Separator) return L"";
    if (entry->type == DockEntryType::QuickSearch) return _LW("app.dock.quick_search");
    if (entry->type == DockEntryType::DesktopItem)
    {
        size_t index = app_->FindItemIndexByKey(entry->reference);
        if (index >= app_->items_.size()) return L"";
        const DesktopItem& item = app_->items_[index];
        if (!app_->ShouldUseDemoIdentity(item))
            return item.name;
        const std::wstring_view identity = item.layoutKey.empty()
            ? std::wstring_view(item.parsingName)
            : std::wstring_view(item.layoutKey);
        return app_->GetDemoIdentityTitle(identity);
    }
    auto it = std::find_if(app_->widgets_.begin(), app_->widgets_.end(),
        [&](const DesktopWidget& widget) { return widget.id == entry->reference; });
    if (it == app_->widgets_.end())
        return _LW("widget.collection");
    if (entry->type == DockEntryType::Collection &&
        app_->ShouldUseDemoCollectionIdentity(&*it))
        return app_->GetDemoCollectionCategoryTitle(*it);
    return it->title;
}

std::wstring DockEntryItem::GetPath() const
{
    const DockEntry* entry = Entry();
    if (!entry || !app_) return L"";
    if (app_->IsFolderDockEntry(*entry))
    {
        const auto target =
            app_->ResolveDockFolderTarget(*entry);
        return target.available ? target.path : L"";
    }
    if (entry->type != DockEntryType::DesktopItem)
        return L"";
    size_t index = app_->FindItemIndexByKey(entry->reference);
    return index < app_->items_.size() ? app_->items_[index].parsingName : L"";
}

HBITMAP DockEntryItem::GetIconBitmap() const
{
    const DockEntry* entry = Entry();
    if (!entry || !app_ || entry->type != DockEntryType::DesktopItem) return nullptr;
    size_t index = app_->FindItemIndexByKey(entry->reference);
    return index < app_->items_.size() ? app_->items_[index].iconBitmap : nullptr;
}

RECT DockEntryItem::GetBounds() const { return bounds_; }
void DockEntryItem::SetBounds(RECT bounds) { bounds_ = bounds; }

bool DockEntryItem::IsSelected() const
{
    const DockEntry* entry = Entry();
    if (!entry || !app_)
        return false;
    if (entry->type == DockEntryType::DesktopItem)
    {
        const size_t itemIndex =
            app_->FindItemIndexByKey(entry->reference);
        if (itemIndex < app_->items_.size() &&
            app_->GetDockWindowVisualState(itemIndex) !=
                DockWindowVisualState::Closed)
            return false;
    }
    return entry->selected;
}

void DockEntryItem::SetSelected(bool selected)
{
    if (!app_ || entryIndex_ >= app_->dockEntries_.size()) return;
    DockEntry& entry = app_->dockEntries_[entryIndex_];
    if (selected && entry.type == DockEntryType::DesktopItem)
    {
        const size_t itemIndex =
            app_->FindItemIndexByKey(entry.reference);
        if (itemIndex < app_->items_.size() &&
            app_->GetDockWindowVisualState(itemIndex) !=
                DockWindowVisualState::Closed)
        {
            entry.selected = false;
            return;
        }
    }
    entry.selected = selected;
}

Container* DockEntryItem::GetContainer() const { return container_; }

void DockEntryItem::Draw(ID2D1DeviceContext* context, RECT rect, int state)
{
    if (!context || IsRectEmpty(&rect)) return;
    const DockEntry* entry = Entry();
    if (entry && app_)
    {
        const auto* dock = dynamic_cast<const DockContainer*>(container_);
        if (dock && app_->fileDropDrag_.dock == dock->GetMonitor() &&
            entry->type == DockEntryType::DesktopItem && app_->fileDropDrag_.HidesOutput(entry->reference)) return;
        if (entry->type == DockEntryType::QuickSearch) return;
        if (entry->type == DockEntryType::Separator)
        {
            if (!dock) return;
            const auto& session = app_->dragSession_;
            const auto* dragged = session.IsActive() ? DraggedSeparator(session.SourceList()) : nullptr;
            if (dragged && dragged->dockReference == entry->reference &&
                dynamic_cast<DockContainer*>(session.TargetContainer())) return;
            const bool vertical = dock->GetInsertionStyle() == BarStyle::HBar;
            const bool light = app_->CurrentDockAppearance(dock->GetMonitor()).contentTheme == 1;
            // The stroke stays centered in the Dock and uses the same artwork as an automatic divider.
            const RECT xBounds = vertical ? bounds_ : rect;
            const RECT yBounds = vertical ? rect : bounds_;
            snowdesktop::DrawDockSeparator(context, (xBounds.left + xBounds.right) * 0.5f,
                (yBounds.top + yBounds.bottom) * 0.5f, vertical, light, 1.0f);
            return;
        }
        if (dock && entry->type == DockEntryType::DesktopItem &&
            app_->FindItemIndexByKey(entry->reference) >= app_->items_.size())
        {
            const auto presentation = dock->CapturePresentationState();
            const auto key = std::to_wstring(static_cast<int>(entry->type)) + L":" + ToUpperInvariant(entry->reference);
            const auto& pending = presentation.removals->Entries();
            const auto retained = std::find_if(pending.begin(), pending.end(), [&](const auto& removal) {
                return !removal.removed && removal.key == key;
            });
            if (retained != pending.end() && retained->snapshot)
            {
                // A complete Shell read can precede independent deletion
                // confirmation. Keep its last artwork until pruning commits.
                const int size = dock->GetElementIconSize(bounds_, rect);
                const float left = (rect.left + rect.right - size) * 0.5f;
                const float top = (rect.top + rect.bottom - size) * 0.5f;
                context->DrawBitmap(retained->snapshot.Get(), D2D1::RectF(left, top, left + size, top + size),
                    1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                return;
            }
        }
        const auto titles = dock ? dock->EntryTitleGroup(entryIndex_) : DockContainer::WindowTitleGroup{};
        RECT titleBase = bounds_;
        if (titles.Visible() && state == 3)
        {
            // Keep the resting plate and title inside the moving drag preview.
            // Preserve the base size so magnification still uses the same icon size.
            OffsetRect(&titleBase,
                (rect.left + rect.right - bounds_.left - bounds_.right) / 2,
                (rect.top + rect.bottom - bounds_.top - bounds_.bottom) / 2);
        }
        const RECT icon = titles.Visible() ? dock->DrawWindowTitleGroup(context, titleBase, rect, titles) : rect;
        const int iconSize = dock ? dock->GetElementIconSize(bounds_, rect) : 0;
        app_->DrawDockEntry(context, *entry, icon, state,
            iconSize,
            nullptr, nullptr, dock ? dock->GetMonitor() : nullptr);
    }
}

ComPtr<IDataObject> DockEntryItem::CreateDataObject()
{
    const DockEntry* entry = Entry();
    if (!entry || !app_ || entry->type != DockEntryType::DesktopItem) return nullptr;
    size_t index = app_->FindItemIndexByKey(entry->reference);
    if (index >= app_->items_.size()) return nullptr;
    DesktopIcon icon(&app_->items_[index], container_, app_);
    return icon.CreateDataObject();
}

struct DockContainer::PresentationMotion
{
    struct HoverMotion
    {
        RECT focus{};
        int axis = 0;
        RECT entryCell{};
        int entryAxis = 0;
    };

    struct Group
    {
        std::vector<HWND> windows;
        snowdesktop::dock_running_animation::Presence presence;
        std::uint64_t layoutRevision = 0;
    };
    std::unordered_map<std::wstring, Group> groups;
    std::unordered_map<std::wstring, snowdesktop::dock_running_animation::Presence> runningMonitorPresence;
    std::unique_ptr<Item> retiredPressedItem;
    std::uint64_t layoutRevision = 0;
    LONG widestItemExtra = 0, titleExtra = 0;
    HoverMotion hover;
    bool primed = false;
    snowdesktop::ScrollAnchor<std::wstring> scrollAnchor;
    std::optional<int> scrollBeforeWidgetInsertion;
    std::array<snowdesktop::ScrollAnchor<std::wstring>, 2> widgetScrollAnchors;
    std::array<snowdesktop::ScrollContentFadeCache, 2> widgetFades;
    struct WidgetWheelGesture
    {
        std::optional<std::uint64_t> lastEvent;
        bool stackOwnsGesture = false;
    } widgetWheel;
};

struct DockContainer::MagnificationLayout
{
    std::uint64_t slotGeneration = 0;
    RECT bounds{}, viewport{}, windowsButton{};
    int maxScrollOffset = 0;
    bool edgeAnchored = false;
    bool scrollsFiles = false;
    std::vector<RECT> candidates;
    std::vector<RECT> scrollCells;
    std::vector<RECT> wideItems;
    std::vector<RECT> titleCells, thumbnailCells;
    std::vector<WindowTitleGroup> titleGroups;
    std::vector<std::pair<RECT, MagnificationZone>> separators;
    size_t leadingCount = 0;

    struct TrackFrame
    {
        std::vector<RECT> cells, painted;
        float pointer = 0.f, scale = 0.f;
        float terminalShift = 0.f;
    };
    mutable std::array<TrackFrame, 3> tracks;

    std::span<const RECT> ForZone(MagnificationZone zone) const
    {
        const std::span<const RECT> rects = candidates;
        return zone == MagnificationZone::Leading
            ? rects.first(leadingCount) : rects.subspan(leadingCount);
    }

    MagnificationZone ZoneOf(const RECT& rect) const
    {
        for (const auto zone : {MagnificationZone::Leading, MagnificationZone::Trailing})
            if (std::ranges::any_of(ForZone(zone), [&](const RECT& candidate) {
                    return EqualRect(&candidate, &rect) != FALSE;
                }))
                return zone;
        return MagnificationZone::None;
    }

    MagnificationZone SeparatorZoneOf(const RECT& rect) const
    {
        const auto match = std::ranges::find_if(separators,
            [&](const auto& separator) { return EqualRect(&separator.first, &rect) != FALSE; });
        return match == separators.end() ? MagnificationZone::None : match->second;
    }
};

DockContainer::DockContainer(DesktopApp* app, std::vector<DockEntry>* entries, RECT area)
    : app_(app), entries_(entries), area_(area),
      presentationMotion_(std::make_shared<PresentationMotion>()) {}

DockContainer::~DockContainer() = default;

HMONITOR DockContainer::GetMonitor() const
{
    if (!app_) return nullptr;
    RECT screen = area_;
    OffsetRect(&screen, app_->virtualLeft_, app_->virtualTop_);
    return MonitorFromRect(&screen, MONITOR_DEFAULTTONEAREST);
}

DockMonitorLayout DockContainer::MonitorLayout() const
{
    return app_ ? app_->DockLayoutForMonitor(GetMonitor()) : DockMonitorLayout{};
}

DockPosition DockContainer::Position() const
{
    return MonitorLayout().position;
}

bool DockContainer::ShowsRunningArea() const
{
    return MonitorLayout().showRunningArea;
}

auto DockContainer::RunningAppIndices() const
{
    const size_t count = app_ && ShowsRunningArea() ? app_->dockUnpinnedRunningApps_.size() : 0;
    const HMONITOR monitor = count && app_->dockSettings_.runningAreaCurrentMonitorOnly ? GetMonitor() : nullptr;
    return std::views::iota(size_t{0}, count) | std::views::filter([this, monitor](size_t index) {
        if (!monitor) return true;
        const auto& running = app_->dockUnpinnedRunningApps_[index];
        // A departing icon still occupies space while this Dock's exit animation runs.
        return presentationMotion_->runningMonitorPresence.contains(running.identityKey) ||
            RunningAppMatchesMonitor(running, monitor);
    });
}

bool DockContainer::RunningAppMatchesMonitor(const DockRunningAppInfo& running, HMONITOR monitor) const
{
    return std::ranges::any_of(running.windowMonitors, [&](const auto& window) {
        return app_->DockRunningAreaMonitor(window.second) == monitor;
    });
}

void DockContainer::AnimateRunningMonitorChange(const DockRunningAppInfo& previous,
    const DockRunningAppInfo& current, double nowMilliseconds)
{
    if (!ShowsRunningArea() || !app_->IsDockContainerInteractionVisible(this)) return;
    const auto monitor = GetMonitor();
    const bool wasVisible = RunningAppMatchesMonitor(previous, monitor);
    const bool isVisible = RunningAppMatchesMonitor(current, monitor);
    if (wasVisible == isVisible) return;
    auto [entry, inserted] = presentationMotion_->runningMonitorPresence.try_emplace(current.identityKey);
    auto& presence = entry->second;
    if (inserted) presence.SetVisible(wasVisible, nowMilliseconds, false);
    presence.SetVisible(isVisible, nowMilliseconds, true, snowdesktop::animation::RuntimeDurationScale());
}

float DockContainer::RunningItemPresence(const DockRunningAppInfo& running) const
{
    const auto& transitions = presentationMotion_->runningMonitorPresence;
    const auto local = transitions.find(running.identityKey);
    return running.presence.Amount() * (local == transitions.end() || !app_->dockSettings_.runningAreaCurrentMonitorOnly
        ? 1.0f : local->second.Amount());
}

bool DockContainer::RunningItemInteractive(size_t index) const
{
    if (!app_ || index >= app_->dockUnpinnedRunningApps_.size()) return false;
    const auto& running = app_->dockUnpinnedRunningApps_[index];
    if (!running.presence.Interactive()) return false;
    const auto& transitions = presentationMotion_->runningMonitorPresence;
    const auto local = transitions.find(running.identityKey);
    return local == transitions.end() || !app_->dockSettings_.runningAreaCurrentMonitorOnly || local->second.Interactive();
}

HWND DockContainer::RunningWindowForMonitor(const DockRunningAppInfo& running) const
{
    if (!app_ || !app_->dockSettings_.runningAreaCurrentMonitorOnly) return running.window;
    const HMONITOR monitor = GetMonitor();
    const auto matches = [&](HWND window) {
        return IsWindow(window) && app_->DockRunningAreaMonitor(
            MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)) == monitor;
    };
    if (matches(running.window)) return running.window;
    const auto local = std::ranges::find_if(running.trackedWindows, matches);
    return local == running.trackedWindows.end() ? nullptr : *local;
}

DockContainer::WindowTitleGroup DockContainer::ResolveTitleGroup(const std::wstring& key,
    std::span<const HWND> windows, float itemPresence) const
{
    auto& transitions = *presentationMotion_;
    const bool visible = !windows.empty();
    auto found = transitions.groups.find(key);
    if (found == transitions.groups.end())
    {
        if (!visible) return {};
        found = transitions.groups.try_emplace(key).first;
    }
    auto& state = found->second;
    state.layoutRevision = transitions.layoutRevision;
    if (visible && !std::ranges::equal(state.windows, windows))
        state.windows.assign(windows.begin(), windows.end());

    const bool animate = transitions.primed && snowdesktop::animation::RuntimeAnimationsEnabled() &&
        app_->IsDockContainerInteractionVisible(this);
    if (state.presence.Visible() != visible || (!animate && state.presence.IsAnimating()))
    {
        state.presence.SetVisible(visible, snowdesktop::UiAnimationScheduler::MonotonicMilliseconds(),
            animate, snowdesktop::animation::RuntimeDurationScale());
        if (state.presence.IsAnimating()) app_->EnsureUiAnimationFrame();
    }
    if (state.presence.IsHidden()) return {};
    return {state.windows, state.presence.Amount(), itemPresence, state.presence.Interactive()};
}

DockContainer::WindowTitleGroup DockContainer::EntryTitleGroup(size_t index) const
{
    if (!app_ || !ShowsRunningArea() ||
        (!app_->dockSettings_.showWindowTitles && presentationMotion_->groups.empty()) ||
        !entries_ || index >= entries_->size() || (*entries_)[index].type != DockEntryType::DesktopItem ||
        (!app_->dockSettings_.freeItemOrder && index >= SortableEntryCount()))
        return {};
    const auto item = app_->FindItemIndexByKey((*entries_)[index].reference);
    if (item >= app_->items_.size()) return {};
    const auto key = DockItemWindowKey(app_->items_[item]);
    const auto state = app_->dockRunningWindows_.find(key);
    std::span<const HWND> windows;
    if (state != app_->dockRunningWindows_.end() && !app_->dockTaskWindowTitles_.empty())
    {
        const auto& candidates = state->second.documentWindows.empty() ?
            state->second.trackedWindows : state->second.documentWindows;
        if (app_->dockSettings_.ShowsWindowTitles(candidates.size())) windows = candidates;
    }
    return ResolveTitleGroup(key, windows);
}

DockContainer::WindowTitleGroup DockContainer::RunningTitleGroup(size_t index) const
{
    if (!app_ || !ShowsRunningArea() ||
        (!app_->dockSettings_.showWindowTitles && presentationMotion_->groups.empty()) ||
        index >= app_->dockUnpinnedRunningApps_.size()) return {};
    const auto& running = app_->dockUnpinnedRunningApps_[index];
    if (running.minimizedThumbnail) return {};
    const auto& candidates = running.documentWindows.empty() ? running.trackedWindows : running.documentWindows;
    std::vector<HWND> local;
    std::span<const HWND> windows = candidates;
    if (app_->dockSettings_.runningAreaCurrentMonitorOnly && !candidates.empty())
    {
        const HMONITOR monitor = GetMonitor();
        const auto appendLocal = [&](const auto& group) {
            for (const HWND window : group)
            {
                const auto entry = std::ranges::find(running.windowMonitors, window, &std::pair<HWND, HMONITOR>::first);
                if (entry != running.windowMonitors.end() && app_->DockRunningAreaMonitor(entry->second) == monitor)
                    local.push_back(window);
            }
        };
        appendLocal(candidates);
        if (local.empty() && !running.documentWindows.empty()) appendLocal(running.trackedWindows);
        windows = local;
    }
    if (app_->dockTaskWindowTitles_.empty() || !app_->dockSettings_.ShowsWindowTitles(windows.size()))
        windows = {};
    return ResolveTitleGroup(running.identityKey, windows, RunningItemPresence(running));
}

DockContainer::WindowTitleLayout* DockContainer::MeasureWindowTitle(HWND window, int icon) const
{
    if (!app_ || !app_->dwriteFactory_) return nullptr;
    const auto found = app_->dockTaskWindowTitles_.find(window);
    if (found == app_->dockTaskWindowTitles_.end() || found->second.empty())
    {
        const auto cached = windowTitleLayouts_.find(window);
        return cached != windowTitleLayouts_.end() && cached->second.full ? &cached->second : nullptr;
    }
    const float fontSize = std::clamp(icon * .29f, 10.f, 20.f);
    const auto revision = snowdesktop::app_fonts::revision.load();
    auto& text = windowTitleLayouts_[window];
    if (text.title == found->second && text.fontSize == fontSize && text.fontRevision == revision)
        return text.full ? &text : nullptr;
    text = {};
    text.title = found->second;
    text.fontSize = fontSize;
    text.fontRevision = revision;
    const auto language = Locale::Instance().GetEffectiveLanguage();
    const std::wstring locale(language.begin(), language.end());
    auto* factory = app_->dwriteFactory_.Get();
    ComPtr<IDWriteTextFormat> format;
    if (FAILED(snowdesktop::app_fonts::CreateTextFormat(factory, L"Segoe UI",
        DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        fontSize, locale.empty() ? L"en-US" : locale.c_str(), &format))) return nullptr;
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (FAILED(factory->CreateTextLayout(text.title.c_str(), static_cast<UINT32>(text.title.size()),
        format.Get(), 65536.f, 100.f, &text.full))) return nullptr;
    DWRITE_TEXT_METRICS metrics{};
    if (SUCCEEDED(text.full->GetMetrics(&metrics))) text.fullWidth = metrics.width;
    return &text;
}

int DockContainer::WindowTitlePadding() const
{
    const int spacing = ScaledSpacing();
    const int inset = std::clamp(spacing / 2, 3, 6);
    return IsMergedWithStatusBar()
        ? FitMergedTitlePlateInset(inset, area_.bottom - area_.top, ItemIconSize(), spacing) : inset;
}

float DockContainer::WindowTitleWidthLimit() const
{
    return static_cast<float>(std::clamp(ItemIconSize() * 5 / 2, 84, 158) - 2 * WindowTitlePadding());
}

float DockContainer::WindowTitleExtent(HWND window) const
{
    const int icon = ItemIconSize();
    if (IsVertical()) return static_cast<float>(std::max(18, icon / 2 + ScaledSpacing()));
    const auto* text = MeasureWindowTitle(window, icon);
    const float width = text ? std::ceil(text->fullWidth) : 0.f;
    return std::min(width, WindowTitleWidthLimit()) + 2 * WindowTitlePadding();
}

float DockContainer::WindowTitleSlotUnits(WindowTitleGroup group) const
{
    if (!group.Visible()) return 0.f;
    float extent = static_cast<float>(2 * WindowTitlePadding());
    for (const auto window : group.windows) extent += WindowTitleExtent(window);
    return extent * group.amount / ItemPitch();
}

DockContainer::WindowTitleGeometry DockContainer::LayoutWindowTitleGroup(
    RECT base, RECT visual, WindowTitleGroup group) const
{
    if (!group.Visible() || IsRectEmpty(&visual)) return {{}, visual, {}};
    const int magnifiedIcon = GetElementIconSize(base, visual);
    const int size = std::max(1, static_cast<int>(std::lround(magnifiedIcon * group.itemPresence)));
    const int restingSize = std::max(1, static_cast<int>(std::lround(ItemIconSize() * group.itemPresence)));
    const int spacing = static_cast<int>(std::lround((ItemPitch() - ItemIconSize()) * group.itemPresence));
    int padding = static_cast<int>(std::lround(WindowTitlePadding() * group.amount * group.itemPresence));
    if (IsMergedWithStatusBar())
        padding = FitMergedTitlePlateInset(padding, base.bottom - base.top, restingSize, ScaledSpacing());
    // The slot supplies the same external gap as every icon-only item.
    // The capsule then owns the icon's internal inset on all three exposed edges.
    if (IsVertical())
    {
        const LONG left = visual.left + (visual.right - visual.left - size) / 2;
        const LONG plateLeft = base.left + (base.right - base.left - restingSize) / 2 - padding;
        const LONG top = visual.top + spacing / 2;
        const RECT plate{plateLeft, top, plateLeft + restingSize + 2 * padding, visual.bottom - (spacing + 1) / 2};
        const RECT icon{left, top + padding, left + size, top + padding + size};
        return {plate, icon, {plate.left, icon.bottom, plate.right, plate.bottom - padding}};
    }
    const LONG top = visual.top + (visual.bottom - visual.top - size) / 2;
    const LONG plateTop = base.top + (base.bottom - base.top - restingSize) / 2 - padding;
    const LONG left = visual.left + spacing / 2;
    const RECT plate{left, plateTop, visual.right - (spacing + 1) / 2, plateTop + restingSize + 2 * padding};
    const RECT icon{left + padding, top, left + padding + size, top + size};
    return {plate, icon, {icon.right, plate.top, plate.right - padding, plate.bottom}};
}

RECT DockContainer::WindowTitleIconRect(RECT base, RECT visual, WindowTitleGroup group) const
{
    return LayoutWindowTitleGroup(base, visual, group).icon;
}

RECT DockContainer::WindowTitlePreviewAnchor(RECT base, WindowTitleGroup group) const
{
    // Hovering a different title can move the painted capsule by a few pixels.
    // Anchor the shared preview to its resting center, or to the visible part
    // of that resting capsule in the scroll lane.
    const RECT plate = LayoutWindowTitleGroup(base, base, group).plate;
    const auto& layout = GetMagnificationLayout();
    if (layout.maxScrollOffset <= 0 || layout.ZoneOf(base) == MagnificationZone::Trailing) return plate;
    RECT visible{};
    IntersectRect(&visible, &plate, &layout.viewport);
    return visible;
}

std::vector<RECT> DockContainer::WindowTitleSegments(
    const WindowTitleGeometry& geometry, WindowTitleGroup group) const
{
    if (!group.Visible() || IsRectEmpty(&geometry.titles)) return {};
    const auto& area = geometry.titles;
    const bool vertical = IsVertical();
    std::vector<float> lengths;
    lengths.reserve(group.windows.size());
    float total = 0.f;
    for (const auto window : group.windows)
    {
        lengths.push_back(WindowTitleExtent(window));
        total += lengths.back();
    }
    const LONG leading = vertical ? area.top : area.left;
    const float scale = (vertical ? area.bottom - leading : area.right - leading) / total;
    float position = 0.f;
    std::vector<RECT> segments;
    segments.reserve(group.windows.size());
    for (const float length : lengths)
    {
        const LONG begin = leading + std::lround(position * scale);
        position += length;
        const LONG end = leading + std::lround(position * scale);
        if (vertical) segments.push_back({area.left, begin, area.right, end});
        else segments.push_back({begin, area.top, end, area.bottom});
    }
    return segments;
}

HWND DockContainer::WindowTitleAtPoint(POINT point, RECT* titleRect) const
{
    if (!app_ || !app_->dockSettings_.showWindowTitles || !ShowsRunningArea()) return nullptr;
    const auto hit = [&](RECT base, WindowTitleGroup group) -> HWND {
        if (!group.interactive) return nullptr;
        const RECT visual = GetElementVisualRect(base, point);
        const auto segments = WindowTitleSegments(LayoutWindowTitleGroup(base, visual, group), group);
        for (size_t index = 0; index < segments.size(); ++index)
        {
            const RECT segment = segments[index];
            if (PtInRect(&segment, point))
            {
                if (titleRect) *titleRect = segment;
                return group.windows[index];
            }
        }
        return nullptr;
    };
    if (const auto* entry = EntryAtPoint(point))
        return hit(entry->GetBounds(), EntryTitleGroup(entry->GetEntryIndex()));
    if (const auto* running = RunningItemAtPoint(point))
        return hit(running->GetBounds(), RunningTitleGroup(running->GetRunningIndex()));
    return nullptr;
}

RECT DockContainer::DrawWindowTitleGroup(ID2D1DeviceContext* context, RECT base, RECT visual,
    WindowTitleGroup group) const
{
    if (!context || !app_ || !app_->dwriteFactory_ || !group.Visible() || IsRectEmpty(&visual)) return visual;
    const auto geometry = LayoutWindowTitleGroup(base, visual, group);
    const bool vertical = IsVertical();
    const auto monitor = GetMonitor();
    const auto appearance = app_->CurrentDockAppearance(monitor);
    const bool light = appearance.contentTheme == 1;
    const auto& beauty = app_->iconBeautifySettings_;
    const float opacity = group.itemPresence * group.amount;
    const float surface = light ? .9f : .13f;
    const float material = beauty.backgroundStartR * .2126f + beauty.backgroundStartG * .7152f +
        beauty.backgroundStartB * .0722f;
    const bool lightPlate = beauty.enabled ? std::lerp(surface, material, beauty.backgroundOpacity * opacity) > .52f : light;
    const float ink = lightPlate ? .07f : .98f;
    app_->DrawDockControlBackground(context, geometry.plate, 0, !light,
        reinterpret_cast<std::uintptr_t>(group.windows.front()), monitor, true, opacity);
    ComPtr<ID2D1SolidColorBrush> brush;
    const auto color = D2D1::ColorF(ink, ink, ink, opacity);
    if (FAILED(context->CreateSolidColorBrush(color, &brush))) return geometry.icon;

    const POINT pointer = app_->lastMousePoint_;
    const auto& scroll = GetMagnificationLayout();
    const bool pointerCanReachTitle = scroll.maxScrollOffset <= 0 ||
        scroll.ZoneOf(base) == MagnificationZone::Trailing || IsPointInScrollViewport(pointer);
    const auto segments = WindowTitleSegments(geometry, group);
    const float textPadding = static_cast<float>(WindowTitlePadding());
    const int baseIconSize = ItemIconSize();
    D2D1_MATRIX_3X2_F transform{};
    context->GetTransform(&transform);
    for (size_t index = 0; index < segments.size(); ++index)
    {
        const HWND window = group.windows[index];
        if (!group.interactive && app_->dockSettings_.showWindowTitles && !app_->dockTaskWindowTitles_.contains(window))
            continue;
        auto* text = MeasureWindowTitle(window, baseIconSize);
        if (!text) continue;
        const RECT bounds = segments[index];
        if (IsRectEmpty(&bounds)) continue;
        if (index > 0)
        {
            brush->SetColor(D2D1::ColorF(ink, ink, ink, .23f * opacity));
            const float inset = vertical ? 5.f : 6.f;
            if (vertical && bounds.right - bounds.left > 2.f * inset)
                context->DrawLine(D2D1::Point2F(bounds.left + inset, static_cast<float>(bounds.top)),
                    D2D1::Point2F(bounds.right - inset, static_cast<float>(bounds.top)), brush.Get());
            if (!vertical && bounds.bottom - bounds.top > 2.f * inset)
                context->DrawLine(D2D1::Point2F(static_cast<float>(bounds.left), bounds.top + inset),
                    D2D1::Point2F(static_cast<float>(bounds.left), bounds.bottom - inset), brush.Get());
        }
        const bool hovered = group.interactive && group.amount >= .98f &&
            PtInRect(&bounds, pointer) && pointerCanReachTitle;
        const float width = std::min(bounds.right - bounds.left - 2.f * textPadding,
            WindowTitleWidthLimit());
        const float height = static_cast<float>(bounds.bottom - bounds.top);
        if (width < 4.f || height < 8.f) continue;

        auto* layout = text->full.Get();
        const float fullWidth = text->fullWidth;
        const float overflow = fullWidth - width;
        const float cycle = fullWidth + std::max(16.f, 2.f * text->fontSize);
        float travel = 0.f;
        if (hovered && overflow > 1.f)
        {
            const auto now = GetTickCount64();
            if (titleMarqueeWindow_ != window)
            {
                titleMarqueeWindow_ = window;
                titleMarqueeStart_ = now;
            }
            constexpr float delayMs = 500.f;
            constexpr float speed = .045f; // Pixels per millisecond at the normal size.
            const float elapsed = static_cast<float>(now - titleMarqueeStart_);
            travel = std::max(0.f, elapsed - delayMs) * speed;
            titleMarqueeAnimating_ = true;
            app_->EnsureUiAnimationFrame();
        }
        else if (titleMarqueeWindow_ == window)
        {
            titleMarqueeWindow_ = nullptr;
            titleMarqueeAnimating_ = false;
        }
        const float offset = std::fmod(travel, cycle);
        const float left = bounds.left + textPadding;
        const float top = static_cast<float>(bounds.top);
        const float originY = top + (height - layout->GetMaxHeight()) * .5f;
        const float centerOffset = vertical ? std::max(0.f, width - fullWidth) * .5f : 0.f;
        const float origin = left + centerOffset - offset;
        ComPtr<ID2D1LinearGradientBrush> fade;
        if (overflow > 0.f)
        {
            const float ramp = std::min(12.f, width * .25f) / width;
            auto leading = color;
            auto trailing = color;
            leading.a *= 1.f - std::min(1.f, travel / 3.f);
            trailing.a *= 1.f - std::min(1.f, (overflow + travel) / 3.f);
            const D2D1_GRADIENT_STOP stops[]{{0.f, leading}, {ramp, color},
                {1.f - ramp, color}, {1.f, trailing}};
            ComPtr<ID2D1GradientStopCollection> collection;
            if (SUCCEEDED(context->CreateGradientStopCollection(stops, ARRAYSIZE(stops), &collection)))
                context->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
                    D2D1::Point2F(left - origin, 0.f),
                    D2D1::Point2F(left + width - origin, 0.f)), collection.Get(), &fade);
        }
        context->PushAxisAlignedClip(D2D1::RectF(left, top, left + width, top + height), D2D1_ANTIALIAS_MODE_ALIASED);
        // Keep the measured line layout stable and let Direct2D position the
        // glyphs between pixels as the capsule grows.
        context->SetTransform(D2D1::Matrix3x2F::Translation(origin, originY) * transform);
        auto textColor = color;
        if (fade)
        {
            // Apply the edge fade to palette glyphs as well as ordinary text.
            textColor.a = 1.0f;
            const auto fadeBounds = D2D1::RectF(left - origin, top - originY,
                left + width - origin, top + height - originY);
            context->PushLayer(D2D1::LayerParameters(fadeBounds, nullptr,
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), 1.0f, fade.Get()), nullptr);
        }
        brush->SetColor(textColor);
        snowdesktop::DrawColorTextLayout(context, D2D1::Point2F(0.f, 0.f), layout, brush.Get(),
            D2D1_DRAW_TEXT_OPTIONS_NO_SNAP);
        if (offset + width > cycle)
            snowdesktop::DrawColorTextLayout(context, D2D1::Point2F(cycle, 0.f), layout, brush.Get(),
                D2D1_DRAW_TEXT_OPTIONS_NO_SNAP);
        if (fade) context->PopLayer();
        context->SetTransform(transform);
        context->PopAxisAlignedClip();
    }
    return geometry.icon;
}

DockContainer::PresentationState DockContainer::CapturePresentationState() const
{
    return {area_, magnificationFocusRect_, scrollOffset_,
        magnificationEntry_, singleMagnification_, entryRemovals_, presentationMotion_, keyboardFocusKey_,
        widgetScrollOffsets_};
}

bool DockContainer::RestorePresentationState(const PresentationState& state)
{
    if (!EqualRect(&area_, &state.reservedArea))
        return false;

    // BuildSlots anchors the restored viewport against the new model. The
    // focus resolver then checks ownership, pointer leave and suppression
    // before the replacement container's first presentation.
    scrollOffset_ = state.scrollOffset;
    widgetScrollOffsets_ = state.widgetScrollOffsets;
    magnificationFocusRect_ = state.focusRect;
    magnificationEntry_ = state.entry;
    singleMagnification_ = state.single;
    if (state.removals) entryRemovals_ = state.removals;
    if (state.motion) presentationMotion_ = state.motion;
    keyboardFocusKey_ = state.keyboardFocusKey;
    ReconcileEntryRemovals();
    InvalidateSlots();
    return true;
}

void DockContainer::SetReservedArea(RECT area)
{
    if (area_.left == area.left && area_.top == area.top &&
        area_.right == area.right && area_.bottom == area.bottom)
        return;

    area_ = area;
    InvalidateSlots();
    hoveredTitleLayout_ = {};
    hoveredTitleBoundsCacheText_.clear();
    hoveredTitleBoundsCacheBody_.clear();
    hoveredTitleBoundsCacheAnchor_ = {};
    hoveredTitleBoundsCacheArea_ = {};
    hoveredTitleBoundsCache_ = {};
    magnificationFocusRect_ = {};
    magnificationEntry_ = {};
    singleMagnification_ = {};
    presentationMotion_->hover = {};
}

RECT DockContainer::GetDesktopItemVisualRect(
    size_t itemIndex, POINT pointer) const
{
    if (!app_ || itemIndex >= app_->items_.size())
        return {};
    for (const auto& item : entryItems_)
    {
        if (!item ||
            item->GetEntryType() != DockEntryType::DesktopItem ||
            app_->FindItemIndexByKey(item->GetReference()) != itemIndex)
            continue;
        return GetElementVisualRect(item->GetBounds(), pointer);
    }
    for (const auto& item : frequentItems_)
    {
        if (item && item->GetItemIndex() == itemIndex)
            return GetElementVisualRect(item->GetBounds(), pointer);
    }
    return {};
}

bool DockContainer::IsVertical() const
{
    return app_ && (Position() == DockPosition::Left ||
        Position() == DockPosition::Right);
}

bool DockContainer::IsEdgeAttached() const
{
    return app_ && MonitorLayout().edgeAttached;
}

bool DockContainer::UsesSingleIsland() const
{
    const auto layout = MonitorLayout();
    return app_ && !layout.edgeAttached && layout.singleIsland;
}

bool DockContainer::UsesSpreadEdge() const
{
    const auto layout = MonitorLayout();
    return layout.edgeAttached && !layout.edgeCentered;
}

bool DockContainer::IsMergedWithStatusBar() const
{
    if (!app_ || !app_->statusBar_ || !IsEdgeAttached()) return false;
    RECT screen = area_;
    OffsetRect(&screen, app_->virtualLeft_, app_->virtualTop_);
    // The merge survives layout and graphics recovery. Presentation separately
    // waits for the shared strip's approved bounds and rendered first frame.
    return app_->statusBar_->MergesDock(MonitorFromRect(&screen, MONITOR_DEFAULTTONULL));
}

bool DockContainer::SharesStatusBarAppearance() const
{
    // Input is deliberately disabled while the shared strip animates. That
    // must not switch the Dock back to a second, independently drawn chrome.
    return IsMergedWithStatusBar();
}

void DockContainer::RefreshEntryGroupCounts() const
{
    const std::uint64_t generation =
        GetSlotGeneration();
    if (entryGroupCountGeneration_ == generation)
        return;

    mainEntryCount_ =
        app_ ? app_->DockMainEntryCount() : 0;
    folderEntryCount_ =
        app_ ? app_->DockFolderEntryCount() : 0;
    separatorEntryCount_ = 0;
    folderSeparatorCount_ = 0;
    hiddenSystemPins_.clear();
    hiddenMainPinCount_ = 0;
    quickSearchEntryIndex_ = static_cast<size_t>(-1);
    if (entries_)
        for (size_t i = 0; i < entries_->size(); ++i)
        {
            const auto& entry = (*entries_)[i];
            const auto type = entry.type;
            if (type == DockEntryType::Separator) ++(i < mainEntryCount_ ? separatorEntryCount_ : folderSeparatorCount_);
            if (type == DockEntryType::QuickSearch) quickSearchEntryIndex_ = i;
            // Retain the model index for future Show and drag insertion, but
            // reserve no space for system icons absent from the Shell model.
            if (app_ && type == DockEntryType::DesktopItem &&
                snowdesktop::IsStandardDesktopIconClsid(entry.reference) &&
                app_->FindItemIndexByKey(entry.reference) >= app_->items_.size())
            {
                hiddenSystemPins_.push_back(i);
                if (i < mainEntryCount_) ++hiddenMainPinCount_;
            }
        }
    entryGroupCountGeneration_ = generation;
}

float DockContainer::FixedEntryUnits() const
{
    RefreshEntryGroupCounts();
    float units = static_cast<float>(mainEntryCount_ - hiddenMainPinCount_) -
        static_cast<float>(separatorEntryCount_) * (1.0f - SeparatorSlotUnits());
    if (app_ && ShowsRunningArea() &&
        (app_->dockSettings_.showWindowTitles || !presentationMotion_->groups.empty()))
        for (size_t index = 0; index < mainEntryCount_; ++index)
            units += WindowTitleSlotUnits(EntryTitleGroup(index));
    return units;
}

float DockContainer::FolderEntryUnits() const
{
    RefreshEntryGroupCounts();
    const bool hiddenSearch = app_ && !app_->dockSettings_.showQuickSearchButton &&
        quickSearchEntryIndex_ < mainEntryCount_ + folderEntryCount_;
    const auto hiddenFolders = hiddenSystemPins_.size() - hiddenMainPinCount_;
    float units = static_cast<float>(folderEntryCount_ - hiddenFolders - static_cast<size_t>(hiddenSearch)) -
        static_cast<float>(folderSeparatorCount_) * (1.0f - SeparatorSlotUnits());
    if (app_ && app_->dockSettings_.freeItemOrder && ShowsRunningArea() &&
        (app_->dockSettings_.showWindowTitles || !presentationMotion_->groups.empty()))
        for (size_t index = mainEntryCount_; index < mainEntryCount_ + folderEntryCount_; ++index)
            units += WindowTitleSlotUnits(EntryTitleGroup(index));
    const float extent = units + static_cast<float>(HasImplicitSearchSlot()) + AdditionalSlotUnits(true);
    // Keep the trailing drop area usable as the last file icon animates out.
    return app_ && (extent <= 0.0f || app_->IsDockRunningDragExplorer()) ? std::max(0.5f, extent) : extent;
}

float DockContainer::SeparatorSlotUnits() const
{
    return static_cast<float>(ScaledSeparatorGap()) / static_cast<float>(ItemPitch());
}

size_t DockContainer::ModelEntryCount() const
{
    return entries_ ? entries_->size() : 0;
}

bool DockContainer::HasImplicitSearchSlot() const
{
    RefreshEntryGroupCounts();
    return app_ && app_->dockSettings_.showQuickSearchButton && quickSearchEntryIndex_ >= ModelEntryCount();
}

size_t DockContainer::SortableEntryCount() const
{
    RefreshEntryGroupCounts();
    return mainEntryCount_;
}

size_t DockContainer::FolderEntryCount() const
{
    RefreshEntryGroupCounts();
    return folderEntryCount_;
}

size_t DockContainer::FolderEntryBegin() const
{
    return SortableEntryCount();
}

bool DockContainer::IsRecycleBinDrag() const
{
    if (!app_) return false;
    const auto& sources = app_->dragSession_.SourceList().entries;
    return sources.size() == 1 && sources.front().kind == DropSourceKind::DesktopIcon &&
        _wcsicmp(sources.front().desktopKey.c_str(), kDesktopIconClsidRecycleBin) == 0;
}

bool DockContainer::IsFolderDragSource(Item* source) const
{
    if (!app_) return false;
    if (auto* dockItem = dynamic_cast<DockEntryItem*>(source))
    {
        const size_t index = dockItem->GetEntryIndex();
        if (index >= app_->dockEntries_.size()) return false;
        const auto& entry = app_->dockEntries_[index];
        if (app_->IsRecycleBinDockEntry(entry))
            return !app_->dockSettings_.freeItemOrder ||
                entry.freeOrderSection.value_or(DockEntrySection::Files) == DockEntrySection::Files;
        return entry.type == DockEntryType::QuickSearch ||
            (entry.type == DockEntryType::Separator && entry.freeOrderSection == DockEntrySection::Files) ||
            app_->IsFolderDockEntry(entry);
    }
    if (auto* widget = dynamic_cast<Widget*>(source))
    {
        const DesktopWidget* data = widget->GetWidgetData();
        return data &&
            (data->type == DesktopWidgetType::FolderMapping || data->type == DesktopWidgetType::FileCategories ||
             data->type == DesktopWidgetType::FileGroup);
    }
    if (auto* groupEntry =
            dynamic_cast<FileGroupEntryItem*>(
                source))
    {
        const size_t widgetIndex =
            app_->FindWidgetIndexById(
                groupEntry->
                    GetChildWidgetId());
        return widgetIndex <
                app_->widgets_.size() &&
            (app_->widgets_[widgetIndex].type == DesktopWidgetType::FolderMapping ||
             app_->widgets_[widgetIndex].type == DesktopWidgetType::FileCategories);
    }
    const DesktopItem* item = nullptr;
    if (const auto* icon = dynamic_cast<const DesktopIcon*>(source))
        item = icon->GetDesktopItem();
    else if (const auto* frequent = dynamic_cast<const DockFrequentItem*>(source);
        frequent && frequent->GetItemIndex() < app_->items_.size())
        item = &app_->items_[frequent->GetItemIndex()];
    if (item)
    {
        const std::wstring& reference =
            item->layoutKey.empty()
            ? item->parsingName
            : item->layoutKey;
        const DockEntry probe{
            DockEntryType::DesktopItem,
            reference,
            true,
        };
        return app_->IsRecycleBinDockEntry(probe) || app_->ResolveDockFolderTarget(
            probe).kind !=
                snowdesktop::item_location::FolderTargetKind::None;
    }
    if (auto* folderEntry =
            dynamic_cast<FolderEntryIcon*>(source))
    {
        return snowdesktop::dock_drop_rules::
            IsFolderSourceTarget(
                snowdesktop::item_location::
                    ResolveFolderTarget(
                        folderEntry->GetPath()).kind);
    }
    return false;
}

bool DockContainer::HasOnlyFolderDragSource() const
{
    if (!app_) return false;
    const auto& sourceItems = app_->dragSession_.Items();
    if (sourceItems.empty())
    {
        if (app_->dragDropController_.
                IsExternalDragActive())
            return app_->dragDropController_.
                ExternalSummary().foldersOnly;
        const auto moving = app_->MovingWidgetIndex();
        if (moving >= app_->widgets_.size()) return false;
        const auto type = app_->widgets_[moving].type;
        return type == DesktopWidgetType::FolderMapping || type == DesktopWidgetType::FileGroup ||
            type == DesktopWidgetType::FileCategories;
    }
    return std::all_of(sourceItems.begin(), sourceItems.end(),
        [this](Item* source) { return IsFolderDragSource(source); });
}

bool DockContainer::HasMixedFolderDragSource() const
{
    if (!app_ || app_->dockSettings_.freeItemOrder) return false;
    bool folders = false, main = false;
    if (app_->dragDropController_.IsExternalDragActive())
        for (const auto& path : app_->externalFileDropPaths_)
        {
            const bool folder = snowdesktop::item_location::ResolveFolderTarget(path).kind !=
                snowdesktop::item_location::FolderTargetKind::None;
            (folder ? folders : main) = true;
        }
    for (auto* source : app_->dragSession_.Items())
        (IsFolderDragSource(source) ? folders : main) = true;
    return folders && main;
}

snowdesktop::dock_folder_rules::InsertRange DockContainer::GetDragInsertRange(POINT point) const
{
    const auto main = SortableEntryCount();
    const bool freeOrder = app_ && app_->dockSettings_.freeItemOrder;
    const auto end = SortableFileEnd(entries_, freeOrder);
    const auto folders = end - main;
    if (freeOrder)
    {
        const auto& sources = app_->dragSession_.SourceList().entries;
        const bool searchDrag = std::any_of(sources.begin(), sources.end(),
            [](const auto& source) { return source.fromDock && source.dockEntryType == DockEntryType::QuickSearch; });
        return snowdesktop::dock_folder_rules::GroupInsertRange(searchDrag || GetSectionAtPoint(point) == DockEntrySection::Files, main, folders);
    }
    if (IsRecycleBinDrag())
    {
        // Grouped layout places Recycle Bin last, following Quick Search.
        const size_t count = ModelEntryCount();
        const bool alreadyInDock = count && snowdesktop::dock_drop_model::IsRecycleBinEntry(entries_->back());
        const size_t index = alreadyInDock ? count - 1 : count;
        return {index, index};
    }
    if (HasMixedFolderDragSource()) return {0, end};
    return snowdesktop::dock_folder_rules::GroupInsertRange(HasOnlyFolderDragSource(), main, folders);
}

int DockContainer::ItemIconSize() const
{
    if (!app_) return kIconSize;
    if (IsMergedWithStatusBar())
    {
        const int height = static_cast<int>(area_.bottom - area_.top);
        const int padding = snowdesktop::MergedDockVerticalPadding(height, ScaledSpacing());
        const int available = std::max(1, height - 2 * padding);
        return std::max(1, static_cast<int>(std::round(available * ClampMergedDockIconScale(MonitorLayout().mergedIconScale))));
    }
    const POINT center{
        (area_.left + area_.right) / 2,
        (area_.top + area_.bottom) / 2
    };
    const GridPage* page = app_->GridPageFromPoint(center);
    const int baseIconSize = page ? app_->GetDockPageItemIconSize(*page) : kIconSize;
    return std::max(1, static_cast<int>(std::round(
        baseIconSize * ClampDockScale(MonitorLayout().thicknessScale))));
}

int DockContainer::ItemPitch() const
{
    return std::max(1, ItemIconSize() + ScaledSpacing());
}

int DockContainer::ScaledSpacing() const
{
    const float scale = app_
        ? ResolveDockScale(MonitorLayout(), IsMergedWithStatusBar()) : 1.0f;
    return std::max(1, static_cast<int>(std::round(kDockSpacing * scale)));
}

int DockContainer::ScaledSeparatorGap() const
{
    const float scale = app_
        ? ResolveDockScale(MonitorLayout(), IsMergedWithStatusBar()) : 1.0f;
    return std::max(1, static_cast<int>(std::round(kDockSeparatorGap * scale)));
}

float DockContainer::RunningSlotUnits() const
{
    if (!app_ || !ShowsRunningArea()) return 0.0f;
    const int pitch = ItemPitch();
    const float iconFraction = IsVertical() ? 0.0f : static_cast<float>(ItemIconSize()) / pitch;
    float units = 0.0f;
    for (const size_t index : RunningAppIndices())
    {
        const auto& running = app_->dockUnpinnedRunningApps_[index];
        const float presence = RunningItemPresence(running);
        units += RunningItemSlotUnits(running, iconFraction, presence) +
            WindowTitleSlotUnits(RunningTitleGroup(index)) * presence;
    }
    return units + RunningDividerAmount() * ScaledSeparatorGap() / pitch;
}

float DockContainer::RunningDividerAmount() const
{
    float icons = 0.0f, thumbnails = 0.0f;
    for (const auto index : RunningAppIndices())
    {
        const auto& running = app_->dockUnpinnedRunningApps_[index];
        (running.minimizedThumbnail ? thumbnails : icons) += RunningItemPresence(running);
    }
    return std::min({1.0f, icons, thumbnails});
}

int DockContainer::EdgeMargin() const
{
    if (app_)
    {
        const POINT center{
            (area_.left + area_.right) / 2,
            (area_.top + area_.bottom) / 2
        };
        const GridPage* page = app_->GridPageFromPoint(center);
        if (page)
            return app_->GetDockPageEdgeMargin(*page, IsVertical());
    }
    return ScaleDockEdgeDistance(IsVertical() ? kGridMarginX : kGridMarginY,
        app_ ? MonitorLayout().edgeDistanceScale : 1.0f);
}

BarStyle DockContainer::GetInsertionStyle() const
{
    return IsVertical() ? BarStyle::HBar : BarStyle::VBar;
}

size_t DockContainer::Capacity() const
{
    return std::numeric_limits<size_t>::max();
}

bool DockContainer::HasCapacity(size_t additional) const
{
    return entries_ && additional <= Capacity() - entries_->size();
}

size_t DockContainer::PendingFileCount(bool folders) const
{
    if (!app_ || app_->pendingLandingCaches_.empty()) return 0;
    size_t count = 0;
    const auto monitor = GetMonitor();
    for (const auto& request : app_->pendingLandingCaches_)
        if (request.dockMonitor && request.dockMonitor == monitor && request.waitingForFiles)
        {
            if (request.files.empty() && (request.dockSection == DockEntrySection::Files) == folders) ++count;
            for (const auto& file : request.files)
                if ((request.dockSection ? *request.dockSection == DockEntrySection::Files : file.appearance->isDirectory) == folders)
                    ++count;
        }
    return count;
}

float DockContainer::AdditionalSlotUnits(bool folders) const
{
    return EntryRemovalUnits(folders) + static_cast<float>(PendingFileCount(folders));
}

float DockContainer::EmptyRunningDragFixedUnits() const
{
    // Use the existing separator gap beside Start. Without Start, reserve a
    // narrow leading target so the running list cannot fill the entire lane.
    return app_ && app_->dockRunningDrag_ && !ShowDockWindowsButton(app_->dockSettings_) &&
        SortableEntryCount() == 0 ? SeparatorSlotUnits() : 0.f;
}

RECT DockContainer::GetBounds() const
{
    ReconcileEntryRemovals();
    return BoundsForRunningUnits(RunningSlotUnits());
}

unsigned DockContainer::WidgetDpi() const
{
    if (!app_) return 96;
    const POINT center{area_.left + (area_.right - area_.left) / 2,
        area_.top + (area_.bottom - area_.top) / 2};
    const auto* page = app_->GridPageFromPoint(center);
    return page && page->dpiX ? page->dpiX : 96;
}

int DockContainer::WidgetPadding() const
{
    return snowdesktop::DockWidgetPadding(ScaledSpacing());
}

int DockContainer::WidgetGap() const
{
    return snowdesktop::DockWidgetIslandGap(ScaledSpacing());
}

std::vector<snowdesktop::DockWidgetItem> DockContainer::GetWidgetItems(int thickness, unsigned dpi, bool vertical,
    bool withInsertion) const
{
    if (!app_) return {};
    const auto monitor = GetMonitor();
    auto widgets = app_->GetDockWidgetItems(monitor, std::max(1, thickness - 2 * WidgetPadding()), dpi, vertical);
    if (!withInsertion) return widgets;
    const auto preview = app_->GetDockWidgetInsertionPreview(monitor);
    if (!preview || preview->length <= 0) return widgets;

    const auto inTargetRegion = [&](const auto& item) { return item.trailing == preview->trailing; };
    auto at = std::find_if(widgets.begin(), widgets.end(), [&](const auto& item) {
        return inTargetRegion(item) && item.id == preview->neighbor;
    });
    if (at != widgets.end())
    {
        if (preview->afterNeighbor) ++at;
    }
    else
    {
        std::size_t relative = 0;
        at = std::find_if(widgets.begin(), widgets.end(), [&](const auto& item) {
            return inTargetRegion(item) && relative++ == preview->index;
        });
    }
    // Resolve against the original identities before removing the moving source.
    widgets.insert(at, snowdesktop::DockWidgetItem{{}, preview->trailing, preview->length, true});
    if (!preview->source.empty())
        std::erase_if(widgets, [&](const auto& item) { return item.id == preview->source; });
    return widgets;
}

RECT DockContainer::BoundsForRunningUnits(float runningUnits, bool withInsertion) const
{
    const size_t frequentCount = app_
        ? app_->GetFrequentDockItemIndices(MonitorLayout(), GetMonitor()).size() : 0;
    const bool showWindowsButton = app_ && ShowDockWindowsButton(app_->dockSettings_);
    const auto axis = snowdesktop::dock_entry_removal::LayoutDockAxis(
        showWindowsButton, FixedEntryUnits() + EmptyRunningDragFixedUnits() + AdditionalSlotUnits(false),
        runningUnits, static_cast<float>(frequentCount),
        FolderEntryUnits());
    const bool vertical = IsVertical();
    const int iconSize = ItemIconSize();
    const int slotLength = ItemPitch();
    const int spacing = ScaledSpacing();
    const int separatorGap = ScaledSeparatorGap();
    const int desiredLength = snowdesktop::dock_running_animation::AxisLength(axis.units, slotLength) + spacing +
        snowdesktop::dock_running_animation::AxisLength(axis.gaps, separatorGap);
    const int areaWidth = std::max(1, static_cast<int>(area_.right - area_.left));
    const int areaHeight = std::max(1, static_cast<int>(area_.bottom - area_.top));
    const int maxLength = std::max(1,
        (vertical ? areaHeight : areaWidth) - spacing * 2);
    const int desiredThickness = iconSize + spacing * 2;
    const int thickness = std::min(desiredThickness,
        vertical ? areaWidth : areaHeight);
    auto ends = std::array<int, 2>{};
    int centralCapacity = maxLength;
    const bool merged = IsMergedWithStatusBar();
    const bool edgeAttached = IsEdgeAttached();
    const bool singleIsland = UsesSingleIsland();
    if (app_ && !merged)
    {
        const auto widgets = GetWidgetItems(thickness, WidgetDpi(), vertical, withInsertion);
        if (!widgets.empty())
        {
            const int axisLength = vertical ? areaHeight : areaWidth;
            const int gap = WidgetGap();
            const int itemGap = WidgetPadding();
            const int endPadding = snowdesktop::DockWidgetEndPadding(itemGap);
            const auto desired = snowdesktop::DockWidgetRegionLengths(widgets, endPadding, itemGap, axisLength);
            const int minimumMiddle = std::min(desiredLength, std::min(axisLength, slotLength + spacing));
            if (singleIsland)
            {
                ends = snowdesktop::AllocateSingleIslandWidgetLengths(desired, maxLength - minimumMiddle);
                centralCapacity = maxLength - ends[0] - ends[1];
            }
            else
            {
                const int widgetAxisLength = edgeAttached ? axisLength : maxLength;
                const int maximumEnd = std::max(0, (widgetAxisLength - minimumMiddle) / 2);
                const bool spread = UsesSpreadEdge();
                const auto preview = std::find_if(widgets.begin(), widgets.end(),
                    [](const auto& item) { return item.insertionPreview; });
                for (std::size_t side = 0; side < ends.size(); ++side)
                {
                    if (!desired[side] || maximumEnd <= gap) continue;
                    int minimumEnd = slotLength + 2 * (endPadding - (edgeAttached ? itemGap : 0));
                    if (preview != widgets.end() && preview->trailing == (side == 1))
                        minimumEnd = std::max(minimumEnd, std::min(preview->length, axisLength) + 2 * endPadding);
                    const int regionLength = spread ? desired[side] : std::min(desired[side], minimumEnd);
                    ends[side] = std::min(maximumEnd, regionLength + gap);
                }
                const int reserved = spread ? ends[0] + ends[1] : 2 * std::max(ends[0], ends[1]);
                centralCapacity = std::max(1, std::min(maxLength, widgetAxisLength - reserved));
            }
        }
    }
    const int length = std::min(desiredLength, centralCapacity);
    if (merged)
    {
        const int left = area_.left + (areaWidth - length) / 2;
        const int top = area_.top + (areaHeight - thickness) / 2;
        return {left, top, left + length, top + thickness};
    }
    if (edgeAttached)
    {
        const int leading = vertical ? area_.top : area_.left;
        const int trailing = vertical ? area_.bottom : area_.right;
        const int centered = leading + (trailing - leading - length) / 2;
        const int start = UsesSpreadEdge() ? leading + ends[0] : centered;
        const int end = UsesSpreadEdge() ? trailing - ends[1] : centered + length;
        switch (Position())
        {
        case DockPosition::Top:
            return RECT{ start, area_.top, end, area_.top + thickness };
        case DockPosition::Left:
            return RECT{ area_.left, start, area_.left + thickness, end };
        case DockPosition::Right:
            return RECT{ area_.right - thickness, start, area_.right, end };
        case DockPosition::Bottom:
        default:
            return RECT{ start, area_.bottom - thickness, end, area_.bottom };
        }
    }
    const int edgeDistance = EdgeMargin();
    const int innerGap = 0;
    // Center the combined island while keeping the main slots in their own viewport.
    const int endDifference = singleIsland ? ends[0] - ends[1] : 0;
    if (vertical)
    {
        const int left = app_ && Position() == DockPosition::Left
            ? area_.left + edgeDistance
            : area_.left + innerGap;
        const int top = area_.top + (areaHeight - length + endDifference) / 2;
        return RECT{ left, top, left + thickness, top + length };
    }
    const int left = area_.left + (areaWidth - length + endDifference) / 2;
    const int top = app_ && Position() == DockPosition::Top
        ? area_.top + edgeDistance
        : area_.top + innerGap;
    return RECT{ left, top, left + length, top + thickness };
}

const DockContainer::MagnificationLayout& DockContainer::GetMagnificationLayout() const
{
    const auto& slots = const_cast<DockContainer*>(this)->GetSlots();
    if (!magnificationLayout_) magnificationLayout_ = std::make_unique<MagnificationLayout>();
    auto& layout = *magnificationLayout_;
    if (layout.slotGeneration == GetSlotGeneration()) return layout;

    // Hit testing, preview positioning and painting can inspect the same
    // slots several times for one pointer sample. Reuse their geometry until
    // the model, scroll offset or title animation rebuilds the slots.
    layout.slotGeneration = GetSlotGeneration();
    layout.candidates.clear();
    layout.scrollCells.clear();
    layout.wideItems.clear();
    layout.titleCells.clear();
    layout.titleGroups.clear();
    layout.thumbnailCells.clear();
    layout.separators.clear();
    for (auto& track : layout.tracks)
    {
        track.scale = 0.f;
        track.cells.clear();
        track.painted.clear();
    }
    ReconcileEntryRemovals();
    const float runningUnits = RunningSlotUnits();
    layout.bounds = BoundsForRunningUnits(runningUnits);
    const auto scroll = ResolveScrollLayout(layout.bounds, runningUnits);
    layout.viewport = scroll.viewport;
    layout.maxScrollOffset = scroll.maxOffset;
    layout.scrollsFiles = scroll.includesFiles;
    layout.windowsButton = GetWindowsButtonRect(layout.bounds);
    layout.edgeAnchored = layout.maxScrollOffset > 0 ||
        snowdesktop::dock_magnification::UsesEdgeAnchoredMagnification(
            UsesSpreadEdge(), IsMergedWithStatusBar());

    auto& candidates = layout.candidates;
    const size_t fixedCount = SortableEntryCount();
    const size_t folderBegin = FolderEntryBegin();
    const size_t folderEnd = folderBegin + FolderEntryCount();
    const bool vertical = IsVertical();
    const int pitch = ItemPitch();
    candidates.reserve(slots.size() + 1);
    const auto include = [&](const RECT& cell) {
        if (IsRectEmpty(&cell)) return;
        candidates.push_back(cell);
        const LONG length = vertical ? cell.bottom - cell.top : cell.right - cell.left;
        if (length > pitch + 1) layout.wideItems.push_back(cell);
    };
    include(layout.windowsButton);
    const bool scrollWave = layout.maxScrollOffset > 0 && MonitorLayout().hoverEffect == 2;
    RECT candidateViewport = layout.viewport;
    if (scrollWave)
    {
        const int reach = 2 * snowdesktop::dock_magnification::MaximumWaveAxisShift(ItemIconSize(), 0, 2.f);
        InflateRect(&candidateViewport, vertical ? 0 : reach, vertical ? reach : 0);
    }
    const auto includeVisible = [&](const RECT& cell) {
        if (scrollWave && !IsRectEmpty(&cell)) layout.scrollCells.push_back(cell);
        RECT visible{};
        if (layout.maxScrollOffset <= 0 || IntersectRect(&visible, &cell, &candidateViewport)) include(cell);
    };
    const auto includeTitle = [&](const RECT& cell, WindowTitleGroup titles) {
        if (!titles.Visible()) return;
        layout.titleCells.push_back(cell);
        layout.titleGroups.push_back(titles);
    };
    const auto includeSlot = [&](size_t index, MagnificationZone zone) {
        if (!slots[index]) return;
        const RECT cell = slots[index]->GetBounds();
        if (IsRectEmpty(&cell)) return;
        if (entries_ && index < entries_->size() && (*entries_)[index].type == DockEntryType::Separator)
            layout.separators.emplace_back(cell, zone);
        else
        {
            if (zone == MagnificationZone::Leading) includeVisible(cell);
            else include(cell);
            includeTitle(cell, EntryTitleGroup(index));
        }
    };
    for (size_t index = 0; index < fixedCount && index < slots.size(); ++index)
        includeSlot(index, MagnificationZone::Leading);
    for (const auto& item : runningItems_)
        if (item && RunningItemInteractive(item->GetRunningIndex()))
        {
            includeVisible(item->GetBounds());
            const size_t index = item->GetRunningIndex();
            includeTitle(item->GetBounds(), RunningTitleGroup(index));
            if (app_->dockUnpinnedRunningApps_[index].minimizedThumbnail)
                layout.thumbnailCells.push_back(item->GetBounds());
        }
    for (const auto& item : frequentItems_)
        if (item)
            includeVisible(item->GetBounds());

    const auto filesZone = layout.scrollsFiles ? MagnificationZone::Leading : MagnificationZone::Trailing;
    layout.leadingCount = candidates.size();
    for (size_t index = folderBegin; index < folderEnd && index < slots.size(); ++index)
        includeSlot(index, filesZone);
    if (HasImplicitSearchSlot() && !slots.empty())
    {
        const RECT search = slots.back()->GetBounds();
        if (layout.scrollsFiles) includeVisible(search);
        else include(search);
    }
    if (layout.scrollsFiles) layout.leadingCount = candidates.size();
    return layout;
}

bool DockContainer::IsMagnificationSuppressed() const
{
    if (!app_)
        return true;
    return snowdesktop::dock_magnification::
        ShouldSuppressMagnification(
            app_->widgetAction_ ==
                DesktopApp::WidgetAction::Resize,
            app_->IsDockContainerInteractionVisible(this));
}

float DockContainer::GetMaximumMagnificationScale() const
{
    if (!app_ || IsMagnificationSuppressed())
        return 1.0f;
    return snowdesktop::dock_magnification::ResolveFocusScale(
        MonitorLayout().hoverEffect,
        MonitorLayout().hoverScale,
        snowdesktop::animation::RuntimeAnimationsEnabled());
}

float DockContainer::GetCurrentMagnificationScale() const
{
    const float maximum = GetMaximumMagnificationScale();
    return app_ && MonitorLayout().hoverEffect == 2
        ? magnificationEntry_.FocusScale(maximum) : maximum;
}

bool DockContainer::IsTitleTransitioning() const
{
    return std::ranges::any_of(presentationMotion_->groups, [](const auto& entry) {
        return entry.second.presence.IsAnimating();
    });
}

bool DockContainer::IsRunningMonitorTransitioning() const
{
    return !presentationMotion_->runningMonitorPresence.empty();
}

bool DockContainer::IsMagnificationAnimating() const
{
    return magnificationEntry_.IsAnimating() || singleMagnification_.IsAnimating() ||
        titleMarqueeAnimating_ || IsTitleTransitioning() || IsRunningMonitorTransitioning();
}

bool DockContainer::AdvanceMagnificationAnimation(double nowMilliseconds)
{
    if (!IsMagnificationAnimating())
        return false;
    // Reconcile leave, drag suppression and preference changes before another
    // frame, even if the pointer stopped moving after entering the Dock.
    if (!app_ || !app_->IsDockContainerInteractionVisible(this))
    {
        titleMarqueeAnimating_ = false;
        titleMarqueeWindow_ = nullptr;
        magnificationFocusRect_ = {};
        magnificationEntry_ = {};
        singleMagnification_ = {};
        presentationMotion_->hover = {};
        if (IsRunningMonitorTransitioning())
        {
            presentationMotion_->runningMonitorPresence.clear();
            InvalidateSlots();
        }
        if (IsTitleTransitioning())
        {
            for (auto& entry : presentationMotion_->groups)
                entry.second.presence.SetVisible(entry.second.presence.Visible(), nowMilliseconds, false);
            InvalidateSlots();
        }
    }
    else
    {
        if (IsRunningMonitorTransitioning())
        {
            auto& transitions = presentationMotion_->runningMonitorPresence;
            if (app_->dockSettings_.runningAreaCurrentMonitorOnly && ShowsRunningArea() &&
                snowdesktop::animation::RuntimeAnimationsEnabled())
            {
                for (auto& entry : transitions) entry.second.Advance(nowMilliseconds);
                std::erase_if(transitions, [](const auto& entry) { return !entry.second.IsAnimating(); });
            }
            else transitions.clear();
            InvalidateSlots();
        }
        if (IsTitleTransitioning())
        {
            for (auto& entry : presentationMotion_->groups)
                entry.second.presence.Advance(nowMilliseconds);
            InvalidateSlots();
        }
        ResolveMagnificationFocusRect(app_->lastMousePoint_, GetMagnificationLayout());
        magnificationEntry_.Advance(nowMilliseconds);
        singleMagnification_.Advance(nowMilliseconds);
    }
    return true; // The terminal frame still needs to be presented.
}

int DockContainer::GetLaunchAnimationPadding(bool reserveForLaunch) const
{
    if (!app_)
        return 0;
    const int iconSize = static_cast<int>(std::ceil(
        ItemIconSize() * GetMaximumMagnificationScale()));
    return snowdesktop::dock_launch_animation::PaddingPixels(
        iconSize, MonitorLayout().launchEffect == 1 &&
            snowdesktop::animation::RuntimeAnimationsEnabled(),
        !app_->dockLaunchBounces_.empty(), reserveForLaunch);
}

RECT DockContainer::ResolveMagnificationFocusRect(POINT pointer, const MagnificationLayout& layout) const
{
    if (IsMagnificationSuppressed())
    {
        magnificationFocusRect_ = {};
        magnificationEntry_ = {};
        singleMagnification_ = {};
        presentationMotion_->hover = {};
        return RECT{};
    }

    const auto& candidates = layout.candidates;
    const auto& windowsButton = layout.windowsButton;
    const bool hasOverflow = layout.maxScrollOffset > 0;
    // The currently painted fixed controls can occlude the scrolling lane.
    const RECT viewport = GetVisualScrollViewport(pointer, layout, magnificationFocusRect_);
    const bool pointerInViewport = IsVertical()
        ? pointer.y >= viewport.top && pointer.y < viewport.bottom
        : pointer.x >= viewport.left && pointer.x < viewport.right;
    const auto pointerVisibleFor = [&](const RECT& candidate) {
        return !hasOverflow || pointerInViewport || EqualRect(&candidate, &windowsButton) ||
            layout.ZoneOf(candidate) == MagnificationZone::Trailing;
    };
    const auto previous = std::find_if(
        candidates.begin(), candidates.end(),
        [&](const RECT& candidate) {
            return EqualRect(
                &candidate,
                &magnificationFocusRect_) != FALSE;
        });
    // A pin/reorder can move every cell before this sample. Its old focus
    // still owns hover retention even though no new cell has that rectangle.
    const bool magnificationActive = !IsRectEmpty(&magnificationFocusRect_);
    const bool wave = MonitorLayout().hoverEffect == 2;
    const bool fixedWave = hasOverflow && wave;
    const bool compactWave = wave && !layout.edgeAnchored;
    const auto* host = magnificationActive ? app_->FindPersistentDockHost(this) : nullptr;
    const bool inHoverBridge = host && host->active && host->frameReady &&
        host->presentedFootprint.ContainsHoverBridge(pointer);

    auto centerDistanceSquared = [&](const RECT& rect) {
        const long long dx = static_cast<long long>(pointer.x) -
            (static_cast<long long>(rect.left) + rect.right) / 2;
        const long long dy = static_cast<long long>(pointer.y) -
            (static_cast<long long>(rect.top) + rect.bottom) / 2;
        return dx * dx + dy * dy;
    };
    const auto resolveRawFocus = [&]() {
        RECT best{};
        long long bestDistance = std::numeric_limits<long long>::max();
        if (fixedWave)
        {
            using snowdesktop::DockWidgetAxisEnd;
            using snowdesktop::DockWidgetAxisRect;
            using snowdesktop::DockWidgetAxisStart;
            const bool vertical = IsVertical();
            const RECT start = MagnifyElementRect(windowsButton, magnificationFocusRect_, pointer, layout);
            const RECT leadingSeam = DockWidgetAxisRect(start, vertical,
                DockWidgetAxisEnd(start, vertical), DockWidgetAxisStart(viewport, vertical));
            // Give the gap between the clipped scroll lane and a fixed
            // control a wave target. Otherwise growth can move the viewport
            // past a stationary pointer and repeatedly start the exit.
            if (PtInRect(&start, pointer) || PtInRect(&leadingSeam, pointer)) return windowsButton;
            const auto trailing = layout.ForZone(MagnificationZone::Trailing);
            for (const RECT& candidate : trailing)
            {
                const RECT painted = MagnifyElementRect(candidate, magnificationFocusRect_, pointer, layout);
                if (PtInRect(&painted, pointer)) return candidate;
                if (&candidate == trailing.data())
                {
                    const RECT trailingSeam = DockWidgetAxisRect(painted, vertical,
                        DockWidgetAxisEnd(viewport, vertical), DockWidgetAxisStart(painted, vertical));
                    if (PtInRect(&trailingSeam, pointer)) return candidate;
                }
            }
        }
        if ((wave || !layout.wideItems.empty()) && previous != candidates.end())
        {
            // The current item can extend over its resting neighbors.
            // Match the painted cells while the pointer is inside the Dock.
            int nearestAxisDistance = std::numeric_limits<int>::max();
            const bool vertical = IsVertical();
            const int axis = vertical ? pointer.y : pointer.x;
            const bool inCrossBand = vertical
                ? pointer.x >= layout.bounds.left && pointer.x < layout.bounds.right
                : pointer.y >= layout.bounds.top && pointer.y < layout.bounds.bottom;
            const bool lookAlongPaintedRow = wave && (inHoverBridge || (compactWave && inCrossBand));
            int first = std::numeric_limits<int>::max();
            int last = std::numeric_limits<int>::min();
            for (const RECT& candidate : candidates)
            {
                if (!pointerVisibleFor(candidate)) continue;
                RECT painted = MagnifyElementRect(candidate, *previous, pointer, layout);
                if (hasOverflow && !EqualRect(&candidate, &windowsButton) &&
                    layout.ZoneOf(candidate) == MagnificationZone::Leading)
                {
                    auto& begin = vertical ? painted.top : painted.left;
                    auto& end = vertical ? painted.bottom : painted.right;
                    begin = std::max(begin, vertical ? viewport.top : viewport.left);
                    end = std::min(end, vertical ? viewport.bottom : viewport.right);
                }
                if (PtInRect(&painted, pointer)) return candidate;
                if (!lookAlongPaintedRow || IsRectEmpty(&painted)) continue;
                // At the exposed edge, the pointer can be higher than the
                // next icon. Use the animated intervals along the Dock.
                const int start = vertical ? painted.top : painted.left;
                const int end = vertical ? painted.bottom : painted.right;
                first = std::min(first, start);
                last = std::max(last, end);
                const int distance = std::max({0, start - axis, axis - end + 1});
                if (distance < nearestAxisDistance)
                {
                    nearestAxisDistance = distance;
                    best = candidate;
                }
            }
            if (!IsRectEmpty(&best) && (!compactWave || (axis >= first && axis < last))) return best;
            // After acquisition the compact track owns its live footprint.
            // Resting slots or a side widget cannot keep the wave open after
            // the pointer leaves the painted application lane.
            if (compactWave) return RECT{};
        }
        for (const RECT& candidate : candidates)
        {
            if (!pointerVisibleFor(candidate) || !PtInRect(&candidate, pointer))
                continue;
            const long long distance =
                centerDistanceSquared(candidate);
            if (distance < bestDistance)
            {
                best = candidate;
                bestDistance = distance;
            }
        }
        if (!IsRectEmpty(&best))
            return best;

        const RECT separatorHoverBounds =
            snowdesktop::dock_magnification::
                ResolveFocusInteractionBounds(
                    layout.bounds,
                    Position(),
                    ItemIconSize(),
                    magnificationActive,
                    GetMaximumMagnificationScale());
        if (PtInRect(&separatorHoverBounds, pointer))
        {
            RECT nearest{};
            long long nearestDistance =
                std::numeric_limits<long long>::max();
            int nearestAxisDistance =
                std::numeric_limits<int>::max();
            const bool vertical = IsVertical();
            const int axis = vertical ? pointer.y : pointer.x;
            const bool mixedWidths = !layout.wideItems.empty();
            for (const RECT& candidate : candidates)
            {
                if (!pointerVisibleFor(candidate)) continue;
                const int start = vertical ? candidate.top : candidate.left;
                const int end = vertical ? candidate.bottom : candidate.right;
                const int axisDistance = mixedWidths
                    ? std::max({0, start - axis, axis - end})
                    : std::abs(start + (end - start) / 2 - axis);
                const long long distance =
                    centerDistanceSquared(candidate);
                const bool nearer = mixedWidths
                    ? std::pair{axisDistance, distance} < std::pair{nearestAxisDistance, nearestDistance}
                    : distance < nearestDistance;
                if (nearer)
                {
                    nearest = candidate;
                    nearestDistance = distance;
                    nearestAxisDistance =
                        axisDistance;
                }
            }
            const int separatorReach =
                ItemPitch() / 2 +
                ScaledSeparatorGap();
            if (!IsRectEmpty(&nearest) &&
                (!layout.edgeAnchored ||
                    nearestAxisDistance <=
                        separatorReach))
            {
                return nearest;
            }
        }

        // The expanded visual bounds are a retention area, not an
        // acquisition area. Entering from the desktop must first reach the
        // base Dock; otherwise the icons appear to magnify at a distance.
        if (!magnificationActive)
            return RECT{};

        const RECT interactive =
            snowdesktop::dock_magnification::
                ExpandInteractionBounds(
                    layout.bounds,
                    Position(),
                    ItemIconSize(),
                    GetMaximumMagnificationScale(), MonitorLayout().hoverEffect == 1);
        if (!PtInRect(&interactive, pointer))
            return RECT{};

        for (const RECT& candidate : candidates)
        {
            if (!pointerVisibleFor(candidate)) continue;
            const RECT magnified = MagnifyElementRect(candidate, candidate, pointer, layout);
            if (!PtInRect(&magnified, pointer))
                continue;
            const long long distance =
                centerDistanceSquared(candidate);
            if (distance < bestDistance)
            {
                best = candidate;
                bestDistance = distance;
            }
        }
        return best;
    };

    RECT nextFocus = resolveRawFocus();
    if (previous != candidates.end() && pointerVisibleFor(*previous) &&
        EqualRect(&nextFocus, &*previous) == FALSE)
    {
        if (IsRectEmpty(&nextFocus))
        {
            const RECT previousVisual = MagnifyElementRect(*previous, *previous, pointer, layout);
            const RECT retention =
                snowdesktop::dock_magnification::
                    ExpandFocusRetentionBounds(
                        previousVisual);
            if (PtInRect(&retention, pointer) || inHoverBridge)
                nextFocus = *previous;
        }
        else if (!compactWave && !(wave && inHoverBridge) && layout.wideItems.empty() &&
            layout.ZoneOf(*previous) == layout.ZoneOf(nextFocus) &&
            (!hasOverflow || (EqualRect(&*previous, &windowsButton) != FALSE) ==
                (EqualRect(&nextFocus, &windowsButton) != FALSE)))
        {
            const bool vertical = IsVertical();
            const int previousCenter = vertical
                ? (previous->top + previous->bottom) / 2
                : (previous->left + previous->right) / 2;
            const int nextCenter = vertical
                ? (nextFocus.top + nextFocus.bottom) / 2
                : (nextFocus.left + nextFocus.right) / 2;
            const int pointerAxis =
                vertical ? pointer.y : pointer.x;
            if (!snowdesktop::dock_magnification::
                    HasCrossedFocusSwitchBoundary(
                        previousCenter, nextCenter,
                        pointerAxis, ItemPitch()))
            {
                nextFocus = *previous;
            }
        }
    }

    // Dirty-bound probes for an earlier sample must leave the live owner alone.
    if (app_ && pointer.x == app_->lastMousePoint_.x &&
        pointer.y == app_->lastMousePoint_.y)
    {
        const bool startingWave = IsRectEmpty(&magnificationFocusRect_) && !magnificationEntry_.IsAnimating();
        magnificationFocusRect_ = nextFocus;
        const auto settings = MonitorLayout();
        const bool enabled = GetMaximumMagnificationScale() > 1.f;
        const bool waveEnabled = enabled && settings.hoverEffect == 2;
        const double now = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
        const double duration = snowdesktop::animation::RuntimeDurationScale();
        const int pointerAxis = IsVertical() ? pointer.y : pointer.x;
        auto& motion = presentationMotion_->hover;
        if (waveEnabled)
        {
            if (!IsRectEmpty(&nextFocus))
            {
                if (startingWave)
                {
                    motion.entryCell = nextFocus;
                    motion.entryAxis = pointerAxis;
                }
                motion.focus = nextFocus;
                motion.axis = pointerAxis;
            }
        }
        else motion = {};
        magnificationEntry_.SetHovered(waveEnabled && !IsRectEmpty(&nextFocus),
            now, duration, waveEnabled);
        if (settings.hoverEffect == 1 && enabled)
        {
            RECT zoomTarget = nextFocus;
            const auto title = std::ranges::find_if(layout.titleCells, [&](const RECT& rect) {
                return EqualRect(&rect, &nextFocus) != FALSE;
            });
            if (title != layout.titleCells.end())
            {
                const auto& group = layout.titleGroups[static_cast<size_t>(title - layout.titleCells.begin())];
                const RECT visual = MagnifyElementRect(nextFocus, nextFocus, pointer, layout);
                const RECT icon = LayoutWindowTitleGroup(nextFocus, visual, group).icon;
                if (!PtInRect(&icon, pointer)) zoomTarget = {};
            }
            // Retarget a relaid-out live hover through SetTarget, preserving
            // its amplitude/deadline. Only an absent replacement drops an
            // owner whose geometry no longer exists.
            const RECT visualOwner = singleMagnification_.CurrentRect();
            if (IsRectEmpty(&nextFocus) && !IsRectEmpty(&visualOwner) && std::none_of(candidates.begin(), candidates.end(),
                [&](const RECT& candidate) { return EqualRect(&candidate, &visualOwner) != FALSE; }))
                singleMagnification_ = {};
            singleMagnification_.SetTarget(zoomTarget, now, duration, pointerAxis);
        }
        else singleMagnification_ = {};
        if (IsMagnificationAnimating())
            app_->EnsureUiAnimationFrame();
    }
    return nextFocus;
}

snowdesktop::dock_magnification::SingleFocusGeometry
DockContainer::GetSingleMagnificationGeometry(
    const RECT& baseRect, const MagnificationLayout& layout) const
{
    const RECT visualOwner = singleMagnification_.CurrentRect();
    if (IsRectEmpty(&visualOwner) || GetMaximumMagnificationScale() <= 1.0f) return {};
    std::span<const RECT> zoneRects = layout.candidates;
    if (layout.edgeAnchored)
    {
        const auto zone = layout.ZoneOf(baseRect);
        if (zone == MagnificationZone::None || zone != layout.ZoneOf(visualOwner)) return {};
        zoneRects = layout.ForZone(zone);
    }
    std::vector<RECT> candidates(zoneRects.begin(), zoneRects.end());
    if (layout.maxScrollOffset > 0)
    {
        const RECT start = layout.windowsButton;
        const bool startOwner = EqualRect(&visualOwner, &start) != FALSE;
        if ((EqualRect(&baseRect, &start) != FALSE) != startOwner) return {};
        std::erase_if(candidates, [&](const RECT& candidate) {
            return (EqualRect(&candidate, &start) != FALSE) != startOwner;
        });
    }
    const auto isTitle = [&](const RECT& cell) {
        return std::ranges::any_of(layout.titleCells, [&](const RECT& title) {
            return EqualRect(&cell, &title) != FALSE;
        });
    };
    if (isTitle(visualOwner))
    {
        return {visualOwner, {}, snowdesktop::dock_magnification::GrowthForScale(
            singleMagnification_.Scale(), ItemIconSize()), 0, IsVertical()};
    }
    std::erase_if(candidates, isTitle);
    return snowdesktop::dock_magnification::ResolveSingleFocusGeometry(
        candidates, IsVertical(), singleMagnification_.PointerAxis(), ItemIconSize(), singleMagnification_.Scale());
}

RECT DockContainer::MagnifyElementRect(const RECT& baseRect, const RECT& focusRect,
    POINT pointer, const MagnificationLayout& layout) const
{
    if (!app_) return baseRect;
    const auto settings = MonitorLayout();
    if (settings.hoverEffect == 0) return baseRect;
    namespace magnification = snowdesktop::dock_magnification;
    const int iconSize = ItemIconSize();
    const bool vertical = IsVertical();
    const bool single = settings.hoverEffect == 1;
    const bool hasOverflow = layout.maxScrollOffset > 0;
    const auto zone = layout.edgeAnchored ? layout.ZoneOf(baseRect) : MagnificationZone::None;
    const bool inScrollLane = hasOverflow && zone == MagnificationZone::Leading &&
        !EqualRect(&baseRect, &layout.windowsButton);
    const auto& motion = presentationMotion_->hover;
    const bool waveExiting = IsRectEmpty(&focusRect) && IsRectEmpty(&magnificationFocusRect_) &&
        magnificationEntry_.IsAnimating();
    const RECT& waveFocus = waveExiting ? motion.focus : focusRect;
    const int pointerAxis = waveExiting ? motion.axis : (vertical ? pointer.y : pointer.x);

    auto gapZone = layout.SeparatorZoneOf(baseRect);
    // Exiting cells occupy space but are not focus or wave targets. Move
    // them with the same gap as any adjacent manual dividers.
    if (gapZone == MagnificationZone::None && zone == MagnificationZone::None && !entryRemovalCells_.empty())
    {
        const auto& removals = entryRemovals_->Entries();
        for (const auto& [index, cell] : entryRemovalCells_)
        {
            if (index >= removals.size() || !EqualRect(&cell, &baseRect)) continue;
            gapZone = !layout.scrollsFiles && removals[index].group == snowdesktop::dock_entry_removal::Group::Folder
                ? MagnificationZone::Trailing : MagnificationZone::Leading;
            break;
        }
    }
    if (gapZone != MagnificationZone::None)
    {
        const auto start = [vertical](const RECT& rect) { return vertical ? rect.top : rect.left; };
        const auto end = [vertical](const RECT& rect) { return vertical ? rect.bottom : rect.right; };
        const auto cells = layout.edgeAnchored ? layout.ForZone(gapZone) : std::span<const RECT>(layout.candidates);
        const RECT* before = nullptr;
        const RECT* after = nullptr;
        for (const RECT& cell : cells)
        {
            if (end(cell) <= start(baseRect) && (!before || end(cell) > end(*before))) before = &cell;
            if (start(cell) >= end(baseRect) && (!after || start(cell) < start(*after))) after = &cell;
        }
        const LONG beforeShift = before ? end(MagnifyElementRect(*before, focusRect, pointer, layout)) - end(*before) : 0;
        const LONG afterShift = after ? start(MagnifyElementRect(*after, focusRect, pointer, layout)) - start(*after) : 0;
        // Like the automatic divider, follow the midpoint of the gap. A run
        // of manual dividers keeps the offsets between its strokes.
        const LONG shift = before && after ? std::lround((beforeShift + afterShift) * .5f) : beforeShift + afterShift;
        RECT painted = baseRect;
        OffsetRect(&painted, vertical ? 0 : shift, vertical ? shift : 0);
        return painted;
    }

    if (!single)
    {
        const float scale = GetCurrentMagnificationScale();
        if (IsRectEmpty(&waveFocus) || scale <= 1.f ||
            (layout.edgeAnchored && zone == MagnificationZone::None)) return baseRect;
        const bool start = hasOverflow && EqualRect(&baseRect, &layout.windowsButton);
        const bool trailingBand = zone == MagnificationZone::Trailing;
        const auto leading = [vertical](const RECT& cell) { return vertical ? cell.top : cell.left; };
        const auto trailing = [vertical](const RECT& cell) { return vertical ? cell.bottom : cell.right; };
        const float axis = static_cast<float>(pointerAxis);
        auto& track = layout.tracks[start ? 0 : trailingBand ? 2 : 1];
        if (track.scale != scale || track.pointer != axis)
        {
            track.scale = scale;
            track.pointer = axis;
            if (track.cells.empty())
            {
                if (start) track.cells.push_back(layout.windowsButton);
                else if (inScrollLane) track.cells = layout.scrollCells;
                else
                {
                    const auto cells = layout.edgeAnchored ? layout.ForZone(zone) : std::span<const RECT>(layout.candidates);
                    track.cells.assign(cells.begin(), cells.end());
                }
            }
            const int spacing = ScaledSpacing();
            magnification::VariableTrackOptions options;
            options.position = settings.position;
            options.iconSize = iconSize;
            options.pitch = ItemPitch();
            options.scale = scale;
            options.pointer = axis;
            options.safeStart = static_cast<float>(leading(area_) + spacing / 2);
            options.safeEnd = static_cast<float>(trailing(area_) - (spacing + 1) / 2);
            options.titleInset = WindowTitlePadding();
            options.titles = layout.titleCells;
            options.thumbnails = layout.thumbnailCells;
            options.entryCell = motion.entryCell;
            options.entryPointer = static_cast<float>(motion.entryAxis);
            if (start)
            {
                options.waveAnchor = magnification::WaveTrackAnchor::Leading;
                options.seam = static_cast<float>(std::max(0L, leading(layout.viewport) - trailing(layout.windowsButton)));
                options.scrollFromSeam = static_cast<float>(scrollOffset_);
            }
            else if (hasOverflow && trailingBand && !track.cells.empty())
            {
                options.waveAnchor = magnification::WaveTrackAnchor::Trailing;
                const RECT& first = *std::ranges::min_element(track.cells, {}, leading);
                options.seam = static_cast<float>(std::max(0L, leading(first) - trailing(layout.viewport)));
                options.scrollFromSeam = static_cast<float>(layout.maxScrollOffset - scrollOffset_);
            }
            else if (inScrollLane)
            {
                options.scrolls = true;
                options.scrollBefore = static_cast<float>(scrollOffset_);
                options.scrollAfter = static_cast<float>(layout.maxScrollOffset - scrollOffset_);
                const RECT& fixed = layout.windowsButton;
                if (!IsRectEmpty(&fixed))
                {
                    (void)MagnifyElementRect(fixed, focusRect, pointer, layout);
                    options.scrollStartShift = layout.tracks[0].terminalShift;
                }
                const auto files = layout.ForZone(MagnificationZone::Trailing);
                if (!files.empty())
                {
                    const RECT& first = *std::ranges::min_element(files, {}, leading);
                    (void)MagnifyElementRect(first, focusRect, pointer, layout);
                    options.scrollEndShift = layout.tracks[2].terminalShift;
                }
            }
            else if (layout.edgeAnchored)
            {
                const auto firstBand = layout.ForZone(MagnificationZone::Leading);
                const auto lastBand = layout.ForZone(MagnificationZone::Trailing);
                if (!firstBand.empty() && !lastBand.empty())
                {
                    const float boundary = std::midpoint(
                        static_cast<float>(trailing(*std::ranges::max_element(firstBand, {}, trailing))),
                        static_cast<float>(leading(*std::ranges::min_element(lastBand, {}, leading))));
                    if (trailingBand) options.safeStart = std::max(options.safeStart, boundary + spacing * .5f);
                    else options.safeEnd = std::min(options.safeEnd, boundary - spacing * .5f);
                }
            }
            track.painted = magnification::ResolveVariableTrack(track.cells, options);
            if (hasOverflow && (start || trailingBand) && !track.cells.empty())
            {
                // Solve the scroll endpoint against its own fixed geometry.
                // The current clip may already be blending into the next card.
                const auto boundary = [&](const RECT& rect) { return start ? trailing(rect) : leading(rect); };
                const auto first = std::ranges::min_element(track.cells, {}, leading);
                const auto index = static_cast<size_t>(first - track.cells.begin());
                const LONG rest = boundary(*first);
                if (options.scrollFromSeam > 0.f)
                {
                    options.scrollFromSeam = 0.f;
                    const auto endpoint = magnification::ResolveVariableTrack(track.cells, options);
                    track.terminalShift = static_cast<float>(boundary(endpoint[index]) - rest);
                }
                else track.terminalShift = static_cast<float>(boundary(track.painted[index]) - rest);
            }
        }
        const auto cell = std::ranges::find_if(track.cells, [&](const RECT& rect) {
            return EqualRect(&rect, &baseRect) != FALSE;
        });
        if (cell == track.cells.end()) return baseRect;
        if (inScrollLane)
        {
            RECT underStart{};
            if (IntersectRect(&underStart, &baseRect, &layout.windowsButton) &&
                axis < leading(GetVisualScrollViewport(pointer, layout, focusRect))) return baseRect;
        }
        // The scroll viewport clips the painted track. Falling back to the
        // resting cell here can draw a hidden item underneath its neighbor.
        return track.painted[static_cast<size_t>(cell - track.cells.begin())];
    }

    const auto geometry = GetSingleMagnificationGeometry(baseRect, layout);
    int shift = geometry.AxisShiftFor(baseRect);
    int total = geometry.leadingGrowth + geometry.trailingGrowth;
    int axisGrowth = geometry.GrowthFor(baseRect);
    for (const auto& owner : {geometry.leading, geometry.trailing})
    {
        if (vertical || IsRectEmpty(&owner) || std::ranges::none_of(layout.thumbnailCells, [&](const RECT& thumbnail) {
                return EqualRect(&thumbnail, &owner) != FALSE;
            })) continue;
        const int extra = std::lround(geometry.GrowthFor(owner) *
            (snowdesktop::dock_window_thumbnail::kHorizontalCardAspectRatio - 1.f));
        total += extra;
        if (EqualRect(&owner, &baseRect)) axisGrowth += extra;
        else shift += geometry.Center(baseRect) < geometry.Center(owner) ? -extra / 2 : (extra + 1) / 2;
    }
    if (inScrollLane)
    {
        shift += FitScrollMagnificationShift(total / 2, total - total / 2, scrollOffset_, layout.maxScrollOffset);
    }
    return magnification::MagnifyRect(baseRect, settings.position, geometry.ScaleFor(baseRect, iconSize),
        iconSize, shift, true, axisGrowth);
}

RECT DockContainer::GetElementVisualRect(
    RECT baseRect, POINT pointer) const
{
    // Hidden controls retain a zero-sized logical insertion boundary. They
    // must not acquire growth, displacement or an invisible drag hit area.
    if (IsRectEmpty(&baseRect)) return baseRect;
    const auto& layout = GetMagnificationLayout();
    return MagnifyElementRect(baseRect, ResolveMagnificationFocusRect(pointer, layout), pointer, layout);
}

int DockContainer::GetElementIconSize(const RECT& baseRect, const RECT& visualRect) const
{
    return snowdesktop::dock_magnification::IconSizeForVisualRect(
        baseRect, visualRect, ItemIconSize());
}

RECT DockContainer::EdgeChromeBounds(RECT bounds) const
{
    if (!IsEdgeAttached() || IsMergedWithStatusBar()) return bounds;
    if (IsVertical())
    {
        bounds.top = area_.top;
        bounds.bottom = area_.bottom;
    }
    else
    {
        bounds.left = area_.left;
        bounds.right = area_.right;
    }
    return bounds;
}

RECT DockContainer::GetVisualPanelBounds(POINT pointer) const
{
    if (IsMagnificationSuppressed())
        return EdgeChromeBounds(GetBounds());
    const auto& layout = GetMagnificationLayout();
    return GetVisualPanelBounds(pointer, layout, ResolveMagnificationFocusRect(pointer, layout));
}

RECT DockContainer::GetVisualIslandBounds(POINT pointer) const
{
    RECT panel = GetVisualPanelBounds(pointer);
    if (UsesSingleIsland())
        for (const auto& region : LayoutWidgetRegions(true, &panel))
            UnionRect(&panel, &panel, &region.bounds);
    return panel;
}

RECT DockContainer::RestingIslandBounds() const
{
    RECT panel = EdgeChromeBounds(GetBounds());
    if (UsesSingleIsland())
        for (const auto& region : LayoutWidgetRegions(true, &panel))
            UnionRect(&panel, &panel, &region.bounds);
    return panel;
}

RECT DockContainer::AdjoiningStatusBarBounds(const RECT& dockBounds,
    const PersonalizationSettings& appearance) const
{
    if (!app_ || !app_->statusBar_ || !app_->dockAppBars_) return {};
    const HMONITOR monitor = GetMonitor();
    if (!app_->dockAppBars_->ApprovedArea(monitor)) return {};
    const auto layout = app_->generalSettings_.statusBar.MonitorLayout(app_->BarRoleForMonitor(monitor));
    const HWND window = app_->statusBar_->RegisteredAppBarWindow(monitor);
    RECT bounds{};
    if (!window || !IsWindowVisible(window) || !GetWindowRect(window, &bounds)) return {};
    OffsetRect(&bounds, -app_->virtualLeft_, -app_->virtualTop_);
    return snowdesktop::StatusBarTouchesDock(bounds, layout.position, dockBounds) &&
        snowdesktop::StatusBarGlassMatchesDock(app_->statusBar_->AppearanceForMonitor(monitor), appearance)
        ? bounds : RECT{};
}

RECT DockContainer::GetVisualPanelBounds(POINT pointer, const MagnificationLayout& layout, const RECT& focus) const
{
    RECT panel = EdgeChromeBounds(layout.bounds);
    if (IsRectEmpty(&focus) && IsRectEmpty(&singleMagnification_.CurrentRect()) &&
        !magnificationEntry_.IsAnimating())
        return panel;

    const bool hasOverflow = layout.maxScrollOffset > 0;
    const bool followPaintedEnds = !hasOverflow && !IsEdgeAttached() && !IsMergedWithStatusBar() &&
        MonitorLayout().hoverEffect == 2;
    RECT restingCells{}, paintedCells{};
    const RECT& viewport = layout.viewport;
    const RECT& windowsButton = layout.windowsButton;
    for (const RECT& candidate : layout.candidates)
    {
        RECT visual = MagnifyElementRect(candidate, focus, pointer, layout);
        if (hasOverflow && !EqualRect(&candidate, &windowsButton) &&
            layout.ZoneOf(candidate) == MagnificationZone::Leading)
        {
            // The panel encloses painted content, not the hidden part of a
            // scrolled cell. Fixed controls can still grow at either end.
            if (IsVertical())
            {
                visual.top = std::max(visual.top, viewport.top);
                visual.bottom = std::min(visual.bottom, viewport.bottom);
            }
            else
            {
                visual.left = std::max(visual.left, viewport.left);
                visual.right = std::min(visual.right, viewport.right);
            }
            if (IsRectEmpty(&visual)) continue;
        }
        if (followPaintedEnds)
        {
            UnionRect(&restingCells, &restingCells, &candidate);
            UnionRect(&paintedCells, &paintedCells, &visual);
        }
        else
        {
            panel = snowdesktop::dock_magnification::
                ExtendPanelAlongDockAxis(panel, visual, Position(), ScaledSpacing() / 2);
        }
    }
    if (followPaintedEnds && !IsRectEmpty(&paintedCells))
    {
        // Retain the original end padding as the painted strip translates.
        // Unioning the resting plate would leave an empty tail at one side.
        if (IsVertical())
        {
            panel.top += paintedCells.top - restingCells.top;
            panel.bottom += paintedCells.bottom - restingCells.bottom;
        }
        else
        {
            panel.left += paintedCells.left - restingCells.left;
            panel.right += paintedCells.right - restingCells.right;
        }
    }
    if (!IsMergedWithStatusBar())
        panel = snowdesktop::dock_magnification::ClipPanelToWorkArea(panel, area_);
    if (app_->statusBar_ && !IsMergedWithStatusBar())
    {
        const auto monitor = GetMonitor();
        MONITORINFO info{sizeof(info)};
        if (GetMonitorInfoW(monitor, &info))
        {
            RECT workArea = app_->statusBar_->AvailableWorkArea(monitor, info.rcMonitor);
            OffsetRect(&workArea, -app_->virtualLeft_, -app_->virtualTop_);
            panel = snowdesktop::dock_magnification::ClipPanelToWorkArea(panel, workArea);
        }
    }
    return panel;
}

float DockContainer::TitleTooltipScale() const
{
    const RECT bounds = GetBounds();
    const auto* page = app_ ? app_->GridPageFromPoint({(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2}) : nullptr;
    return page ? static_cast<float>(page->dpiX) / 96.f : 1.f;
}

RECT DockContainer::CalculateTitleTooltipBounds(const std::wstring& title, const std::wstring& body,
    const RECT& hoveredBounds, const RECT& placementArea) const
{
    if (!app_ || (title.empty() && body.empty()) || !app_->dwriteFactory_) return {};
    const float scale = TitleTooltipScale();
    snowdesktop::NativeTooltipTextLayout measured;
    if (body.empty())
    {
        ComPtr<IDWriteTextFormat> format;
        if (FAILED(snowdesktop::CreateNativeTooltipTextFormat(app_->dwriteFactory_.Get(), &format, scale, false))) return {};
        snowdesktop::NativeTooltipLayoutOptions options;
        options.scale = scale;
        options.centered = true;
        if (FAILED(snowdesktop::MeasureNativeTooltip(app_->dwriteFactory_.Get(), format.Get(), {}, title,
            300.f * scale, 96.f * scale, measured, options))) return {};
    }
    else
    {
        SIZE available{};
        if (!IsRectEmpty(&placementArea))
        {
            available.cx = std::max(1L, placementArea.right - placementArea.left - 2 * kDockTooltipWorkAreaMargin);
            available.cy = std::max(1L, placementArea.bottom - placementArea.top - 2 * kDockTooltipWorkAreaMargin);
        }
        if (FAILED(snowdesktop::MeasureDockWidgetTooltip(app_->dwriteFactory_.Get(), title, body,
            scale, available, measured))) return {};
    }
    hoveredTitleLayout_ = measured;
    return PositionTitleTooltipBounds(hoveredBounds, static_cast<int>(std::ceil(measured.width)),
        static_cast<int>(std::ceil(measured.height)), placementArea);
}

RECT DockContainer::PositionTitleTooltipBounds(
    const RECT& hoveredBounds,
    int tooltipWidth,
    int tooltipHeight,
    const RECT& placementArea) const
{
    if (!app_ || IsRectEmpty(&hoveredBounds) ||
        tooltipWidth <= 0 || tooltipHeight <= 0)
        return RECT{};

    constexpr int tooltipGap = 8;
    RECT tooltip = snowdesktop::dock_magnification::
        AnchorTooltipBounds(
            hoveredBounds,
            Position(),
            tooltipWidth,
            tooltipHeight,
            tooltipGap);
    OffsetRect(&tooltip, 0, 4);

    if (!IsRectEmpty(&placementArea))
    {
        const LONG minLeft = placementArea.left + kDockTooltipWorkAreaMargin;
        const LONG minTop = placementArea.top + kDockTooltipWorkAreaMargin;
        const LONG maxLeft = std::max(minLeft, placementArea.right - tooltipWidth - kDockTooltipWorkAreaMargin);
        const LONG maxTop = std::max(minTop, placementArea.bottom - tooltipHeight - kDockTooltipWorkAreaMargin);
        tooltip.left = std::clamp(tooltip.left, minLeft, maxLeft);
        tooltip.top = std::clamp(tooltip.top, minTop, maxTop);
        tooltip.right = tooltip.left + tooltipWidth;
        tooltip.bottom = tooltip.top + tooltipHeight;
    }
    return tooltip;
}

RECT DockContainer::GetHoveredTitleBounds(POINT pointer, std::wstring& stackId) const
{
    if (!app_ || IsMagnificationSuppressed() || app_->IsPointOccludedByOpenPopup(pointer) ||
        app_->dragSession_.IsActive() || app_->dragDropController_.IsTransportActive() ||
        app_->WidgetPlacementDragActive() ||
        !app_->quickNavigation_->animation.IsHidden() || app_->quickNavigation_->open ||
        app_->HasActiveContextMenuSession())
        return RECT{};

    const auto* host = app_->FindPersistentDockHost(this);
    if (host && app_->statusBar_ && app_->statusBar_->HasInteractionSession(host->monitor))
        return RECT{};

    std::wstring title;
    std::wstring body;
    RECT baseBounds{};
    RECT widgetTooltipAnchor{};
    if (DockEntryItem* entry = EntryAtPoint(pointer))
    {
        if (EntryTitleGroup(entry->GetEntryIndex()).Visible()) return {};
        title = entry->GetTitle();
        baseBounds = entry->GetBounds();
    }
    else if (DockRunningItem* running =
        RunningItemAtPoint(pointer))
    {
        if (RunningTitleGroup(running->GetRunningIndex()).Visible()) return {};
        title = running->GetTitle();
        baseBounds = running->GetBounds();
    }
    else if (DockFrequentItem* frequent =
        FrequentItemAtPoint(pointer))
    {
        title = frequent->GetTitle();
        baseBounds = frequent->GetBounds();
    }
    else if (IsWindowsButtonPoint(pointer))
    {
        title = _LW("app.dock.start_menu");
        baseBounds = GetWindowsButtonRect();
    }
    else if (IsSearchPoint(pointer))
    {
        title = _LW("app.dock.quick_search");
        baseBounds = GetSearchRect();
    }
    else if (app_->widgetEngine_)
    {
        if (const auto hit = WidgetAtPoint(pointer))
        {
            const auto index = app_->FindWidgetIndexById(hit->id);
            if (index < app_->widgets_.size())
                if (const auto* content = app_->ResolveLuaWidgetContent(&app_->widgets_[index]))
                {
                    std::string key;
                    if (app_->widgetEngine_->GetBarInteractionTooltip(content->id, GetMonitor(), true,
                            pointer.x - hit->contentBounds.left, pointer.y - hit->contentBounds.top,
                            key, title, body))
                    {
                        baseBounds = hit->bounds;
                        // Match the painted panel edge while centering over the visible widget.
                        const RECT panel = UsesSingleIsland() || IsEdgeAttached()
                            ? GetVisualIslandBounds(pointer) : GetBounds();
                        const bool vertical = IsVertical();
                        widgetTooltipAnchor = snowdesktop::DockWidgetAxisRect(panel, vertical,
                            snowdesktop::DockWidgetAxisStart(baseBounds, vertical),
                            snowdesktop::DockWidgetAxisEnd(baseBounds, vertical));
                        if (app_->widgets_[index].type == DesktopWidgetType::LuaStack)
                        {
                            stackId = hit->id;
                            widgetTooltipAnchor = snowdesktop::DockStackTooltipAnchor(widgetTooltipAnchor,
                                app_->DockStackIndicatorBounds(stackId, GetMonitor()), Position());
                        }
                    }
                }
        }
    }
    if ((title.empty() && body.empty()) || IsRectEmpty(&baseBounds))
        return RECT{};

    if (app_->dockWindowPreview_ && !app_->dockWindowPreview_->IsClosing() &&
        app_->dockWindowPreview_->IsVisible() && !app_->dockWindowPreviewKey_.empty())
    {
        DockWindowPreviewTarget target;
        if (app_->ResolveDockWindowPreviewTarget(pointer, target) &&
            target.targetToken == app_->dockWindowPreviewKey_)
            return RECT{};
    }

    const RECT visualBounds = IsRectEmpty(&widgetTooltipAnchor)
        ? GetElementVisualRect(baseBounds, pointer) : widgetTooltipAnchor;
    if (IsRectEmpty(&visualBounds)) return {};

    const POINT center{
        (visualBounds.left + visualBounds.right) / 2,
        (visualBounds.top + visualBounds.bottom) / 2
    };
    RECT placementArea{};
    MONITORINFO monitor{sizeof(monitor)};
    if (!body.empty() && GetMonitorInfoW(GetMonitor(), &monitor))
    {
        placementArea = monitor.rcWork;
        OffsetRect(&placementArea, -app_->virtualLeft_, -app_->virtualTop_);
    }
    else if (const auto* page = app_->GridPageFromPoint(center);
             page && PtInRect(&page->bounds, center))
    {
        placementArea = page->bounds;
    }

    const int position = static_cast<int>(
        Position());
    const bool lightTheme =
        (app_->CurrentDockAppearance(GetMonitor()).contentTheme == 1);
    const float tooltipFontSize = snowdesktop::NativeTooltipFontSize() * TitleTooltipScale();
    const bool cachedMeasurement =
        tooltipFontSize == hoveredTitleBoundsCacheFontSize_ &&
        title == hoveredTitleBoundsCacheText_ &&
        body == hoveredTitleBoundsCacheBody_ &&
        EqualRect(&placementArea, &hoveredTitleBoundsCacheArea_) &&
        position ==
            hoveredTitleBoundsCachePosition_ &&
        lightTheme ==
            hoveredTitleBoundsCacheLightTheme_ &&
        !IsRectEmpty(&hoveredTitleBoundsCache_);
    if (cachedMeasurement)
    {
        if (EqualRect(
                &visualBounds,
                &hoveredTitleBoundsCacheAnchor_))
        {
            return hoveredTitleBoundsCache_;
        }

        const int tooltipWidth =
            hoveredTitleBoundsCache_.right -
            hoveredTitleBoundsCache_.left;
        const int tooltipHeight =
            hoveredTitleBoundsCache_.bottom -
            hoveredTitleBoundsCache_.top;
        hoveredTitleBoundsCacheAnchor_ = visualBounds;
        hoveredTitleBoundsCache_ =
            PositionTitleTooltipBounds(
                visualBounds,
                tooltipWidth,
                tooltipHeight,
                placementArea);
        return hoveredTitleBoundsCache_;
    }

    hoveredTitleBoundsCacheFontSize_ = tooltipFontSize;
    hoveredTitleBoundsCacheText_ = std::move(title);
    hoveredTitleBoundsCacheBody_ = std::move(body);
    hoveredTitleBoundsCacheArea_ = placementArea;
    hoveredTitleBoundsCacheAnchor_ =
        visualBounds;
    hoveredTitleBoundsCachePosition_ =
        position;
    hoveredTitleBoundsCacheLightTheme_ =
        lightTheme;
    hoveredTitleLayout_ = {};
    hoveredTitleBoundsCache_ =
        CalculateTitleTooltipBounds(
            hoveredTitleBoundsCacheText_, hoveredTitleBoundsCacheBody_, visualBounds, placementArea);
    return hoveredTitleBoundsCache_;
}

void DockContainer::ShowHoveredTitle(POINT pointer, HWND owner, snowdesktop::NativeTooltip& tooltip) const
{
    std::wstring stackId;
    RECT bounds = GetHoveredTitleBounds(pointer, stackId);
    if (IsRectEmpty(&bounds) || !hoveredTitleLayout_.layout)
    {
        tooltip.Hide();
        return;
    }
    OffsetRect(&bounds, app_->virtualLeft_, app_->virtualTop_);
    app_->ConfigureFixedTooltip(tooltip, owner);
    std::wstring text = hoveredTitleBoundsCacheText_;
    if (!hoveredTitleBoundsCacheBody_.empty())
    {
        if (!text.empty()) text += L'\n';
        text += hoveredTitleBoundsCacheBody_;
    }
    tooltip.ShowAt(std::move(text), bounds, hoveredTitleLayout_);
    if (tooltip.Visible() && !stackId.empty())
        app_->AvoidDockStackTooltip(stackId, bounds);
}

bool DockContainer::IsFocusedElementRect(
    const RECT& baseRect, POINT pointer) const
{
    const auto& layout = GetMagnificationLayout();
    return IsFocusedElementRect(baseRect, pointer, layout, ResolveMagnificationFocusRect(pointer, layout));
}

bool DockContainer::IsFocusedElementRect(const RECT& baseRect, POINT pointer,
    const MagnificationLayout& layout, const RECT& focus) const
{
    if (layout.SeparatorZoneOf(baseRect) != MagnificationZone::None)
    {
        const RECT painted = MagnifyElementRect(baseRect, focus, pointer, layout);
        return PtInRect(&painted, pointer) != FALSE;
    }
    if (IsRectEmpty(&focus))
        return PtInRect(&baseRect, pointer) != FALSE;
    if (EqualRect(&baseRect, &focus) == FALSE)
        return false;
    const RECT visualRect = MagnifyElementRect(baseRect, focus, pointer, layout);
    if (!PtInRect(&visualRect, pointer)) return false;
    const auto title = std::ranges::find_if(layout.titleCells, [&](const RECT& cell) {
        return EqualRect(&cell, &baseRect) != FALSE;
    });
    if (title != layout.titleCells.end())
    {
        const auto index = static_cast<size_t>(title - layout.titleCells.begin());
        const auto geometry = LayoutWindowTitleGroup(baseRect, visualRect, layout.titleGroups[index]);
        if (!PtInRect(&geometry.plate, pointer) && !PtInRect(&geometry.icon, pointer)) return false;
    }
    const auto* host = app_ ? app_->FindPersistentDockHost(this) : nullptr;
    return !host || !host->active || !host->frameReady ||
        !host->presentedFootprint.ContainsHoverBridge(pointer) ||
        host->presentedFootprint.ContainsPaintedInputPoint(pointer);
}

std::array<snowdesktop::DockWidgetRegion, 2> DockContainer::LayoutWidgetRegions(bool withInsertion,
    const RECT* visualPanel, WidgetLayoutFrame* frame, bool forWheel) const
{
    using namespace snowdesktop;
    std::array<DockWidgetRegion, 2> regions{};
    if (!app_ || IsMergedWithStatusBar()) return regions;

    const bool vertical = IsVertical();
    const bool edgeAttached = IsEdgeAttached();
    const bool singleIsland = UsesSingleIsland();
    const bool hasInsertion = app_->GetDockWidgetInsertionPreview(GetMonitor()).has_value();
    const bool useRestingGeometry = !withInsertion && hasInsertion;
    const auto main = withInsertion ? GetBounds() : BoundsForRunningUnits(RunningSlotUnits(), false);
    const int thickness = vertical ? main.right - main.left : main.bottom - main.top;
    const auto dpi = WidgetDpi();
    auto widgets = GetWidgetItems(thickness, dpi, vertical, withInsertion);
    if (frame)
    {
        frame->thickness = std::max(1, thickness - 2 * WidgetPadding());
        frame->dpi = dpi;
        frame->vertical = vertical;
        for (const auto& widget : widgets)
            if (!widget.insertionPreview) frame->items[widget.id] = {widget.length, {}, {}};
    }
    if (widgets.empty()) return regions;

    const int padding = WidgetPadding();
    const int endPadding = snowdesktop::DockWidgetEndPadding(padding);
    const int gap = WidgetGap();
    const auto extent = DockWidgetRegionLengths(widgets, endPadding, padding,
        std::numeric_limits<int>::max() / 4);
    const int edgeInset = edgeAttached ? 0 : ScaledSpacing();
    const int areaStart = DockWidgetAxisStart(area_, vertical) + edgeInset;
    const int areaEnd = DockWidgetAxisEnd(area_, vertical) - edgeInset;
    const auto adjacent = edgeAttached || useRestingGeometry ? main :
        visualPanel ? *visualPanel : GetVisualPanelBounds(app_->lastMousePoint_);
    const int middleStart = DockWidgetAxisStart(adjacent, vertical);
    const int middleEnd = DockWidgetAxisEnd(adjacent, vertical);
    const int leadingBoundary = std::max(areaStart, middleStart - (singleIsland ? 0 : gap));
    const int trailingBoundary = std::min(areaEnd, middleEnd + (singleIsland ? 0 : gap));
    // Magnification moves each widget region with the painted end of the main Dock.
    // Keep its resting width until that end leaves too little space on its side.
    const int mainLength = DockWidgetAxisEnd(main, vertical) - DockWidgetAxisStart(main, vertical);
    const int available = areaEnd - areaStart - mainLength;
    const auto desired = singleIsland ? AllocateSingleIslandWidgetLengths(extent, available) : extent;
    const std::array<int, 2> length{
        std::min(desired[0], leadingBoundary - areaStart),
        std::min(desired[1], areaEnd - trailingBoundary)};
    const std::array<int, 2> start{
        edgeAttached ? areaStart : leadingBoundary - length[0],
        edgeAttached ? areaEnd - length[1] : trailingBoundary};

    for (std::size_t side = 0; side < regions.size(); ++side)
    {
        // An island needs room for both end paddings and a visible content viewport.
        if (length[side] <= (edgeAttached ? 0 : 2 * endPadding) || thickness <= 0) continue;
        auto& region = regions[side];
        region.bounds = DockWidgetAxisRect(main, vertical, start[side], start[side] + length[side]);
        const int axisPadding = std::min(endPadding, (length[side] - 1) / 2);
        const int crossPadding = std::min(padding, (thickness - 1) / 2);
        const int contentLength = extent[side] - 2 * endPadding;
        // The attached bar can use more of its continuous surface for clipped content.
        const int innerPadding = edgeAttached && contentLength > length[side] - 2 * axisPadding
            ? (vertical ? 0 : std::min(axisPadding, padding / 2)) : axisPadding;
        const int startPadding = side == 0 ? axisPadding : innerPadding;
        const int finishPadding = side == 0 ? innerPadding : axisPadding;
        region.viewport = DockWidgetAxisRect(region.bounds, vertical,
            start[side] + startPadding, start[side] + length[side] - finishPadding);
        InflateRect(&region.viewport, vertical ? -crossPadding : 0, vertical ? 0 : -crossPadding);
        const int visibleLength = length[side] - startPadding - finishPadding;
        region.maxOffset = std::max(0, contentLength - visibleLength);
        region.offset = std::clamp(widgetScrollOffsets_[side], 0, region.maxOffset);
        if (!withInsertion || !hasInsertion)
        {
            std::vector<ScrollAnchor<std::wstring>::Item> anchors;
            if (region.maxOffset > 0)
            {
                int itemStart = 0;
                for (const auto& widget : widgets)
                {
                    if (widget.length <= 0 || widget.trailing != (side == 1)) continue;
                    const int itemEnd = itemStart + widget.length;
                    anchors.push_back({widget.id, itemStart, itemEnd});
                    itemStart = itemEnd + padding;
                }
            }
            auto& anchor = presentationMotion_->widgetScrollAnchors[side];
            if (frame || forWheel)
                region.offset = widgetScrollOffsets_[side] = anchor.Arrange(
                    widgetScrollOffsets_[side], visibleLength, region.maxOffset, std::move(anchors));
            else
                region.offset = anchor.Resolve(widgetScrollOffsets_[side], visibleLength, region.maxOffset, anchors);
        }
        int beforePreview = 0;
        for (const auto& widget : widgets)
        {
            if (widget.length <= 0 || widget.trailing != (side == 1)) continue;
            if (widget.insertionPreview)
            {
                const int shown = std::min(widget.length, visibleLength);
                const int revealed = std::clamp(region.offset, beforePreview + shown - visibleLength, beforePreview);
                // This reveal is presentation-only. Wheel offsets are owned by the real regions.
                region.offset = std::clamp(revealed, 0, region.maxOffset);
                break;
            }
            beforePreview += widget.length + padding;
        }
        int cursor = DockWidgetAxisStart(region.viewport, vertical) - region.offset;
        for (auto& widget : widgets)
        {
            if (widget.length <= 0 || widget.trailing != (side == 1)) continue;
            const int end = cursor + widget.length;
            region.items.push_back({std::move(widget), DockWidgetAxisRect(region.viewport, vertical, cursor, end)});
            cursor = end + padding;
        }
        if (region.items.empty()) region.maxOffset = region.offset = 0;
    }
    return regions;
}

RECT DockContainer::WidgetDropZone(const snowdesktop::DockWidgetRegion& region, RECT panel, bool trailing) const
{
    if (!region.items.empty() && !IsRectEmpty(&region.bounds)) return region.bounds;
    const bool vertical = IsVertical();
    const LONG start = snowdesktop::DockWidgetAxisStart(panel, vertical);
    const LONG end = snowdesktop::DockWidgetAxisEnd(panel, vertical);
    const LONG extent = std::min<LONG>(MulDiv(28, static_cast<int>(WidgetDpi()), 96), (end - start) / 2);
    if (extent <= 0) return {};
    const auto exterior = snowdesktop::DockWidgetAxisRect(panel, vertical,
        trailing ? end : start - extent, trailing ? end + extent : start);
    RECT visible{};
    if (IntersectRect(&visible, &exterior, &area_) &&
        snowdesktop::DockWidgetAxisEnd(visible, vertical) - snowdesktop::DockWidgetAxisStart(visible, vertical) > 2)
        return visible;
    // A Dock flush with the end of the work area has no exterior pixels.
    return snowdesktop::BarWidgetPlacementFrame(panel, vertical, trailing ? end - extent : start, extent, false);
}

std::optional<snowdesktop::DockWidgetPlacementHit> DockContainer::WidgetDropTarget(
    POINT point,
    const std::function<int(HMONITOR, int, unsigned, bool)>& measure) const
{
    using namespace snowdesktop;
    if (!app_ || IsMergedWithStatusBar()) return {};
    const bool vertical = IsVertical();
    const int axis = vertical ? point.y : point.x;
    const RECT visualPanel = GetVisualPanelBounds(app_->lastMousePoint_);
    const auto preview = app_->GetDockWidgetInsertionPreview(GetMonitor());
    // Once an insertion opens, use the resting order for thresholds so the
    // inserted space cannot push a stationary pointer to another side.
    const auto panel = preview
        ? EdgeChromeBounds(BoundsForRunningUnits(RunningSlotUnits(), false))
        : visualPanel;
    const auto regions = LayoutWidgetRegions(false, &panel);
    const int panelStart = DockWidgetAxisStart(panel, vertical);
    const int panelEnd = DockWidgetAxisEnd(panel, vertical);
    const RECT interactive = GetMainInteractiveBounds(false);
    const RECT leadingZone = WidgetDropZone(regions[0], panel, false);
    const RECT trailingZone = WidgetDropZone(regions[1], panel, true);
    const bool leading = PtInRect(&leadingZone, point) != FALSE;
    const bool trailing = PtInRect(&trailingZone, point) != FALSE;
    const bool overMain = PtInRect(&interactive, point) || PtInRect(&visualPanel, point);
    if (!leading && !trailing && !overMain)
    {
        if (!preview) return {};
        const std::size_t side = preview->trailing ? 1 : 0;
        const auto displayed = LayoutWidgetRegions();
        const auto& lane = displayed[side];
        const auto slot = std::find_if(lane.items.begin(), lane.items.end(),
            [](const auto& item) { return item.item.insertionPreview; });
        RECT visible{};
        if (slot == lane.items.end() || !IntersectRect(&visible, &slot->bounds, &lane.viewport)) return {};

        // Keep the opened slot reachable across the small gap to the resting Dock.
        // The resting items and main Dock keep their normal hit precedence above.
        const int first = DockWidgetAxisStart(visible, vertical);
        const int last = DockWidgetAxisEnd(visible, vertical);
        const int bridge = WidgetGap() + snowdesktop::DockWidgetEndPadding(WidgetPadding());
        int hitFirst = first;
        int hitLast = last;
        const auto extend = [&](RECT resting) {
            if (IsRectEmpty(&resting)) return;
            const int start = DockWidgetAxisStart(resting, vertical);
            const int end = DockWidgetAxisEnd(resting, vertical);
            if (end <= first && first - end <= bridge) hitFirst = std::min(hitFirst, end);
            if (start >= last && start - last <= bridge) hitLast = std::max(hitLast, start);
        };
        extend(interactive);
        extend(regions[side].bounds);
        const RECT hitBounds = DockWidgetAxisRect(visible, vertical, hitFirst, hitLast);
        if (!PtInRect(&hitBounds, point)) return {};
        DockWidgetPlacementHit hit{preview->trailing, preview->index, visible,
            preview->neighbor, preview->afterNeighbor};
        hit.insertionLength = preview->length;
        return hit;
    }

    const bool useTrailing = trailing || (!leading && axis >= panelStart + (panelEnd - panelStart) / 2);
    const auto& region = regions[useTrailing ? 1 : 0];
    const auto position = std::find_if(region.items.begin(), region.items.end(), [&](const auto& item) {
        const int start = DockWidgetAxisStart(item.bounds, vertical);
        return axis < start + (DockWidgetAxisEnd(item.bounds, vertical) - start) / 2;
    });
    const bool after = position == region.items.end();
    const bool empty = region.items.empty();
    RECT viewport = region.viewport;
    if (empty)
    {
        viewport = useTrailing ? trailingZone : leadingZone;
        const int crossExtent = vertical ? viewport.right - viewport.left : viewport.bottom - viewport.top;
        const int padding = std::min(WidgetPadding(), std::max(0, (crossExtent - 1) / 2));
        InflateRect(&viewport, vertical ? -padding : 0, vertical ? 0 : -padding);
    }
    if (IsRectEmpty(&viewport)) return {};

    const int thickness = vertical ? viewport.right - viewport.left : viewport.bottom - viewport.top;
    const int measured = measure(GetMonitor(), thickness, WidgetDpi(), vertical);
    const int itemExtent = measured > 0 ? measured : ItemPitch();
    const int boundary = empty ? DockWidgetAxisStart(viewport, vertical) :
        after ? DockWidgetAxisEnd(region.items.back().bounds, vertical) :
        DockWidgetAxisStart(position->bounds, vertical);
    const bool growsBackward = !empty && IsEdgeAttached() == useTrailing;
    const auto frame = BarWidgetPlacementFrame(viewport, vertical,
        boundary - (growsBackward ? itemExtent : 0), itemExtent, false);
    const std::wstring neighbor = empty ? std::wstring{} :
        after ? region.items.back().item.id : position->item.id;
    DockWidgetPlacementHit hit{useTrailing, static_cast<std::size_t>(position - region.items.begin()),
        frame, neighbor, after && !empty};
    hit.insertionLength = itemExtent;
    if (PtInRect(&region.viewport, point))
        for (const auto& item : region.items)
        {
            RECT visible{};
            if (item.item.id.empty() || !IntersectRect(&visible, &item.bounds, &region.viewport) ||
                !IsDockWidgetStackPoint(visible, point, vertical)) continue;
            hit.stackTarget = item.item.id;
            hit.stackFrame = visible;
            break;
        }
    return hit;
}

bool DockContainer::GameModeMaskContains(POINT point) const
{
    if (!app_ || !app_->gameMode_.dockMasked || IsMergedWithStatusBar()) return false;
    const bool showGuides = app_->barWidgetDropGuides_.dock;
    const RECT guidePanel = showGuides ? GetVisualPanelBounds(app_->lastMousePoint_) : RECT{};
    const auto regions = LayoutWidgetRegions(true, showGuides ? &guidePanel : nullptr);
    return std::ranges::any_of(regions, [point](const auto& region) {
        return !region.items.empty() && PtInRect(&region.viewport, point);
    });
}

std::vector<snowdesktop::DockWidgetItemHit> DockContainer::VisibleWidgetItems() const
{
    std::vector<snowdesktop::DockWidgetItemHit> hits;
    if (app_->gameMode_.dockMasked) return hits;
    for (const auto& region : LayoutWidgetRegions())
        for (std::size_t index = 0; index < region.items.size(); ++index)
        {
            const auto& item = region.items[index];
            RECT visible{};
            if (item.item.insertionPreview || !IntersectRect(&visible, &region.viewport, &item.bounds)) continue;
            hits.push_back({item.item.id, item.item.trailing, index, visible, item.bounds});
        }
    return hits;
}

std::optional<snowdesktop::DockWidgetItemHit> DockContainer::WidgetAtPoint(POINT point) const
{
    if (app_->gameMode_.dockMasked) return {};
    const auto regions = LayoutWidgetRegions();
    for (const auto& region : regions)
    {
        if (!PtInRect(&region.viewport, point)) continue;
        for (std::size_t index = 0; index < region.items.size(); ++index)
        {
            const auto& item = region.items[index];
            if (item.item.insertionPreview || !PtInRect(&item.bounds, point)) continue;
            RECT visible{};
            IntersectRect(&visible, &region.viewport, &item.bounds);
            return snowdesktop::DockWidgetItemHit{item.item.id, item.item.trailing, index, visible, item.bounds};
        }
    }
    return std::nullopt;
}

bool DockContainer::VisualFootprint::ContainsPoint(POINT point) const
{
    return ContainsPaintedInputPoint(point) || ContainsHoverBridge(point);
}

bool DockContainer::VisualFootprint::ContainsHoverBridge(POINT point) const
{
    return std::ranges::any_of(hoverBridges, [&](const auto& bridge) {
        for (size_t index = 0; index < bridge.size(); ++index)
        {
            const auto& start = bridge[index];
            const auto& end = bridge[(index + 1) % bridge.size()];
            // The vertices wind clockwise in screen coordinates. Use the
            // pixel center, like the rounded panel hit test.
            const auto cross = (end.x - start.x) * (2LL * (point.y - start.y) + 1) -
                (end.y - start.y) * (2LL * (point.x - start.x) + 1);
            if (cross < 0) return false;
        }
        return true;
    });
}

bool DockContainer::VisualFootprint::ContainsPaintedInputPoint(POINT point) const
{
    return std::ranges::any_of(panels, [&](const RECT& bounds) {
        return PtInRect(&bounds, point) && snowdesktop::smooth_corners::Contains(
            D2D1::RectF(static_cast<float>(bounds.left), static_cast<float>(bounds.top),
                static_cast<float>(bounds.right), static_cast<float>(bounds.bottom)),
            panelRadius, D2D1::Point2F(static_cast<float>(point.x) + 0.5f,
                static_cast<float>(point.y) + 0.5f));
    }) || std::ranges::any_of(overflowIcons, [&](const RECT& bounds) {
        return PtInRect(&bounds, point) != FALSE;
    });
}

bool DockContainer::VisualFootprint::operator==(const VisualFootprint& other) const
{
    const auto sameRect = [](const RECT& a, const RECT& b) { return EqualRect(&a, &b) != FALSE; };
    const auto sameBridge = [](const auto& a, const auto& b) {
        return std::ranges::equal(a, b, [](POINT left, POINT right) {
            return left.x == right.x && left.y == right.y;
        });
    };
    return panelRadius == other.panelRadius && std::ranges::equal(panels, other.panels, sameRect) &&
        std::ranges::equal(overflowIcons, other.overflowIcons, sameRect) &&
        std::ranges::equal(hoverBridges, other.hoverBridges, sameBridge) &&
        std::ranges::equal(visualOverdraw, other.visualOverdraw, sameRect);
}

bool DockContainer::ContainsInteractivePoint(POINT pt) const
{
    if (!app_ ||
        !app_->IsDockContainerInteractionVisible(this))
    {
        return false;
    }
    if (const auto* host = app_->FindPersistentDockHost(this); host && host->active && host->frameReady)
        return host->presentedFootprint.ContainsPoint(pt);
    return GetVisualFootprint(app_->lastMousePoint_).ContainsPoint(pt);
}

RECT DockContainer::GetMainInteractiveBounds(bool withInsertion) const
{
    const RECT bounds = EdgeChromeBounds(withInsertion ? GetBounds() :
        BoundsForRunningUnits(RunningSlotUnits(), false));
    if (IsMagnificationSuppressed())
        return bounds;
    namespace magnification = snowdesktop::dock_magnification;
    const float scale = GetMaximumMagnificationScale();
    const int hoverEffect = MonitorLayout().hoverEffect;
    RECT expanded = magnification::ExpandInteractionBounds(
        bounds, Position(), ItemIconSize(), scale, hoverEffect == 1);
    if (hoverEffect == 2)
    {
        const int reach = magnification::MaximumWaveAxisShift(ItemIconSize(), presentationMotion_->titleExtra, scale);
        const bool vertical = IsVertical();
        if (vertical)
        {
            expanded.top = std::min(expanded.top, std::max(area_.top, bounds.top - 2 * reach));
            expanded.bottom = std::max(expanded.bottom, std::min(area_.bottom, bounds.bottom + 2 * reach));
        }
        else
        {
            expanded.left = std::min(expanded.left, std::max(area_.left, bounds.left - 2 * reach));
            expanded.right = std::max(expanded.right, std::min(area_.right, bounds.right + 2 * reach));
        }
    }
    else if (!IsEdgeAttached())
    {
        const int reach = static_cast<int>(std::ceil(presentationMotion_->widestItemExtra * (scale - 1.f)));
        InflateRect(&expanded, IsVertical() ? 0 : reach, IsVertical() ? reach : 0);
    }
    return expanded;
}

RECT DockContainer::GetInteractiveBounds() const
{
    RECT bounds = GetMainInteractiveBounds();
    for (const auto& region : LayoutWidgetRegions())
        UnionRect(&bounds, &bounds, &region.bounds);
    return bounds;
}

RECT DockContainer::GetAnimationVisualBounds(bool reserveForLaunch) const
{
    RECT bounds = GetMainInteractiveBounds();
    const bool showGuides = app_ && app_->barWidgetDropGuides_.dock && !IsMergedWithStatusBar();
    const RECT guidePanel = showGuides ? GetVisualPanelBounds(app_->lastMousePoint_) : RECT{};
    const auto regions = LayoutWidgetRegions(true, showGuides ? &guidePanel : nullptr);
    for (const auto& region : regions)
        UnionRect(&bounds, &bounds, &region.bounds);
    if (showGuides)
    {
        for (std::size_t side = 0; side < regions.size(); ++side)
        {
            const RECT guide = WidgetDropZone(regions[side], guidePanel, side == 1);
            UnionRect(&bounds, &bounds, &guide);
        }
    }
    if (const int padding = GetLaunchAnimationPadding(reserveForLaunch); padding > 0)
        bounds = snowdesktop::dock_magnification::ExpandPerpendicularBounds(bounds, Position(), padding, 2.0f);
    return bounds;
}

DockContainer::VisualFootprint DockContainer::GetVisualFootprint(POINT pointer) const
{
    VisualFootprint result;
    if (!app_) return result;
    const auto& layout = GetMagnificationLayout();
    const RECT focus = ResolveMagnificationFocusRect(pointer, layout);
    const RECT panel = IsMagnificationSuppressed()
        ? EdgeChromeBounds(GetBounds()) : GetVisualPanelBounds(pointer, layout, focus);
    if (IsRectEmpty(&panel)) return result;
    const auto monitor = GetMonitor();
    const auto settings = MonitorLayout();
    result.panelRadius = settings.edgeAttached ? 0.f : app_->CurrentDockAppearance(monitor).cornerRadius;
    RECT& main = result.panels.front();
    main = panel;
    const bool singleIsland = UsesSingleIsland();
    const auto regions = LayoutWidgetRegions(true, &panel);
    const bool showGuides = app_->barWidgetDropGuides_.dock && !IsMergedWithStatusBar();
    for (size_t side = 0; side < regions.size(); ++side)
    {
        if (singleIsland) UnionRect(&main, &main, &regions[side].bounds);
        else result.panels[side + 1] = regions[side].bounds;
        if (showGuides)
        {
            const RECT guide = WidgetDropZone(regions[side], panel, side == 1);
            if (!IsRectEmpty(&guide)) result.visualOverdraw.push_back(guide);
        }
    }
    const auto& drag = app_->dragSession_;
    if ((drag.IsActive() || app_->dragDropController_.IsExternalDragActive()) &&
        drag.TargetContainer() == this && drag.TargetRegion() != HitRegion::None)
    {
        const auto index = app_->dockRunningDrag_
            ? (app_->dockRunningDrag_->target.area == snowdesktop::dock_running_drag::Area::None
                ? std::nullopt : std::optional<size_t>{0})
            : InsertionPreviewIndex(drag.TargetSlot(), drag.TargetRegion());
        if (index)
        {
            // The indicator can extend above the glass between two icons.
            // Include its painted extent in the window region, with room
            // for antialiasing. Visual overdraw does not accept input.
            for (const auto& indicator : ResolveInsertionPreview(*index))
            {
                const auto& line = indicator.rect;
                result.visualOverdraw.push_back({
                    static_cast<LONG>(std::floor(line.left)) - 1,
                    static_cast<LONG>(std::floor(line.top)) - 1,
                    static_cast<LONG>(std::ceil(line.right)) + 1,
                    static_cast<LONG>(std::ceil(line.bottom)) + 1
                });
            }
        }
        else if (const auto* slot = drag.TargetSlot(); !app_->dockRunningDrag_ && slot && slot->GetItem() &&
            drag.TargetRegion() == HitRegion::Handoff)
        {
            const auto preview = GetDockHandoffPreview(*this, *slot, pointer, ItemIconSize(),
                {app_->virtualLeft_, app_->virtualTop_});
            RECT overdraw = preview.bounds;
            if (!IsRectEmpty(&overdraw))
            {
                const LONG strokePadding = static_cast<LONG>(std::ceil(preview.scale));
                InflateRect(&overdraw, strokePadding, strokePadding);
                result.visualOverdraw.push_back(overdraw);
            }
        }
    }
    const bool launchActive = settings.launchEffect != 0 && !app_->dockLaunchBounces_.empty();
    const bool drawShadows = app_->iconShadows_.DockStrength() > 0;
    if (!launchActive && !drawShadows && IsRectEmpty(&focus) &&
        IsRectEmpty(&singleMagnification_.CurrentRect()) && !magnificationEntry_.IsAnimating())
        return result;
    const RECT viewport = GetVisualScrollViewport(pointer, layout, focus);
    const bool hasOverflow = layout.maxScrollOffset > 0;
    const auto position = settings.position;
    RECT visualViewport = snowdesktop::dock_magnification::
        ExpandPerpendicularBounds(viewport, position,
            ItemIconSize(), GetMaximumMagnificationScale(), settings.hoverEffect == 1);
    if (const int launchPadding = GetLaunchAnimationPadding(); launchPadding > 0)
        visualViewport = snowdesktop::dock_magnification::ExpandPerpendicularBounds(
            visualViewport, position, launchPadding, 2.0f);
    const bool vertical = IsVertical();
    const int pitch = ItemPitch();
    const int maxBridgeGap = std::max(ScaledSpacing() * 2, pitch / 2);
    const bool bridgeHover = !IsRectEmpty(&focus);
    const float waveScale = bridgeHover && settings.hoverEffect == 2 ? GetCurrentMagnificationScale() : 1.f;
    const bool waveHover = waveScale > 1.f;
    RECT hoverBand{};
    if (waveHover)
    {
        // Keep the wave's cross-axis reach while passing the next few cells.
        // Limit the invisible input area to the neighborhood of the active cell.
        // This band only joins adjacent cells and never starts a hover.
        hoverBand = snowdesktop::dock_magnification::ExpandPerpendicularBounds(
            panel, position, ItemIconSize(), waveScale);
        const RECT activeCell = MagnifyElementRect(focus, focus, pointer, layout);
        if (vertical)
        {
            if (position == DockPosition::Left) hoverBand.left = panel.right;
            else hoverBand.right = panel.left;
            hoverBand.top = activeCell.top - 2 * pitch;
            hoverBand.bottom = activeCell.bottom + 2 * pitch;
        }
        else
        {
            if (position == DockPosition::Top) hoverBand.top = panel.bottom;
            else hoverBand.bottom = panel.top;
            hoverBand.left = activeCell.left - 2 * pitch;
            hoverBand.right = activeCell.right + 2 * pitch;
        }
    }
    RECT previousBody{};
    bool previousOverflow = false;
    for (size_t index = 0; index < layout.candidates.size(); ++index)
    {
        const RECT& base = layout.candidates[index];
        const bool clipped = hasOverflow && index < layout.leadingCount &&
            !EqualRect(&base, &layout.windowsButton);
        const RECT visual = MagnifyElementRect(base, focus, pointer, layout);
        const bool wide = (vertical ? base.bottom - base.top : base.right - base.left) > pitch + 1;
        size_t launchIndex = static_cast<size_t>(-1);
        WindowTitleGroup titles;
        const DockRunningAppInfo* running = nullptr;
        if (wide || launchActive)
        {
            for (const auto& item : entryItems_)
            {
                if (!item) continue;
                const RECT bounds = item->GetBounds();
                if (!EqualRect(&bounds, &base)) continue;
                if (wide) titles = EntryTitleGroup(item->GetEntryIndex());
                if (launchActive && item->GetEntryType() == DockEntryType::DesktopItem)
                    launchIndex = app_->FindItemIndexByKey(item->GetReference());
                break;
            }
        }
        if (wide && !titles.Visible())
        {
            for (const auto& item : runningItems_)
            {
                if (!item) continue;
                const RECT bounds = item->GetBounds();
                const size_t runningIndex = item->GetRunningIndex();
                if (!EqualRect(&bounds, &base) || runningIndex >= app_->dockUnpinnedRunningApps_.size())
                    continue;
                running = &app_->dockUnpinnedRunningApps_[runningIndex];
                titles = RunningTitleGroup(runningIndex);
                break;
            }
        }
        if (launchActive && launchIndex == static_cast<size_t>(-1))
        {
            for (const auto& item : frequentItems_)
            {
                if (!item) continue;
                const RECT bounds = item->GetBounds();
                if (!EqualRect(&bounds, &base)) continue;
                launchIndex = item->GetItemIndex();
                break;
            }
        }
        const int requestedSize = GetElementIconSize(base, visual);
        const int iconSize = running
            ? std::max(1, static_cast<int>(std::lround(requestedSize * RunningItemPresence(*running))))
            : requestedSize;
        const auto titleGeometry = LayoutWindowTitleGroup(base, visual, titles);
        const RECT cell = titleGeometry.icon;
        RECT icon{
            cell.left + (cell.right - cell.left - iconSize) / 2,
            cell.top + (cell.bottom - cell.top - iconSize) / 2,
            cell.left + (cell.right - cell.left + iconSize) / 2,
            cell.top + (cell.bottom - cell.top + iconSize) / 2};
        if (running && running->minimizedThumbnail)
            icon = snowdesktop::dock_window_thumbnail::CardAnchor(cell, iconSize, vertical);
        RECT paintedIcon = icon;
        if (launchIndex != static_cast<size_t>(-1))
        {
            const float pulse = app_->GetDockLaunchPulseScale(launchIndex, monitor);
            const float centerX = (icon.left + icon.right) * 0.5f;
            const float centerY = (icon.top + icon.bottom) * 0.5f;
            const float offset = app_->GetDockLaunchBounceOffset(launchIndex, iconSize, monitor);
            const float offsetX = position == DockPosition::Left
                ? offset : position == DockPosition::Right ? -offset : 0.0f;
            const float offsetY = position == DockPosition::Top
                ? offset : position == DockPosition::Bottom ? -offset : 0.0f;
            paintedIcon = RECT{
                static_cast<LONG>(std::floor(centerX + (icon.left - centerX) * pulse + offsetX)),
                static_cast<LONG>(std::floor(centerY + (icon.top - centerY) * pulse + offsetY)),
                static_cast<LONG>(std::ceil(centerX + (icon.right - centerX) * pulse + offsetX)),
                static_cast<LONG>(std::ceil(centerY + (icon.bottom - centerY) * pulse + offsetY))};
        }
        const auto clipToViewport = [&](RECT bounds) {
            if (clipped) IntersectRect(&bounds, &bounds, &visualViewport);
            return bounds;
        };
        const auto appendOverflow = [&](RECT bounds, std::vector<RECT>& target) {
            bounds = clipToViewport(bounds);
            RECT covered{};
            IntersectRect(&covered, &bounds, &main);
            if (IsRectEmpty(&bounds) || EqualRect(&covered, &bounds)) return false;
            target.push_back(bounds);
            return true;
        };
        const bool titleOverflows = appendOverflow(titleGeometry.plate, result.overflowIcons);
        if (!EqualRect(&paintedIcon, &icon))
        {
            IntersectRect(&icon, &icon, &paintedIcon);
            appendOverflow(paintedIcon, result.visualOverdraw);
        }
        const bool iconOverflows = appendOverflow(icon, result.overflowIcons);
        if (bridgeHover)
        {
            // The title plate is the long item's outer edge. A neighbour
            // inside the main panel can still be the other end of the bridge.
            RECT body{};
            UnionRect(&body, &titleGeometry.plate, &icon);
            body = clipToViewport(body);
            // Bridge consecutive visible bodies across the scroll seams,
            // skipping scroll cells fully clipped by the viewport.
            if (!IsRectEmpty(&body))
            {
                const bool overflows = titleOverflows || iconOverflows;
                if (waveHover || previousOverflow || overflows)
                {
                    if (const auto bridge = DockIconHoverBridge(previousBody, body, vertical, maxBridgeGap,
                        hoverBand, previousOverflow || overflows))
                        result.hoverBridges.push_back(*bridge);
                }
                previousBody = body;
                previousOverflow = overflows;
            }
        }
        if (drawShadows)
        {
            const float scale = app_->GetItemLayoutScale(paintedIcon);
            const LONG blur = static_cast<LONG>(std::ceil(3.f * snowdesktop::kIconShadowBlur * scale));
            InflateRect(&paintedIcon, blur, blur);
            paintedIcon.bottom += static_cast<LONG>(std::ceil(snowdesktop::kIconShadowOffset * scale));
            appendOverflow(paintedIcon, result.visualOverdraw);
        }
    }
    return result;
}

RECT DockContainer::GetVisualScrollViewport(POINT pointer) const
{
    const auto& layout = GetMagnificationLayout();
    if (layout.maxScrollOffset <= 0)
        return layout.viewport;
    return GetVisualScrollViewport(pointer, layout, ResolveMagnificationFocusRect(pointer, layout));
}

RECT DockContainer::GetVisualScrollViewport(
    POINT pointer, const MagnificationLayout& layout, const RECT& focus) const
{
    RECT viewport = layout.viewport;
    if (layout.maxScrollOffset <= 0)
        return viewport;
    const RECT leadingVisual = IsRectEmpty(&layout.windowsButton)
        ? RECT{} : MagnifyElementRect(layout.windowsButton, focus, pointer, layout);
    const auto trailing = layout.ForZone(MagnificationZone::Trailing);
    const RECT trailingVisual = trailing.empty() || IsRectEmpty(&trailing.front())
        ? RECT{} : MagnifyElementRect(trailing.front(), focus, pointer, layout);
    viewport = snowdesktop::dock_magnification::FitOverflowViewportToFixedVisuals(
        viewport, Position(), leadingVisual, trailingVisual, ScaledSeparatorGap());

    // Begin the fade at the Start separator, rather than after the entire
    // separator gap. Its fixed boundary must not follow an off-screen item.
    if (!IsRectEmpty(&leadingVisual))
    {
        const int halfSeparatorGap = ScaledSeparatorGap() / 2;
        if (IsVertical())
            viewport.top = std::min(viewport.bottom,
                leadingVisual.bottom + halfSeparatorGap);
        else
            viewport.left = std::min(viewport.right,
                leadingVisual.right + halfSeparatorGap);
    }
    return viewport;
}

RECT DockContainer::GetScrollViewport(const RECT& bounds) const
{
    return ResolveScrollLayout(bounds, RunningSlotUnits()).viewport;
}

DockContainer::ScrollLayout DockContainer::ResolveScrollLayout(const RECT& bounds, float runningUnits) const
{
    namespace removal = snowdesktop::dock_entry_removal;
    using snowdesktop::dock_running_animation::AxisLength;
    const bool vertical = IsVertical();
    const int pitch = ItemPitch();
    const int spacing = ScaledSpacing();
    const int separator = ScaledSeparatorGap();
    const bool showWindows = app_ && ShowDockWindowsButton(app_->dockSettings_);
    const float frequentUnits = app_
        ? static_cast<float>(app_->GetFrequentDockItemIndices(MonitorLayout(), GetMonitor()).size()) : 0.f;
    const float fixedUnits = FixedEntryUnits() + EmptyRunningDragFixedUnits() + AdditionalSlotUnits(false);
    const float folderUnits = FolderEntryUnits();
    const float firstUnits = fixedUnits > 0 ? fixedUnits : runningUnits > 0 ? runningUnits :
        frequentUnits > 0 ? frequentUnits : folderUnits;
    const float leadingGap = fixedUnits <= 0.0f && runningUnits > 0.0f ? 1.0f :
        snowdesktop::dock_running_animation::GroupAmount(firstUnits);
    const int leadingLength = showWindows ? pitch + AxisLength(leadingGap, separator) : 0;
    const int folderLength = AxisLength(folderUnits, pitch);
    const LONG areaLength = vertical ? area_.bottom - area_.top : area_.right - area_.left;
    const LONG available = std::max(1L, areaLength - (UsesSpreadEdge() ? 0 : 2 * spacing));
    // Use the monitor's available Dock length, including for compact bars
    // whose current bounds are derived from the very same entries.
    const bool includesFiles = folderUnits > .5f && 5LL * folderLength > 2LL * available;
    const float previousUnits = std::max({frequentUnits, runningUnits, fixedUnits});
    const int trailingLength = includesFiles ? 0 : folderLength +
        AxisLength(removal::GapUnits(previousUnits, folderUnits), separator);
    RECT viewport = bounds;
    auto& start = vertical ? viewport.top : viewport.left;
    auto& end = vertical ? viewport.bottom : viewport.right;
    start += spacing / 2 + leadingLength;
    end = std::max(start, end - spacing / 2 - trailingLength);
    const auto axis = removal::LayoutAxis({fixedUnits, runningUnits, frequentUnits, includesFiles ? folderUnits : 0.f});
    const long long content = static_cast<long long>(AxisLength(axis.units, pitch)) + AxisLength(axis.gaps, separator);
    const auto maxOffset = static_cast<int>(std::clamp<long long>(content - (end - start), 0, std::numeric_limits<int>::max()));
    return {viewport, maxOffset, includesFiles};
}

int DockContainer::GetMaxScrollOffset(const RECT& bounds) const
{
    return ResolveScrollLayout(bounds, RunningSlotUnits()).maxOffset;
}

RECT DockContainer::GetMinimizedThumbnailAnchor(HWND window, POINT pointer, bool restoring) const
{
    if (!app_ || !window || !ShowsRunningArea()) return {};
    const HMONITOR monitor = app_->dockSettings_.runningAreaCurrentMonitorOnly ? GetMonitor() : nullptr;
    if (monitor && app_->DockRunningAreaMonitor(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)) != monitor)
        return {};
    const bool vertical = IsVertical();
    const int pitch = ItemPitch();
    const int spacing = ScaledSpacing();
    const int separatorGap = ScaledSeparatorGap();
    const int iconSize = ItemIconSize();
    const float cardUnits = ThumbnailSlotUnits(vertical ? 0.0f : static_cast<float>(iconSize) / pitch);
    namespace thumbnails = snowdesktop::dock_window_thumbnail;
    if (restoring)
    {
        for (const auto& slot : const_cast<DockContainer*>(this)->GetSlots())
        {
            if (!slot) continue;
            const auto* item = dynamic_cast<const DockRunningItem*>(slot->GetItem());
            if (!item || item->GetRunningIndex() >= app_->dockUnpinnedRunningApps_.size()) continue;
            const auto& app = app_->dockUnpinnedRunningApps_[item->GetRunningIndex()];
            if (!app.minimizedThumbnail || app.window != window || !RunningItemInteractive(item->GetRunningIndex())) continue;
            const RECT base = item->GetBounds();
            const RECT visual = GetElementVisualRect(base, pointer);
            const int edge = std::max(1, static_cast<int>(std::lround(
                GetElementIconSize(base, visual) * RunningItemPresence(app))));
            const RECT card = thumbnails::CardAnchor(visual, edge, vertical);
            const RECT viewport = GetVisualScrollViewport(pointer);
            RECT clipped{};
            if (IntersectRect(&clipped, &card, &viewport)) return clipped;
            break;
        }
        return {};
    }

    float icons = 0.0f;
    float cards = 0.0f;
    std::optional<float> beforeCard;
    for (const size_t index : RunningAppIndices())
    {
        const auto& app = app_->dockUnpinnedRunningApps_[index];
        if (monitor && !RunningAppMatchesMonitor(app, monitor)) continue;
        if (app.minimizedThumbnail && app.window == window)
        {
            beforeCard = cards;
            cards += cardUnits;
        }
        else if (app.presence.Visible())
        {
            if (app.minimizedThumbnail) cards += cardUnits;
            else icons += 1.0f + WindowTitleSlotUnits(RunningTitleGroup(index));
        }
    }
    // New cards append after existing cards. Project the settled layout
    // without inserting a task or changing the live Dock's scroll position.
    if (!beforeCard)
    {
        beforeCard = cards;
        cards += cardUnits;
    }
    const float divider = icons > 0.0f ? static_cast<float>(separatorGap) / pitch : 0.0f;
    const float runningUnits = icons + divider + cards;
    const RECT bounds = BoundsForRunningUnits(runningUnits);
    const auto scroll = ResolveScrollLayout(bounds, runningUnits);
    const auto axis = snowdesktop::dock_entry_removal::LayoutDockAxis(
        ShowDockWindowsButton(app_->dockSettings_),
        FixedEntryUnits() + EmptyRunningDragFixedUnits() + AdditionalSlotUnits(false),
        runningUnits, static_cast<float>(app_->GetFrequentDockItemIndices(MonitorLayout(), GetMonitor()).size()), FolderEntryUnits());
    const RECT cell = DockAxisCell(bounds, vertical, pitch, spacing, separatorGap,
        std::clamp(scrollOffset_, 0, scroll.maxOffset), axis.groups[2], icons + divider + *beforeCard, cardUnits);
    const RECT card = thumbnails::CardAnchor(cell, iconSize, vertical);
    const RECT viewport = scroll.viewport;
    RECT clipped{};
    if (IntersectRect(&clipped, &card, &viewport) &&
        clipped.right - clipped.left > 1 && clipped.bottom - clipped.top > 1) return clipped;
    if (viewport.right - viewport.left < 2 || viewport.bottom - viewport.top < 2) return {};
    // A scrolled-out card enters at the edge of the scrollable section.
    if (vertical)
    {
        const LONG edge = cell.top < viewport.top ? viewport.top : viewport.bottom - 2;
        return {card.left, edge, card.right, edge + 2};
    }
    const LONG edge = cell.left < viewport.left ? viewport.left : viewport.right - 2;
    return {edge, card.top, edge + 2, card.bottom};
}

bool DockContainer::IsPointInScrollViewport(POINT point) const
{
    return IsPointInScrollViewport(point, GetVisualScrollViewport(point));
}

RECT DockContainer::GetSlotInteractionClip(RECT frame, POINT pointer, const Item* item) const
{
    const auto& layout = GetMagnificationLayout();
    if (layout.maxScrollOffset <= 0) return frame;
    const auto* entry = dynamic_cast<const DockEntryItem*>(item);
    if (!layout.scrollsFiles && (!item || (entry && entry->GetEntryIndex() >= FolderEntryBegin())))
        return frame;

    const auto viewport = ScrollInteractionBounds(GetVisualScrollViewport(pointer));
    RECT clip{};
    IntersectRect(&clip, &frame, &viewport);
    return clip;
}

bool DockContainer::IsPointInScrollViewport(POINT point, RECT viewport) const
{
    const auto bounds = ScrollInteractionBounds(viewport);
    return PtInRect(&bounds, point) != FALSE;
}

RECT DockContainer::ScrollInteractionBounds(RECT viewport) const
{
    if (!IsMagnificationSuppressed())
    {
        viewport = snowdesktop::dock_magnification::
            ExpandPerpendicularBounds(viewport,
                Position(), ItemIconSize(),
                GetMaximumMagnificationScale(), MonitorLayout().hoverEffect == 1);
    }
    return viewport;
}

bool DockContainer::CanScrollAt(POINT pointer) const
{
    const auto widgetRegions = LayoutWidgetRegions(false);
    if (std::any_of(widgetRegions.begin(), widgetRegions.end(), [&](const auto& region) {
        return PtInRect(&region.bounds, pointer) && region.maxOffset > 0;
    })) return true;
    return IsPointInScrollViewport(pointer) && GetMaxScrollOffset(GetBounds()) > 0;
}

std::optional<RECT> DockContainer::RouteWidgetRegionWheel(POINT pointer, int wheelDelta,
    const std::function<bool()>& routeStack)
{
    if (wheelDelta == 0) return std::nullopt;
    const auto widgetRegions = LayoutWidgetRegions(false, nullptr, nullptr, true);
    for (std::size_t side = 0; side < widgetRegions.size(); ++side)
    {
        const auto& region = widgetRegions[side];
        if (!PtInRect(&region.bounds, pointer)) continue;
        const bool canScroll = (wheelDelta > 0 && region.offset > 0) ||
            (wheelDelta < 0 && region.offset < region.maxOffset);
        const auto now = GetTickCount64();
        // Stack callbacks can rebuild the Dock, so keep the gesture state alive.
        const auto motion = presentationMotion_;
        auto& gesture = motion->widgetWheel;
        const bool continues = gesture.lastEvent &&
            now - *gesture.lastEvent < snowdesktop::lua_stack::WheelGesture::QuietMilliseconds;
        if (continues ? gesture.stackOwnsGesture : !canScroll)
        {
            const bool handled = routeStack();
            if (continues || handled) gesture = {now, true};
            return RECT{};
        }
        gesture = {now, false};
        if (!canScroll) return RECT{};
        const int offset = std::clamp(region.offset - wheelDelta / 2, 0, region.maxOffset);
        widgetScrollOffsets_[side] = offset;
        if (offset == region.offset) return RECT{};
        if (app_)
        {
            app_->RequestDockAnimationPresentation(*this);
            app_->RequestDesktopDockAnimationPresentation(region.bounds);
        }
        return region.bounds;
    }
    return std::nullopt;
}

bool DockContainer::ScrollByWheelDelta(POINT pointer, int wheelDelta)
{
    const auto& layout = GetMagnificationLayout();
    const int maxOffset = layout.maxScrollOffset;
    const RECT viewport = maxOffset > 0
        ? GetVisualScrollViewport(pointer, layout, ResolveMagnificationFocusRect(pointer, layout))
        : layout.viewport;
    if (!IsPointInScrollViewport(pointer, viewport))
        return false;

    if (maxOffset <= 0)
    {
        if (scrollOffset_ != 0)
        {
            scrollOffset_ = 0;
            InvalidateSlots();
        }
        return false;
    }

    const int previousOffset = scrollOffset_;
    scrollOffset_ = std::clamp(scrollOffset_ - wheelDelta / 2, 0, maxOffset);
    if (scrollOffset_ != previousOffset)
    {
        if (auto& saved = presentationMotion_->scrollBeforeWidgetInsertion; saved)
            *saved = scrollOffset_;
        InvalidateSlots();
    }
    return true;
}

std::vector<DockContainer::KeyboardTarget> DockContainer::KeyboardTargets(bool alongDock)
{
    using Kind = KeyboardTarget::Kind;
    std::vector<KeyboardTarget> targets;
    if (!app_ || !app_->IsDockContainerInteractionVisible(this)) return targets;
    const auto& slots = GetSlots();
    const auto& layout = GetMagnificationLayout();
    const RECT viewport = layout.viewport;
    const bool includeOverflow = alongDock && !keyboardFocusKey_.empty();
    const auto add = [&](Kind kind, size_t index, std::wstring key, RECT bounds, bool scrollable) {
        if (IsRectEmpty(&bounds)) return;
        RECT visible{};
        if (scrollable && !includeOverflow && !IntersectRect(&visible, &bounds, &viewport)) return;
        const bool focused = key == keyboardFocusKey_;
        targets.push_back({kind, index, std::move(key), bounds, focused, scrollable, {}, {}});
    };
    const auto addTitles = [&](RECT bounds, WindowTitleGroup group, bool scrollable) {
        if (!group.interactive) return;
        const auto segments = WindowTitleSegments(LayoutWindowTitleGroup(bounds, bounds, group), group);
        for (size_t index = 0; index < segments.size(); ++index)
        {
            const auto handle = reinterpret_cast<std::uintptr_t>(group.windows[index]);
            add(Kind::WindowTitle, handle, L"title:" + std::to_wstring(handle),
                segments[index], scrollable);
        }
    };
    if (app_->widgetEngine_)
    {
        for (const auto& [ownerId, item] : widgetLayoutFrame_.items)
        {
            if (IsRectEmpty(&item.visibleBounds)) continue;
            const auto index = app_->FindWidgetIndexById(ownerId);
            if (index >= app_->widgets_.size()) continue;
            const auto* content = app_->ResolveLuaWidgetContent(&app_->widgets_[index]);
            if (!content) continue;
            for (auto target : app_->widgetEngine_->DockFocusTargets(content->id, GetMonitor()))
            {
                const auto local = ProjectWidgetDamage(ownerId, target.bounds);
                if (!local || IsRectEmpty(&*local)) continue;
                std::wstring identity = L"widget:" + content->id + L":";
                for (unsigned char byte : target.key) identity.push_back(static_cast<wchar_t>(byte));
                const bool focused = identity == keyboardFocusKey_;
                targets.push_back({Kind::WidgetRegion, index, std::move(identity), *local, focused, false,
                    content->id, std::move(target.key)});
            }
        }
    }
    add(Kind::Start, 0, L"start", GetWindowsButtonRect(), false);
    add(Kind::Search, 0, L"search", GetSearchRect(), layout.scrollsFiles);
    const size_t fixedCount = SortableEntryCount();
    for (const auto& slot : slots)
    {
        if (!slot) continue;
        const RECT bounds = slot->GetBounds();
        if (const auto* entry = dynamic_cast<const DockEntryItem*>(slot->GetItem()))
        {
            if (IsDockLayoutEntry(entry->GetEntryType())) continue;
            const size_t index = entry->GetEntryIndex();
            const auto windows = EntryTitleGroup(index);
            add(Kind::Entry, index, L"entry:" + std::to_wstring(static_cast<int>(entry->GetEntryType())) +
                L":" + ToUpperInvariant(entry->GetReference()),
                WindowTitleIconRect(bounds, bounds, windows), layout.scrollsFiles || index < fixedCount);
            addTitles(bounds, windows, layout.scrollsFiles || index < fixedCount);
        }
        else if (const auto* running = dynamic_cast<const DockRunningItem*>(slot->GetItem()))
        {
            const size_t index = running->GetRunningIndex();
            if (RunningItemInteractive(index))
            {
                const auto windows = RunningTitleGroup(index);
                add(Kind::Running, index, L"running:" + running->GetIdentityKey(),
                    WindowTitleIconRect(bounds, bounds, windows), true);
                addTitles(bounds, windows, true);
            }
        }
        else if (const auto* frequent = dynamic_cast<const DockFrequentItem*>(slot->GetItem()))
        {
            const size_t index = frequent->GetItemIndex();
            if (index < app_->items_.size())
                add(Kind::Frequent, index, L"frequent:" + ToUpperInvariant(app_->items_[index].layoutKey),
                    bounds, true);
        }
    }
    return targets;
}

std::optional<DockContainer::KeyboardTarget> DockContainer::FocusedKeyboardTarget()
{
    if (keyboardFocusKey_.empty()) return std::nullopt;
    auto targets = KeyboardTargets();
    const auto focused = std::find_if(targets.begin(), targets.end(), [](const auto& target) {
        return target.focused;
    });
    if (focused == targets.end()) return std::nullopt;
    return std::move(*focused);
}

void DockContainer::SetKeyboardFocus(const KeyboardTarget& target)
{
    if (keyboardFocusKey_ != target.key)
    {
        ClearKeyboardFocus();
        keyboardFocusKey_ = target.key;
        if (target.kind == KeyboardTarget::Kind::WidgetRegion && app_->widgetEngine_)
            app_->widgetEngine_->SetDockRegionFocus(target.widgetId, GetMonitor(), target.regionKey);
    }
    if (!target.scrollable) return;
    const RECT bounds = GetBounds();
    const RECT viewport = GetScrollViewport(bounds);
    const LONG start = IsVertical() ? target.bounds.top : target.bounds.left;
    const LONG end = IsVertical() ? target.bounds.bottom : target.bounds.right;
    const LONG viewStart = IsVertical() ? viewport.top : viewport.left;
    const LONG viewEnd = IsVertical() ? viewport.bottom : viewport.right;
    const LONG adjustment = start < viewStart ? start - viewStart : std::max(0L, end - viewEnd);
    const int offset = std::clamp(scrollOffset_ + static_cast<int>(adjustment), 0, GetMaxScrollOffset(bounds));
    if (offset == scrollOffset_) return;
    scrollOffset_ = offset;
    if (auto& saved = presentationMotion_->scrollBeforeWidgetInsertion; saved)
        *saved = offset;
    InvalidateSlots();
}

bool DockContainer::ClearKeyboardFocus()
{
    if (keyboardFocusKey_.empty()) return false;
    if (keyboardFocusKey_.starts_with(L"widget:") && app_->widgetEngine_)
        if (const auto previous = FocusedKeyboardTarget(); previous && !previous->widgetId.empty())
            app_->widgetEngine_->SetDockRegionFocus(previous->widgetId, GetMonitor(), {});
    keyboardFocusKey_.clear();
    return true;
}

std::vector<std::unique_ptr<Slot>> DockContainer::BuildSlots()
{
    namespace removal = snowdesktop::dock_entry_removal;
    namespace motion = snowdesktop::dock_running_animation;
    std::vector<std::unique_ptr<Slot>> slots;
    const size_t count = ModelEntryCount();
    auto& transitions = *presentationMotion_;
    auto& retiredPressedItem = transitions.retiredPressedItem;
    const Item* pressed = app_ && app_->dockPressedContainer_ == this ? app_->mouseDownHit_ : nullptr;
    if (retiredPressedItem.get() != pressed) retiredPressedItem.reset();
    if (pressed && !retiredPressedItem)
    {
        // Slot refreshes can run between pointer messages. Keep the one
        // wrapper that the in-flight press still references until it ends.
        const auto retain = [&](auto first, auto last) {
            const auto found = std::find_if(first, last, [&](const auto& item) { return item.get() == pressed; });
            if (found != last) retiredPressedItem = std::move(*found);
        };
        retain(runningItems_.begin(), runningItems_.end());
        if (!retiredPressedItem) retain(frequentItems_.begin(), frequentItems_.end());
        if (!retiredPressedItem && count < entryItems_.size())
            retain(entryItems_.begin() + static_cast<std::ptrdiff_t>(count), entryItems_.end());
    }
    if (magnificationLayout_) magnificationLayout_->slotGeneration = 0;
    runningItems_.clear();
    frequentItems_.clear();
    entryRemovalCells_.clear();
    ++transitions.layoutRevision;
    transitions.widestItemExtra = 0;
    transitions.titleExtra = 0;
    const RECT bounds = GetBounds();
    const float runningUnits = RunningSlotUnits();
    const auto scroll = ResolveScrollLayout(bounds, runningUnits);
    // Press/drag sessions can still own these wrappers while scrolling.
    entryItems_.resize(count);
    const size_t fixedCount = SortableEntryCount();
    const size_t folderCount = FolderEntryCount();
    const size_t folderBegin = FolderEntryBegin();
    const auto frequentIndices = app_ ? app_->GetFrequentDockItemIndices(MonitorLayout(), GetMonitor()) : std::vector<size_t>{};
    const size_t frequentCount = frequentIndices.size();
    const bool showWindowsButton = app_ && ShowDockWindowsButton(app_->dockSettings_);
    const float fixedUnits = FixedEntryUnits() + EmptyRunningDragFixedUnits() + AdditionalSlotUnits(false);
    const float folderUnits = FolderEntryUnits();
    const float implicitSearchUnits = HasImplicitSearchSlot() ? 1.0f : 0.0f;
    const auto axis = removal::LayoutDockAxis(showWindowsButton,
        fixedUnits, runningUnits, static_cast<float>(frequentCount),
        folderUnits);
    const int pitch = ItemPitch();
    const int spacing = ScaledSpacing();
    const int halfGap = spacing / 2;
    const bool vertical = IsVertical();
    const float runningIconFraction = vertical ? 0.0f : static_cast<float>(pitch - spacing) / pitch;
    const auto makeCell = [&](size_t group, float begin, float amount = 1.0f) {
        return DockAxisCell(bounds, vertical, pitch, spacing, ScaledSeparatorGap(),
            0, axis.groups[group], begin, amount);
    };
    const auto trailingCell = [&](float before, float amount = 1.0f) {
        const int start = motion::AxisLength(before, pitch);
        const int end = motion::AxisLength(before - amount, pitch);
        if (vertical)
            return RECT{bounds.left, bounds.bottom - halfGap - start, bounds.right, bounds.bottom - halfGap - end};
        return RECT{bounds.right - halfGap - start, bounds.top, bounds.right - halfGap - end, bounds.bottom};
    };
    std::vector<RECT> entryCells(count);
    const auto keys = EntryRemovalKeys();
    size_t fixedRemovalCount = 0;
    for (const auto group : {removal::Group::Fixed, removal::Group::Folder})
    {
        const bool folder = group == removal::Group::Folder;
        auto& pendingCells = pendingFileCells_[folder];
        pendingCells.clear();
        const auto cells = entryRemovals_->Layout(keys, folder ? folderBegin : 0,
            folder ? folderCount : fixedCount, group);
        std::vector<std::pair<size_t, std::shared_ptr<FolderEntry>>> incoming;
        const size_t first = folder ? folderBegin : 0;
        const size_t end = first + (folder ? folderCount : fixedCount);
        if (app_ && !app_->pendingLandingCaches_.empty())
            for (const auto& request : app_->pendingLandingCaches_)
                if (request.waitingForFiles && request.dockMonitor && request.dockMonitor == GetMonitor())
                {
                    const auto boundary = std::clamp(request.dockInsertIndex, first, end);
                    if (request.files.empty() && (request.dockSection == DockEntrySection::Files) == folder)
                        incoming.emplace_back(boundary, nullptr);
                    for (const auto& file : request.files)
                        if ((request.dockSection ? *request.dockSection == DockEntrySection::Files : file.appearance->isDirectory) == folder)
                            incoming.emplace_back(file.position ? std::clamp(file.position->index, first, end) : boundary,
                                file.appearance);
                }
        std::stable_sort(incoming.begin(), incoming.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        const auto cellAt = [&](float begin, float amount) {
            if (!folder) return makeCell(1, begin, amount);
            return scroll.includesFiles ? makeCell(4, begin, amount) : trailingCell(folderUnits - begin, amount);
        };
        size_t inserted = 0;
        float tail = 0.0f;
        float slotReduction = 0.0f;
        for (const auto& cell : cells)
        {
            const float begin = cell.begin - slotReduction;
            float amount = cell.amount;
            if (cell.modelIndex != removal::kNoIndex)
            {
                const auto type = (*entries_)[cell.modelIndex].type;
                if (type == DockEntryType::Separator) amount = SeparatorSlotUnits();
                else if (type == DockEntryType::QuickSearch && !app_->dockSettings_.showQuickSearchButton) amount = 0.0f;
                else if (std::ranges::binary_search(hiddenSystemPins_, cell.modelIndex)) amount = 0.0f;
                else if (type == DockEntryType::DesktopItem) amount += WindowTitleSlotUnits(EntryTitleGroup(cell.modelIndex));
            }
            while (cell.modelIndex != removal::kNoIndex && inserted < incoming.size() && incoming[inserted].first <= cell.modelIndex)
            {
                pendingCells.emplace_back(cellAt(begin + static_cast<float>(inserted), 1.f), incoming[inserted].second);
                ++inserted;
            }
            tail = begin + amount;
            slotReduction += cell.amount - amount;
            const RECT rect = cellAt(begin + static_cast<float>(inserted), amount);
            if (cell.modelIndex != removal::kNoIndex) entryCells[cell.modelIndex] = rect;
            else entryRemovalCells_.emplace_back(cell.removalIndex, rect);
        }
        for (; inserted < incoming.size(); ++inserted)
            pendingCells.emplace_back(cellAt(tail + static_cast<float>(inserted), 1.f), incoming[inserted].second);
        if (!folder) fixedRemovalCount = entryRemovalCells_.size();
    }

    const auto viewStart = snowdesktop::DockWidgetAxisStart(scroll.viewport, vertical);
    const auto viewLength = snowdesktop::DockWidgetAxisEnd(scroll.viewport, vertical) - viewStart;
    const bool widgetInsertion = app_ && app_->GetDockWidgetInsertionPreview(GetMonitor()).has_value();
    const bool collectAnchors = !widgetInsertion && scroll.maxOffset > 0;
    std::vector<snowdesktop::ScrollAnchor<std::wstring>::Item> anchors;
    const auto addAnchor = [&](std::wstring key, RECT cell) {
        if (IsRectEmpty(&cell)) return;
        anchors.push_back({std::move(key), snowdesktop::DockWidgetAxisStart(cell, vertical) - viewStart,
            snowdesktop::DockWidgetAxisEnd(cell, vertical) - viewStart});
    };
    const auto entryScrolls = [&](size_t index) {
        return index < fixedCount || (scroll.includesFiles && index >= folderBegin && index < folderBegin + folderCount);
    };
    if (collectAnchors)
        for (size_t i = 0; i < count; ++i)
            if (entryScrolls(i) && (*entries_)[i].type != DockEntryType::Separator)
                addAnchor((*entries_)[i].type == DockEntryType::QuickSearch ? L"search" : L"entry:" + keys[i], entryCells[i]);

    std::vector<std::pair<size_t, RECT>> runningCells;
    float runningBegin = 0.0f;
    float runningDivider = RunningDividerAmount() * ScaledSeparatorGap() / pitch;
    for (const size_t i : RunningAppIndices())
    {
        const auto& running = app_->dockUnpinnedRunningApps_[i];
        if (running.minimizedThumbnail)
            runningBegin += std::exchange(runningDivider, 0.0f);
        const float presence = RunningItemPresence(running);
        const float amount = RunningItemSlotUnits(running, runningIconFraction, presence) +
            WindowTitleSlotUnits(RunningTitleGroup(i)) * presence;
        const RECT cell = makeCell(2, runningBegin, amount);
        runningBegin += amount;
        runningCells.emplace_back(i, cell);
        if (collectAnchors && RunningItemInteractive(i))
            addAnchor(L"running:" + running.identityKey, cell);
    }
    if (collectAnchors)
        for (size_t i = 0; i < frequentCount; ++i)
            addAnchor(L"frequent:" + ToUpperInvariant(app_->items_[frequentIndices[i]].layoutKey),
                makeCell(3, static_cast<float>(i)));
    // Isolated renderers can omit the layout entry. Their fallback slot
    // shares the empty insertion anchor used by the hosted Dock.
    RECT implicitSearch = scroll.includesFiles
        ? makeCell(4, folderUnits - implicitSearchUnits, implicitSearchUnits)
        : trailingCell(implicitSearchUnits, implicitSearchUnits);
    if (collectAnchors && scroll.includesFiles && implicitSearchUnits > 0.f)
        addAnchor(L"search", implicitSearch);

    auto& savedOffset = transitions.scrollBeforeWidgetInsertion;
    if (widgetInsertion)
    {
        if (!savedOffset) savedOffset = scrollOffset_;
        scrollOffset_ = std::clamp(*savedOffset, 0, scroll.maxOffset);
    }
    else
    {
        const int offset = std::exchange(savedOffset, std::nullopt).value_or(scrollOffset_);
        scrollOffset_ = transitions.scrollAnchor.Arrange(offset, viewLength, scroll.maxOffset, std::move(anchors));
    }
    const auto applyScroll = [&](RECT& cell) {
        OffsetRect(&cell, vertical ? 0 : -scrollOffset_, vertical ? -scrollOffset_ : 0);
    };
    if (scrollOffset_ != 0)
    {
        for (size_t i = 0; i < count; ++i)
            if (entryScrolls(i)) applyScroll(entryCells[i]);
        for (auto& pending : pendingFileCells_[false]) applyScroll(pending.first);
        if (scroll.includesFiles)
        {
            for (auto& pending : pendingFileCells_[true]) applyScroll(pending.first);
            applyScroll(implicitSearch);
        }
        for (size_t i = 0; i < entryRemovalCells_.size(); ++i)
            if (i < fixedRemovalCount || scroll.includesFiles) applyScroll(entryRemovalCells_[i].second);
    }

    slots.reserve(count + (app_ ? app_->dockUnpinnedRunningApps_.size() : 0) + frequentCount + 1);
    for (size_t i = 0; i < count; ++i)
    {
        auto slot = std::make_unique<Slot>(this, entryCells[i], i);
        if (!entryItems_[i]) entryItems_[i] = std::make_unique<DockEntryItem>(app_, this, i);
        entryItems_[i]->SetBounds(entryCells[i]);
        slot->SetItem(entryItems_[i].get());
        slots.push_back(std::move(slot));
    }
    for (auto& [i, cell] : runningCells)
    {
        applyScroll(cell);
        auto slot = std::make_unique<Slot>(this, cell, slots.size());
        auto item = std::make_unique<DockRunningItem>(app_, this, i);
        item->SetBounds(cell);
        slot->SetItem(item.get());
        runningItems_.push_back(std::move(item));
        slots.push_back(std::move(slot));
    }
    const size_t runningCount = runningItems_.size();
    for (size_t i = 0; i < frequentCount; ++i)
    {
        RECT cell = makeCell(3, static_cast<float>(i));
        applyScroll(cell);
        auto slot = std::make_unique<Slot>(this, cell, count + runningCount + i);
        auto item = std::make_unique<DockFrequentItem>(app_, this, frequentIndices[i]);
        item->SetBounds(cell);
        slot->SetItem(item.get());
        frequentItems_.push_back(std::move(item));
        slots.push_back(std::move(slot));
    }
    slots.push_back(std::make_unique<Slot>(this, implicitSearch,
        count + runningCount + frequentCount));
    for (const auto& slot : slots)
    {
        const RECT cell = slot->GetBounds();
        const LONG extent = vertical ? cell.bottom - cell.top : cell.right - cell.left;
        transitions.widestItemExtra = std::max(transitions.widestItemExtra, extent - pitch);
        transitions.titleExtra += std::max(0L, extent - pitch);
    }
    transitions.primed = true;
    std::erase_if(transitions.groups, [&](const auto& entry) {
        return entry.second.layoutRevision != transitions.layoutRevision || entry.second.presence.IsHidden();
    });
    return slots;
}

size_t DockContainer::GetExternalDropInsertIndex(Slot* slot, HitRegion region) const
{
    if (app_ && app_->dockSettings_.freeItemOrder)
        return GetInsertIndexAtPoint(app_->dragSession_.CurrentPoint());
    const snowdesktop::dock_folder_rules::InsertRange range{0, SortableFileEnd(entries_, false)};
    if (!slot) return range.end;
    return snowdesktop::dock_folder_rules::SlotInsertionIndex(range, slot->GetIndex(), region == HitRegion::SortAfter);
}

size_t DockContainer::InsertIndexFor(Slot* slot, HitRegion region) const
{
    const auto point = app_ && app_->dragSession_.HasContext() ? app_->dragSession_.CurrentPoint() : app_ ? app_->lastMousePoint_ : POINT{};
    if (app_ && app_->dockSettings_.freeItemOrder) return GetInsertIndexAtPoint(point);
    const auto range = GetDragInsertRange(point);
    if (!slot) return range.end;
    return snowdesktop::dock_folder_rules::SlotInsertionIndex(
        range, slot->GetIndex(), region == HitRegion::SortAfter);
}

RECT DockContainer::InsertionBodyBounds(const Slot& slot, RECT visual) const
{
    if (IsRectEmpty(&visual)) return visual;
    const auto base = slot.GetBounds();
    const bool vertical = IsVertical();
    const int icon = GetElementIconSize(base, visual);
    LONG length = icon;
    WindowTitleGroup titles;
    if (const auto* entry = dynamic_cast<const DockEntryItem*>(slot.GetItem()))
    {
        if (entry->GetEntryType() == DockEntryType::Separator) length = 2;
        else titles = EntryTitleGroup(entry->GetEntryIndex());
    }
    else if (const auto* running = dynamic_cast<const DockRunningItem*>(slot.GetItem()))
    {
        const size_t index = running->GetRunningIndex();
        if (app_ && index < app_->dockUnpinnedRunningApps_.size() && app_->dockUnpinnedRunningApps_[index].minimizedThumbnail)
            return snowdesktop::dock_window_thumbnail::CardAnchor(visual, icon, vertical);
        titles = RunningTitleGroup(index);
    }
    if (titles.Visible()) return LayoutWindowTitleGroup(base, visual, titles).plate;
    LONG& start = vertical ? visual.top : visual.left;
    LONG& end = vertical ? visual.bottom : visual.right;
    length = std::min(length, end - start);
    start += (end - start - length) / 2;
    end = start + length;
    return visual;
}

const FolderEntry* DockContainer::PendingFileAt(POINT point, RECT& hitBounds)
{
    GetSlots();
    for (const auto& group : pendingFileCells_)
        for (const auto& [bounds, file] : group)
        {
            const auto visual = GetElementVisualRect(bounds, point);
            if (file && PtInRect(&visual, point))
            {
                hitBounds = visual;
                return file.get();
            }
        }
    return nullptr;
}

size_t DockContainer::PendingFileBoundary(POINT point, bool folders) const
{
    const auto main = SortableEntryCount();
    return GetInsertIndexAtPoint(point, snowdesktop::dock_folder_rules::GroupInsertRange(
        folders, main, FolderEntryCount()));
}

size_t DockContainer::GetInsertIndexAtPoint(POINT pt) const
{
    return GetInsertIndexAtPoint(pt, GetDragInsertRange(pt));
}

size_t DockContainer::GetInsertIndexAtPoint(POINT pt, snowdesktop::dock_folder_rules::InsertRange range) const
{
    const auto& slots = const_cast<DockContainer*>(this)->GetSlots();
    const bool vertical = IsVertical();
    const long axis = vertical ? pt.y : pt.x;
    for (size_t index = range.begin; index < range.end && index < slots.size(); ++index)
    {
        const auto base = slots[index]->GetBounds();
        if (IsRectEmpty(&base)) continue;
        const RECT bounds = InsertionBodyBounds(*slots[index], GetElementVisualRect(base, pt));
        const long center = vertical ? (bounds.top + bounds.bottom) / 2 : (bounds.left + bounds.right) / 2;
        if (axis < center) return index;
    }
    return range.end;
}

RECT DockContainer::FirstVisibleFileSlot() const
{
    const auto& slots = const_cast<DockContainer*>(this)->GetSlots();
    const auto begin = FolderEntryBegin();
    const auto end = begin + FolderEntryCount();
    RECT first = HasImplicitSearchSlot() && !slots.empty() ? slots.back()->GetBounds() : RECT{};
    const bool vertical = IsVertical();
    const auto include = [&](const RECT& bounds) {
        if (!IsRectEmpty(&bounds) && (IsRectEmpty(&first) ||
            (vertical ? bounds.top < first.top : bounds.left < first.left))) first = bounds;
    };
    for (size_t i = begin; i < end && i < slots.size(); ++i)
    {
        const RECT bounds = slots[i]->GetBounds();
        if (IsRectEmpty(&bounds)) continue;
        include(bounds);
        break;
    }
    const auto& pending = pendingFileCells_[true];
    if (!pending.empty()) include(pending.front().first);
    return first;
}

LONG DockContainer::FileSectionStartAtPoint(POINT point) const
{
    const bool vertical = IsVertical();
    const RECT bounds = GetMagnificationLayout().bounds;
    const LONG leading = vertical ? bounds.top : bounds.left;
    const RECT base = FirstVisibleFileSlot();
    if (!IsRectEmpty(&base))
    {
        const RECT visual = GetElementVisualRect(base, point);
        const LONG start = vertical ? visual.top : visual.left;
        // If Files is the first visible group, its leading padding is the
        // only hit area available for the empty Fixed section.
        const LONG leadingPadding = leading + std::max(1, ScaledSpacing() / 4);
        return std::clamp(start - ScaledSeparatorGap() / 2, std::min(leadingPadding, start), start);
    }
    const LONG end = vertical ? bounds.bottom : bounds.right;
    const int reserved = snowdesktop::dock_running_animation::AxisLength(FolderEntryUnits(), ItemPitch());
    return std::max(leading + 1, end - ScaledSpacing() / 2 - reserved);
}

DockEntrySection DockContainer::GetSectionAtPoint(POINT point) const
{
    const LONG axis = IsVertical() ? point.y : point.x;
    return axis >= FileSectionStartAtPoint(point) ? DockEntrySection::Files : DockEntrySection::Fixed;
}

std::optional<size_t> DockContainer::GetSeparatorInsertIndex(POINT point) const
{
    const RECT panel = GetVisualPanelBounds(point);
    const bool freeOrder = app_ && app_->dockSettings_.freeItemOrder;
    if (!PtInRect(&panel, point) || IsWindowsButtonPoint(point) || (!freeOrder && IsSearchPoint(point)) ||
        RunningItemAtPoint(point) || FrequentItemAtPoint(point)) return std::nullopt;

    const bool files = GetSectionAtPoint(point) == DockEntrySection::Files;
    const auto main = SortableEntryCount();
    const auto range = snowdesktop::dock_folder_rules::GroupInsertRange(
        files, main, SortableFileEnd(entries_, freeOrder) - main);
    if (const auto* hit = EntryAtPoint(point); hit &&
        (hit->GetEntryIndex() < range.begin || hit->GetEntryIndex() >= range.end || hit->GetEntryType() == DockEntryType::Separator))
        return std::nullopt;

    const auto& slots = const_cast<DockContainer*>(this)->GetSlots();
    const bool vertical = IsVertical();
    const long axis = vertical ? point.y : point.x;
    const auto start = [vertical](const RECT& rect) { return vertical ? rect.top : rect.left; };
    const auto end = [vertical](const RECT& rect) { return vertical ? rect.bottom : rect.right; };
    if (files && !freeOrder)
    {
        for (size_t i = range.end; i < ModelEntryCount() && i < slots.size(); ++i)
        {
            const RECT base = slots[i]->GetBounds();
            if (IsRectEmpty(&base)) continue;
            const RECT visual = GetElementVisualRect(base, point);
            if (axis >= (start(visual) + end(visual)) / 2) return std::nullopt;
            break;
        }
    }
    if (range.begin == range.end) return range.end;
    const auto& layout = GetMagnificationLayout();
    if (layout.maxScrollOffset > 0 && (!files || layout.scrollsFiles) && !IsPointInScrollViewport(point)) return std::nullopt;

    long firstStart = LONG_MAX;
    long lastEnd = LONG_MIN;
    size_t boundary = range.end;
    for (size_t i = range.begin; i < range.end; ++i)
    {
        const RECT base = slots[i]->GetBounds();
        if (IsRectEmpty(&base)) continue;
        const RECT rect = GetElementVisualRect(base, point);
        firstStart = std::min(firstStart, start(rect));
        lastEnd = std::max(lastEnd, end(rect));
        const bool separator = (*entries_)[i].type == DockEntryType::Separator;
        const RECT body = separator ? rect : InsertionBodyBounds(*slots[i], rect);
        const long center = (start(body) + end(body)) / 2;
        if (axis >= start(body) && axis < end(body)) return std::nullopt;
        if (boundary == range.end && axis < center) boundary = i;
    }
    if (firstStart == LONG_MAX || (axis >= firstStart - ScaledSpacing() && axis < lastEnd + ScaledSpacing()))
        return boundary;
    return std::nullopt;
}

snowdesktop::dock_running_drag::Target DockContainer::GetRunningDragTarget(POINT pt) const
{
    namespace running = snowdesktop::dock_running_drag;
    const RECT bounds = GetInteractiveBounds();
    if (!app_ || !app_->IsDockContainerInteractionVisible(this) ||
        !PtInRect(&bounds, pt) || (!app_->dockSettings_.freeItemOrder && IsSearchPoint(pt)) || IsWindowsButtonPoint(pt))
        return {};
    const auto& slots = const_cast<DockContainer*>(this)->GetSlots();
    const auto visualBounds = [&](size_t index) {
        return GetElementVisualRect(slots[index]->GetBounds(), pt);
    };
    const auto bodyBounds = [&](size_t index) { return InsertionBodyBounds(*slots[index], visualBounds(index)); };
    const RECT panel = GetVisualPanelBounds(pt);
    if (!PtInRect(&panel, pt) && std::none_of(slots.begin(), slots.end(), [&](const auto& slot) {
        const RECT visual = GetElementVisualRect(slot->GetBounds(), pt);
        return PtInRect(&visual, pt) != FALSE;
    })) return {};
    const size_t count = ModelEntryCount();
    const size_t runningCount = runningItems_.size();
    if (!runningCount || count + runningCount > slots.size()) return {};
    const auto start = [&](const RECT& rect) { return IsVertical() ? rect.top : rect.left; };
    const auto end = [&](const RECT& rect) { return IsVertical() ? rect.bottom : rect.right; };
    const long axis = IsVertical() ? pt.y : pt.x;
    const size_t mainEnd = SortableEntryCount();
    const size_t filesEnd = SortableFileEnd(entries_, app_->dockSettings_.freeItemOrder);
    if (!app_->dockSettings_.freeItemOrder)
    {
        if (const auto* entry = EntryAtPoint(pt); entry && entry->GetEntryIndex() < count &&
            app_->IsRecycleBinDockEntry((*entries_)[entry->GetEntryIndex()])) return {};
    }
    const long runningBegin = start(visualBounds(count));
    const long lastRunningEnd = end(visualBounds(count + runningCount - 1));
    const long filesBegin = std::max(lastRunningEnd, FileSectionStartAtPoint(pt));
    running::Target result{ running::AreaAt(axis, runningBegin, filesBegin), 0, 0 };
    if (app_->dockSettings_.freeItemOrder && result.area != running::Area::Running)
        result.section = result.area == running::Area::Files ? DockEntrySection::Files : DockEntrySection::Fixed;
    size_t begin = 0;
    size_t limit = mainEnd;
    if (result.area == running::Area::Running)
    {
        // Frequent icons remain generated launchers; they cannot consume a
        // running application and must not become part of its sort order.
        if (!IsPointInScrollViewport(pt)) return {};
        begin = count;
        const auto firstThumbnail = std::ranges::find_if(runningItems_, [&](const auto& item) {
            return app_->dockUnpinnedRunningApps_[item->GetRunningIndex()].minimizedThumbnail != nullptr;
        });
        limit = count + static_cast<size_t>(firstThumbnail - runningItems_.begin());
        if (limit == begin) return {};
    }
    else if (result.area == running::Area::Files)
    {
        if (GetMagnificationLayout().scrollsFiles && !IsPointInScrollViewport(pt)) return {};
        begin = mainEnd;
        limit = filesEnd;
    }
    else if (mainEnd && !IsPointInScrollViewport(pt)) return {};
    if (result.area != running::Area::Running)
    {
        result.index = GetInsertIndexAtPoint(pt, {begin, limit});
        if (result.section) result.area = running::Area::Fixed;
        return result;
    }
    const size_t boundary = snowdesktop::dock_drop_rules::ResolveRedirectedInsertionIndex(
        axis, begin, limit, [&](size_t i) {
            const RECT rect = bodyBounds(i);
            return (start(rect) + end(rect)) / 2;
        });
    result.index = boundary < limit ? runningItems_[boundary - count]->GetRunningIndex()
        : runningItems_[limit - count - 1]->GetRunningIndex() + 1;
    result.axis = std::lround(DockInsertionAxis(boundary > begin ? bodyBounds(boundary - 1) : RECT{},
        boundary < limit ? bodyBounds(boundary) : RECT{}, IsVertical(), ScaledSpacing() * .5f,
        static_cast<float>(runningBegin)));
    const auto& layout = GetMagnificationLayout();
    if (layout.maxScrollOffset > 0)
    {
        const RECT viewport = GetVisualScrollViewport(pt);
        result.axis = std::clamp(result.axis, start(viewport), end(viewport));
    }
    return result;
}

HitRegion DockContainer::RedirectDragToNearestInsertion(
    POINT point, Slot*& outSlot)
{
    outSlot = nullptr;
    const auto range = GetDragInsertRange(point);
    const size_t insertIndex = GetInsertIndexAtPoint(point);
    const auto& slots = GetSlots();

    if (insertIndex < range.end &&
        insertIndex < slots.size() && slots[insertIndex])
    {
        outSlot = slots[insertIndex].get();
        return HitRegion::SortBefore;
    }
    if (range.end > range.begin &&
        range.end - 1 < slots.size() && slots[range.end - 1])
    {
        outSlot = slots[range.end - 1].get();
        return HitRegion::SortAfter;
    }

    // The trailing synthetic slot gives an empty sortable
    // group a stable presentation anchor while InsertIndexFor clamps the drop
    // back to that group's sole boundary.
    if (!slots.empty() && slots.back())
    {
        outSlot = slots.back().get();
        return HitRegion::SortAfter;
    }
    return HitRegion::Empty;
}

void DockContainer::DrawInsertionPreview(ID2D1DeviceContext* context, size_t insertIndex) const
{
    if (!context) return;
    const auto indicators = ResolveInsertionPreview(insertIndex);
    if (indicators.empty()) return;
    ComPtr<ID2D1SolidColorBrush> brush;
    if (SUCCEEDED(context->CreateSolidColorBrush(D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.95f), &brush)))
        for (const auto& indicator : indicators)
            context->FillRoundedRectangle(indicator, brush.Get());
}

std::vector<D2D1_ROUNDED_RECT> DockContainer::ResolveInsertionPreview(size_t insertIndex) const
{
    if (!app_) return {};
    if (app_->fileDropDrag_.dock == GetMonitor() && app_->fileDropDrag_.dragging)
    {
        const bool files = app_->fileDropDrag_.dockFiles;
        return {ResolvePartitionInsertionPreview(insertIndex,
            snowdesktop::dock_folder_rules::GroupInsertRange(files, SortableEntryCount(), FolderEntryCount()), files)};
    }
    if (app_->dockRunningDrag_)
    {
        namespace running = snowdesktop::dock_running_drag;
        const POINT pointer = app_->dragSession_.CurrentPoint();
        const auto target = GetRunningDragTarget(pointer);
        if (target.area == running::Area::None) return {};
        const auto& slots = const_cast<DockContainer*>(this)->GetSlots();
        const size_t count = ModelEntryCount();
        const size_t main = SortableEntryCount();
        if (target.area != running::Area::Running)
        {
            const bool files = target.section == DockEntrySection::Files || target.area == running::Area::Files;
            const auto range = files ? snowdesktop::dock_folder_rules::InsertRange{main,
                SortableFileEnd(entries_, app_->dockSettings_.freeItemOrder)} :
                snowdesktop::dock_folder_rules::InsertRange{0, main};
            return {ResolvePartitionInsertionPreview(target.index, range, files)};
        }
        const size_t end = count + runningItems_.size();
        const auto next = std::ranges::find_if(runningItems_, [&](const auto& item) {
            return item->GetRunningIndex() >= target.index;
        });
        const size_t boundary = count + static_cast<size_t>(next - runningItems_.begin());
        const size_t anchor = std::min(boundary, end - 1);
        RECT base = anchor < slots.size() ? slots[anchor]->GetBounds() : GetBounds();
        RECT visual = GetElementVisualRect(base, pointer);
        if (boundary > count && boundary - 1 < slots.size())
        {
            const RECT previousBase = slots[boundary - 1]->GetBounds();
            const RECT previousVisual = GetElementVisualRect(previousBase, pointer);
            if (DockPreviewScale(previousBase, previousVisual, ItemIconSize()) > DockPreviewScale(base, visual, ItemIconSize()))
            { base = previousBase; visual = previousVisual; }
        }
        return {DockInsertionIndicator(base, visual,
            static_cast<float>(target.axis), IsVertical(), ItemIconSize())};
    }
    if (HasMixedFolderDragSource())
    {
        const auto main = SortableEntryCount();
        const auto end = SortableFileEnd(entries_, false);
        return {
            ResolvePartitionInsertionPreview(std::min(insertIndex, main), {0, main}, false),
            ResolvePartitionInsertionPreview(std::clamp(insertIndex, main, end), {main, end}, true)
        };
    }
    const POINT pointer = app_->dragSession_.HasContext() ? app_->dragSession_.CurrentPoint() : app_->lastMousePoint_;
    const auto range = GetDragInsertRange(pointer);
    if (!app_->dockSettings_.freeItemOrder && IsRecycleBinDrag())
    {
        const size_t index = range.begin;
        const size_t count = ModelEntryCount();
        if (index == count && HasImplicitSearchSlot())
        {
            const RECT base = GetSearchRect();
            const RECT visual = GetElementVisualRect(base, pointer);
            const float axis = DockInsertionAxis(visual, {}, IsVertical(), ScaledSpacing() * .5f, 0);
            return {DockInsertionIndicator(base, visual, axis, IsVertical(), ItemIconSize())};
        }
        // Anchor an existing bin at its own slot, or a new bin after the file lane.
        const size_t begin = index < count ? index : FolderEntryBegin();
        return {ResolvePartitionInsertionPreview(index, {begin, count}, true)};
    }
    const bool files = app_->dockSettings_.freeItemOrder ?
        range.begin >= FolderEntryBegin() && (range.end > SortableEntryCount() || GetSectionAtPoint(pointer) == DockEntrySection::Files) :
        HasOnlyFolderDragSource();
    return {ResolvePartitionInsertionPreview(insertIndex, range, files)};
}

D2D1_ROUNDED_RECT DockContainer::ResolvePartitionInsertionPreview(size_t insertIndex,
    snowdesktop::dock_folder_rules::InsertRange range, bool folderSource) const
{
    const size_t begin = range.begin;
    const size_t end = range.end;
    insertIndex = std::clamp(insertIndex, begin, end);
    const RECT bounds = GetBounds();
    // The insertion line follows the same animated slot edges as hit testing.
    // Fixed pitch arithmetic would leave it behind the magnified icons.
    const auto& slots = const_cast<DockContainer*>(this)->GetSlots();
    const auto& session = app_->dragSession_;
    const POINT pointer = session.HasContext() ? session.CurrentPoint() : app_->lastMousePoint_;
    RECT boundary{};
    bool after = false;
    for (size_t i = insertIndex; i < end && i < slots.size() && IsRectEmpty(&boundary); ++i)
        boundary = slots[i]->GetBounds();
    for (size_t i = std::min(insertIndex, slots.size()); i > begin && IsRectEmpty(&boundary);)
    {
        boundary = slots[--i]->GetBounds();
        after = true;
    }
    if (IsRectEmpty(&boundary))
    {
        const bool vertical = IsVertical();
        const auto axisStart = [vertical](const RECT& rect) { return vertical ? rect.top : rect.left; };
        const auto axisEnd = [vertical](const RECT& rect) { return vertical ? rect.bottom : rect.right; };
        if (folderSource)
        {
            const RECT firstFile = FirstVisibleFileSlot();
            const bool hasFile = !IsRectEmpty(&firstFile);
            const RECT visual = hasFile ? GetElementVisualRect(firstFile, pointer) : bounds;
            const LONG start = FileSectionStartAtPoint(pointer);
            const LONG sectionEnd = hasFile ? axisStart(visual) : axisEnd(bounds) - ScaledSpacing() / 2;
            const float axis = start + std::max(0L, sectionEnd - start) * .5f;
            return DockInsertionIndicator(hasFile ? firstFile : bounds, visual, axis, vertical, ItemIconSize());
        }

        const RECT windows = GetWindowsButtonRect();
        const bool hasWindows = !IsRectEmpty(&windows);
        const RECT leading = hasWindows ? GetElementVisualRect(windows, pointer) : bounds;
        const LONG start = hasWindows ? axisEnd(leading) : axisStart(bounds);
        const size_t count = ModelEntryCount();
        const size_t generatedEnd = std::min(slots.size(), count + runningItems_.size() + frequentItems_.size());
        RECT next{};
        for (size_t i = count; i < generatedEnd && IsRectEmpty(&next); ++i)
            next = slots[i]->GetBounds();

        const bool hasNext = !IsRectEmpty(&next);
        const RECT following = hasNext ? GetElementVisualRect(next, pointer) : bounds;
        LONG divider = axisStart(GetVisualScrollViewport(pointer));
        if (GetMagnificationLayout().maxScrollOffset <= 0)
        {
            if (hasNext)
                divider = hasWindows ? start + (axisStart(following) - start) / 2 : axisStart(following);
            else if (!UsesSpreadEdge())
                divider = FileSectionStartAtPoint(pointer);
        }
        const float axis = start + std::clamp(divider - start, 0L, static_cast<LONG>(ScaledSeparatorGap())) * .5f;
        const RECT base = hasWindows ? windows : hasNext ? next : bounds;
        return DockInsertionIndicator(base, hasWindows ? leading : following, axis, vertical, ItemIconSize());
    }
    RECT base = boundary;
    RECT visual = GetElementVisualRect(base, pointer);
    float axis = static_cast<float>(IsVertical()
        ? (after ? visual.bottom : visual.top)
        : (after ? visual.right : visual.left));
    const auto* dragged = session.IsActive() ? DraggedSeparator(session.SourceList()) : nullptr;
    const auto dividerMove = entries_ ? PreviewSeparatorMove(dragged, *entries_, range, insertIndex, ScaledSeparatorGap()) : std::nullopt;
    const bool vertical = IsVertical();
    struct Neighbor
    {
        RECT base, visual, body;
    };
    const auto neighborAt = [&](size_t index) -> std::optional<Neighbor> {
        RECT cell = slots[index]->GetBounds();
        if (IsRectEmpty(&cell)) return std::nullopt;
        const auto& entry = (*entries_)[index];
        const bool divider = entry.type == DockEntryType::Separator;
        if (divider && dragged && entry.reference == dragged->dockReference) return std::nullopt;
        RECT painted = GetElementVisualRect(cell, pointer);
        if (dividerMove) dividerMove->Shift(painted, index, vertical);
        return Neighbor{cell, painted, InsertionBodyBounds(*slots[index], painted)};
    };
    const bool validRange = entries_ && end <= entries_->size() && end <= slots.size();
    std::optional<Neighbor> preceding, following;
    if (validRange)
    {
        for (size_t index = insertIndex; index > begin && !preceding;)
            preceding = neighborAt(--index);
        for (size_t index = insertIndex; index < end && !following; ++index)
            following = neighborAt(index);
    }
    const float padding = (ScaledSpacing() + (dividerMove ? dividerMove->width : 0)) * 0.5f;
    axis = DockInsertionAxis(preceding ? preceding->body : RECT{}, following ? following->body : RECT{},
        vertical, padding, axis);
    if (!preceding && !following && dividerMove)
    {
        const auto sourceRect = GetElementVisualRect(slots[dividerMove->source]->GetBounds(), pointer);
        axis = (vertical ? sourceRect.top + sourceRect.bottom : sourceRect.left + sourceRect.right) * 0.5f;
    }
    // Keep the insertion indicator inside the same clip as the entries.
    const auto& layout = GetMagnificationLayout();
    if (layout.maxScrollOffset > 0 && (!folderSource || layout.scrollsFiles))
    {
        const RECT viewport = GetVisualScrollViewport(pointer);
        axis = IsVertical()
            ? std::clamp(axis, static_cast<float>(viewport.top), static_cast<float>(viewport.bottom))
            : std::clamp(axis, static_cast<float>(viewport.left), static_cast<float>(viewport.right));
    }
    // Either adjacent icon can own the hover; use the larger growth budget so
    // a line after the focused icon also extends in single-icon hover mode.
    if (following) { base = following->base; visual = following->visual; }
    if (preceding && DockPreviewScale(preceding->base, preceding->visual, ItemIconSize()) >
            DockPreviewScale(base, visual, ItemIconSize()))
    {
        base = preceding->base;
        visual = preceding->visual;
    }
    return DockInsertionIndicator(base, visual, axis, IsVertical(), ItemIconSize());
}

DropPreviewList DockContainer::FilePinPreview(const DragSourceList& sources, size_t insertIndex, POINT point) const
{
    DropPreviewList preview;
    if (!app_ || sources.Empty() || !std::all_of(sources.entries.begin(), sources.entries.end(),
            [](const auto& entry) { return dynamic_cast<FolderEntryIcon*>(entry.item) != nullptr; })) return preview;
    preview = app_->BuildDropPreviewList(sources, app_->GetDesktopGrid(), nullptr, HitRegion::Empty, MK_ALT, point);
    preview.action = DropAction::Link;
    preview.pinMaterializedItemsToDock = true;
    preview.dockMonitor = GetMonitor();
    preview.dockInsertIndex = insertIndex;
    if (app_->dockSettings_.freeItemOrder) preview.dockSection = GetSectionAtPoint(point);
    return preview;
}

DropReceipt DockContainer::OnItemsDropped(const ItemDrop& drop)
{
    if (!app_ || drop.region == HitRegion::Blocked) return {};
    if (drop.preview.pinMaterializedItemsToDock)
    {
        if (!drop.Allows(DropAction::Link)) return {};
        if (!HasCapacity(drop.items.size())) { MessageBeep(MB_ICONWARNING); return {}; }
        return DropReceipt::Submitted(app_->ExecuteDropPipeline(drop.sources, drop.preview), DropAction::Link);
    }
    return app_->CommitDockDrop(drop.items, drop.sources.origin, this,
        drop.preview.dockInsertIndex, drop.modifiers, drop.allowedEffects, drop.preview.dockSection,
        drop.sources.dropSelectionRevision);
}

void DockContainer::DrawChrome(ID2D1DeviceContext* context, POINT mousePt)
{
    if (!context || SharesStatusBarAppearance()) return;
    RECT bounds = GetVisualIslandBounds(mousePt);
    const auto p = app_ ? app_->CurrentDockAppearance(GetMonitor()) : PersonalizationSettings::DarkPreset();
    const RECT restingBounds = RestingIslandBounds();
    const RECT barBounds = app_ && app_->renderingPersistentDockHost_ &&
        app_->renderingPersistentDockHost_->container == this
        ? AdjoiningStatusBarBounds(restingBounds, p) : RECT{};
    const float panelRadius = IsEdgeAttached() ? 0.0f : p.cornerRadius;
    const D2D1_COLOR_F fill = D2D1::ColorF(
        p.widgetBgR, p.widgetBgG, p.widgetBgB, p.widgetAlpha);
    const D2D1_COLOR_F border = D2D1::ColorF(
        p.widgetBorderR, p.widgetBorderG, p.widgetBorderB, p.widgetBorderAlpha);
    const float borderWidth = std::clamp(p.widgetBorderWidth,
        kMinimumWidgetBorderWidth, kMaximumWidgetBorderWidth);
    if (app_)
    {
        PersonalizationSettings fillSettings = p;
        fillSettings.widgetEdgeHighlightEnabled = false;
        if (!IsRectEmpty(&barBounds))
        {
            const HWND bar = app_->statusBar_->RegisteredAppBarWindow(GetMonitor());
            const UINT dpi = bar ? GetDpiForWindow(bar) : 96;
            fillSettings.glassBlurRadius *= static_cast<float>(dpi ? dpi : 96) / 96.f;
        }
        app_->DrawWidgetPanelBackground(context, bounds, panelRadius, fill,
            D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f), false, borderWidth,
            &fillSettings, true, reinterpret_cast<std::uintptr_t>(this));
    }

    if (border.a > 0.0f)
    {
        ComPtr<ID2D1SolidColorBrush> borderBrush;
        if (SUCCEEDED(context->CreateSolidColorBrush(border, &borderBrush)) && borderBrush)
        {
            if (IsEdgeAttached())
            {
                D2D1_POINT_2F start{};
                D2D1_POINT_2F end{};
                switch (Position())
                {
                case DockPosition::Top:
                    start = D2D1::Point2F(static_cast<float>(bounds.left),
                        static_cast<float>(bounds.bottom) - 0.5f);
                    end = D2D1::Point2F(static_cast<float>(bounds.right), start.y);
                    break;
                case DockPosition::Left:
                    start = D2D1::Point2F(static_cast<float>(bounds.right) - 0.5f,
                        static_cast<float>(bounds.top));
                    end = D2D1::Point2F(start.x, static_cast<float>(bounds.bottom));
                    break;
                case DockPosition::Right:
                    start = D2D1::Point2F(static_cast<float>(bounds.left) + 0.5f,
                        static_cast<float>(bounds.top));
                    end = D2D1::Point2F(start.x, static_cast<float>(bounds.bottom));
                    break;
                case DockPosition::Bottom:
                default:
                    start = D2D1::Point2F(static_cast<float>(bounds.left),
                        static_cast<float>(bounds.top) + 0.5f);
                    end = D2D1::Point2F(static_cast<float>(bounds.right), start.y);
                    break;
                }
                context->DrawLine(start, end, borderBrush.Get(), borderWidth);
            }
            else
            {
                const float inset = borderWidth * 0.5f;
                const float borderRadius = std::max(0.0f, panelRadius - inset);
                snowdesktop::smooth_corners::Stroke(context,
                    D2D1::RectF(static_cast<float>(bounds.left) + inset,
                        static_cast<float>(bounds.top) + inset,
                        static_cast<float>(bounds.right) - inset,
                        static_cast<float>(bounds.bottom) - inset),
                    borderRadius, borderBrush.Get(), borderWidth);
            }
        }
    }
    if (app_ && IsEdgeAttached() && p.widgetEdgeHighlightEnabled)
    {
        RECT lightingBounds{};
        float scale = 1.f;
        if (!IsRectEmpty(&barBounds))
        {
            const HMONITOR monitor = GetMonitor();
            const auto layout = app_->generalSettings_.statusBar.MonitorLayout(app_->BarRoleForMonitor(monitor));
            const HWND barWindow = app_->statusBar_->RegisteredAppBarWindow(monitor);
            const UINT barDpi = barWindow ? GetDpiForWindow(barWindow) : 96;
            scale = layout.scale * (barDpi ? static_cast<float>(barDpi) / 96.f : 1.f);
            UnionRect(&lightingBounds, &barBounds, &restingBounds);
        }
        using snowdesktop::widget_preview::HighlightEdge;
        const auto position = Position();
        const auto edge = position == DockPosition::Top ? HighlightEdge::Bottom :
            position == DockPosition::Left ? HighlightEdge::Right :
            position == DockPosition::Right ? HighlightEdge::Left : HighlightEdge::Top;
        (void)snowdesktop::widget_preview::DrawEdgeHighlight(context, bounds, 0.f, fill,
            p.widgetEdgeHighlightWidth * scale, p.widgetEdgeHighlightStrength, p.edgeLight,
            edge, true, &lightingBounds);
    }
    // Paint the island reflection before magnified icons cross its rim.
    if (app_ && !IsEdgeAttached())
    {
        (void)app_->DrawWidgetPanelEdgeHighlight(
            context, bounds, panelRadius, fill, &p);
        if (UsesSingleIsland()) return;
        const auto regions = LayoutWidgetRegions();
        for (std::size_t side = 0; side < regions.size(); ++side)
        {
            const RECT island = regions[side].bounds;
            if (IsRectEmpty(&island) || regions[side].items.empty()) continue;
            app_->DrawWidgetPanelBackground(context, island, panelRadius, fill, border, false,
                borderWidth, &p, true, reinterpret_cast<std::uintptr_t>(&widgetScrollOffsets_[side]));
        }
    }
}

std::optional<RECT> DockContainer::ProjectWidgetDamage(const std::wstring& id, RECT local) const
{
    const auto item = widgetLayoutFrame_.items.find(id);
    if (item == widgetLayoutFrame_.items.end()) return std::nullopt;
    const auto& slot = item->second;
    OffsetRect(&local, slot.contentBounds.left, slot.contentBounds.top);
    RECT clipped{};
    IntersectRect(&clipped, &local, &slot.visibleBounds);
    return clipped;
}

DockContainer::WidgetRefreshDamage DockContainer::MeasureWidgetRefreshDamage(
    const DesktopWidget& widget, bool contentChanged) const
{
    const auto& frame = widgetLayoutFrame_;
    const auto previous = frame.items.find(widget.id);
    if (previous == frame.items.end()) return {{}, true};
    const int length = app_->MeasureDockWidgetLength(widget, GetMonitor(), frame.thickness, frame.dpi, frame.vertical);
    return {contentChanged ? previous->second.visibleBounds : RECT{}, length != previous->second.length};
}

void DockContainer::DrawWidgetRegions(ID2D1DeviceContext* context, const RECT* damage)
{
    using namespace snowdesktop;
    // MeasureWidgetRefreshDamage compares against the last full layout. An
    // earlier content patch may already observe the newly measured length.
    auto* frame = damage ? nullptr : &widgetLayoutFrame_;
    if (frame)
        for (auto& entry : frame->items) entry.second.length = 0;
    const bool showGuides = app_->barWidgetDropGuides_.dock && !IsMergedWithStatusBar();
    const RECT guidePanel = showGuides ? GetVisualPanelBounds(app_->lastMousePoint_) : RECT{};
    const auto regions = LayoutWidgetRegions(true, showGuides ? &guidePanel : nullptr, frame);
    const auto monitor = GetMonitor();
    const auto dpi = WidgetDpi();
    const bool vertical = IsVertical();
    if (app_->gameMode_.dockMasked)
    {
        if (IsMergedWithStatusBar()) return;
        const auto appearance = app_->CurrentDockAppearance(monitor);
        HIGHCONTRASTW contrast{sizeof(contrast)};
        const bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
            (contrast.dwFlags & HCF_HIGHCONTRASTON);
        for (const auto& region : regions)
        {
            RECT dirty{};
            if (!region.items.empty() && (!damage || IntersectRect(&dirty, &region.viewport, damage)))
                DrawGameModeBarMask(context, app_->dwriteFactory_.Get(), region.viewport,
                    IsEdgeAttached() ? 0.f : appearance.cornerRadius, dpi / 96.f,
                    appearance.contentTheme == 1, highContrast);
        }
        return;
    }
    // A widget callback may invalidate the live drag while its slot is drawn.
    const auto& pending = app_->barWidgetDrop_;
    const auto mapping = pending && pending->dockMonitor == monitor && pending->renderMapping
        ? pending : std::nullopt;
    const auto axis = vertical ? ScrollContentAxis::Vertical : ScrollContentAxis::Horizontal;
    RECT insertionFrame{};
    for (std::size_t side = 0; side < regions.size(); ++side)
    {
        const auto& region = regions[side];
        if (IsRectEmpty(&region.viewport) || region.items.empty()) continue;
        const int visibleExtent = DockWidgetAxisEnd(region.viewport, vertical) -
            DockWidgetAxisStart(region.viewport, vertical);
        {
            ScrollContentClip clip(context, presentationMotion_->widgetFades[side], region.viewport,
                region.offset, visibleExtent + region.maxOffset,
                static_cast<float>(std::clamp(ItemIconSize() / 3, 12, 28)), axis);
            for (const auto& item : region.items)
            {
                RECT visible{};
                if (!IntersectRect(&visible, &region.viewport, &item.bounds)) continue;
                if (mapping && (item.item.insertionPreview || item.item.id == mapping->stackTarget))
                    mapping->renderMapping(context, item.bounds, dpi, vertical);
                else if (item.item.insertionPreview) insertionFrame = visible;
                else
                {
                    if (frame)
                    {
                        if (const auto found = frame->items.find(item.item.id); found != frame->items.end())
                        {
                            found->second.visibleBounds = visible;
                            found->second.contentBounds = item.bounds;
                        }
                    }
                    RECT overlap{};
                    if (!damage || IntersectRect(&overlap, &visible, damage))
                        app_->DrawDockWidgetItem(context, item.item, item.bounds, monitor, dpi, vertical);
                }
            }
        }
    }
    if (frame) std::erase_if(frame->items, [](const auto& entry) { return !entry.second.length; });
    if (showGuides)
    {
        const std::array guides{
            BarWidgetDropGuide{WidgetDropZone(regions[0], guidePanel, false)},
            BarWidgetDropGuide{WidgetDropZone(regions[1], guidePanel, true)}};
        DrawBarWidgetDropGuides(context, guides, dpi, app_->barWidgetDropGuides_.dockWholeStack
            ? kBarWholeStackStroke : kBarWidgetPlacementStroke);
    }
    if (mapping) return;
    const auto& drop = app_->barWidgetDrop_;
    const auto stroke = drop && drop->wholeStack ? kBarWholeStackStroke : kBarWidgetPlacementStroke;
    if (app_->GetDockWidgetInsertionPreview(monitor))
    {
        DrawBarWidgetPlacementFrame(context, insertionFrame, dpi, stroke,
            kBarWidgetPlacementFillOpacity);
        return;
    }

    const RECT marker = app_->BarWidgetDropMarker();
    if (IsRectEmpty(&marker) || IsMergedWithStatusBar()) return;
    const bool stacking = drop && drop->dockMonitor == monitor && !drop->stackTarget.empty();
    const auto drawMarker = [&](RECT bounds) {
        if (stacking) DrawBarWidgetStackPlacementFrame(context, bounds, dpi);
        else DrawBarWidgetPlacementFrame(context, bounds, dpi, stroke, kBarWidgetPlacementFillOpacity);
    };
    for (const auto& region : regions)
    {
        RECT visible{};
        if (!IntersectRect(&visible, &marker, &region.viewport)) continue;
        drawMarker(visible);
        return;
    }
    const RECT panel = GetVisualPanelBounds(app_->lastMousePoint_);
    RECT visible{};
    if (IntersectRect(&visible, &marker, &panel))
        drawMarker(visible);
}

void DockContainer::DrawContents(ID2D1DeviceContext* context)
{
    DrawContents(context, nullptr);
}

void DockContainer::DrawContents(ID2D1DeviceContext* context, const RECT* damage)
{
    DrawContents(context, damage, false);
}

void DockContainer::DrawMainPreview(ID2D1DeviceContext* context, RECT destination, bool trailing)
{
    if (!context || !app_ || IsRectEmpty(&destination)) return;
    const RECT source = EdgeChromeBounds(GetBounds());
    if (IsRectEmpty(&source)) return;
    const bool vertical = IsVertical();
    const auto dx = vertical ? (destination.left + destination.right - source.left - source.right) / 2 :
        trailing ? destination.right - source.right : destination.left - source.left;
    const auto dy = !vertical ? (destination.top + destination.bottom - source.top - source.bottom) / 2 :
        trailing ? destination.bottom - source.bottom : destination.top - source.top;
    D2D1_MATRIX_3X2_F saved{};
    context->GetTransform(&saved);
    context->PushAxisAlignedClip(D2D1::RectF(static_cast<float>(destination.left), static_cast<float>(destination.top),
        static_cast<float>(destination.right), static_cast<float>(destination.bottom)), D2D1_ANTIALIAS_MODE_ALIASED);
    context->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(dx), static_cast<float>(dy)));
    DrawContents(context, nullptr, true);
    context->SetTransform(saved);
    context->PopAxisAlignedClip();
}

void DockContainer::DrawContents(ID2D1DeviceContext* context, const RECT* damage, bool preview)
{
    if (!preview && titleMarqueeWindow_ && (!app_ || WindowTitleAtPoint(app_->lastMousePoint_) != titleMarqueeWindow_))
    {
        titleMarqueeWindow_ = nullptr;
        titleMarqueeAnimating_ = false;
    }
    if (!preview && app_ && !windowTitleLayouts_.empty() && !IsTitleTransitioning())
        std::erase_if(windowTitleLayouts_, [this](const auto& entry) {
            return !app_->dockTaskWindowTitles_.contains(entry.first);
        });
    if (!context || !app_) return;
    std::optional<snowdesktop::SystemIconPlaceholderDemand::Paint> placeholderPaint;
    if (!preview) placeholderPaint.emplace(app_->systemIconDemand_,
        snowdesktop::SystemIconPlaceholderDemand::Host::Dock, this);
    const auto& slots = GetSlots();
    const size_t fixedCount = SortableEntryCount();
    const size_t folderBegin = FolderEntryBegin();
    const size_t folderCount = FolderEntryCount();
    const size_t folderEnd = folderBegin + folderCount;
    const auto& session = app_->dragSession_;
    const auto* dragged = session.IsActive() && session.TargetContainer() == this
        ? DraggedSeparator(session.SourceList()) : nullptr;
    std::optional<DockSeparatorMove> separatorMove;
    if (dragged && entries_)
    {
        const auto point = session.CurrentPoint();
        separatorMove = PreviewSeparatorMove(dragged, *entries_, GetDragInsertRange(point),
            GetDropInsertIndex(session.TargetSlot(), session.TargetRegion()), ScaledSeparatorGap());
    }
    const auto monitor = GetMonitor();
    const bool lt = app_->CurrentDockAppearance(monitor).contentTheme == 1;
    const auto& layout = GetMagnificationLayout();
    const POINT pointer = app_->lastMousePoint_;
    const RECT magnificationFocus = preview ? RECT{} : ResolveMagnificationFocusRect(pointer, layout);
    auto isFocused = [&](const RECT& rect) {
        return !IsRectEmpty(&magnificationFocus) &&
            EqualRect(&rect, &magnificationFocus) != FALSE;
    };
    auto visualRectFor = [&](const RECT& rect) {
        return MagnifyElementRect(rect, magnificationFocus, pointer, layout);
    };

    const RECT windowsButton = layout.windowsButton;
    if (!IsRectEmpty(&windowsButton))
    {
        const RECT windowsVisual = visualRectFor(windowsButton);
        const int backgroundSize = GetElementIconSize(windowsButton, windowsVisual);
        RECT background{
            windowsVisual.left +
                (windowsVisual.right - windowsVisual.left - backgroundSize) / 2,
            windowsVisual.top +
                (windowsVisual.bottom - windowsVisual.top - backgroundSize) / 2,
            windowsVisual.left +
                (windowsVisual.right - windowsVisual.left + backgroundSize) / 2,
            windowsVisual.top +
                (windowsVisual.bottom - windowsVisual.top + backgroundSize) / 2
        };
        auto* custom = app_->GetSmallCustomIcon(context, L"control:start", backgroundSize);
        const float iconScale = app_->GetItemLayoutScale(background);
        const auto drawIcon = [&](ID2D1DeviceContext* drawing) {
            if (custom)
            {
                app_->DrawIconBitmap(drawing, custom, background);
                return;
            }
            const bool withBorder = app_->dockSettings_.startIconBorder ||
                app_->iconOverrides_.contains(L"control:start") ||
                app_->ResolveIconAppearance(L"control:start").enabled;
            if (withBorder)
                app_->DrawDockControlBackground(drawing, background, 0, !lt, 0, monitor);
            const float logoSize = std::max(1.0f, backgroundSize * (withBorder ? 0.58f : 1.0f));
            const float paneGap = std::max(1.5f, logoSize * 0.09f);
            const float paneSize = (logoSize - paneGap) * 0.5f;
            const float logoLeft = (background.left + background.right - logoSize) * 0.5f;
            const float logoTop = (background.top + background.bottom - logoSize) * 0.5f;
            const auto drawSubject = [&](ID2D1DeviceContext* subject) {
                ComPtr<ID2D1SolidColorBrush> windowsBrush;
                if (FAILED(subject->CreateSolidColorBrush(
                        D2D1::ColorF(0.0f, 0.47f, 0.84f, 0.94f), &windowsBrush)))
                    return;
                subject->FillRectangle(D2D1::RectF(logoLeft, logoTop,
                    logoLeft + paneSize, logoTop + paneSize), windowsBrush.Get());
                subject->FillRectangle(D2D1::RectF(logoLeft + paneSize + paneGap, logoTop,
                    logoLeft + logoSize, logoTop + paneSize), windowsBrush.Get());
                subject->FillRectangle(D2D1::RectF(logoLeft, logoTop + paneSize + paneGap,
                    logoLeft + paneSize, logoTop + logoSize), windowsBrush.Get());
                subject->FillRectangle(D2D1::RectF(
                    logoLeft + paneSize + paneGap, logoTop + paneSize + paneGap,
                    logoLeft + logoSize, logoTop + logoSize), windowsBrush.Get());
            };
            app_->DrawDockControlSubjectShadow(drawing, background, iconScale, drawSubject);
            drawSubject(drawing);
        };
        app_->DrawIconWithShadows(context, background, iconScale,
            app_->iconShadows_.DockStrength(), drawIcon);
    }

    const RECT search = GetSearchRect();
    const auto drawSearch = [&] {
        if (IsRectEmpty(&search)) return;
        RECT searchVisual = visualRectFor(search);
        if (separatorMove) separatorMove->Shift(searchVisual, quickSearchEntryIndex_, IsVertical());
        const int backgroundSize = GetElementIconSize(search, searchVisual);
        RECT searchBackground{
            searchVisual.left +
                (searchVisual.right - searchVisual.left - backgroundSize) / 2,
            searchVisual.top +
                (searchVisual.bottom - searchVisual.top - backgroundSize) / 2,
            searchVisual.left +
                (searchVisual.right - searchVisual.left + backgroundSize) / 2,
            searchVisual.top +
                (searchVisual.bottom - searchVisual.top + backgroundSize) / 2
        };
        auto* custom = app_->GetSmallCustomIcon(context, L"control:search", backgroundSize);
        const float iconScale = app_->GetItemLayoutScale(searchBackground);
        const auto drawIcon = [&](ID2D1DeviceContext* drawing) {
            if (custom)
            {
                app_->DrawIconBitmap(drawing, custom, searchBackground);
                return;
            }
            const bool withBorder = app_->dockSettings_.quickSearchIconBorder ||
                app_->iconOverrides_.contains(L"control:search") ||
                app_->ResolveIconAppearance(L"control:search").enabled;
            if (withBorder)
                app_->DrawDockControlBackground(drawing, searchBackground, 0, !lt, 0, monitor);
            constexpr float ringRadius = 9.2f;
            constexpr float handleEnd = 13.5f;
            constexpr float stroke = 2.35f;
            const float searchScale = static_cast<float>(backgroundSize) /
                (withBorder ? 52.0f : ringRadius + handleEnd + stroke);
            const float centerOffset = (withBorder ? 2.7f : (handleEnd - ringRadius) * 0.5f) * searchScale;
            const auto drawSubject = [&](ID2D1DeviceContext* subject) {
                ComPtr<ID2D1SolidColorBrush> brush;
                if (FAILED(subject->CreateSolidColorBrush(
                        lt ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.72f)
                           : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.92f), &brush)))
                    return;
                ComPtr<ID2D1Factory> factory;
                ComPtr<ID2D1StrokeStyle> roundedStroke;
                subject->GetFactory(&factory);
                if (factory)
                {
                    const D2D1_STROKE_STYLE_PROPERTIES properties = D2D1::StrokeStyleProperties(
                        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                        D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_SOLID, 0.0f);
                    factory->CreateStrokeStyle(properties, nullptr, 0, &roundedStroke);
                }
                const float centerX = (searchBackground.left + searchBackground.right) / 2.0f -
                    centerOffset;
                const float centerY = (searchBackground.top + searchBackground.bottom) / 2.0f -
                    centerOffset;
                const float searchStroke = std::max(1.5f, stroke * searchScale);
                subject->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(centerX, centerY),
                    ringRadius * searchScale, ringRadius * searchScale),
                    brush.Get(), searchStroke, roundedStroke.Get());
                subject->DrawLine(D2D1::Point2F(centerX + 6.6f * searchScale,
                        centerY + 6.6f * searchScale),
                    D2D1::Point2F(centerX + handleEnd * searchScale,
                        centerY + handleEnd * searchScale),
                    brush.Get(), searchStroke, roundedStroke.Get());
            };
            app_->DrawDockControlSubjectShadow(drawing, searchBackground, iconScale, drawSubject);
            drawSubject(drawing);
        };
        app_->DrawIconWithShadows(context, searchBackground, iconScale,
            app_->iconShadows_.DockStrength(), drawIcon);
    };
    const int maxScrollOffset = layout.maxScrollOffset;
    const bool hasOverflow = maxScrollOffset > 0;
    // Keep the image in the Dock surface when its scroll opacity mask applies.
    if (auto* host = app_->renderingPersistentDockHost_; host && host->container == this)
        host->drawLiveThumbnails = !hasOverflow;
    const RECT scrollViewport = GetVisualScrollViewport(pointer, layout, magnificationFocus);
    RECT scrollVisualViewport = snowdesktop::dock_magnification::
        ExpandPerpendicularBounds(scrollViewport, Position(),
            ItemIconSize(), GetMaximumMagnificationScale(), MonitorLayout().hoverEffect == 1);
    if (const int launchPadding = GetLaunchAnimationPadding(); launchPadding > 0)
        scrollVisualViewport = snowdesktop::dock_magnification::ExpandPerpendicularBounds(
            scrollVisualViewport, Position(), launchPadding, 2.0f);
    const D2D1_RECT_F scrollVisualViewportF = D2D1::RectF(
        static_cast<float>(scrollVisualViewport.left),
        static_cast<float>(scrollVisualViewport.top),
        static_cast<float>(scrollVisualViewport.right),
        static_cast<float>(scrollVisualViewport.bottom));
    bool scrollClipPushed = false;
    std::optional<snowdesktop::ScopedIconBackdropClip> scrollGlassClip;
    if (hasOverflow)
    {
        context->PushAxisAlignedClip(
            scrollVisualViewportF,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        scrollClipPushed = true;
        scrollGlassClip.emplace(context, scrollVisualViewport);
    }

    bool hasLeadingOverflow =
        hasOverflow && scrollOffset_ > 0;
    bool hasTrailingOverflow =
        hasOverflow && scrollOffset_ < maxScrollOffset;
    if (hasOverflow && (!hasLeadingOverflow || !hasTrailingOverflow))
    {
        const bool vertical = IsVertical();
        const auto begin = [vertical](const RECT& rect) { return vertical ? rect.top : rect.left; };
        const auto end = [vertical](const RECT& rect) { return vertical ? rect.bottom : rect.right; };
        const RECT* first = nullptr;
        const RECT* last = nullptr;
        for (const RECT& candidate : layout.ForZone(MagnificationZone::Leading))
        {
            if (EqualRect(&candidate, &windowsButton)) continue;
            if (!first || begin(candidate) < begin(*first)) first = &candidate;
            if (!last || end(candidate) > end(*last)) last = &candidate;
        }
        // The fixed controls can reduce the painted viewport during hover,
        // even at a logical scroll endpoint.
        if (!hasLeadingOverflow && first)
            hasLeadingOverflow = begin(visualRectFor(*first)) < begin(scrollViewport);
        if (!hasTrailingOverflow && last)
            hasTrailingOverflow = end(visualRectFor(*last)) > end(scrollViewport);
    }
    ComPtr<ID2D1LinearGradientBrush> overflowMask;
    std::optional<snowdesktop::ScopedContentOpacityLayer> overflowMaskLayer;
    if (hasLeadingOverflow || hasTrailingOverflow)
    {
        const int viewportExtent = std::max(0, IsVertical()
            ? static_cast<int>(
                scrollViewport.bottom - scrollViewport.top)
            : static_cast<int>(
                scrollViewport.right - scrollViewport.left));
        const int fadeLength = std::min(
            std::clamp(ItemIconSize() / 3, 12, 28),
            viewportExtent / 2);
        if (fadeLength > 0 && viewportExtent > 0)
        {
            const float fadeFraction =
                static_cast<float>(fadeLength) /
                static_cast<float>(viewportExtent);
            D2D1_GRADIENT_STOP opacityStops[4]{};
            UINT32 stopCount = 0;
            opacityStops[stopCount++] = {
                0.0f,
                D2D1::ColorF(1.0f, 1.0f, 1.0f,
                    hasLeadingOverflow ? 0.0f : 1.0f)
            };
            if (hasLeadingOverflow)
            {
                opacityStops[stopCount++] = {
                    fadeFraction,
                    D2D1::ColorF(
                        1.0f, 1.0f, 1.0f, 1.0f)
                };
            }
            if (hasTrailingOverflow)
            {
                opacityStops[stopCount++] = {
                    1.0f - fadeFraction,
                    D2D1::ColorF(
                        1.0f, 1.0f, 1.0f, 1.0f)
                };
            }
            opacityStops[stopCount++] = {
                1.0f,
                D2D1::ColorF(1.0f, 1.0f, 1.0f,
                    hasTrailingOverflow ? 0.0f : 1.0f)
            };

            ComPtr<ID2D1GradientStopCollection> stopCollection;
            if (SUCCEEDED(context->CreateGradientStopCollection(
                    opacityStops, stopCount, D2D1_GAMMA_2_2,
                    D2D1_EXTEND_MODE_CLAMP, &stopCollection)) &&
                stopCollection)
            {
                const D2D1_POINT_2F start = D2D1::Point2F(
                    static_cast<float>(scrollViewport.left),
                    static_cast<float>(scrollViewport.top));
                const D2D1_POINT_2F end = IsVertical()
                    ? D2D1::Point2F(
                        static_cast<float>(scrollViewport.left),
                        static_cast<float>(scrollViewport.bottom))
                    : D2D1::Point2F(
                        static_cast<float>(scrollViewport.right),
                        static_cast<float>(scrollViewport.top));
                if (SUCCEEDED(context->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(start, end),
                        stopCollection.Get(), &overflowMask)) &&
                    overflowMask)
                {
                    overflowMaskLayer.emplace(
                        context, scrollVisualViewportF, 1.0f, overflowMask.Get());
                }
            }
        }
    }
    auto isVisibleInViewport = [&](const RECT& rect) {
        // Without overflow the panel follows the magnified cells. An end cell
        // can move completely outside the resting viewport and still be visible.
        if (!hasOverflow) return !IsRectEmpty(&rect);
        RECT intersection{};
        return IntersectRect(&intersection, &rect, &scrollViewport) != FALSE;
    };
    auto drawScrollableItem = [&](Item* item, const RECT& itemBounds,
        bool focusedPass) {
        if (!item) return;
        const bool hovered = isFocused(itemBounds);
        if (hovered != focusedPass)
            return;
        RECT visualBounds = visualRectFor(itemBounds);
        if (separatorMove)
            if (const auto* entry = dynamic_cast<const DockEntryItem*>(item))
                separatorMove->Shift(visualBounds, entry->GetEntryIndex(), IsVertical());
        if (isVisibleInViewport(visualBounds)) item->Draw(context, visualBounds, item->IsSelected() ? 2 : 0);
    };
    const auto drawPendingFiles = [&](bool folder) {
        for (const auto& [cell, file] : pendingFileCells_[folder])
        {
            const auto& drag = app_->fileDropDrag_;
            if (drag.dragging && drag.dock == GetMonitor() && file && file == drag.appearance) continue;
            if (!(folder && !layout.scrollsFiles) && !isVisibleInViewport(cell)) continue;
            const RECT visual = visualRectFor(cell);
            const int size = GetElementIconSize(cell, visual);
            const LONG x = visual.left + (visual.right - visual.left - size) / 2;
            const LONG y = visual.top + (visual.bottom - visual.top - size) / 2;
            const RECT icon{x, y, x + size, y + size};
            constexpr float opacity = 0.6f;
            auto* bitmap = file ? app_->GetSmallCustomIcon(context, file->fullPath, size) : nullptr;
            if (!bitmap && file && file->iconBitmap)
                bitmap = app_->GetTargetIconBitmap(context, file->iconBitmap, file->fullPath, file->iconIsMediaThumbnail);
            if (bitmap)
                app_->DrawIconBitmap(context, bitmap, icon, opacity, reinterpret_cast<std::uintptr_t>(file.get()));
            else
                app_->DrawPlaceholderIcon(context, file ? file->sysIconIndex : -1, icon, opacity);
        }
    };
    auto drawScrollablePass = [&](bool focusedPass) {
        for (size_t i = 0; i < fixedCount && i < slots.size(); ++i)
            drawScrollableItem(
                slots[i]->GetItem(), slots[i]->GetBounds(), focusedPass);
        for (const auto& item : runningItems_)
            if (item)
                drawScrollableItem(
                    item.get(), item->GetBounds(), focusedPass);
        for (const auto& item : frequentItems_)
            if (item)
                drawScrollableItem(
                    item.get(), item->GetBounds(), focusedPass);
        if (layout.scrollsFiles)
            for (size_t i = folderBegin; i < folderEnd && i < slots.size(); ++i)
                drawScrollableItem(slots[i]->GetItem(), slots[i]->GetBounds(), focusedPass);
    };
    drawScrollablePass(false);
    drawScrollablePass(true);
    DrawEntryRemovals(context, false);
    drawPendingFiles(false);
    if (app_->fileDropDrag_.dock == GetMonitor() && app_->fileDropDrag_.dragging &&
        !IsRectEmpty(&app_->fileDropDrag_.marker))
        DrawInsertionPreview(context, app_->fileDropDrag_.dockIndex);
    if (layout.scrollsFiles)
    {
        DrawEntryRemovals(context, true);
        if (isVisibleInViewport(search)) drawSearch();
        drawPendingFiles(true);
    }

    auto drawSeparatorBetween = [&](
        const RECT& precedingBounds,
        const RECT& followingBounds, float opacity,
        bool followingFixed, bool scrollable) {
        if (IsRectEmpty(&precedingBounds) ||
            IsRectEmpty(&followingBounds))
            return;
        const RECT precedingVisual = visualRectFor(precedingBounds);
        const RECT followingVisual = visualRectFor(followingBounds);
        const bool precedingIsWindows = EqualRect(&precedingBounds, &windowsButton) != FALSE;
        const bool anchorToFollowing = followingFixed &&
            (hasOverflow || UsesSpreadEdge() || IsMergedWithStatusBar());
        const float precedingEnd = static_cast<float>(
            IsVertical() ? precedingVisual.bottom : precedingVisual.right);
        const float followingStart = static_cast<float>(
            IsVertical() ? followingVisual.top : followingVisual.left);
        const float halfGap = ScaledSeparatorGap() * 0.5f;
        // A scroll seam follows the adjacent fixed control even as the
        // scroll cells cross its clip. Other dividers follow their neighbors.
        float position = (precedingEnd + followingStart) * 0.5f;
        if (hasOverflow && precedingIsWindows)
            position = precedingEnd + halfGap;
        else if (anchorToFollowing)
            position = followingStart - halfGap;
        if ((hasOverflow || IsEdgeAttached()) && scrollable)
        {
            const float begin = static_cast<float>(IsVertical() ? scrollViewport.top : scrollViewport.left);
            const float end = static_cast<float>(IsVertical() ? scrollViewport.bottom : scrollViewport.right);
            if (position < begin || position >= end) return;
        }
        const bool vertical = IsVertical();
        snowdesktop::DrawDockSeparator(context, vertical ? (followingBounds.left + followingBounds.right) * 0.5f : position,
            vertical ? position : (followingBounds.top + followingBounds.bottom) * 0.5f, vertical, lt, opacity);
    };

    struct Boundary
    {
        RECT first{}, last{};
        float units = 0.0f;
    };
    std::array<Boundary, 5> groups{};
    const auto include = [&](Boundary& group, RECT rect) {
        if (IsRectEmpty(&rect)) return;
        if (IsRectEmpty(&group.first) || (IsVertical() ? rect.top < group.first.top : rect.left < group.first.left))
            group.first = rect;
        if (IsRectEmpty(&group.last) || (IsVertical() ? rect.bottom > group.last.bottom : rect.right > group.last.right))
            group.last = rect;
    };
    include(groups[0], windowsButton);
    groups[0].units = IsRectEmpty(&windowsButton) ? 0.0f : 1.0f;
    groups[1].units = FixedEntryUnits() + AdditionalSlotUnits(false);
    groups[2].units = RunningSlotUnits();
    groups[3].units = static_cast<float>(frequentItems_.size());
    groups[4].units = FolderEntryUnits();
    for (size_t i = 0; i < fixedCount && i < slots.size(); ++i)
        if (slots[i]) include(groups[1], slots[i]->GetBounds());
    Boundary runningIcons, minimizedThumbnails;
    for (const auto& item : runningItems_)
    {
        if (!item) continue;
        const RECT bounds = item->GetBounds();
        include(groups[2], bounds);
        const auto index = item->GetRunningIndex();
        if (index >= app_->dockUnpinnedRunningApps_.size()) continue;
        include(app_->dockUnpinnedRunningApps_[index].minimizedThumbnail
            ? minimizedThumbnails : runningIcons, bounds);
    }
    for (const auto& item : frequentItems_) if (item) include(groups[3], item->GetBounds());
    for (size_t i = folderBegin; i < folderEnd && i < slots.size(); ++i)
        if (slots[i]) include(groups[4], slots[i]->GetBounds());
    for (const auto& pending : pendingFileCells_[false]) include(groups[1], pending.first);
    for (const auto& pending : pendingFileCells_[true]) include(groups[4], pending.first);
    if (HasImplicitSearchSlot()) include(groups[4], search);
    const auto& removals = entryRemovals_->Entries();
    for (const auto& [index, rect] : entryRemovalCells_)
        if (index < removals.size())
            include(groups[removals[index].group == snowdesktop::dock_entry_removal::Group::Folder ? 4 : 1], rect);
    const auto drawBoundaries = [&](bool clipped) {
        size_t previous = groups.size();
        float precedingUnits = 0.0f;
        for (size_t i = 0; i < groups.size(); ++i)
        {
            if (IsRectEmpty(&groups[i].first)) continue;
            if (previous != groups.size())
            {
                const bool withinScroll = previous != 0 && (i != 4 || layout.scrollsFiles);
                if (withinScroll == clipped)
                    drawSeparatorBetween(groups[previous].last, groups[i].first,
                        previous == 0 ? (i == 2 ? 1.0f : snowdesktop::dock_running_animation::GroupAmount(groups[i].units)) :
                        snowdesktop::dock_entry_removal::GapUnits(precedingUnits, groups[i].units),
                        i == 4 && !layout.scrollsFiles, withinScroll);
            }
            previous = i;
            if (i != 0) precedingUnits = std::max(precedingUnits, groups[i].units);
        }
    };
    const float runningDivider = RunningDividerAmount();
    if (runningDivider > 0.0f)
        drawSeparatorBetween(runningIcons.last, minimizedThumbnails.first, runningDivider, false, true);
    drawBoundaries(true);
    overflowMaskLayer.reset();
    if (scrollClipPushed) context->PopAxisAlignedClip();
    scrollGlassClip.reset();

    if (!layout.scrollsFiles)
    {
        auto drawFixedFolderPass = [&](bool focusedPass) {
            for (size_t i = folderBegin; i < folderEnd && i < slots.size(); ++i)
            {
                if (!slots[i]) continue;
                Item* item = slots[i]->GetItem();
                if (!item) continue;
                const RECT itemBounds = slots[i]->GetBounds();
                const bool hovered = isFocused(itemBounds);
                if (hovered != focusedPass) continue;
                RECT visual = visualRectFor(itemBounds);
                if (separatorMove) separatorMove->Shift(visual, i, IsVertical());
                item->Draw(context, visual, item->IsSelected() ? 2 : 0);
            }
        };
        drawFixedFolderPass(false);
        drawFixedFolderPass(true);
        DrawEntryRemovals(context, true);
    }
    drawBoundaries(false);

    if (!layout.scrollsFiles)
    {
        drawSearch();
        drawPendingFiles(true);
    }
    if (preview) return;
    DrawWidgetRegions(context, damage);
    if (const auto focused = FocusedKeyboardTarget())
    {
        RECT outline = focused->kind == KeyboardTarget::Kind::WidgetRegion ? focused->bounds : visualRectFor(focused->bounds);
        if (focused->scrollable && hasOverflow)
            IntersectRect(&outline, &outline, &scrollVisualViewport);
        app_->DrawWidgetPanelBorder(context, outline, 6.f,
            D2D1::ColorF(0, 0.f), true, 1.6f);
    }
}

std::vector<Item*> DockContainer::GetSelectedItems() const
{
    std::vector<Item*> selected;
    for (const auto& item : entryItems_)
        if (item && item->IsSelected()) selected.push_back(item.get());
    for (const auto& item : frequentItems_)
        if (item && item->IsSelected()) selected.push_back(item.get());
    return selected;
}

HitRegion DockContainer::HitTestDrag(POINT pt, Slot*& outSlot)
{
    auto resetDwell = [&]() {
        if (!app_) return;
        app_->ResetDockHandoffDwell();
    };
    outSlot = nullptr;
    if (!app_ ||
        !app_->IsDockContainerInteractionVisible(this))
        return HitRegion::None;
    RECT dockBounds = GetInteractiveBounds();
    // The resolver can visit other monitors before the Dock under the drag.
    // A non-hit must leave that Dock's timer alone.
    if (!PtInRect(&dockBounds, pt))
        return HitRegion::None;
    if (IsWindowsButtonPoint(pt))
    {
        resetDwell();
        return RedirectDragToNearestInsertion(pt, outSlot);
    }
    const auto& layout = GetMagnificationLayout();
    const bool pointInScrollViewport = layout.maxScrollOffset <= 0 || IsPointInScrollViewport(pt);
    const bool scrollsFiles = layout.scrollsFiles;
    const bool freeOrder = app_->dockSettings_.freeItemOrder;
    const auto& sources = app_->dragSession_.SourceList().entries;
    const bool layoutDrag = IsRecycleBinDrag() ||
        std::any_of(sources.begin(), sources.end(),
            [](const auto& source) { return source.fromDock && IsDockLayoutEntry(source.dockEntryType); });
    const bool insertionOnly = layoutDrag || IsDockFrequentDrag(app_->dragSession_.Items());
    const auto& slots = GetSlots();
    for (const auto& slot : slots)
    {
        RECT bounds = GetElementVisualRect(slot->GetBounds(), pt);
        if (!PtInRect(&bounds, pt)) continue;
        Item* targetItem = slot->GetItem();
        const auto* dockEntry = dynamic_cast<DockEntryItem*>(targetItem);
        const bool recycleBinSlot = dockEntry && app_ &&
            dockEntry->GetEntryIndex() < app_->dockEntries_.size() &&
            app_->IsRecycleBinDockEntry(
                app_->dockEntries_[dockEntry->GetEntryIndex()]);
        const bool fixedTrailingSlot = !scrollsFiles &&
            (!targetItem || (dockEntry && dockEntry->GetEntryIndex() >= FolderEntryBegin()));
        if (!pointInScrollViewport && !fixedTrailingSlot)
            continue;
        outSlot = slot.get();
        if (!targetItem)
        {
            resetDwell();
            return RedirectDragToNearestInsertion(pt, outSlot);
        }
        if (dynamic_cast<DockFrequentItem*>(targetItem) ||
            dynamic_cast<DockRunningItem*>(targetItem))
        {
            // Generated frequent and running items are not sortable. Keep the
            // Dock as the target, but redirect to the closest boundary in the
            // payload's sortable main/folder group.
            resetDwell();
            return RedirectDragToNearestInsertion(pt, outSlot);
        }

        RECT handoffRect = bounds;
        InflateRect(&handoffRect, -16, -10);
        // Keep the edges sortable in free order, even on small Dock icons.
        RECT recycleCenter = bounds;
        InflateRect(&recycleCenter, -(bounds.right - bounds.left) / 4, -(bounds.bottom - bounds.top) / 4);
        const bool fromDock = dynamic_cast<DockContainer*>(app_->dragSession_.Source()) != nullptr;
        if (recycleBinSlot && !layoutDrag &&
            (!freeOrder || PtInRect(fromDock ? &recycleCenter : &handoffRect, pt)))
        {
            resetDwell();
            const auto& sourceItems = app_->dragSession_.Items();
            const bool isDragSource = std::find(sourceItems.begin(), sourceItems.end(),
                targetItem) != sourceItems.end();
            return isDragSource ? HitRegion::None : HitRegion::Handoff;
        }
        const auto* folderDockItem =
            dynamic_cast<DockEntryItem*>(
                targetItem);
        const bool folderTarget =
            folderDockItem &&
            folderDockItem->GetEntryIndex() <
                app_->dockEntries_.size() &&
            app_->IsFolderDockEntry(
                app_->dockEntries_[
                    folderDockItem->
                        GetEntryIndex()]);
        const bool groupTarget = folderDockItem && IsGroupDockEntryType(folderDockItem->GetEntryType());
        const auto& sourceList = app_->dragSession_.SourceList();
        const auto groupSurface = folderDockItem && folderDockItem->GetEntryType() == DockEntryType::FileGroup
            ? snowdesktop::slot_contract::SlotSurfaceKind::FileGroup
            : snowdesktop::slot_contract::SlotSurfaceKind::CollectionGroup;
        const bool groupAcceptsSource = groupTarget && (app_->dragDropController_.IsExternalDragActive() ||
            snowdesktop::slot_contract::AcceptsSlotDrop(sourceList.SourceSurfaceKind(), sourceList.SlotPayloadKind(),
                groupSurface, snowdesktop::slot_contract::ClassifyRelation(sourceList.SourceSurfaceKind(), groupSurface, false)));
        const bool dockMetadataReorder = !groupAcceptsSource &&
            snowdesktop::dock_drop_rules::
                ShouldPreferMetadataReorder(
                    dynamic_cast<DockContainer*>(
                        app_->dragSession_.Source()) != nullptr,
                    HasOnlyFolderDragSource(),
                    folderTarget);
        const bool collectionTarget =
            folderDockItem &&
            IsLogicalDockEntryType(folderDockItem->GetEntryType());
        const bool canHandoff = !insertionOnly && !dockMetadataReorder &&
            !(freeOrder && dynamic_cast<DockContainer*>(app_->dragSession_.Source())) &&
            targetItem && !targetItem->IsSelected() &&
            (groupAcceptsSource || (!groupTarget && snowdesktop::dock_drop_rules::
                SupportsHandoffTarget(
                    app_->dragSession_.SourceList().
                        hasWidgets,
                    folderTarget,
                    collectionTarget))) &&
            PtInRect(&handoffRect, pt);
        if (canHandoff && app_)
        {
            const size_t index = slot->GetIndex();
            if (index < SortableEntryCount() && !folderTarget && !groupTarget &&
                dockEntry && !IsDockLayoutEntry(dockEntry->GetEntryType()))
            {
                resetDwell();
                return HitRegion::Handoff;
            }
            const bool newDwellTarget = app_->dragSession_.TargetContainer() != this ||
                app_->dockHandoffDwellIndex_ != index;
            if (folderTarget && !collectionTarget)
            {
                const size_t entryIndex =
                    folderDockItem->
                        GetEntryIndex();
                const DockEntry& entry =
                    app_->dockEntries_[entryIndex];
                const std::wstring sourceId =
                    std::to_wstring(
                        static_cast<int>(
                            entry.type)) +
                    L":" +
                    ToUpperInvariant(
                        entry.reference);
                if (app_->
                        dockFolderPopupOpen_ &&
                    app_->
                        dockFolderPopupSourceId_ ==
                            sourceId)
                {
                    resetDwell();
                    return HitRegion::Handoff;
                }

                const DWORD now =
                    GetTickCount();
                if (newDwellTarget)
                {
                    app_->
                        dockHandoffDwellIndex_ =
                            index;
                    app_->
                        dockHandoffDwellStartTick_ =
                            now;
                    app_->
                        dockHandoffDwellReady_ =
                            false;
                    if (app_->hwnd_)
                        SetTimer(
                            app_->hwnd_,
                            kDockHandoffDwellTimerId,
                            kDockHandoffDwellIntervalMs,
                            nullptr);
                }
                return HitRegion::Handoff;
            }
            const DWORD now = GetTickCount();
            if (newDwellTarget)
            {
                app_->dockHandoffDwellIndex_ = index;
                app_->dockHandoffDwellStartTick_ = now;
                app_->dockHandoffDwellReady_ = false;
                if (app_->hwnd_)
                    SetTimer(app_->hwnd_, kDockHandoffDwellTimerId,
                        kDockHandoffDwellIntervalMs, nullptr);
            }
            if (app_->dockHandoffDwellReady_ ||
                now - app_->dockHandoffDwellStartTick_ >= kDockHandoffDwellDelayMs)
            {
                app_->dockHandoffDwellReady_ = true;
                return HitRegion::Handoff;
            }
            if (groupAcceptsSource) return HitRegion::Handoff;
        }
        else
        {
            resetDwell();
        }
        const RECT body = InsertionBodyBounds(*slot, bounds);
        if (IsVertical())
            return pt.y < (body.top + body.bottom) / 2
                ? HitRegion::SortBefore : HitRegion::SortAfter;
        return pt.x < (body.left + body.right) / 2
            ? HitRegion::SortBefore : HitRegion::SortAfter;
    }
    const RECT panel = GetVisualPanelBounds(pt);
    if (!PtInRect(&panel, pt)) return HitRegion::None;
    resetDwell();
    return RedirectDragToNearestInsertion(pt, outSlot);
}

std::wstring DockContainer::GetDragHint(Slot* slot, HitRegion region,
    const std::vector<Item*>& sourceItems, Container* origin, int mods) const
{
    if (app_ && app_->dockRunningDrag_) return app_->GetDockRunningDragHint();
    if (region == HitRegion::Blocked) return L"";
    if (region == HitRegion::Handoff && slot && slot->GetItem())
        return _LFW("core.drag.release_handle", slot->GetItem()->GetTitle());
    if (origin != this && !HasCapacity(sourceItems.empty() ? 1 : sourceItems.size()))
        return _LW("core.drag.dock_full");
    const DragSourceList source = app_
        ? app_->BuildDragSourceList(sourceItems, origin) : DragSourceList{};
    const bool pinFrequent = IsDockFrequentDrag(sourceItems);
    const auto hint = _LW(snowdesktop::drag_hint_rules::DockInsertionHintKey(
        origin == this && !pinFrequent,
        app_ && app_->dragDropController_.IsExternalDragActive(),
        source.hasWidgets || source.hasCollectionGroupEntries ||
            source.hasFileGroupSourceLabels,
        (mods & MK_CONTROL) != 0));
    if (app_ && !app_->dockSettings_.freeItemOrder && app_->dragSession_.HasContext())
    {
        const bool belongsToFiles = HasOnlyFolderDragSource();
        const bool overFiles = GetSectionAtPoint(app_->dragSession_.CurrentPoint()) == DockEntrySection::Files;
        if (IsRecycleBinDrag() || overFiles != belongsToFiles || HasMixedFolderDragSource())
            return _LFW("core.drag.dock_section_redirect", hint);
    }
    return hint;
}

std::optional<size_t> DockContainer::InsertionPreviewIndex(Slot* slot, HitRegion region) const
{
    if (!slot || region == HitRegion::None || region == HitRegion::Blocked) return std::nullopt;
    const auto& slots = const_cast<DockContainer*>(this)->GetSlots();
    if (!slots.empty() && slot == slots.back().get())
        return GetDragInsertRange(app_->dragSession_.CurrentPoint()).end;
    if (region == HitRegion::Handoff) return std::nullopt;
    return InsertIndexFor(slot, region);
}

void DockContainer::DrawDropPreview(ID2D1DeviceContext* ctx, Slot* slot, HitRegion region)
{
    if (app_ && app_->dockRunningDrag_)
    {
        app_->DrawDockRunningDragPreview(ctx, this);
        return;
    }
    if (!slot || !ctx || region == HitRegion::Blocked) return;
    if (const auto index = InsertionPreviewIndex(slot, region))
    {
        DrawInsertionPreview(ctx, *index);
        return;
    }
    if (region == HitRegion::Handoff)
    {
        const auto [bounds, scale] = GetDockHandoffPreview(*this, *slot, app_->lastMousePoint_,
            ItemIconSize(), {app_->virtualLeft_, app_->virtualTop_});
        app_->DrawD2DRoundedRectangle(ctx, bounds, 12.0f * scale,
            D2D1::ColorF(0.28f, 0.80f, 0.48f, 0.18f),
            D2D1::ColorF(0.28f, 0.90f, 0.52f, 0.88f), 2.0f * scale);
        return;
    }
}

RECT DockContainer::GetSearchRect() const
{
    if (!app_ || !app_->dockSettings_.showQuickSearchButton) return RECT{};
    const auto& slots = const_cast<DockContainer*>(this)->GetSlots();
    if (quickSearchEntryIndex_ < ModelEntryCount() && quickSearchEntryIndex_ < slots.size())
        return slots[quickSearchEntryIndex_]->GetBounds();
    return slots.empty() ? RECT{} : slots.back()->GetBounds();
}

RECT DockContainer::GetWindowsButtonRect() const
{
    if (!app_ || !ShowDockWindowsButton(app_->dockSettings_))
        return RECT{};
    return GetWindowsButtonRect(GetBounds());
}

RECT DockContainer::GetWindowsButtonRect(const RECT& bounds) const
{
    if (!app_ || !ShowDockWindowsButton(app_->dockSettings_))
        return RECT{};
    const int halfGap = ScaledSpacing() / 2;
    const int slotLength = ItemPitch();
    if (IsVertical())
        return RECT{ bounds.left, bounds.top + halfGap,
            bounds.right, bounds.top + halfGap + slotLength };
    return RECT{ bounds.left + halfGap, bounds.top,
        bounds.left + halfGap + slotLength, bounds.bottom };
}

bool DockContainer::IsWindowsButtonPoint(POINT pt) const
{
    const RECT rect = GetWindowsButtonRect();
    return !IsRectEmpty(&rect) && IsFocusedElementRect(rect, pt);
}

bool DockContainer::IsSearchPoint(POINT pt) const
{
    const RECT rect = GetSearchRect();
    if (IsRectEmpty(&rect)) return false;
    const auto& layout = GetMagnificationLayout();
    const RECT focus = ResolveMagnificationFocusRect(pt, layout);
    if (layout.scrollsFiles && layout.maxScrollOffset > 0 &&
        !IsPointInScrollViewport(pt, GetVisualScrollViewport(pt, layout, focus))) return false;
    return IsFocusedElementRect(rect, pt, layout, focus);
}

DockEntryItem* DockContainer::EntryAtPoint(POINT pt) const
{
    const auto& slots = const_cast<DockContainer*>(this)->GetSlots();
    const size_t fixedCount = SortableEntryCount();
    const auto& layout = GetMagnificationLayout();
    const RECT focus = ResolveMagnificationFocusRect(pt, layout);
    const bool inViewport = layout.maxScrollOffset <= 0 ||
        IsPointInScrollViewport(pt, GetVisualScrollViewport(pt, layout, focus));
    if (inViewport)
    {
        for (size_t i = 0; i < fixedCount && i < slots.size(); ++i)
        {
            RECT bounds = slots[i]->GetBounds();
            if (IsFocusedElementRect(bounds, pt, layout, focus))
                return dynamic_cast<DockEntryItem*>(slots[i]->GetItem());
        }
    }
    if (inViewport || !layout.scrollsFiles)
    {
        const size_t end = FolderEntryBegin() + FolderEntryCount();
        for (size_t i = FolderEntryBegin();
             i < end && i < slots.size(); ++i)
        {
            RECT bounds = slots[i]->GetBounds();
            if (IsFocusedElementRect(bounds, pt, layout, focus))
                return dynamic_cast<DockEntryItem*>(slots[i]->GetItem());
        }
    }
    return nullptr;
}

DockRunningItem* DockContainer::RunningItemAtPoint(POINT pt) const
{
    const auto& layout = GetMagnificationLayout();
    const RECT focus = ResolveMagnificationFocusRect(pt, layout);
    if (layout.maxScrollOffset > 0 &&
        !IsPointInScrollViewport(pt, GetVisualScrollViewport(pt, layout, focus))) return nullptr;
    for (const auto& item : runningItems_)
    {
        if (!item) continue;
        if (!RunningItemInteractive(item->GetRunningIndex())) continue;
        RECT bounds = item->GetBounds();
        if (IsFocusedElementRect(bounds, pt, layout, focus)) return item.get();
    }
    return nullptr;
}

DockFrequentItem* DockContainer::FrequentItemAtPoint(POINT pt) const
{
    const auto& layout = GetMagnificationLayout();
    const RECT focus = ResolveMagnificationFocusRect(pt, layout);
    if (layout.maxScrollOffset > 0 &&
        !IsPointInScrollViewport(pt, GetVisualScrollViewport(pt, layout, focus))) return nullptr;
    for (const auto& item : frequentItems_)
    {
        if (!item) continue;
        RECT bounds = item->GetBounds();
        if (IsFocusedElementRect(bounds, pt, layout, focus)) return item.get();
    }
    return nullptr;
}
