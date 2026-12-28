/**
 * @file collection.cpp
 * @brief Collection（集合）控件实现
 *
 * 实现固定大小的缩略图网格控件，支持分类标签页和"全部"拼贴按钮。
 * Collection 是桌面上的一类特殊容器控件，以网格形式展示其子项缩略图，
 * 提供紧凑模式（2x2 网格）和大文件夹模式；无字大文件夹会在
 * 图标缩放下限内解析容量最大的固定网格。
 * 当子项数量超过物理网格容量时，最后一个槽位变为"全部"拼贴按钮，
 * 以 2x2 缩略图形式展示剩余项目。恰好填满网格时静止态展示最后
 * 一个普通项目；兼容的项目拖拽期间临时恢复"全部"按钮供悬停展开。
 */

#include "core/widget.h"
#include "core/slot.h"
#include "core/item.h"
#include "common/types.h"
#include "layout/list_detail_rules.h"
#include "app/app.h"
#include "common/utils.h"
#include "layout/item_layout_rules.h"
#include "core/drop_model.h"
#include "widget/preview/widget_preview_scene.h"
#include "layout/item_render_layer_rules.h"
#include "layout/collection_titleless_rules.h"
#include "ui/render/d2d_drawing.h"
#include "widget/runtime/widget_item_layout.h"
#include "storage_title_bar_layout.h"
#include "single_cell_widget_rules.h"
#include "collection_group_rules.h"
#include <algorithm>
#include <array>
#include <shlobj.h>
#include <shlwapi.h>
#include "common/l10n.h"


static size_t CollectionItemCount(Collection* widget)
{
    DesktopWidget* data = widget ? widget->GetWidgetData() : nullptr;
    return data ? data->itemKeys.size() : 0;
}

static bool CollectionItemIsDirectory(Item* item)
{
    if (!item) return false;
    const std::wstring path = item->GetPath();
    const DWORD attributes = path.empty()
        ? INVALID_FILE_ATTRIBUTES
        : GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

// ── Scroll container helpers (shared with draw/slot code) ─────

/**
 * @brief 获取滚动容器内容区域（同 FolderMapping 的 padding）
 */
static RECT CollectionScrollContentRect(Collection* widget)
{
    if (!widget) return {};
    if (!widget->IsPopupHosted() && widget->GetWidgetData() &&
        snowdesktop::storage_title_bar::IsTitlelessScroll(*widget->GetWidgetData()))
        return widget->GetFrameRect();
    RECT body = snowdesktop::storage_title_bar::InsetContent(
        widget->GetBodyRect(), widget->UsesTopTitleBar(),
        widget->Cu(4.0f), widget->Cu(8.0f), widget->Cu(4.0f));
    // Fade near the footer, or near the frame edge when the title is on top.
    body.bottom = std::max<LONG>(body.top,
        std::min<LONG>(body.bottom + widget->Cu(4.0f),
            widget->GetScrollContentBottom()));
    return widget->ApplyDetailsHeaderToViewport(body);
}

static snowdesktop::PageItemVisualMetrics CollectionVisualMetrics(
    Collection* widget)
{
    if (!widget || !widget->GetApp())
        return snowdesktop::ResolvePageItemVisualMetrics(
            kCellWidth, kMinCellHeight, kDefaultItemFontSizeCu);
    return widget->GetItemVisualMetrics();
}

static bool CollectionTitlelessActive(const Collection* widget)
{
    const DesktopWidget* data = widget
        ? widget->GetWidgetData() : nullptr;
    return data && !widget->IsPopupHosted() &&
        snowdesktop::collection_titleless_rules::IsActive(
            data->largeFolderTitleless,
            data->ViewSpan().columns,
            data->ViewSpan().rows);
}

static snowdesktop::collection_titleless_rules::DenseLayout
CollectionDenseLayout(Collection* widget)
{
    if (!widget || !widget->GetWidgetData()) return {};
    DesktopWidget* data = widget->GetWidgetData();
    const auto metrics = CollectionVisualMetrics(widget);
    auto dense = snowdesktop::collection_titleless_rules::ResolveDenseLayout(
        widget->GetFrameRect(),
        data->ViewSpan().columns, data->ViewSpan().rows,
        metrics.iconSize, metrics.sideInset, metrics.topInset,
        widget->GetLayoutSpacingScale());
    dense.geometry.scrolling = data->scrollContainerMode;
    return dense;
}

static snowdesktop::widget_item_layout::Layout CollectionLocalLayout(
    Collection* widget, int fixedRows = 0)
{
    if (!widget || !widget->GetWidgetData()) return {};
    DesktopWidget* data = widget->GetWidgetData();
    if (CollectionTitlelessActive(widget))
        return CollectionDenseLayout(widget).geometry;
    RECT content{};
    if (data->scrollContainerMode)
        content = CollectionScrollContentRect(widget);
    else if (snowdesktop::widget_item_layout::CollectionUsesFullFrame(
            data->scrollContainerMode,
            data->ViewSpan().columns, data->ViewSpan().rows))
        // Large folders have no title bar; fixed rows use the complete frame.
        content = widget->GetFrameRect();
    else
        content = widget->GetBodyRect();
    const auto metrics = CollectionVisualMetrics(widget);
    const auto spacing = data->scrollContainerMode
        ? widget->GetScrollingIconSpacing()
        : snowdesktop::layout_spacing_rules::ContentSpacing(widget->GetLayoutSpacingScale());
    if (data->scrollContainerMode && data->listMode)
    {
        return snowdesktop::widget_item_layout::ResolveList(
            content,
            std::max(widget->GetListRowHeight(),
                metrics.minimumListHeight),
            widget->GetListSpacing(), snowdesktop::list_detail_rules::ListColumns(*data));
    }
    auto layout = snowdesktop::widget_item_layout::ResolveGrid(
        content, std::max(1, data->ViewSpan().columns), fixedRows,
        metrics.minimumGridWidth, metrics.minimumGridHeight,
        spacing);
    const int savedTitleHeight = std::max(0,
        snowdesktop::item_layout_rules::CollapsedTextHeight(
            metrics.fontSize * 7.0f / 6.0f) - metrics.titleHeight);
    if (!data->scrollContainerMode && savedTitleHeight > 0)
    {
        layout = snowdesktop::widget_item_layout::ResolveGrid(
            content, std::max(1, data->ViewSpan().columns), fixedRows,
            metrics.minimumGridWidth, metrics.minimumGridHeight + savedTitleHeight, spacing);
        layout = snowdesktop::widget_item_layout::CompressFixedGridRows(
            layout, savedTitleHeight);
    }
    return layout;
}

/**
 * @brief 计算滚动容器内容总高度
 */
static int CollectionScrollContentHeight(Collection* widget, size_t itemCount)
{
    DesktopWidget* data = widget ? widget->GetWidgetData() : nullptr;
    if (!data || !data->scrollContainerMode) return 0;
    return snowdesktop::widget_item_layout::ContentHeight(
        CollectionLocalLayout(widget), widget->PendingFileLayout().Count(itemCount));
}

/**
 * @brief 计算滚动容器最大滚动偏移
 */
static int CollectionScrollMaxOffset(Collection* widget)
{
    DesktopWidget* data = widget ? widget->GetWidgetData() : nullptr;
    if (!data || !data->scrollContainerMode || widget->IsSingleCellPresentation()) return 0;
    RECT content = CollectionScrollContentRect(widget);
    int visibleHeight = std::max<int>(1, content.bottom - content.top);
    return std::max(0, CollectionScrollContentHeight(widget,
        CollectionItemCount(widget)) -
        visibleHeight);
}

/**
 * @brief 计算滚动容器中条目的绘制矩形
 */
static RECT CollectionItemRect(Collection* widget, size_t linearIndex)
{
    DesktopWidget* data = widget ? widget->GetWidgetData() : nullptr;
    if (!data || !data->scrollContainerMode) return {};
    return snowdesktop::widget_item_layout::ItemRect(
        CollectionLocalLayout(widget), linearIndex, widget->GetScrollOffset());
}

// ═══════════════════════════════════════════════════════════════
/// @name 静态辅助函数
/// 集合控件布局计算相关工具函数，非类成员。
/// @{
// ═══════════════════════════════════════════════════════════════

/**
 * @brief 获取集合的物理网格容量
 *
 * 紧凑模式（单行单列）下返回 4（2x2 网格），
 * 非紧凑模式下返回当前解析网格的完整槽位数；无字模式的解析网格
 * 可能比组件跨度更密集。
 * @param collection 集合组件
 * @return 物理网格槽位数量
 */
static size_t GetCollectionPhysicalCapacity(
    const Collection* collection)
{
    const DesktopWidget* widget = collection
        ? collection->GetWidgetData() : nullptr;
    if (!widget) return 0;
    if (snowdesktop::widget_item_layout::IsCompactCollectionSpan(
            widget->ViewSpan().columns, widget->ViewSpan().rows)) return 4;
    int columns = std::max(1, widget->ViewSpan().columns);
    int rows = std::max(1, widget->ViewSpan().rows);
    if (CollectionTitlelessActive(collection))
    {
        const auto dense = CollectionDenseLayout(
            const_cast<Collection*>(collection));
        columns = dense.columns;
        rows = dense.rows;
    }
    return static_cast<size_t>(columns * rows);
}

static snowdesktop::widget_item_layout::CollectionPresentation
GetCollectionPresentation(
    const Collection* collection, bool compatibleItemDrag)
{
    const DesktopWidget* widget = collection
        ? collection->GetWidgetData() : nullptr;
    if (!widget) return {};
    const size_t itemCount = collection->IsLargeFolderMode()
        ? collection->PendingFileLayout().Count(widget->itemKeys.size())
        : widget->itemKeys.size();
    return snowdesktop::widget_item_layout::
        ResolveCollectionPresentation(
            itemCount,
            GetCollectionPhysicalCapacity(collection),
            snowdesktop::widget_item_layout::
                IsCompactCollectionSpan(
                    widget->ViewSpan().columns,
                    widget->ViewSpan().rows),
            compatibleItemDrag);
}

static RECT GetCollectionCompactSlotRect(
    const Collection* collection, size_t slot, RECT body, int padding)
{
    if (!collection || IsRectEmptyRect(body) || slot >= 4) return {};

    constexpr int columns = 2;
    padding = std::max(0, padding);
    InflateRect(&body, -padding, -padding);
    const int bodyW = std::max<int>(1, body.right - body.left);
    const int bodyH = std::max<int>(1, body.bottom - body.top);
    const int itemSize = std::max(1, std::min(bodyW, bodyH) / columns);
    const int extraX = std::max(0, bodyW - itemSize * columns);
    const int extraY = std::max(0, bodyH - itemSize * columns);
    const int gapX = extraX >= 3 ? extraX / 3 : (extraX > 0 ? 1 : 0);
    const int gapY = extraY >= 3 ? extraY / 3 : (extraY > 0 ? 1 : 0);
    const int gridW = itemSize * columns + gapX;
    const int gridH = itemSize * columns + gapY;
    const int gridLeft = body.left + (bodyW - gridW) / 2;
    const int gridTop = body.top + (bodyH - gridH) / 2;
    const int col = static_cast<int>(slot % columns);
    const int row = static_cast<int>(slot / columns);
    return RECT{
        gridLeft + col * (itemSize + gapX),
        gridTop + row * (itemSize + gapY),
        col + 1 == columns ? gridLeft + gridW
                           : gridLeft + (col + 1) * itemSize + col * gapX,
        row + 1 == columns ? gridTop + gridH
                           : gridTop + (row + 1) * itemSize + row * gapY
    };
}

/**
 * @brief 计算集合中指定槽位的矩形区域（与桌面网格对齐）
 *
 * 紧凑模式（2x2 网格）下，槽位居中于 body 区域内；
 * 非紧凑模式下槽位与桌面网格的行列对齐，使用网格页面配置的 cellHeight 和 gapY。
 * 此函数向后兼容原有的 GetCollectionPreviewSlotRect。
 * @param widget  桌面控件描述符
 * @param slot    槽位序号
 * @param body    集合控件的 body 矩形
 * @param app     桌面应用指针，用于获取网格页面配置
 * @return 槽位的矩形区域，若无效则返回空矩形
 */
static RECT GetCollectionSlotRect(const Collection* collection, size_t slot, RECT body)
{
    if (!collection || IsRectEmptyRect(body)) return {};
    DesktopWidget* data = collection->GetWidgetData();
    DesktopApp* app = collection->GetApp();
    if (!data || !app) return {};

    bool compact = snowdesktop::widget_item_layout::IsCompactCollectionSpan(
        data->ViewSpan().columns, data->ViewSpan().rows);
    if (compact)
        return GetCollectionCompactSlotRect(collection, slot, body,
            collection->Cu(6.0f));

    int rows = std::max(1, data->ViewSpan().rows);
    (void)body;
    return snowdesktop::widget_item_layout::ItemRect(
        CollectionLocalLayout(const_cast<Collection*>(collection), rows),
        slot);
}

/// @}

// ═══════════════════════════════════════════════════════════════
/// @name 绘制方法
/// 集合控件及其子项的缩略图绘制。
/// @{
// ═══════════════════════════════════════════════════════════════

// Compact slots and the All-button mosaic share their icon inset in both
// the saved-key placeholder path and the resolved-item thumbnail path.
RECT Collection::GetThumbnailIconRect(RECT rect) const
{
    return snowdesktop::single_cell_widget::ThumbnailIconRect(
        rect, Cu(6.0f), Cu(4.0f), Cu(16.0f));
}

void Collection::DrawThumbnail(ID2D1DeviceContext* context,
    const DesktopItem& item, RECT rect, bool selected) const
{
    if (!app_ || !context || IsRectEmptyRect(rect)) return;

    if (selected)
    {
        app_->DrawD2DRoundedRectangle(context, rect, static_cast<float>(Cu(7.0f)),
            D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.24f),
            D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.78f));
    }
    const RECT iconRect = GetThumbnailIconRect(rect);
    const bool useDemoIdentity =
        app_->ShouldUseDemoCollectionIdentity(data_);
    const std::wstring_view demoIdentity = item.layoutKey.empty()
        ? std::wstring_view(item.parsingName)
        : std::wstring_view(item.layoutKey);

    const float iconOpacity = MemberIconOpacity();
    const auto drawIcon = [&](ID2D1DeviceContext* drawing) {
        if (useDemoIdentity)
        {
            app_->DrawDemoCollectionIdentityIcon(
                drawing, *data_, demoIdentity, iconRect, iconOpacity);
        }
        else if (!item.iconBitmap)
        {
            app_->DrawPlaceholderIcon(drawing, item.sysIconIndex, iconRect, iconOpacity);
        }
        else
        {
            auto* bmp = app_->GetTargetIconBitmap(drawing, item.iconBitmap,
                item.layoutKey, item.iconIsMediaThumbnail);
            if (bmp)
            {
                app_->DrawIconBitmap(drawing, bmp, iconRect, iconOpacity,
                    reinterpret_cast<std::uintptr_t>(&item));
            }
            else
            {
                app_->DrawPlaceholderIcon(drawing, item.sysIconIndex, iconRect, iconOpacity);
            }
        }

        if (!useDemoIdentity &&
            app_->ShouldDrawShortcutArrow(item.isShortcut, item.isApplicationShortcut) &&
            (item.iconBitmap || item.iconState != IconState::Loading))
        {
            app_->DrawShortcutArrowOverlay(drawing, iconRect, iconOpacity);
        }
    };
    app_->DrawIconWithShadows(context, iconRect, app_->GetItemLayoutScale(rect),
        IsPopupHosted() ? app_->iconShadows_.PopupStrength() : app_->iconShadows_.WidgetStrength(), drawIcon);
}

/**
 * @brief 绘制集合控件的全部内容
 *
 * 遍历内联槽位绘制每个可见项。紧凑模式下调用 DrawThumbnail 绘制纯缩略图，
 * 非紧凑模式下以 DesktopIcon 方式绘制（含文本标签、悬浮高亮等效果）。
 * 当存在超出内联容量的剩余项时，在"全部"按钮位置绘制 2x2 拼贴缩略图。
 * 若该区域无有效剩余项且鼠标不在区域内，则跳过拼贴绘制以提升性能。
 * @param context  Direct2D 设备上下文
 * @param body     集合控件的 body 矩形
 */
void Collection::DrawContent(ID2D1DeviceContext* context, RECT body)
{
    auto tooltipPaint = titleTooltipBackdrop_.BeginPaint([this](std::uintptr_t key) {
        if (app_) app_->ClearInlineTooltipBackdrop(key);
    });
    if (!data_ || !app_) return;
    const bool fixedLargeFolder = IsLargeFolderMode();
    if (data_->itemKeys.empty() && (!fixedLargeFolder || PendingFileLayout().gaps.empty()))
    {
        if (data_->scrollContainerMode)
            DrawDetailsHeader(context, GetContentViewportRect());
        return;
    }
    const bool preview = IsPreviewRendering();
    auto resolveItem = [&](const std::wstring& key) -> DesktopItem* {
        if (auto* scene = GetPreviewScene())
            return scene->FindDesktopItem(key);
        const size_t index = app_->FindItemIndexByKey(key);
        return index == static_cast<size_t>(-1)
            ? nullptr : &app_->GetDesktopItems()[index];
    };
    const bool lt = app_->IsLightContentTheme();

    const bool privacyActive = IsPrivacyActive();

    // ── Scroll container mode (like FolderMapping) ───────────
    const bool titleless = CollectionTitlelessActive(this);
    if (data_->scrollContainerMode && !titleless)
    {
        RECT content = GetContentViewportRect();
        DrawDetailsHeader(context, content);
        DrawMemberCells(context, content, data_->itemKeys.size(),
            {data_->listMode, privacyActive, lt, data_, !preview && app_->initialShellReadPending_});
        return;
    }

    // Scrolling icon-only views share centered icons and hover labels with
    // large folders, but have no fixed capacity or final Show all cell.
    const bool scrolling = data_->scrollContainerMode;
    const RECT viewport = scrolling ? GetContentViewportRect() : GetFrameRect();
    bool compact = snowdesktop::widget_item_layout::IsCompactCollectionSpan(
        data_->ViewSpan().columns, data_->ViewSpan().rows);
    const int titlelessIconSize = titleless
        ? CollectionDenseLayout(this).iconSize : 0;
    auto& slots = GetSlots();
    const snowdesktop::file_drop_presentation::Layout emptyLayout;
    const auto& pending = (fixedLargeFolder || scrolling) ? PendingFileLayout() : emptyLayout;
    const auto& drag = app_->fileDropDrag_;
    const bool draggingMember = !preview && drag.InMemberView(data_);
    const size_t modelCount = data_->itemKeys.size();
    const size_t displayItemCount = pending.Count(modelCount);
    const auto presentation = scrolling
        ? snowdesktop::widget_item_layout::CollectionPresentation{}
        : GetCollectionPresentation(this, app_->CanCurrentDragUseCollectionPopup());
    const size_t inlineCapacity = scrolling ? displayItemCount : presentation.visibleItemCount;
    const auto pointer = GetRenderPointer();
    const auto hit = !preview && PtInRect(&viewport, pointer) ? HitTestWidget(pointer) : WidgetHit::None;
    const bool memberHover = hit == WidgetHit::Content || hit == WidgetHit::CollectionOpenBtn;
    std::vector<std::pair<Item*, RECT>>
        foregroundTitles;
    std::wstring hoveredTooltipTitle;
    RECT hoveredTooltipAnchor{};
    const bool canShowTitlelessTooltip =
        titleless && !preview && !privacyActive &&
        !app_->dragSession_.IsActive() &&
        !app_->dragDropController_.IsExternalDragActive();
    const auto finishTitleLayers = [&]() {
        for (const auto& [item, bounds] : foregroundTitles)
            item->DrawTitle(
                context, bounds, true, 1.0f, lt, data_);
        if (canShowTitlelessTooltip &&
            !hoveredTooltipTitle.empty())
            tooltipPaint.Keep(DrawAnchoredTooltip(context, hoveredTooltipTitle,
                hoveredTooltipAnchor, GetFrameRect(), titleTooltipBackdrop_));
    };

    for (const auto& slot : slots)
    {
        if (!slot) continue;
        const auto position = pending.Member(slot->GetIndex());
        if (!position || *position >= inlineCapacity) continue;
        auto* icon = dynamic_cast<DesktopIcon*>(slot->GetItem());
        DesktopItem* item = icon ? icon->GetDesktopItem() : nullptr;
        RECT slotRect = slot->GetBounds();
        if (IsRectEmptyRect(slotRect)) continue;
        RECT visible{};
        if (scrolling && !IntersectRect(&visible, &slotRect, &viewport)) continue;
        if (!item)
        {
            if (!preview && app_->initialShellReadPending_)
            {
                const RECT iconRect = compact ? GetThumbnailIconRect(slotRect) : titleless
                    ? snowdesktop::ResolveCenteredIconRect(slotRect, titlelessIconSize)
                    : app_->GetItemIconRect(slotRect, app_->ResolveItemTitleLines(data_, IsPopupHosted()));
                app_->DrawPlaceholderIcon(context, -1, iconRect, MemberIconOpacity());
            }
            continue;
        }
        const DesktopItem& di = *item;
        if (draggingMember && drag.HidesOutput(di.layoutKey)) continue;

        if (compact)
        {
            if (privacyActive)
                DrawPrivacyPlaceholder(context, slotRect, di.name, false, false);
            else
                DrawThumbnail(context, di, slotRect, di.selected);
        }
        else
        {
            if (privacyActive)
                DrawPrivacyPlaceholder(context, slotRect,
                    di.name, false, !titleless, titleless, titlelessIconSize);
            else
            {
                const bool pointerOver = memberHover && PtInRect(&slotRect, pointer);
                if (titleless)
                {
                    icon->Draw(context, slotRect,
                        di.selected ? 2 : (pointerOver ? 1 : 0),
                        lt, false, false, data_, true, true,
                        titlelessIconSize);
                    if (canShowTitlelessTooltip && pointerOver)
                    {
                        const std::wstring_view identity =
                            di.layoutKey.empty()
                                ? std::wstring_view(di.parsingName)
                                : std::wstring_view(di.layoutKey);
                        hoveredTooltipTitle =
                            app_->ShouldUseDemoCollectionIdentity(data_)
                                ? app_->GetDemoCollectionIdentityTitle(
                                    *data_, identity)
                                : di.name;
                        hoveredTooltipAnchor =
                            snowdesktop::ResolveCenteredIconRect(
                                slotRect, titlelessIconSize);
                    }
                }
                else
                {
                    const bool hovered =
                        pointerOver && !di.selected;
                    const auto titleLayers =
                        snowdesktop::item_render_layer_rules::
                            ResolveTitleLayerPlan(di.selected);
                    icon->Draw(context, slotRect,
                        di.selected ? 2 : (hovered ? 1 : 0),
                        lt, titleLayers.drawWithItem,
                        false, data_);
                    if (titleLayers.drawInForeground)
                        foregroundTitles.emplace_back(
                            icon, slotRect);
                }
            }
        }
    }

    // "All" button: 2×2 mosaic of remaining items
    const size_t allSlot = presentation.allButtonSlot;
    if (presentation.showAllButton && !compact)
    {
        RECT allRect = GetCollectionSlotRect(this, allSlot, body);
        if (!IsRectEmptyRect(allRect))
        {
            // Ordinary slots and the mosaic share the projected positions
            // while files are being materialized or removed.
            std::array<DesktopItem*, 4> icons{};
            std::array<const snowdesktop::file_drop_presentation::Gap*, 4> gaps{};
            const size_t mosaicEnd = inlineCapacity + icons.size();
            const auto [first, last] = pending.ModelRange({inlineCapacity, mosaicEnd}, modelCount);
            for (size_t index = first; index < last; ++index)
            {
                if (draggingMember && drag.HidesOutput(data_->itemKeys[index])) continue;
                const auto position = pending.Member(index);
                if (position && *position >= inlineCapacity && *position < mosaicEnd)
                    icons[*position - inlineCapacity] = resolveItem(data_->itemKeys[index]);
            }
            for (const auto& gap : pending.gaps)
                if (!drag.HidesPending(gap.ticket, gap.sourceIndex) &&
                    gap.position >= inlineCapacity && gap.position < mosaicEnd)
                    gaps[gap.position - inlineCapacity] = &gap;
            const bool hasRemainingIcon =
                (!preview && app_->initialShellReadPending_ && inlineCapacity < displayItemCount) ||
                std::any_of(icons.begin(), icons.end(), [](const auto* icon) { return icon != nullptr; }) ||
                std::any_of(gaps.begin(), gaps.end(), [](const auto* gap) { return gap != nullptr; });
            if (!hasRemainingIcon && !PtInRect(&allRect, GetRenderPointer()))
            {
                finishTitleLayers();
                return;
            }

            RECT mosaicRect = app_->GetItemIconRect(allRect, app_->ResolveItemTitleLines(data_, IsPopupHosted()));
            if (titleless)
                mosaicRect =
                    snowdesktop::ResolveCenteredIconRect(
                        allRect, titlelessIconSize);
            for (size_t j = 0; j < icons.size(); ++j)
            {
                RECT tile = GetCollectionCompactSlotRect(this, j, mosaicRect, 0);
                if (IsRectEmptyRect(tile)) continue;

                if (const auto* gap = gaps[j])
                {
                    const auto* file = privacyActive ? nullptr : gap->file.get();
                    const RECT iconRect = GetThumbnailIconRect(tile);
                    auto* bitmap = file && file->iconBitmap
                        ? app_->GetTargetIconBitmap(context, file->iconBitmap, file->fullPath,
                            file->iconIsMediaThumbnail) : nullptr;
                    if (bitmap)
                        app_->DrawIconBitmap(context, bitmap, iconRect, 0.7f * MemberIconOpacity());
                    else
                        app_->DrawPlaceholderIcon(context, file ? file->sysIconIndex : -1, iconRect, 0.4f * MemberIconOpacity(), false);
                }
                else if (const auto* item = icons[j])
                {
                    if (privacyActive)
                    {
                        // Paint the glyph at thumbnail size in the recorded scene.
                        const RECT iconRect = GetThumbnailIconRect(tile);
                        context->PushAxisAlignedClip(
                            snowdesktop::ToD2DRect(tile), D2D1_ANTIALIAS_MODE_ALIASED);
                        app_->DrawIconWithShadows(context, iconRect, app_->GetItemLayoutScale(tile),
                            IsPopupHosted() ? app_->iconShadows_.PopupStrength()
                                            : app_->iconShadows_.WidgetStrength(),
                            [&](auto* drawing) {
                                app_->DrawPrivacyFaIcon(drawing, iconRect,
                                    /*directory=*/false, /*useBitmap=*/false, MemberIconOpacity());
                            });
                        context->PopAxisAlignedClip();
                    }
                    else
                        DrawThumbnail(context, *item, tile, item->selected);
                }
                else if (inlineCapacity + j < displayItemCount)
                {
                    if (!preview && app_->initialShellReadPending_)
                        app_->DrawPlaceholderIcon(context, -1, GetThumbnailIconRect(tile), MemberIconOpacity());
                }
                else if (!hasRemainingIcon)
                {
                    InflateRect(&tile, -Cu(2.0f), -Cu(2.0f));
                    app_->DrawD2DRoundedRectangle(context, tile, static_cast<float>(Cu(3.0f)),
                        lt ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.12f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f),
                        lt ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.20f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.32f));
                }
            }

            const std::wstring collectionTitle =
                app_->ShouldUseDemoCollectionIdentity(data_)
                ? app_->GetDemoCollectionCategoryTitle(*data_)
                : (data_->title.empty()
                    ? _LW("widget.collection") : data_->title);
            if (!titleless)
            {
                app_->DrawItemText(context, allRect,
                    collectionTitle, false, 1.0f,
                    app_->IsLightContentTheme(), true, app_->ResolveItemTitleLines(data_, IsPopupHosted()));
            }
            else if (canShowTitlelessTooltip && memberHover && PtInRect(&allRect, pointer))
            {
                hoveredTooltipTitle = collectionTitle;
                hoveredTooltipAnchor = mosaicRect;
            }
        }
    }
    finishTitleLayers();
}

/// @}

// ═══════════════════════════════════════════════════════════════
/// @name 槽管理
/// 集合内联槽位的构建与查询。
/// @{
// ═══════════════════════════════════════════════════════════════

/**
 * @brief 构建集合的所有内联槽位
 *
 * 根据集合的内联容量计算可见槽位数，为每个槽位计算矩形区域，
 * 创建 Slot 对象并关联对应的 Item。槽位 Item 临时缓存在 slotItemCache_ 中。
 * @return 包含所有可见槽位的 unique_ptr 容器
 */
std::vector<std::unique_ptr<Slot>> Collection::BuildSlots()
{
    if (IsSingleCellPresentation()) return {};
    slotItemCache_.clear();

    std::vector<std::unique_ptr<Slot>> slots;
    if (!data_ || !app_) return slots;

    // ── Scroll container mode: only materialize the visible rows ──
    if (data_->scrollContainerMode)
    {
        const auto layout = CollectionLocalLayout(this);
        const int scroll = GetScrollOffset();
        const auto& pending = PendingFileLayout();
        const size_t count = CollectionItemCount(this);
        const auto [firstIndex, lastIndex] = pending.ModelRange(
            snowdesktop::widget_item_layout::VisibleRange(layout, pending.Count(count),
                scroll, layout.viewport.bottom - layout.viewport.top), count);
        slots.reserve(lastIndex - firstIndex);
        for (size_t idx = firstIndex; idx < lastIndex; ++idx)
        {
            RECT cell = snowdesktop::widget_item_layout::ItemRect(layout, idx, scroll);
            if (IsRectEmptyRect(cell)) continue;
            auto slot = std::make_unique<Slot>(this, cell, idx);
            Item* item = GetSlotItem(idx);
            if (item) item->SetBounds(cell);
            slot->SetItem(item);
            slots.push_back(std::move(slot));
        }
        return slots;
    }

    // ── Original: large folder mode ─────────────────────────
    const size_t visible = GetSlotCount();
    RECT body = GetBodyRect();
    for (size_t idx = 0; idx < visible; ++idx)
    {
        RECT cell = GetCollectionSlotRect(this, idx, body);
        if (IsRectEmptyRect(cell)) continue;
        auto slot = std::make_unique<Slot>(this, cell, idx);
        Item* item = GetSlotItem(idx);
        if (item) item->SetBounds(cell);
        slot->SetItem(item);
        slots.push_back(std::move(slot));
    }

    return slots;
}

/**
 * @brief 获取当前可见的槽位数量
 *
 * 取内联容量与项总数的较小值，即实际显示的缩略图数量。
 * @return 可见槽位数，无数据时返回 0
 */
size_t Collection::GetSlotCount() const
{
    if (!data_) return 0;
    if (data_->itemKeys.empty()) return 0;

    // A single cell remembers the scrolling preference for expansion, but
    // only its four thumbnails can be revealed without opening the popup.
    if (data_->scrollContainerMode && !IsSingleCellPresentation())
        return CollectionItemCount(
            const_cast<Collection*>(this));

    const auto visible = GetCollectionPresentation(this, false).materializedItemCount;
    return IsLargeFolderMode()
        ? PendingFileLayout().ModelRange({0, visible}, data_->itemKeys.size()).second
        : visible;
}

/**
 * @brief 获取指定索引处的槽位关联项
 *
 * 创建 DesktopIcon 作为该槽位的显示项，并缓存到 slotItemCache_ 中，
 * 供后续绘制使用。
 * @param idx 项在集合中的索引
 * @return 关联的 Item 指针，无效索引或超出内联容量时返回 nullptr
 */
Item* Collection::GetSlotItem(size_t idx) const
{
    if (!data_ || !app_ ||
        idx >= CollectionItemCount(const_cast<Collection*>(this)))
        return nullptr;
    if ((!data_->scrollContainerMode || IsSingleCellPresentation()) && idx >= GetSlotCount())
        return nullptr;
    if (auto* scene = GetPreviewScene())
    {
        DesktopItem* sample = scene->FindDesktopItem(data_->itemKeys[idx]);
        if (!sample) return nullptr;
        auto icon = std::make_unique<DesktopIcon>(
            sample,
            const_cast<Collection*>(this), app_);
        Item* result = icon.get();
        slotItemCache_.push_back(std::move(icon));
        return result;
    }
    size_t itemIdx = app_->FindItemIndexByKey(data_->itemKeys[idx]);
    if (itemIdx == static_cast<size_t>(-1)) return nullptr;
    auto icon = std::make_unique<DesktopIcon>(&app_->GetDesktopItems()[itemIdx],
        const_cast<Collection*>(this), app_);
    Item* result = icon.get();
    slotItemCache_.push_back(std::move(icon));
    return result;
}

/// @}

// ═══════════════════════════════════════════════════════════════
/// @name 成员访问与拖拽
/// 集合成员的查询、选择、重排序以及拖拽源项获取。
/// @{
// ═══════════════════════════════════════════════════════════════

/**
 * @brief 获取集合中指定索引处的成员项（用于拖拽操作）
 *
 * 与 GetSlotItem 类似，但创建的 DesktopIcon 缓存在 dragSourceCache_ 中，
 * 供拖拽过程中使用，避免与常规槽位显示缓存冲突。
 * @param idx 项在集合中的索引
 * @return 成员项的 Item 指针，无效时返回 nullptr
 */
Item* Collection::GetMemberItem(size_t idx) const
{
    if (!data_ || idx >= data_->itemKeys.size() || !app_) return nullptr;
    size_t itemIdx = app_->FindItemIndexByKey(data_->itemKeys[idx]);
    if (itemIdx == static_cast<size_t>(-1)) return nullptr;
    auto icon = std::make_unique<DesktopIcon>(&app_->GetDesktopItems()[itemIdx],
        const_cast<Collection*>(this), app_);
    Item* result = icon.get();
    dragSourceCache_.push_back(std::move(icon));
    return result;
}

/**
 * @brief 获取集合中所有处于选中状态的成员索引
 *
 * 遍历集合的全部项，筛选出 app 层面标记为 selected 的项。
 * @return 选中项的索引列表
 */
std::vector<size_t> Collection::GetSelectedMemberIndices() const
{
    std::vector<size_t> result;
    if (!data_ || !app_) return result;
    for (size_t i = 0; i < data_->itemKeys.size(); ++i)
    {
        size_t itemIdx = app_->FindItemIndexByKey(data_->itemKeys[i]);
        if (itemIdx == static_cast<size_t>(-1)) continue;
        if (app_->GetDesktopItems()[itemIdx].selected)
            result.push_back(i);
    }
    return result;
}

/**
 * @brief 重排序集合成员
 *
 * 将指定索引的成员移动到目标位置之前。内部从后往前依次移除待移动项以避免索引偏移，
 * 再在 adjusted 位置依次插入。操作完成后使槽位失效以触发重建。
 * @param indices      要移动的项索引列表（由大到小）
 * @param insertBefore 插入位置的目标索引
 */
void Collection::ReorderMembers(const std::vector<size_t>& indices, size_t insertBefore)
{
    if (!data_) return;
    data_->itemKeys = snowdesktop::collection_group_rules::ReorderItems(
        data_->itemKeys, indices, insertBefore);
    data_->contentSortColumn =
        snowdesktop::list_detail_rules::Column::None;
    if (app_)
        app_->demoCollectionIdentityCache_.erase(data_->id);
    InvalidateSlots();
}

/**
 * @brief 获取集合中所有选中项的 Item 指针（用于拖拽操作）
 *
 * 遍历集合的全部项，为每个选中项创建 DesktopIcon。当前没有可见边界的
 * 成员仍属于拖拽载荷，其空边界仅用于预览几何。调用时清空之前的拖拽缓存。
 * @return 选中项的 Item 指针列表
 */
std::vector<Item*> Collection::GetSelectedItems() const
{
    dragSourceCache_.clear();
    std::vector<Item*> result;
    if (!data_ || !app_) return result;

    for (const auto& key : data_->itemKeys)
    {
        size_t idx = app_->FindItemIndexByKey(key);
        if (idx == static_cast<size_t>(-1)) continue;
        DesktopItem& di = app_->GetDesktopItems()[idx];
        if (!di.selected) continue;
        RECT bounds = app_->GetVisibleCollectionItemBounds(idx);

        auto icon = std::make_unique<DesktopIcon>(&app_->GetDesktopItems()[idx], const_cast<Collection*>(this), app_);
        icon->SetBounds(bounds);
        result.push_back(icon.get());
        dragSourceCache_.push_back(std::move(icon));
    }
    return result;
}

/// @}

// ═══════════════════════════════════════════════════════════════
/// @name 交互与命中测试
/// 集合控件的点击检测、"全部"按钮区域计算以及拖放事件处理。
/// @{
// ═══════════════════════════════════════════════════════════════

/**
 * @brief 获取"全部"拼贴按钮的矩形区域
 *
 * 紧凑模式下直接返回 body 区域（压缩内边距后），
 * 非紧凑模式下计算最后一个槽位的矩形。
 * @return "全部"按钮的矩形区域，无按钮时返回空矩形
 */
RECT Collection::GetAllButtonRect() const
{
    if (!data_ || !app_) return {};
    if (data_->scrollContainerMode) return {};
    RECT body = GetBodyRect();
    bool compact = data_->ViewSpan().columns <= 1 && data_->ViewSpan().rows <= 1;
    if (compact)
    {
        InflateRect(&body, -Cu(6.0f), -Cu(6.0f));
        return body;
    }
    const auto presentation = GetCollectionPresentation(
        this, app_->CanCurrentDragUseCollectionPopup());
    if (!presentation.showAllButton) return {};
    return GetCollectionSlotRect(
        this, presentation.allButtonSlot, body);
}

RECT Collection::GetTitleCellRect() const
{
    if (!app_ || (!IsLargeFolderMode() && !CollectionTitlelessActive(this))) return {};
    // The Show all mosaic and dense titleless grids carry the collection's
    // title in the final resolved cell; ordinary final cells keep the bottom
    // title and rename there instead.
    return GetCollectionSlotRect(this,
        GetCollectionPhysicalCapacity(this) - 1, GetBodyRect());
}

bool Collection::HidesBottomBarTitle() const
{
    if (data_ && data_->scrollContainerMode) return CollectionTitlelessActive(this);
    if (!IsLargeFolderMode() || !data_ || !app_) return false;
    // Match the drawn presentation: a compatible drag temporarily turns the
    // final cell of an exactly filled grid into the Show all mosaic, which
    // owns the title again, so the bottom bar must not repeat it meanwhile.
    return snowdesktop::widget_item_layout::LargeFolderHidesBottomBarTitle(
        CollectionTitlelessActive(this),
        GetCollectionPresentation(this,
            app_->CanCurrentDragUseCollectionPopup()));
}

/**
 * @brief 对指定点执行命中测试
 *
 * 先调用基类的命中测试，然后根据集合特性进一步判断：
 * - 紧凑模式下点击内容区域视为点击"全部"按钮（CollectionOpenBtn）
 * - 非紧凑模式下检测是否点击了"全部"拼贴按钮槽位
 * @param pt 测试点的屏幕坐标
 * @return 命中类型，未命中则返回 WidgetHit::None
 */
static RECT CollectionViewToggleRect(const Collection* widget, RECT handle)
{
    const int size = widget->Cu(14.f * widget->GetBarScale()), gap = widget->Cu(4.f * widget->GetBarScale());
    const int reserve = widget->GetTitleBarResizeReserve();
    return {handle.right - reserve - gap - size, handle.top + (handle.bottom - handle.top - size) / 2,
        handle.right - reserve - gap, handle.top + (handle.bottom - handle.top + size) / 2};
}

void Collection::CollectControlRegions(std::vector<WidgetControlRegion>& regions) const
{
    ScrollingItemWidget::CollectControlRegions(regions);
    if (!data_) return;
    if (data_->scrollContainerMode && CollectionTitlelessActive(this)) return;
    if (data_->scrollContainerMode)
        AddControlRegion(regions, L"view", L"List view", CollectionViewToggleRect(this, GetMoveHandleRect()), WidgetHit::ListToggleBtn, "button", data_->listMode);
    else AddControlRegion(regions, L"open", L"Show all", GetAllButtonRect(), WidgetHit::CollectionOpenBtn);
}

WidgetHit Collection::HitTestWidget(POINT pt) const
{
    WidgetHit base = WidgetContainer::HitTestWidget(pt);
    if (IsSingleCellDesktopPoint(pt)) return base;
    if (base == WidgetHit::None || base == WidgetHit::ResizeHandle) return base;
    if (!data_ || !app_ || data_->type != DesktopWidgetType::Collection) return base;

    RECT frame = GetFrameRect();
    if (!PtInRect(&frame, pt)) return WidgetHit::None;

    if (data_->scrollContainerMode)
    {
        if (CollectionTitlelessActive(this))
        {
            // The bottom edge remains draggable in gaps. Scrolled icons take
            // precedence over the invisible move handle.
            if (base == WidgetHit::MoveHandle)
            {
                for (const auto& slot : const_cast<Collection*>(this)->GetSlots())
                {
                    if (!slot) continue;
                    const RECT bounds = slot->GetBounds();
                    if (PtInRect(&bounds, pt)) return WidgetHit::Content;
                }
            }
            return base;
        }
        const WidgetHit details = HitTestDetailsHeader(
            pt, GetContentViewportRect());
        if (details != WidgetHit::None) return details;
        if (base == WidgetHit::MoveHandle)
        {
            const auto toggleBtn = CollectionViewToggleRect(this, GetMoveHandleRect());
            if (PtInRect(&toggleBtn, pt)) return WidgetHit::ListToggleBtn;
        }
        return base;
    }

    if (base == WidgetHit::MoveHandle) return base;

    const bool compact = data_->ViewSpan().columns <= 1 && data_->ViewSpan().rows <= 1;
    if (compact)
        return base == WidgetHit::Content ? WidgetHit::CollectionOpenBtn : base;

    const auto presentation = GetCollectionPresentation(
        this, app_->CanCurrentDragUseCollectionPopup());
    if (presentation.showAllButton)
    {
        RECT allRect = GetCollectionSlotRect(
            this, presentation.allButtonSlot,
            GetBodyRect());
        if (PtInRect(&allRect, pt)) return WidgetHit::CollectionOpenBtn;
    }
    return base;
}

HitRegion Collection::HitTestDrag(POINT pt, Slot*& outSlot)
{
    if (IsSingleCellDesktopPoint(pt)) return WidgetContainer::HitTestDrag(pt, outSlot);
    if (data_ && !data_->scrollContainerMode &&
        GetCollectionPresentation(this, false).interactiveItemCount == 0)
    {
        // The four compact thumbnails remain drawable slots, but drops
        // belong to the collection, never to a previewed application/file.
        outSlot = nullptr;
        const RECT frame = GetFrameRect();
        return PtInRect(&frame, pt) ? HitRegion::SortAfter : HitRegion::None;
    }

    const auto insertionRegion = [this, pt](Slot* slot) {
        if (!slot) return HitRegion::SortAfter;
        const RECT bounds = slot->GetBounds();
        if (data_->scrollContainerMode)
            return pt.x < bounds.left + (bounds.right - bounds.left) / 2
                ? HitRegion::SortBefore : HitRegion::SortAfter;
        return pt.y < bounds.top +
                (bounds.bottom - bounds.top) / 2
            ? HitRegion::SortBefore
            : HitRegion::SortAfter;
    };

    if (data_ && !data_->scrollContainerMode &&
        !snowdesktop::widget_item_layout::IsCompactCollectionSpan(
            data_->ViewSpan().columns, data_->ViewSpan().rows))
    {
        const RECT allButton = GetAllButtonRect();
        if (!IsRectEmptyRect(allButton) &&
            PtInRect(&allButton, pt))
        {
            outSlot = nullptr;
            if (app_)
                app_->ResetCompactCollectionHandoffDwell();
            return HitRegion::SortAfter;
        }
    }

    // Dense icon-only cells do not share Slot::GetIconRect's ordinary
    // icon-and-title geometry. Resolve the physical cell and the actual icon
    // first, like DockContainer, so generic insertion canonicalization cannot
    // redirect the dwell to the following slot before the icon is tested.
    if (data_ && app_ && CollectionTitlelessActive(this))
    {
        const auto dense = CollectionDenseLayout(this);
        if (data_->scrollContainerMode && !PtInRect(&dense.geometry.viewport, pt))
        {
            outSlot = nullptr;
            app_->ResetCompactCollectionHandoffDwell();
            const RECT frame = GetFrameRect();
            return PtInRect(&frame, pt) ? HitRegion::SortAfter : HitRegion::None;
        }
        const int iconSize = dense.iconSize;
        for (const auto& candidate : GetSlots())
        {
            if (!candidate) continue;
            const RECT bounds = candidate->GetBounds();
            if (!PtInRect(&bounds, pt)) continue;

            Item* targetItem = candidate->GetItem();
            if (!targetItem || targetItem->IsSelected())
                break;

            RECT handoffRect = snowdesktop::ResolveCenteredIconRect(
                bounds, iconSize);
            InflateRect(&handoffRect, Cu(4.0f), Cu(4.0f));
            if (!PtInRect(&handoffRect, pt))
                break;

            outSlot = candidate.get();
            if (CollectionItemIsDirectory(targetItem))
            {
                app_->ResetCompactCollectionHandoffDwell();
                return HitRegion::Handoff;
            }

            const size_t index = outSlot->GetIndex();
            const DWORD now = GetTickCount();
            if (app_->compactCollectionHandoffWidgetId_ != data_->id ||
                app_->compactCollectionHandoffIndex_ != index)
            {
                app_->ResetCompactCollectionHandoffDwell();
                app_->compactCollectionHandoffWidgetId_ = data_->id;
                app_->compactCollectionHandoffIndex_ = index;
                app_->compactCollectionHandoffStartTick_ = now;
                app_->compactCollectionHandoffReady_ = false;
                if (app_->hwnd_)
                {
                    SetTimer(app_->hwnd_,
                        kCompactCollectionHandoffDwellTimerId,
                        kCompactCollectionHandoffDwellIntervalMs,
                        nullptr);
                }
            }

            if (snowdesktop::collection_titleless_rules::
                    IsHandoffDwellReady(
                        true,
                        app_->compactCollectionHandoffReady_,
                        now - app_->compactCollectionHandoffStartTick_,
                        kCompactCollectionHandoffDwellDelayMs))
            {
                app_->compactCollectionHandoffReady_ = true;
                if (app_->hwnd_)
                    KillTimer(app_->hwnd_,
                        kCompactCollectionHandoffDwellTimerId);
                return HitRegion::Handoff;
            }
            return insertionRegion(outSlot);
        }
    }

    HitRegion result = WidgetContainer::HitTestDrag(pt, outSlot);
    if (app_ && data_ &&
        snowdesktop::collection_titleless_rules::
            CollectionOwnsHandoffDwell(
                app_->compactCollectionHandoffWidgetId_,
                data_->id))
    {
        app_->ResetCompactCollectionHandoffDwell();
    }
    return CollectionTitlelessActive(this) &&
            result == HitRegion::Handoff
        ? insertionRegion(outSlot) : result;
}

std::wstring Collection::GetDragHint(Slot* slot, HitRegion region,
    const std::vector<Item*>& sourceItems, Container* origin,
    int mods) const
{
    if (CollectionTitlelessActive(this) &&
        region == HitRegion::Handoff && slot && slot->GetItem())
    {
        Item* target = slot->GetItem();
        if (CollectionItemIsDirectory(target))
        {
            return _LFW("core.drag.release_drop_into",
                target->GetTitle());
        }
        return _LFW("core.drag.open_with", target->GetTitle());
    }
    return WidgetContainer::GetDragHint(
        slot, region, sourceItems, origin, mods);
}

// ═══════════════════════════════════════════════════════════════
/// @name 滚动容器方法
/// Collection 在 scrollContainerMode 下的滚动、尺寸、布局方法。
/// @{
// ═══════════════════════════════════════════════════════════════

int Collection::GetScrollOffset() const
{
    if (!CollectionTitlelessActive(this) || !data_->scrollContainerMode)
        return ScrollingItemWidget::GetScrollOffset();
    using namespace snowdesktop::widget_item_layout;
    const auto layout = CollectionDenseLayout(const_cast<Collection*>(this)).geometry;
    const int maximum = ContentHeight(layout, PendingFileLayout().Count(data_->itemKeys.size())) -
        layout.vertical.extent;
    const int offset = std::clamp(data_->scrollOffset, 0, std::max(0, maximum));
    return NearestRow(layout.vertical, offset) * RowPitch(layout.vertical);
}

int Collection::WheelScrollDistance(int delta)
{
    if (!CollectionTitlelessActive(this) || !data_->scrollContainerMode)
        return delta / 2;
    // High-resolution wheels and touch pans can send fractions of a notch.
    if ((wheelRemainder_ < 0 && delta > 0) || (wheelRemainder_ > 0 && delta < 0))
        wheelRemainder_ = 0;
    wheelRemainder_ += delta;
    const int rows = wheelRemainder_ / WHEEL_DELTA;
    wheelRemainder_ %= WHEEL_DELTA;
    return rows * snowdesktop::widget_item_layout::RowPitch(CollectionDenseLayout(this).geometry.vertical);
}

int Collection::GetMaxScrollOffset() const
{
    return CollectionScrollMaxOffset(const_cast<Collection*>(this));
}

int Collection::GetTotalContentHeight() const
{
    if (!data_ || !data_->scrollContainerMode) return 0;
    return CollectionScrollContentHeight(const_cast<Collection*>(this),
        CollectionItemCount(const_cast<Collection*>(this)));
}

int Collection::GetVisibleContentHeight() const
{
    RECT content = CollectionScrollContentRect(const_cast<Collection*>(this));
    return std::max(1, (int)(content.bottom - content.top));
}

bool Collection::SingleColumn() const
{
    if (!data_ || !data_->scrollContainerMode) return false;
    return data_->listMode && !CollectionTitlelessActive(this);
}

BarStyle Collection::GetInsertionStyle() const
{
    if (!data_ || !data_->scrollContainerMode) return BarStyle::VBar;
    return SingleColumn() && snowdesktop::list_detail_rules::ListColumns(*data_) == 1
        ? BarStyle::HBar : BarStyle::VBar;
}

int Collection::GetItemHeight() const
{
    if (!data_ || !data_->scrollContainerMode) return Cu(136.0f);
    return CollectionLocalLayout(const_cast<Collection*>(this)).vertical.cell;
}

RECT Collection::GetMemberLayoutRect(size_t index) const
{
    if (data_ && (!data_->scrollContainerMode || IsSingleCellPresentation()))
    {
        if (app_ && IsLargeFolderMode())
        {
            const auto presentation = GetCollectionPresentation(this, app_->CanCurrentDragUseCollectionPopup());
            if (index >= GetCollectionPhysicalCapacity(this) ||
                (presentation.showAllButton && index >= presentation.allButtonSlot)) return {};
        }
        return GetCollectionSlotRect(this, index, GetBodyRect());
    }
    return CollectionItemRect(
        const_cast<Collection*>(this), index);
}

RECT Collection::PresentedSlotBounds(size_t index, RECT modelBounds) const
{
    if (IsLargeFolderMode())
    {
        const auto& pending = PendingFileLayout();
        if (!pending.gaps.empty() || !pending.hidden.empty())
        {
            const auto position = pending.Member(index);
            return position ? GetMemberLayoutRect(*position) : RECT{};
        }
    }
    return WidgetContainer::PresentedSlotBounds(index, modelBounds);
}

int Collection::GetItemWidth() const
{
    if (!data_ || !data_->scrollContainerMode) return Cu(92.0f);
    return CollectionLocalLayout(
        const_cast<Collection*>(this)).horizontal.cell;
}

int Collection::GetMemberColumnCount() const
{
    if (!data_ || IsSingleCellPresentation() ||
        (!data_->scrollContainerMode && !CollectionTitlelessActive(this)))
        return data_ ? std::max(1, data_->ViewSpan().columns) : 1;
    return CollectionLocalLayout(
        const_cast<Collection*>(this)).horizontal.count;
}

int Collection::GetBottomBarButtonCount() const
{
    return data_ && data_->scrollContainerMode && !CollectionTitlelessActive(this) ? 1 : 0;
}

void Collection::DrawButtons(ID2D1DeviceContext* context, RECT handleRect, bool hovered)
{
    if (!data_ || !app_ || !data_->scrollContainerMode || CollectionTitlelessActive(this)) return;

    const float bs = GetBarScale();
    const auto toggleBtn = CollectionViewToggleRect(this, handleRect);

    IDWriteTextFormat* fluentFormat =
        GetCuFluentTextFormat(14.0f * bs);

    bool hot = IsPreviewInteractive() && PtInRect(&toggleBtn, GetRenderPointer()) != FALSE;
    app_->DrawD2DText(context,
        data_->listMode ? L"\uF462" : L"\uF4ED", toggleBtn,
        fluentFormat ? fluentFormat :
            (app_->fluentIconTextFormat_
                ? app_->fluentIconTextFormat_.Get()
                : app_->listItemTextFormat_.Get()),
        app_->IsLightContentTheme()
            ? (hot ? D2D1::ColorF(0.10f, 0.12f, 0.16f, 0.85f) : D2D1::ColorF(0.10f, 0.12f, 0.16f, 0.50f))
            : (hot ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.95f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.60f)));
    (void)hovered;
}

RECT Collection::GetContentViewportRect() const
{
    if (!data_ || !data_->scrollContainerMode)
        return GetBodyRect();
    return CollectionScrollContentRect(const_cast<Collection*>(this));
}

void Collection::ApplyMarqueeSelection(const RECT& contentRect)
{
    if (!data_ || !app_) return;
    const bool scrolling = data_->scrollContainerMode;
    const size_t interactiveCount = scrolling ? data_->itemKeys.size()
        : GetCollectionPresentation(this, false).interactiveItemCount;
    const auto& pending = PendingFileLayout();
    // Marquee coordinates already include the scroll offset.
    const auto layout = scrolling ? CollectionLocalLayout(this)
        : snowdesktop::widget_item_layout::Layout{};
    const int scroll = scrolling ? GetScrollOffset() : 0;
    const int anchorScroll = app_->marqueeInitialScrollOffset_;
    const bool crossedRows = scrolling && CollectionTitlelessActive(this) && anchorScroll != scroll;
    const bool anchorAtTop = app_->marqueeAnchorPoint_.y + anchorScroll == contentRect.top;
    for (size_t i = 0; i < data_->itemKeys.size(); ++i)
    {
        RECT itemRect{};
        const auto position = pending.Member(i);
        if (position && *position < interactiveCount)
        {
            itemRect = scrolling ? snowdesktop::widget_item_layout::ItemRect(layout, *position, scroll)
                : GetCollectionSlotRect(this, *position, GetBodyRect());
            OffsetRect(&itemRect, 0, scroll);
            if (crossedRows)
            {
                // Test each endpoint in the grid where it was hit. Rows outside
                // the current viewport use synthetic positions for key navigation.
                const auto initial = snowdesktop::widget_item_layout::ItemRect(layout, *position, anchorScroll);
                if (anchorAtTop) itemRect.bottom = initial.bottom + anchorScroll;
                else itemRect.top = initial.top + anchorScroll;
            }
        }
        size_t itemIdx = app_->FindItemIndexByKey(data_->itemKeys[i]);
        if (itemIdx != static_cast<size_t>(-1))
            app_->GetDesktopItems()[itemIdx].selected = RectsIntersect(itemRect, contentRect);
    }
}

/// @}
