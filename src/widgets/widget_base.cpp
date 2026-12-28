#include "ui/input/private_pointer.h"
#include "ui/render/d2d_color_text.h"
#include "ui/render/font_weight_rules.h"
#include "ui/render/app_font.h"
/**
 * @file widget_base.cpp
 * @brief Widget 基类、容器布局、滚动列表、组件 Chrome 绘制、滚动条绘制及组件工厂的实现。
 *
 * 本文件聚合了桌面组件系统中所有抽象基类的默认行为：
 * - Widget：所有组件的纯虚基类，提供标题、边界、选择状态等基本接口。
 * - WidgetContainer：容器类组件的通用布局引擎，负责网格化的 Slot 构建、
 *   帧区域计算、命中测试、拖放预览和通用 chrome 绘制。
 * - ScrollingItemWidget：支持滚动的列表/网格组件基类，提供列表项绘制、
 *   滚动偏移和插入指示器等共享逻辑。
 * - DrawScrollbarAt：被多个组件共享的滚动条绘制工具函数。
 * - CreateWidget：组件工厂函数，根据 DesktopWidgetType 创建对应的具体组件实例。
 */
#include "core/widget.h"
#include "drag_drop/desktop_widget_icon_drop_rules.h"
#include "guide_widget.h"
#include "layout/collection_popup_layout.h"
#include "layout/list_detail_rules.h"
#include "layout/item_render_layer_rules.h"
#include "widget/view/widget_clip_geometry.h"
#include "common/types.h"
#include "common/constants.h"
#include "common/utils.h"
#include "app/app.h"
#include "ui/input/text_input_window.h"
#include "collection_group_rules.h"
#include "group_tab_drag_preview.h"
#include "widget_chrome_rules.h"
#include "lua_stack.h"
#include "widget_folder_search.h"
#include "single_cell_widget_rules.h"
#include "layout/popup_scrollbar_layout.h"
#include "layout/popup_drag_rules.h"
#include "storage_title_bar_layout.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "widget/preview/widget_preview_scene.h"
#include "widget/runtime/widget_instance_manifest.h"
#include "widget/runtime/widget_item_layout.h"
#include "widget/view/widget_scroll_rules.h"
#include "layout/category_collection_rules.h"
#include "layout/collection_titleless_rules.h"
#include "desktop/desktop_category_item_rules.h"
#include <d2d1_1.h>
#include <imm.h>
#include <wrl/client.h>
#include "common/l10n.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>

namespace
{
// Popup groups share their model/view with the desktop. Project a desktop
// draw or hit without invalidating the popup's live slots or drag pointers.
struct ScopedDesktopFrame
{
    bool& hosted;
    bool& popup;
    bool savedHosted;
    bool savedPopup;
    ScopedDesktopFrame(bool& hostedFlag, bool& popupFlag)
        : hosted(hostedFlag), popup(popupFlag), savedHosted(hostedFlag), savedPopup(popupFlag)
    {
        hosted = false;
        popup = false;
    }
    ~ScopedDesktopFrame()
    {
        hosted = savedHosted;
        popup = savedPopup;
    }
};

ScrollingItemWidget* CategoryTabSource(ScrollingItemWidget* widget)
{
    if (auto* group = dynamic_cast<FileGroup*>(widget))
        return group->GetActiveSourceContainer();
    return dynamic_cast<FileCategories*>(widget) || dynamic_cast<FolderMapping*>(widget)
        ? widget : nullptr;
}

void InvalidateCategoryTabSource(ScrollingItemWidget* widget)
{
    if (auto* group = dynamic_cast<FileGroup*>(widget)) group->InvalidateHostedView();
    else if (auto* categories = dynamic_cast<FileCategories*>(widget)) categories->InvalidateCategoryCache();
    else if (auto* folder = dynamic_cast<FolderMapping*>(widget)) folder->InvalidateFilterCache();
}
}

std::vector<std::wstring> ScrollingItemWidget::GetCategoryTabOrder() const
{
    auto* source = CategoryTabSource(const_cast<ScrollingItemWidget*>(this));
    const auto defaults = app_ ? GetCategoryOrder(app_->GetCategorySettings()) : std::vector<std::wstring>{};
    return source && source->GetWidgetData()
        ? snowdesktop::category_collection_rules::ResolveTabOrder(defaults, source->GetWidgetData()->categoryTabOrder)
        : defaults;
}

bool ScrollingItemWidget::BeginCategoryTabDrag(POINT point)
{
    auto* source = CategoryTabSource(this);
    if (!source || !source->GetWidgetData()) return false;
    const auto id = CategoryIdAtPoint(point);
    if (id.empty()) return false;
    pressedCategoryTab_ = id;
    pressedCategorySourceId_ = source->GetWidgetData()->id;
    categoryTabPressPoint_ = point;
    categoryTabOriginalOrder_ = source->GetWidgetData()->categoryTabOrder;
    categoryTabDragging_ = false;
    return true;
}

bool ScrollingItemWidget::HasCategoryTabPress() const
{
    if (const auto* group = dynamic_cast<const FileGroup*>(this))
        if (const auto* child = dynamic_cast<const FolderMapping*>(group->GetActiveSourceContainer());
            child && child->HasLibraryTabPress()) return true;
    const auto* mapping = dynamic_cast<const FolderMapping*>(this);
    return !pressedCategoryTab_.empty() || (mapping && mapping->HasLibraryTabPress());
}

bool ScrollingItemWidget::UpdateCategoryTabDrag(POINT point, bool* orderChanged)
{
    if (orderChanged) *orderChanged = false;
    if (auto* group = dynamic_cast<FileGroup*>(this); group &&
        group->WithHostedLibraryView([&](FolderMapping& mapping) {
            if (!mapping.HasLibraryTabPress()) return false;
            const bool changed = mapping.UpdateLibraryTabDrag(point);
            if (orderChanged) *orderChanged = changed;
            return true;
        })) return true;
    if (auto* mapping = dynamic_cast<FolderMapping*>(this); mapping && mapping->HasLibraryTabPress())
    {
        const bool changed = mapping->UpdateLibraryTabDrag(point);
        if (orderChanged) *orderChanged = changed;
        return true;
    }
    if (pressedCategoryTab_.empty()) return false;
    auto* source = CategoryTabSource(this);
    if (!source || !source->GetWidgetData() ||
        source->GetWidgetData()->id != pressedCategorySourceId_) return true;
    if (!categoryTabDragging_)
    {
        if (std::abs(point.x - categoryTabPressPoint_.x) < GetSystemMetrics(SM_CXDRAG) &&
            std::abs(point.y - categoryTabPressPoint_.y) < GetSystemMetrics(SM_CYDRAG)) return true;
        categoryTabDragging_ = true;
    }
    const auto target = CategoryIdAtPoint(point);
    if (target.empty()) return true;
    auto order = GetCategoryTabOrder();
    if (snowdesktop::category_collection_rules::MoveTab(order, pressedCategoryTab_, target))
    {
        source->GetWidgetData()->categoryTabOrder = std::move(order);
        InvalidateCategoryTabSource(this);
        if (orderChanged) *orderChanged = true;
    }
    return true;
}

bool ScrollingItemWidget::EndCategoryTabDrag(bool commit)
{
    if (auto* group = dynamic_cast<FileGroup*>(this); group &&
        group->WithHostedLibraryView([&](FolderMapping& mapping) {
            if (!mapping.HasLibraryTabPress()) return false;
            mapping.EndLibraryTabPress(commit);
            return true;
        }))
    {
        group->InvalidateHostedView();
        return true;
    }
    if (auto* mapping = dynamic_cast<FolderMapping*>(this); mapping && mapping->HasLibraryTabPress())
    {
        mapping->EndLibraryTabPress(commit);
        return true;
    }
    if (pressedCategoryTab_.empty()) return false;
    auto* source = CategoryTabSource(this);
    if (source && source->GetWidgetData() && source->GetWidgetData()->id == pressedCategorySourceId_)
    {
        if (!commit)
        {
            source->GetWidgetData()->categoryTabOrder = categoryTabOriginalOrder_;
            InvalidateCategoryTabSource(this);
        }
        else if (categoryTabDragging_ && app_)
            app_->RequestLayoutSave();
    }
    pressedCategoryTab_.clear();
    pressedCategorySourceId_.clear();
    categoryTabOriginalOrder_.clear();
    categoryTabDragging_ = false;
    return true;
}


using Microsoft::WRL::ComPtr;

// ── Widget base (Item only) ─────────────────────────────────

/**
 * @brief 构造 Widget 基类实例。
 * @param data 关联的桌面组件数据对象。
 * @param app  桌面应用实例指针，用于访问 D2D/DWrite 工厂等全局资源。
 */
Widget::Widget(DesktopWidget* data, DesktopApp* app)
    : data_(data), app_(app) {}

/**
 * @brief 获取组件标题
 * @return 标题字符串，无数据时返回空
 */
std::wstring Widget::GetTitle() const { return data_ ? data_->title : L""; }
/**
 * @brief 获取组件路径（Widget 基类不实现）
 * @return 空字符串
 */
std::wstring Widget::GetPath() const { return L""; }
/**
 * @brief 获取图标位图（Widget 基类不实现）
 * @return nullptr
 */
HBITMAP Widget::GetIconBitmap() const { return nullptr; }
/**
 * @brief 获取边界矩形
 * @return 组件边界，无数据时返回空矩形
 */
RECT Widget::GetBounds() const { return data_ ? data_->bounds : RECT{}; }
/**
 * @brief 设置边界矩形
 * @param bounds 新的边界矩形
 */
void Widget::SetBounds(RECT bounds) { if (data_) data_->bounds = bounds; }
/**
 * @brief 判断组件是否处于选中状态
 * @return 选中状态
 */
bool Widget::IsSelected() const { return data_ && data_->selected; }
/**
 * @brief 设置选中状态
 * @param selected 是否选中
 */
void Widget::SetSelected(bool selected) { if (data_) data_->selected = selected; }
/**
 * @brief 图标入口参与桌面选择与拖放，其他组件保留独立容器语义
 */
Container* Widget::GetContainer() const
{
    return app_ && data_ && snowdesktop::single_cell_widget::IsIconMode(*data_) &&
        !app_->IsGroupedWidget(*data_)
        ? app_->GetDesktopGrid() : nullptr;
}

/**
 * @brief 绘制桌面图标入口；其他组件由子类实现
 * @param context D2D 设备上下文
 * @param rect 绘制区域
 * @param state 绘制状态（0=普通, 1=悬停, 2=选中, 3=拖拽中）
 */
void Widget::Draw(ID2D1DeviceContext* context, RECT rect, int state)
{
    if (!context || !app_ || !data_ || !snowdesktop::single_cell_widget::IsIconMode(*data_)) return;
    // Ordinary desktop icons use wallpaper-facing title/highlight colors.
    const bool light = false;
    app_->DrawItemSelectionBackground(context, rect, state, light);
    const RECT icon = app_->GetItemIconRect(rect);
    const bool dragged = state == 3;
    if (dragged)
        context->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), .6f), nullptr);
    DockEntry entrance;
    entrance.type = DockEntryTypeForWidget(data_->type);
    entrance.reference = data_->id;
    app_->DrawDockEntry(context, entrance, icon, 0,
        icon.right - icon.left, data_, GetPreviewScene());
    if (dragged) context->PopLayer();
    const bool renaming = app_->renameController_.IsWidget() &&
        app_->renameController_.Index() < app_->widgets_.size() &&
        &app_->widgets_[app_->renameController_.Index()] == data_;
    if (!dragged && !renaming)
        app_->DrawItemText(context, rect, data_->title, state == 2, 1.0f, light);
}

/**
 * @brief 创建数据对象（Widget 基类不实现 OLE 拖拽）
 * @return nullptr
 */
ComPtr<IDataObject> Widget::CreateDataObject()
{
    return nullptr;
}

float Widget::GetCellScale() const
{
    return data_ ? (app_ ? app_->GetWidgetCellScale(*data_) : data_->cellScale) : 1.0f;
}

float Widget::GetLayoutSpacingScale() const
{
    return app_ ? app_->GetLayoutSpacingScale() : 1.0f;
}

snowdesktop::layout_spacing_rules::ContentSpacing Widget::GetScrollingIconSpacing() const
{
    return app_ ? app_->GetScrollingIconSpacing()
        : snowdesktop::layout_spacing_rules::ContentSpacing{};
}

snowdesktop::layout_spacing_rules::ContentSpacing Widget::GetListSpacing() const
{
    return app_ ? app_->GetListSpacing()
        : snowdesktop::layout_spacing_rules::ContentSpacing{};
}

float WidgetContainer::MemberIconOpacity() const
{
    if (!app_) return 1.0f;
    // A plain folder popup can use the shared folder view without a popup frame.
    // Inline navigation reuses that same view inside the desktop widget.
    if (this == app_->dockFolderPopupContainer_.get())
        return app_->folderPreview_ && app_->folderPreview_->inlineBounds
            ? app_->exposedWidgetIconOpacity_ : 1.0f;
    return IsPopupHosted() ? 1.0f : app_->exposedWidgetIconOpacity_;
}

bool Widget::UsesLightContentTheme() const
{
    if (!app_) return false;
    const auto* container = dynamic_cast<const WidgetContainer*>(this);
    const auto* mapping = dynamic_cast<const FolderMapping*>(this);
    return container && container->IsPopupHosted() && !(mapping && mapping->IsInlinePreview())
        ? app_->collectionPopupLightTheme_ : app_->IsLightContentTheme();
}

snowdesktop::PageItemVisualMetrics Widget::GetItemVisualMetrics() const
{
    const auto* container = dynamic_cast<const WidgetContainer*>(this);
    return app_
        ? app_->GetItemVisualMetrics(GetBounds(), app_->ResolveItemTitleLines(data_,
            container && container->IsPopupHosted()))
        : snowdesktop::ResolvePageItemVisualMetrics(
            kCellWidth, kMinCellHeight, kDefaultItemFontSizeCu);
}

int Widget::Cu(float value) const
{
    return ScaleWidgetCu(value, GetCellScale());
}

bool Widget::UsesTopTitleBar() const
{
    return data_ && app_ && snowdesktop::storage_title_bar::UsesTop(
        *data_, app_->CurrentPersonalization().scrollableTitleBarOnTop);
}

float Widget::GetResizeBarHeight() const
{
    return app_ ? app_->CurrentPersonalization().barHeight : 24.0f;
}

float Widget::GetBarHeight() const
{
    return UsesTopTitleBar()
        ? app_->GetCategorizedWidgetTabHeight() : GetResizeBarHeight();
}

float Widget::GetBarScale() const
{
    return GetBarHeight() / (UsesTopTitleBar() ? 34.0f : 24.0f);
}

int Widget::GetTitleBarResizeReserve() const
{
    return UsesTopTitleBar() ? 0 : Cu(20.0f * GetBarScale());
}

namespace
{
bool HasPersistentStorageBar(const DesktopWidget& widget)
{
    return !widget.bottomBarHover ||
        widget.type == DesktopWidgetType::FileCategories ||
        widget.type == DesktopWidgetType::FolderMapping ||
        widget.type == DesktopWidgetType::CollectionGroup ||
        widget.type == DesktopWidgetType::FileGroup ||
        (widget.type == DesktopWidgetType::Collection && (widget.scrollContainerMode ||
            (widget.ViewSpan().columns <= 1 && widget.ViewSpan().rows <= 1)));
}

snowdesktop::storage_title_bar::Layout StorageChromeLayout(
    const WidgetContainer& widget, float cornerRadius)
{
    return snowdesktop::storage_title_bar::Resolve(
        widget.GetLayoutFrameRect(), widget.UsesTopTitleBar(),
        widget.Cu(widget.GetBarHeight()),
        widget.Cu(widget.GetResizeBarHeight()),
        widget.Cu(widget.GetResizeBarHeight() - 2.0f),
        widget.Cu(cornerRadius),
        widget.Cu(4.0f), widget.Cu(2.0f));
}
} // namespace

float Widget::FontCu(float value) const
{
    return ScaleWidgetFontCu(value, GetCellScale());
}

IDWriteTextFormat* Widget::GetCuTextFormat(float value, bool bold, bool centered) const
{
    if (!app_ || !app_->dwriteFactory_)
        return nullptr;
    const float size = FontCu(value);
    const int key = static_cast<int>(std::round(size * 100.0f)) |
        (bold ? 1 << 20 : 0) | (centered ? 1 << 21 : 0);
    auto found = cuTextFormatCache_.find(key);
    if (found != cuTextFormatCache_.end())
        return found->second.Get();

    ComPtr<IDWriteTextFormat> format;
    snowdesktop::app_fonts::CreateTextFormat(app_->dwriteFactory_, L"Segoe UI",
        bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &format);
    if (!format)
        return nullptr;
    format->SetTextAlignment(centered
        ? DWRITE_TEXT_ALIGNMENT_CENTER
        : DWRITE_TEXT_ALIGNMENT_LEADING);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return cuTextFormatCache_.emplace(key, std::move(format)).first->second.Get();
}

IDWriteTextFormat* Widget::GetCuTextFormatWeight(float value, DWRITE_FONT_WEIGHT weight, bool centered) const
{
    if (!app_ || !app_->dwriteFactory_)
        return nullptr;
    const float size = FontCu(value);
    const int key = static_cast<int>(std::round(size * 100.0f)) |
        (static_cast<int>(weight) << 14) | (centered ? 1 << 25 : 0);
    auto found = cuTextFormatCache_.find(key);
    if (found != cuTextFormatCache_.end())
        return found->second.Get();

    ComPtr<IDWriteTextFormat> format;
    snowdesktop::app_fonts::CreateTextFormat(app_->dwriteFactory_, L"Segoe UI",
        weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &format);
    if (!format)
        return nullptr;
    format->SetTextAlignment(centered
        ? DWRITE_TEXT_ALIGNMENT_CENTER
        : DWRITE_TEXT_ALIGNMENT_LEADING);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return cuTextFormatCache_.emplace(key, std::move(format)).first->second.Get();
}

IDWriteTextFormat* Widget::GetCuFaTextFormat(float value) const
{
    if (!app_ || !app_->dwriteFactory_)
        return nullptr;
    const float size = FontCu(value);
    const int key = static_cast<int>(std::round(size * 100.0f));
    auto found = cuFaTextFormatCache_.find(key);
    if (found != cuFaTextFormatCache_.end())
        return found->second.Get();

    ComPtr<IDWriteTextFormat> format;
    format.Attach(CreateFaTextFormat(app_->dwriteFactory_.Get(), size));
    if (!format)
        return nullptr;
    format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return cuFaTextFormatCache_.emplace(key, std::move(format)).first->second.Get();
}

void Widget::DrawPreview(ID2D1DeviceContext* context, RECT frame,
    const snowdesktop::WidgetRenderOptions& options)
{
    const auto* previous = renderOptions_;
    renderOptions_ = &options;
    Draw(context, frame, 0);
    renderOptions_ = previous;
}

snowdesktop::WidgetPreviewScene* Widget::GetPreviewScene() const
{
    return renderOptions_ ? renderOptions_->previewScene : nullptr;
}

bool Widget::IsPreviewRendering() const
{
    return GetPreviewScene() != nullptr ||
        (renderOptions_ && !renderOptions_->registerBackdrop);
}

bool Widget::IsPreviewInteractive() const
{
    return !renderOptions_ || renderOptions_->interactive;
}

bool Widget::ShouldRegisterBackdrop() const
{
    return !renderOptions_ || renderOptions_->registerBackdrop;
}

POINT Widget::GetRenderPointer() const
{
    return renderOptions_ ? renderOptions_->pointer : (app_ ? app_->lastMousePoint_ : POINT{});
}

IDWriteTextFormat* Widget::GetCuFluentTextFormat(float value) const
{
    if (!app_ || !app_->dwriteFactory_)
        return nullptr;
    const float size = FontCu(value);
    const int key = static_cast<int>(std::round(size * 100.0f));
    auto found = cuFluentTextFormatCache_.find(key);
    if (found != cuFluentTextFormatCache_.end())
        return found->second.Get();

    ComPtr<IDWriteTextFormat> format;
    format.Attach(CreateFluentTextFormat(
        app_->dwriteFactory_.Get(), size));
    if (!format)
        return nullptr;
    format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return cuFluentTextFormatCache_.emplace(
        key, std::move(format)).first->second.Get();
}

// ── WidgetContainer geometry ──────────────────────────────────

/**
 * @brief WidgetContainer 构建插槽列表
 * @details 根据 GetBodyRect 返回的内容区域按行列网格化生成插槽，每个插槽通过 GetSlotItem 获取关联的 Item
 * @return 插槽列表
 */
std::vector<std::unique_ptr<Slot>> WidgetContainer::BuildSlots()
{
    slotItemCache_.clear();

    std::vector<std::unique_ptr<Slot>> slots;
    size_t count = GetSlotCount();
    if (count == 0 && !IncludeTrailingEmptySlot()) return slots;

    RECT body = GetBodyRect();
    int bodyW = std::max(1L, static_cast<LONG>(body.right - body.left));
    int itemW = GetItemWidth();
    int itemH = GetItemHeight();
    int cols = SingleColumn() ? 1 : std::max(1, bodyW / std::max(1, itemW));

    size_t total = IncludeTrailingEmptySlot() ? count + 1 : count;
    for (size_t idx = 0; idx < total; ++idx)
    {
        int col = static_cast<int>(idx) % cols;
        int row = static_cast<int>(idx) / cols;
        RECT cell = {
            body.left + col * itemW,
            body.top + row * itemH,
            body.left + std::min<LONG>(col * itemW + itemW, body.right),
            body.top + row * itemH + itemH
        };
        auto slot = std::make_unique<Slot>(this, cell, idx);
        Item* item = GetSlotItem(idx);
        if (item) item->SetBounds(cell);
        slot->SetItem(item);
        slots.push_back(std::move(slot));
    }
    return slots;
}

int WidgetContainer::GetMemberColumnCount() const
{
    return data_ ? std::max(1, data_->ViewSpan().columns) : 1;
}

/**
 * @brief 获取组件外框矩形（吸收半个网格间距使相邻组件视觉上保持固定间隙）
 * @return 外框边界矩形
 */
RECT WidgetContainer::GetFrameRect() const
{
    if (!data_) return {};
    if (hostedFrameActive_)
        return hostedFrame_;
    if (IsSingleCellIconMode()) return data_->bounds;
    if (app_ && app_->IsGroupedWidget(*data_) && !app_->IsPresentedStackStorage(*data_))
        return {};
    if (drawingHoverRollSnapshot_) return GetLayoutFrameRect();
    return app_
        ? app_->GetStandaloneWidgetFrameRect(*data_)
        : data_->bounds;
}

RECT WidgetContainer::GetLayoutFrameRect() const
{
    if (!data_) return {};
    if (hostedFrameActive_) return hostedFrame_;
    if (app_ && app_->IsGroupedWidget(*data_) && !app_->IsPresentedStackStorage(*data_)) return {};
    return app_ ? app_->GetExpandedWidgetFrameRect(*data_) : data_->bounds;
}

bool WidgetContainer::PrefersNativeDragPresentation() const
{
    if (!app_ || !data_ || !data_->HasCollectionRenderer()) return false;
    const auto* manifest = snowdesktop::widget_runtime::LoadedManifest(
        app_->widgetEngine_.get(), data_->collectionRendererId);
    constexpr std::string_view feature = "collection.renderer.nativeDuringDrag";
    return manifest && manifest->extendsCollection &&
        (std::ranges::find(manifest->optionalFeatures, feature) != manifest->optionalFeatures.end() ||
            std::ranges::find(manifest->requiredFeatures, feature) != manifest->requiredFeatures.end());
}

bool WidgetContainer::UsesNativeDragPresentation() const
{
    return app_ && app_->dragSession_.HasContext() && PrefersNativeDragPresentation();
}

bool WidgetContainer::IsCollapsed() const
{
    // A source hosted inside a file group follows its host's layout, not its
    // own saved standalone collapse preference. Previews also stay expanded.
    return !drawingHoverRollSnapshot_ && !hostedFrameActive_ &&
        data_ && app_ && app_->IsWidgetCollapsed(*data_);
}

bool WidgetContainer::IsPrivacyActive() const
{
    if (!data_ || !app_ || !data_->privacyMode) return false;
    const auto pointer = GetRenderPointer();
    const RECT frame = GetFrameRect();
    if (IsPreviewRendering()) return !PtInRect(&frame, pointer);
    return app_->IsWidgetPrivacyActive(*data_, frame, pointer);
}

RECT WidgetContainer::PresentedSlotBounds(size_t index, RECT bounds) const
{
    const auto& layout = PendingFileLayout();
    if (layout.hidden.empty() && layout.gaps.empty()) return bounds;
    const auto position = layout.Member(index);
    if (!position) return {};
    return *position == index ? bounds : GetMemberLayoutRect(*position);
}

const snowdesktop::file_drop_presentation::Layout& WidgetContainer::PendingFileLayout() const
{
    static const snowdesktop::file_drop_presentation::Layout empty;
    return app_ && data_ ? app_->FileDropMemberLayout(*data_, this) : empty;
}

bool WidgetContainer::IsSingleCellPresentation() const
{
    return data_ && snowdesktop::single_cell_widget::IsDesktopSingleCell(*data_) &&
        (!app_ || !app_->IsGroupedWidget(*data_) || app_->IsPresentedStackStorage(*data_) || IsPreviewRendering()) &&
        !IsPopupHosted() && (!IsHosted() || IsPreviewRendering());
}

bool WidgetContainer::IsSingleCellDesktopPoint(POINT point) const
{
    return data_ && snowdesktop::single_cell_widget::IsDesktopSingleCell(*data_) &&
        (!app_ || !app_->IsGroupedWidget(*data_) || app_->IsPresentedStackStorage(*data_) || IsPreviewRendering()) &&
        (!IsHosted() || IsPreviewRendering() ||
            (IsPopupHosted() && !PtInRect(&hostedFrame_, point)));
}

bool WidgetContainer::IsSingleCellIconMode() const
{
    return IsSingleCellPresentation() && snowdesktop::single_cell_widget::IsIconMode(*data_);
}

RECT WidgetContainer::GetSingleCellIconRect() const
{
    if (!data_ || !app_) return {};
    return app_->GetItemIconRect(IsPreviewRendering() ? GetFrameRect() : data_->bounds);
}

void WidgetContainer::DrawSingleCellContents(ID2D1DeviceContext* context, RECT body)
{
    if (!app_ || !data_ || !context) return;
    struct Entry
    {
        const DesktopWidget* owner;
        const DesktopItem* desktop;
        const FolderEntry* folder;
    };
    std::vector<Entry> entries;
    auto* scene = GetPreviewScene();
    const auto append = [&](const DesktopWidget& source) {
        if (source.type == DesktopWidgetType::FolderMapping)
        {
            for (const auto& entry : source.folderEntries)
            {
                if (entries.size() == 4) break;
                const auto* icon = scene ? scene->FindFolderEntry(entry.fullPath) : &entry;
                if (icon && (scene || !app_->IsPendingMovedFile(entry.fullPath))) entries.push_back({&source, nullptr, icon});
            }
        }
        else for (const auto& key : source.itemKeys)
        {
            if (entries.size() == 4) break;
            const auto index = scene ? static_cast<size_t>(-1) : app_->FindItemIndexByKey(key);
            const auto* item = scene ? scene->FindDesktopItem(key)
                : (index < app_->items_.size() ? &app_->items_[index] : nullptr);
            if (item && (scene || !app_->IsPendingMovedFile(item->parsingName, key))) entries.push_back({&source, item, nullptr});
        }
    };
    if (IsGroupWidgetType(data_->type))
        for (const auto& id : data_->childWidgetIds)
        {
            const auto index = scene ? static_cast<size_t>(-1) : app_->FindWidgetIndexById(id);
            const auto* child = scene ? scene->FindWidget(id)
                : (index < app_->widgets_.size() ? &app_->widgets_[index] : nullptr);
            if (child) append(*child);
            if (entries.size() == 4) break;
        }
    else append(*data_);

    const bool privateContents = IsPrivacyActive();
    for (size_t index = 0; index < entries.size(); ++index)
    {
        RECT tile = snowdesktop::single_cell_widget::ThumbnailCell(body, index, Cu(6.0f));
        const RECT icon = snowdesktop::single_cell_widget::ThumbnailIconRect(
            tile, Cu(6.0f), Cu(4.0f), Cu(16.0f));
        const int edge = icon.right - icon.left;
        const auto& entry = entries[index];
        const auto ownerKey = entry.folder ? reinterpret_cast<std::uintptr_t>(entry.folder)
            : reinterpret_cast<std::uintptr_t>(entry.desktop);
        const bool directory = entry.folder && entry.folder->isDirectory;
        const float iconOpacity = MemberIconOpacity();
        const auto drawIcon = [&](ID2D1DeviceContext* drawing) {
            if (privateContents)
            {
                app_->DrawPrivacyFaIcon(drawing, icon, directory, true, iconOpacity);
                return;
            }
            const auto& identity = entry.folder ? entry.folder->fullPath : entry.desktop->layoutKey;
            const HBITMAP bitmap = entry.folder ? entry.folder->iconBitmap : entry.desktop->iconBitmap;
            const bool thumbnail = entry.folder ? entry.folder->iconIsMediaThumbnail : entry.desktop->iconIsMediaThumbnail;
            const int sysIndex = entry.folder ? entry.folder->sysIconIndex : entry.desktop->sysIconIndex;
            const bool demo = entry.desktop && app_->ShouldUseDemoCollectionIdentity(entry.owner);
            if (demo)
                app_->DrawDemoCollectionIdentityIcon(drawing, *entry.owner, identity, icon, iconOpacity);
            else if (auto* custom = app_->GetSmallCustomIcon(drawing, identity, edge))
                app_->DrawIconBitmap(drawing, custom, icon, iconOpacity, ownerKey);
            else if (bitmap)
            {
                if (auto* image = app_->GetTargetIconBitmap(drawing, bitmap, identity, thumbnail))
                    app_->DrawIconBitmap(drawing, image, icon, iconOpacity, ownerKey);
                else app_->DrawPlaceholderIcon(drawing, sysIndex, icon, iconOpacity);
            }
            else app_->DrawPlaceholderIcon(drawing, sysIndex, icon, iconOpacity);
            if (!demo && app_->ShouldDrawShortcutArrow(
                    entry.folder ? entry.folder->isShortcut : entry.desktop->isShortcut,
                    entry.folder ? entry.folder->isApplicationShortcut : entry.desktop->isApplicationShortcut))
                app_->DrawShortcutArrowOverlay(drawing, icon, iconOpacity);
        };
        app_->DrawIconWithShadows(context, icon, app_->GetItemLayoutScale(tile),
            IsPopupHosted() ? app_->iconShadows_.PopupStrength() : app_->iconShadows_.WidgetStrength(), drawIcon);
    }
}

RECT WidgetContainer::GetCollapseButtonRect() const
{
    if (!UsesTopTitleBar()) return {};
    RECT bar = GetMoveHandleRect();
    const int size = Cu(22.0f * GetBarScale());
    const LONG y = bar.top + (bar.bottom - bar.top - size) / 2;
    return {bar.left, y, std::min<LONG>(bar.right, bar.left + size), y + size};
}

snowdesktop::PageItemVisualMetrics WidgetContainer::GetItemVisualMetrics() const
{
    return app_
        ? app_->GetItemVisualMetrics(GetLayoutFrameRect(), app_->ResolveItemTitleLines(data_, IsPopupHosted()))
        : Widget::GetItemVisualMetrics();
}

/**
 * @brief 获取内容区域矩形（去除当前标题栏区域）
 * @return 内容边界矩形
 */
RECT WidgetContainer::GetBodyRect() const
{
    if (popupFrameActive_) return hostedFrame_;
    // Large folders keep the complete frame: their bottom title (when the
    // inline grid does not own it) overlays the content edge on hover and must
    // not shrink the grid.
    if (IsLargeFolderMode() || (data_ && snowdesktop::storage_title_bar::IsTitlelessScroll(*data_)))
        return GetLayoutFrameRect();
    return StorageChromeLayout(*this,
        app_ ? app_->CurrentPersonalization().cornerRadius : 12.0f).body;
}

/**
 * @brief 获取标题栏移动区域
 * @return 移动操作栏边界矩形
 */
RECT WidgetContainer::GetMoveHandleRect() const
{
    // Geometry is also used by rename and preview layout. Hit testing decides ownership.
    return StorageChromeLayout(*this,
        app_ ? app_->CurrentPersonalization().cornerRadius : 12.0f).titleBar;
}

bool WidgetContainer::IsLargeFolderMode() const
{
    return data_ && data_->type == DesktopWidgetType::Collection &&
        !IsPopupHosted() &&
        snowdesktop::widget_item_layout::CollectionUsesFullFrame(
            data_->scrollContainerMode,
            data_->ViewSpan().columns, data_->ViewSpan().rows);
}

/**
 * @brief 获取右下角缩放手柄区域
 * @return 缩放手柄边界矩形
 */
RECT WidgetContainer::GetResizeHandleRect() const
{
    if (IsSingleCellIconMode())
        return snowdesktop::single_cell_widget::ArcBounds(
            snowdesktop::single_cell_widget::ResolveArc(GetSingleCellIconRect(), GetCellScale()), true);
    if (IsCollapsed()) return {};
    return StorageChromeLayout(*this,
        app_ ? app_->CurrentPersonalization().cornerRadius : 12.0f).resize;
}

LONG WidgetContainer::GetScrollContentBottom() const
{
    if (popupFrameActive_) return hostedFrame_.bottom;
    return StorageChromeLayout(*this,
        app_ ? app_->CurrentPersonalization().cornerRadius : 12.0f).contentBottom;
}

RECT WidgetContainer::GetScrollbarViewportRect() const
{
    RECT viewport = GetContentViewportRect();
    const auto* preview = app_ && popupFrameActive_ && app_->folderPreview_ &&
        this == app_->dockFolderPopupContainer_.get() && app_->folderPreview_->inlineTopTitleBar
        ? &*app_->folderPreview_ : nullptr;
    if (popupFrameActive_ && !preview)
    {
        RECT panel = hostedFrame_;
        if (app_ && !(app_->folderPreview_ && app_->folderPreview_->inlineBounds))
        {
            const auto metrics = app_->GetOpenCollectionPopupLayoutMetrics();
            panel.right += metrics.paddingX - snowdesktop::collection_popup_layout::ScaleDimension(
                snowdesktop::collection_popup_layout::kHostedBodyInsetCu, metrics.scale);
        }
        return snowdesktop::popup_scrollbar_layout::Viewport(panel, viewport);
    }
    if (preview || UsesTopTitleBar())
    {
        const RECT resize = preview ? preview->inlineResizeHandle : GetResizeHandleRect();
        viewport.bottom = std::max<LONG>(viewport.top,
            std::min(viewport.bottom, resize.top));
    }
    return viewport;
}

/**
 * @brief 获取标题文字显示区域
 * @return 标题边界矩形
 */
RECT WidgetContainer::GetTitleRect() const
{
    if (IsSingleCellIconMode() && app_)
        return app_->GetItemTextRect(IsPreviewRendering() ? GetFrameRect() : data_->bounds, data_->selected);
    RECT handle = GetMoveHandleRect();
    const float barScale = GetBarScale();
    const int reserved = snowdesktop::widget_chrome_rules::
        BottomBarTitleTrailingReserve(
            IsSingleCellPresentation() ? 0 : GetBottomBarButtonCount(),
            Cu(14.0f * barScale),
            Cu(4.0f * barScale),
            Cu(4.0f * barScale),
            GetTitleBarResizeReserve(),
            Cu(2.0f * barScale));
    if (UsesTopTitleBar())
        return snowdesktop::storage_title_bar::CenteredTitleRect(handle,
            Cu(26.0f * barScale), reserved, Cu(GetBarHeight() * 0.083f));
    // Mirror the resize dot's outside edge, including its rounded-corner inset.
    const RECT resize = GetResizeHandleRect();
    const LONG dotRight = resize.left + (resize.right - resize.left) / 2 +
        Cu(GetResizeBarHeight() * 0.333f) / 2;
    const RECT frame = GetLayoutFrameRect();
    const LONG left = std::min<LONG>(handle.right,
        std::max<LONG>(handle.left + Cu(2.0f * barScale),
            frame.left + frame.right - dotRight));
    LONG right = std::max<LONG>(left + 1, handle.right - reserved);
    const float bh = GetBarHeight();
    return { left, handle.top + Cu(bh * 0.083f), right, handle.bottom - Cu(bh * 0.083f) };
}

// ── Hit testing ───────────────────────────────────────────────

/**
 * @brief 判断点是否在缩放手柄区域内
 * @param pt 屏幕坐标点
 * @return 是否命中缩放手柄
 */
bool WidgetContainer::HitResizeHandle(POINT pt) const
{
    if (IsSingleCellIconMode())
    {
        if (!snowdesktop::single_cell_widget::HitArc(
                snowdesktop::single_cell_widget::ResolveArc(GetSingleCellIconRect(), GetCellScale()), pt))
            return false;
    }
    else
    {
        const RECT bounds = GetResizeHandleRect();
        if (!PtInRect(&bounds, pt)) return false;
    }
    return !app_ || !data_ || !snowdesktop::lua_stack::PositionLocked(app_->widgets_, *data_);
}

/**
 * @brief 组件级命中测试（缩放手柄 > 移动操作栏 > 内容区）
 * @param pt 屏幕坐标点
 * @return 命中的组件区域类型
 */
std::vector<WidgetControlRegion> WidgetContainer::GetControlRegions() const
{
    std::vector<WidgetControlRegion> regions;
    CollectControlRegions(regions);
    return regions;
}

bool WidgetContainer::DrawAnchoredTooltip(ID2D1DeviceContext* context, const std::wstring& text,
    RECT anchor, RECT frame, snowdesktop::InlineTooltipBackdrop& backdrop) const
{
    if (!app_ || !context || text.empty() || IsRectEmptyRect(anchor) || !app_->dwriteFactory_) return false;
    const auto* page = app_->GridPageFromPoint({anchor.left, anchor.top});
    const float scale = page ? static_cast<float>(page->dpiX) / 96.f : 1.f;
    ComPtr<IDWriteTextFormat> format;
    if (FAILED(snowdesktop::CreateNativeTooltipTextFormat(app_->dwriteFactory_.Get(), &format, scale, false))) return false;
    snowdesktop::NativeTooltipTextLayout measured;
    snowdesktop::NativeTooltipLayoutOptions options;
    options.scale = scale;
    options.centered = true;
    if (FAILED(snowdesktop::MeasureNativeTooltip(app_->dwriteFactory_.Get(), format.Get(), {}, text,
        std::max(1.f, std::min(280.f * scale, static_cast<float>(frame.right - frame.left) - 8.f * scale)),
        std::max(1.f, std::min(96.f * scale, static_cast<float>(frame.bottom - frame.top) - 8.f * scale)),
        measured, options))) return false;
    const RECT bounds = snowdesktop::collection_titleless_rules::ResolveTooltipBounds(anchor, frame,
        static_cast<int>(std::ceil(measured.width)), static_cast<int>(std::ceil(measured.height)),
        static_cast<int>(2.f * scale), static_cast<int>(4.f * scale));
    return app_->DrawInlineTooltip(context, bounds, measured, scale, backdrop);
}

void WidgetContainer::AddControlRegion(std::vector<WidgetControlRegion>& regions,
    std::wstring key, std::wstring name, RECT bounds, WidgetHit hit,
    std::string role, std::optional<bool> checked, bool selected) const
{
    RECT clipped{}; const auto frame = GetFrameRect();
    if (!IntersectRect(&clipped, &bounds, &frame)) return;
    const POINT center{clipped.left + (clipped.right - clipped.left) / 2,
        clipped.top + (clipped.bottom - clipped.top) / 2};
    // The same hit-test used for real input is the final authority, including
    // collapsed/hosted modes and controls occluded by other widget chrome.
    if (HitTestWidget(center) != hit) return;
    regions.push_back({std::move(key), std::move(name), clipped, hit, std::move(role), checked, selected});
}

void WidgetContainer::CollectControlRegions(std::vector<WidgetControlRegion>& regions) const
{
    AddControlRegion(regions, L"collapse", L"Collapse or expand", GetCollapseButtonRect(), WidgetHit::CollapseToggleBtn);
    if (app_ && data_ && snowdesktop::lua_stack::PositionLocked(app_->widgets_, *data_)) return;
    AddControlRegion(regions, L"move", L"Move widget", GetTitleRect(), WidgetHit::MoveHandle);
    AddControlRegion(regions, L"resize", L"Resize widget", GetResizeHandleRect(), WidgetHit::ResizeHandle);
}

void ScrollingItemWidget::CollectControlRegions(std::vector<WidgetControlRegion>& regions) const
{
    WidgetContainer::CollectControlRegions(regions);
    AddControlRegion(regions, L"search", L"Search", GetSearchBoxRect(), WidgetHit::SearchBox, "edit");
    const auto header = GetDetailsHeaderRectFromViewport(GetContentViewportRect());
    if (IsRectEmpty(&header)) return;
    const auto columns = GetDetailsColumns(header.right - header.left);
    LONG left = header.left;
    const auto column = [&](const wchar_t* key, const char* label, int width, WidgetHit hit, WidgetHit divider) {
        RECT bounds{left, header.top, left + width, header.bottom}; left += width;
        if (width <= 0) return;
        AddControlRegion(regions, std::wstring(L"header/") + key, _LW(label), bounds, hit, "columnheader");
        if (divider != WidgetHit::None)
        {
            RECT edge{bounds.left - Cu(4.f), header.top, bounds.left + Cu(4.f) + 1, header.bottom};
            AddControlRegion(regions, std::wstring(L"divider/") + key, _LW(label), edge, divider, "separator");
        }
    };
    column(L"name", "widget.details.name", columns.nameWidth, WidgetHit::DetailsNameHeader, WidgetHit::None);
    if (columns.showModified) column(L"modified", "widget.details.modified", columns.modifiedWidth, WidgetHit::DetailsModifiedHeader, WidgetHit::DetailsModifiedDivider);
    if (columns.showType) column(L"type", "widget.details.type", columns.typeWidth, WidgetHit::DetailsTypeHeader, WidgetHit::DetailsTypeDivider);
    if (columns.showSize) column(L"size", "widget.details.size", columns.sizeWidth, WidgetHit::DetailsSizeHeader, WidgetHit::DetailsSizeDivider);
}

WidgetHit WidgetContainer::HitTestWidget(POINT pt) const
{
    if (app_ && app_->gameMode_.active && (!IsPopupHosted() || IsSingleCellDesktopPoint(pt)))
        return WidgetHit::None;
    if (IsPopupHosted() && IsSingleCellDesktopPoint(pt))
    {
        auto* self = const_cast<WidgetContainer*>(this);
        ScopedDesktopFrame desktop(self->hostedFrameActive_, self->popupFrameActive_);
        return self->HitTestWidget(pt);
    }
    RECT frame = GetFrameRect();
    if (IsRectEmpty(&frame)) return WidgetHit::None;
    if (IsSingleCellIconMode())
    {
        if (HitResizeHandle(pt)) return WidgetHit::ResizeHandle;
        const RECT icon = GetSingleCellIconRect();
        if (PtInRect(&icon, pt)) return WidgetHit::CollectionOpenBtn;
        const RECT title = GetTitleRect();
        return PtInRect(&frame, pt) || PtInRect(&title, pt)
            ? WidgetHit::IconTitle : WidgetHit::None;
    }

    if (!PtInRect(&frame, pt)) return WidgetHit::None;

    if (IsPopupHosted()) return WidgetHit::Content;

    if (HitResizeHandle(pt)) return WidgetHit::ResizeHandle;

    RECT collapse = GetCollapseButtonRect();
    if (PtInRect(&collapse, pt)) return WidgetHit::CollapseToggleBtn;

    RECT move = GetMoveHandleRect();
    // The inset is padding for the title, not a second strip of file cells.
    // Resize already won above. Keep the hidden/locked title policies below.
    if (pt.y >= move.top && IsLargeFolderMode() && data_->showTitle &&
        !UsesTopTitleBar() && !HidesBottomBarTitle())
        move = {frame.left, move.top, frame.right, frame.bottom};
    if (PtInRect(&move, pt))
    {
        if (app_ && data_ && snowdesktop::lua_stack::PositionLocked(app_->widgets_, *data_))
        {
            const auto& preview = app_->folderPreview_;
            const bool inlinePreview = preview && preview->inlineBounds && preview->hostWidgetId == data_->id;
            if (!inlinePreview && (!HasPersistentStorageBar(*data_) ||
                HidesBottomBarTitle() || (IsLargeFolderMode() && !data_->showTitle)))
                return WidgetHit::Content;
        }
        return WidgetHit::MoveHandle;
    }

    if (IsSingleCellPresentation()) return WidgetHit::CollectionOpenBtn;

    return IsCollapsed() ? WidgetHit::MoveHandle : WidgetHit::Content;
}

// ── Container drag virtuals ──────────────────────────────────────

/**
 * @brief 拖放命中测试 - 遍历插槽检查点坐标
 * @param pt 屏幕坐标点
 * @param outSlot [out] 命中的插槽指针
 * @return 命中区域类型
 */
HitRegion WidgetContainer::HitTestDragInDesktopFrame(POINT pt, Slot*& slot)
{
    ScopedDesktopFrame desktop(hostedFrameActive_, popupFrameActive_);
    return HitTestDrag(pt, slot);
}

HitRegion WidgetContainer::HitTestDrag(POINT pt, Slot*& outSlot)
{
    if (app_ && app_->gameMode_.active && (!IsPopupHosted() || IsSingleCellDesktopPoint(pt)))
    {
        outSlot = nullptr;
        return HitRegion::None;
    }
    if (IsPopupHosted() && IsSingleCellDesktopPoint(pt))
        return HitTestDragInDesktopFrame(pt, outSlot);
    outSlot = nullptr;
    if (data_ && app_ && app_->dragSession_.IsActive() &&
        snowdesktop::widget_pair_drag::IsCapturedDesktopIcon(
            app_->dragSession_.SourceList(), *data_))
        return HitRegion::None;
    RECT frame = GetFrameRect();
    if (!PtInRect(&frame, pt)) return HitRegion::None;

    if (IsSingleCellPresentation()) return HitRegion::SortAfter;
    HitRegion searchRegion{};
    if (auto* search = dynamic_cast<ScrollingItemWidget*>(this);
        search && search->HitTestSearchDrop(pt, outSlot, searchRegion)) return searchRegion;

    auto& slots = GetSlots();
    const bool verticalBar =
        GetInsertionStyle() == BarStyle::VBar;
    for (size_t i = 0; i < slots.size(); ++i)
    {
        HitRegion region = slots[i]->HitTest(pt);
        if (region != HitRegion::None)
        {
            outSlot = slots[i].get();
            if (region == HitRegion::Handoff)
            {
                Item* item = outSlot->GetItem();
                if (item && item->IsSelected())
                {
                    RECT r = outSlot->GetBounds();
                    region = verticalBar
                        ? (pt.x < r.left + (r.right - r.left) / 2
                            ? HitRegion::SortBefore
                            : HitRegion::SortAfter)
                        : (pt.y < r.top + (r.bottom - r.top) / 2
                            ? HitRegion::SortBefore
                            : HitRegion::SortAfter);
                }
            }

            // Canonicalize the trailing half of an item to the leading half
            // of its adjacent item. Together with the explicit gap hit below,
            // all three pointer zones resolve to one insertion index and one
            // indicator boundary.
            if (region == HitRegion::SortAfter && i + 1 < slots.size() &&
                snowdesktop::widget_item_layout::SharesInsertionBoundary(
                    slots[i]->GetBounds(), slots[i + 1]->GetBounds(),
                    verticalBar))
            {
                outSlot = slots[i + 1].get();
                return HitRegion::SortBefore;
            }
            return region;
        }
    }

    // Gaps are first-class insertion targets. Map the complete gap to the
    // following slot so it shares the same result as both neighboring halves.
    if (slots.size() >= 2)
    {
        for (size_t i = 0; i + 1 < slots.size(); ++i)
        {
            RECT upper = slots[i]->GetBounds();
            RECT lower = slots[i + 1]->GetBounds();
            if (snowdesktop::widget_item_layout::PointInInsertionGap(
                    upper, lower, pt, verticalBar))
            {
                outSlot = slots[i + 1].get();
                return HitRegion::SortBefore;
            }
        }
    }

    // Padding and distant blank space still need an actual drawable target.
    // Compare against visible insertion edges using the same gap midpoint as
    // DrawDropPreview; never promote blank space into an icon handoff.
    const RECT viewport = GetContentViewportRect();
    if (pt.y >= viewport.top && pt.y < viewport.bottom)
    {
        auto bestDistance = std::numeric_limits<long long>::max();
        HitRegion nearestRegion = HitRegion::SortAfter;
        for (size_t i = 0; i < slots.size(); ++i)
        {
            const RECT bounds = slots[i]->GetBounds();
            RECT visible{};
            if (!IntersectRect(&visible, &bounds, &viewport)) continue;
            for (bool after : {false, true})
            {
                float pad = 0.0f;
                if (after && i + 1 < slots.size())
                    pad = snowdesktop::widget_item_layout::InsertionBoundaryPad(
                        bounds, slots[i + 1]->GetBounds(), verticalBar);
                else if (!after && i > 0)
                    pad = snowdesktop::widget_item_layout::InsertionBoundaryPad(
                        slots[i - 1]->GetBounds(), bounds, verticalBar);
                const auto distance = snowdesktop::popup_drag_rules::InsertionEdgeDistanceSquared(
                    bounds, visible, pt, !verticalBar, after, static_cast<long>(std::ceil(pad)));
                if (distance >= bestDistance) continue;
                bestDistance = distance;
                outSlot = slots[i].get();
                nearestRegion = outSlot->IsEmpty() ? HitRegion::Empty
                    : after ? HitRegion::SortAfter : HitRegion::SortBefore;
                if (nearestRegion == HitRegion::SortAfter && i + 1 < slots.size() &&
                    snowdesktop::widget_item_layout::SharesInsertionBoundary(
                        bounds, slots[i + 1]->GetBounds(), verticalBar))
                {
                    outSlot = slots[i + 1].get();
                    nearestRegion = outSlot->IsEmpty() ? HitRegion::Empty : HitRegion::SortBefore;
                }
            }
        }
        if (outSlot) return nearestRegion;
    }

    // Chrome and containers without visible items retain container append.
    return HitRegion::SortAfter;
}

/**
 * @brief 获取拖放提示文本
 * @param slot 目标插槽
 * @param region 命中区域类型
 * @param sourceItems 拖拽源项目列表
 * @param origin 源容器
 * @param mods 键盘修饰键
 * @return 提示字符串
 */
std::wstring WidgetContainer::GetDragHint(Slot* slot, HitRegion region,
    const std::vector<Item*>& sourceItems, Container* origin, int mods) const
{
    if (region == HitRegion::None ||
        region == HitRegion::Blocked)
        return L"";
    DropAction action = DropActionFromMods(mods, sourceItems.empty() ? DropAction::Copy : DropAction::Move);
    if (data_ && data_->type == DesktopWidgetType::FileCategories)
    {
        auto isShortcutPath = [](const std::wstring& path) {
            return _wcsicmp(PathFindExtensionW(path.c_str()), L".lnk") == 0;
        };

        bool sourceHasShortcut = sourceItems.empty() && app_ &&
            app_->dragDropController_.IsExternalDragActive() &&
            app_->dragDropController_.ExternalSummary().hasShortcut;
        bool sourceHasNamespaceProgram = false;
        for (auto* item : sourceItems)
        {
            if (!item) continue;
            const DesktopItem* desktopItem = nullptr;
            if (auto* icon = dynamic_cast<DesktopIcon*>(item))
                desktopItem = icon->GetDesktopItem();
            else if (app_)
            {
                size_t index = static_cast<size_t>(-1);
                if (auto* dockItem = dynamic_cast<DockEntryItem*>(item);
                    dockItem && dockItem->GetEntryType() == DockEntryType::DesktopItem)
                    index = app_->FindItemIndexByKey(dockItem->GetReference());
                else if (auto* frequent = dynamic_cast<DockFrequentItem*>(item))
                    index = frequent->GetItemIndex();
                if (index < app_->GetDesktopItems().size())
                    desktopItem = &app_->GetDesktopItems()[index];
            }
            if (desktopItem && snowdesktop::category_collection_rules::
                    IsDesktopNamespaceProgram(*desktopItem))
                sourceHasNamespaceProgram = true;
            std::wstring path = item->GetPath();
            if (!path.empty() && isShortcutPath(path))
            {
                sourceHasShortcut = true;
                break;
            }
        }

        if (app_ && !app_->GetCategorySettings().collectProgramsEnabled &&
            (sourceHasNamespaceProgram || sourceHasShortcut || action == DropAction::Link))
            return _LW("app.settings.collect_programs_confirm_title");

        if (data_->dateHeaders &&
            origin == this && (region == HitRegion::SortBefore || region == HitRegion::SortAfter))
            return _LW("widget.desktop.sort_after_date");
    }

    auto actionText = [&]() -> std::wstring {
        switch (action)
        {
        case DropAction::Copy:
            return _LW("widget.base.copy_label");
        case DropAction::Link:
            return _LW("widget.base.create_shortcut");
        case DropAction::Move:
        default:
            return _LW("widget.base.move");
        }
    };

    if (data_ && data_->dateHeaders &&
        (region == HitRegion::SortBefore || region == HitRegion::SortAfter))
        return _LFW("widget.base.release_move_here", actionText());
    if (region == HitRegion::SortBefore || region == HitRegion::SortAfter)
    {
        if (origin == this && action == DropAction::Move)
            return _LW("widget.base.release_reorder");
        return _LFW("widget.base.release_insert", actionText());
    }
    if (region == HitRegion::Empty)
        return _LFW("widget.base.release_move_here", actionText());
    if (slot)
        return slot->GetDropHint(region, sourceItems);
    return _LFW("widget.base.release_move_here", actionText());
}

/**
 * @brief 绘制拖放预览指示器
 * @param ctx D2D 设备上下文
 * @param slot 目标插槽
 * @param region 命中区域类型
 */
void WidgetContainer::DrawDropPreview(ID2D1DeviceContext* ctx, Slot* slot, HitRegion region)
{
    if (app_ && IsPopupHosted() && IsSingleCellDesktopPoint(app_->lastMousePoint_))
    {
        ScopedDesktopFrame desktop(hostedFrameActive_, popupFrameActive_);
        DrawDropPreview(ctx, slot, region);
        return;
    }
    if (!slot || !ctx) return;
    slot->DrawDropIndicator(ctx, region, GetDropInsertionPad(slot, region));
}

bool WidgetContainer::DrawDateGroupDropPreview(ID2D1DeviceContext* ctx, Slot* slot,
    HitRegion region, const RECT* popupContent)
{
    if (region != HitRegion::SortBefore && region != HitRegion::SortAfter && region != HitRegion::Empty)
        return false;
    const auto* content = GetContentViewData();
    if (!content || !content->dateHeaders) return false;
    if (slot && slot->GetFeedbackIdentity().role == SlotFeedbackRole::FileGroupSourceTab)
        return false;
    if (data_ && data_->type == DesktopWidgetType::FileGroup && app_)
    {
        const auto& sources = app_->dragSession_.SourceList();
        if (sources.UsesFileGroupSourceInsertion() || snowdesktop::desktop_widget_icon_drop::HasGroupMembers(
            sources, data_->type, DropActionToMods(app_->dragSession_.Action()))) return false;
    }
    // Keep the real hit slot for drop routing. Only the date determines the visible row.
    const RECT bounds = popupContent ? *popupContent : GetContentViewportRect();
    if (!IsRectEmpty(&bounds))
        Slot(this, bounds, 0).DrawDropIndicator(ctx, HitRegion::Empty);
    return true;
}

float WidgetContainer::GetDropInsertionPad(Slot* slot, HitRegion region)
{
    if (!slot || (region != HitRegion::SortBefore && region != HitRegion::SortAfter))
        return 0.f;
    const bool verticalBar =
        GetInsertionStyle() == BarStyle::VBar;
    const auto& slots = GetSlots();
    for (size_t i = 0; i < slots.size(); ++i)
    {
        if (slots[i].get() != slot) continue;
        if (region == HitRegion::SortBefore && i > 0)
        {
            return snowdesktop::widget_item_layout::
                InsertionBoundaryPad(
                    slots[i - 1]->GetBounds(),
                    slots[i]->GetBounds(), verticalBar);
        }
        else if (region == HitRegion::SortAfter && i + 1 < slots.size())
        {
            return snowdesktop::widget_item_layout::
                InsertionBoundaryPad(
                    slots[i]->GetBounds(),
                    slots[i + 1]->GetBounds(), verticalBar);
        }
        break;
    }
    return 0.f;
}

DropReceipt WidgetContainer::OnItemsDropped(const ItemDrop& drop)
{
    if (!app_ || !data_ || !drop.Allows(drop.preview.action)) return {};
    DesktopApp* app = app_;
    const auto& childId = drop.preview.activateChildId;
    const auto groupId = childId.empty() ? std::wstring{} : data_->id;
    const auto receipt = DropReceipt::Submitted(app->ExecuteDropPipeline(drop.sources, drop.preview), drop.preview.action);
    if (!receipt.action || childId.empty()) return receipt;

    // Submission may rebuild every container. Resolve the group again by ID.
    const auto index = app->FindWidgetIndexById(groupId);
    if (index >= app->widgets_.size()) return receipt;
    auto& group = app->widgets_[index];
    if (std::find(group.childWidgetIds.begin(), group.childWidgetIds.end(), childId) == group.childWidgetIds.end())
        return receipt;
    group.activeCategoryId = childId;
    for (const auto& container : app->containers_)
        if (auto* view = dynamic_cast<WidgetContainer*>(container.get()); view && view->GetWidgetData() == &group)
            view->InvalidateActiveDropChild();
    app->RequestLayoutSave();
    InvalidateRect(app->hwnd_, nullptr, FALSE);
    return receipt;
}

WidgetMemberDestination WidgetContainer::ResolveMemberDestination(Slot* slot, HitRegion region, POINT)
{
    return {this, data_, GetDropInsertIndex(slot, region), {}};
}

size_t WidgetContainer::GroupDropInsertIndex(Slot* slot, HitRegion region, POINT point) const
{
    if (DropTabAt(point).empty() && !snowdesktop::group_tab_drag_preview::IsTabInsertion(slot, region))
        return data_ ? data_->childWidgetIds.size() : 0;
    return GetDropInsertIndex(slot, region);
}

/**
 * @brief 计算拖放插入索引位置
 * @param targetSlot 目标插槽
 * @param region 命中区域（决定插入前/后）
 * @return 插入位置的索引
 */
size_t WidgetContainer::GetDropInsertIndex(Slot* slot, HitRegion region) const
{
    const auto* model = GetContentViewData();
    if (!model) return 0;
    const auto members = FilteredDropMembers(*model);
    if (!slot) return members.ModelCount();
    return members.ModelBoundary(slot->GetIndex() + (region == HitRegion::SortAfter ? 1u : 0u));
}

// ── ScrollingItemWidget shared helpers ─────────────────────────

/**
 * @brief 判断是否使用单列（列表）模式
 * @return 列表模式返回 true，网格模式返回 false
 */
bool ScrollingItemWidget::SingleColumn() const
{
    const auto* view = GetContentViewData();
    return view && view->listMode;
}

/**
 * @brief 获取当前滚动偏移量（自动限制在有效范围内）
 * @return 非负滚动偏移值
 */
int ScrollingItemWidget::GetScrollOffset() const
{
    EnsureFolderSearch();
    if (folderSearch_ && !searchText_.empty()) return GetFolderSearchScrollOffset();
    const auto* model = GetContentScrollModel();
    return model ? std::clamp(model->scrollOffset, 0, GetMaxScrollOffset()) : 0;
}

void ScrollingItemWidget::SetContentScrollOffset(int offset)
{
    if (SetFolderSearchScrollOffset(offset)) return;
    if (auto* model = GetContentScrollModel()) model->scrollOffset = offset;
}

/**
 * @brief 获取插入指示条样式
 * @return 列表模式使用水平条(HBar)，网格模式使用竖直条(VBar)
 */
BarStyle ScrollingItemWidget::GetInsertionStyle() const
{
    const auto* view = GetContentViewData();
    return view && view->listMode && snowdesktop::list_detail_rules::ListColumns(*view) == 1
        ? BarStyle::HBar : BarStyle::VBar;
}

void WidgetContainer::SetHostedFrame(const RECT* frame)
{
    if (hostedFrameActive_ == (frame != nullptr) &&
        (!frame || EqualRect(&hostedFrame_, frame))) return;
    hostedFrameActive_ = frame != nullptr;
    hostedFrame_ = frame ? *frame : RECT{};
    InvalidateSlots();
}

void WidgetContainer::SetPopupFrame(const RECT* frame)
{
    const float scale = frame && app_
        ? app_->GetOpenCollectionPopupLayoutMetrics().scale : 1.0f;
    const bool changed = popupFrameActive_ != (frame != nullptr) ||
        popupFrameScale_ != scale;
    SetHostedFrame(frame);
    popupFrameActive_ = frame != nullptr;
    popupFrameScale_ = scale;
    if (changed) InvalidateSlots();
}

float WidgetContainer::GetCellScale() const
{
    // A popup projects the original component onto another page. Keep its
    // render/input scale with that projection, without changing saved layout.
    return popupFrameActive_ ? popupFrameScale_ : Widget::GetCellScale();
}

RECT ScrollingItemWidget::GetCategorizedSearchBoxRect(
    bool visible) const
{
    if (categorizedSearchVisibilityOverrideActive_)
        visible = categorizedSearchVisible_;
    if (!visible) return {};
    if (IsPopupHosted())
    {
        namespace layout = snowdesktop::collection_popup_layout;
        RECT row = layout::ResolveHostedContentRect(GetBodyRect(), GetCellScale());
        const int height = Cu(GetCategorizedSearchBoxHeight());
        const bool groupTabs = data_ && IsGroupWidgetType(data_->type) && !data_->childWidgetIds.empty() &&
            (data_->type != DesktopWidgetType::FileGroup ||
                snowdesktop::collection_group_rules::ShouldShowFileGroupSourceTabs(data_->showSearchBox, searchText_.empty()));
        if (groupTabs || categorizedTabRowOffset_ > 0) row.top += height + Cu(layout::kControlGapCu);
        row.bottom = std::min<LONG>(row.bottom, row.top + height);
        return IsRectEmpty(&row) ? RECT{} : row;
    }
    RECT body = snowdesktop::storage_title_bar::InsetContent(
        GetBodyRect(), UsesTopTitleBar(), Cu(10.0f), Cu(12.0f), Cu(4.0f));
    if ((data_ && IsGroupWidgetType(data_->type) && !data_->childWidgetIds.empty()) ||
        categorizedTabRowOffset_ > 0)
        body.top += Cu(GetCategorizedTabRowPitch());
    if (IsRectEmptyRect(body)) return {};
    // Tab segments also inset their visible outline by 2 CU. Keep the search
    // outline aligned with those segments in both desktop and popup frames.
    InflateRect(&body, -Cu(2.0f), 0);
    if (IsRectEmptyRect(body)) return {};
    const LONG bottom = std::min<LONG>(
        body.bottom, body.top + Cu(GetCategorizedSearchBoxHeight()));
    return bottom > body.top
        ? MakeRect(
            body.left, body.top,
            body.right, bottom)
        : RECT{};
}

RECT ScrollingItemWidget::GetCategorizedTabsRect(
    bool visible, const RECT* preceding, bool useCategoryVisibility) const
{
    if (useCategoryVisibility && categorizedTabsVisibilityOverrideActive_)
        visible = categorizedTabsVisible_;
    if (!visible) return {};
    if (IsPopupHosted())
    {
        namespace layout = snowdesktop::collection_popup_layout;
        RECT row = layout::ResolveHostedContentRect(GetBodyRect(), GetCellScale());
        const int outlineInset = Cu(layout::kTabSegmentInsetCu);
        const int height = Cu(GetCategorizedSearchBoxHeight());
        const int gap = Cu(layout::kControlGapCu);
        const RECT search = preceding ? *preceding
            : data_ && IsGroupWidgetType(data_->type) ? RECT{} : GetSearchBoxRect();
        const LONG top = IsRectEmptyRect(search)
            ? row.top + categorizedTabRowOffset_ * (height + gap) : search.bottom + gap;
        // Segment painters trim 2 CU on each edge. Give the raw tab strip
        // that allowance so its visible outline matches the search row.
        row.left -= outlineInset;
        row.right += outlineInset;
        row.top = top - outlineInset;
        row.bottom = std::min<LONG>(row.bottom + outlineInset, top + height + outlineInset);
        return IsRectEmpty(&row) ? RECT{} : row;
    }
    RECT body = snowdesktop::storage_title_bar::InsetContent(
        GetBodyRect(), UsesTopTitleBar(), Cu(10.0f), Cu(8.0f), Cu(4.0f));
    if (IsRectEmptyRect(body)) return {};
    const bool groupTabs = data_ && IsGroupWidgetType(data_->type);
    const RECT search = preceding ? *preceding : groupTabs ? RECT{} : GetSearchBoxRect();
    LONG top = IsRectEmptyRect(search)
        ? body.top
        : search.bottom + Cu(5.0f);
    if (IsRectEmptyRect(search))
        top += categorizedTabRowOffset_ * Cu(GetCategorizedTabRowPitch());
    const LONG bottom = std::min<LONG>(
        body.bottom, top + Cu(GetCategorizedTabHeight()));
    return bottom > top
        ? MakeRect(body.left, top, body.right, bottom)
        : RECT{};
}

void ScrollingItemWidget::SetCategorizedHostOptions(
    int tabRowOffset,
    bool searchVisibilityOverrideActive,
    bool searchVisible,
    bool tabsVisibilityOverrideActive,
    bool tabsVisible,
    bool searchAllCategories)
{
    categorizedTabRowOffset_ = std::max(0, tabRowOffset);
    categorizedSearchVisibilityOverrideActive_ =
        searchVisibilityOverrideActive;
    categorizedSearchVisible_ = searchVisible;
    categorizedTabsVisibilityOverrideActive_ =
        tabsVisibilityOverrideActive;
    categorizedTabsVisible_ = tabsVisible;
    categorizedSearchAllCategories_ = searchAllCategories;
    InvalidateSlots();
}

void ScrollingItemWidget::ClearCategorizedHostOptions()
{
    categorizedTabRowOffset_ = 0;
    categorizedSearchVisibilityOverrideActive_ = false;
    categorizedSearchVisible_ = false;
    categorizedTabsVisibilityOverrideActive_ = false;
    categorizedTabsVisible_ = false;
    categorizedSearchAllCategories_ = false;
    InvalidateSlots();
}

float ScrollingItemWidget::
    GetCategorizedTabHeight() const
{
    return app_
        ? app_->GetCategorizedWidgetTabHeight()
        : 34.0f;
}

float ScrollingItemWidget::
    GetCategorizedTabFontSize() const
{
    return snowdesktop::collection_group_rules::
        ResolveCategorizedControlMetrics(
            GetCategorizedTabHeight()).fontSizeCu;
}

float ScrollingItemWidget::
    GetCategorizedTabRowPitch() const
{
    if (IsPopupHosted())
        return GetCategorizedSearchBoxHeight() + snowdesktop::collection_popup_layout::kControlGapCu;
    return snowdesktop::collection_group_rules::
        ResolveCategorizedControlMetrics(
            GetCategorizedTabHeight()).rowPitchCu;
}

float ScrollingItemWidget::
    GetCategorizedSearchBoxHeight() const
{
    return snowdesktop::collection_group_rules::
        ResolveCategorizedControlMetrics(
            GetCategorizedTabHeight()).searchBoxHeightCu;
}

bool ScrollingItemWidget::
    ShowCategoryTabItemCounts() const
{
    if (app_)
        return app_->CurrentPersonalization().showCategoryTabCounts;
    return true;
}

bool ScrollingItemWidget::ShowGroupTabItemCounts() const
{
    return app_ && app_->CurrentPersonalization().showGroupTabCounts;
}

std::vector<int>
ScrollingItemWidget::BuildCategorizedTabWidths(
    const std::vector<std::wstring>& labels,
    int availableWidth) const
{
    std::vector<int> widths;
    widths.reserve(labels.size());
    IDWriteTextFormat* format =
        GetCuTextFormat(
            GetCategorizedTabFontSize(),
            true, true);
    IDWriteFactory* dwrite =
        app_ ? app_->GetDWriteFactory() : nullptr;
    for (const auto& label : labels)
    {
        int measured = 0;
        if (dwrite && format && !label.empty())
        {
            Microsoft::WRL::ComPtr<
                IDWriteTextLayout> layout;
            if (SUCCEEDED(dwrite->CreateTextLayout(
                    label.c_str(),
                    static_cast<UINT32>(label.size()),
                    format, 4096.0f, FontCu(24.0f),
                    &layout)) &&
                layout)
            {
                DWRITE_TEXT_METRICS metrics{};
                if (SUCCEEDED(
                        layout->GetMetrics(&metrics)))
                    measured = static_cast<int>(
                        std::max(
                            metrics.width,
                            metrics.
                                widthIncludingTrailingWhitespace) +
                        1.0f);
            }
        }
        if (measured <= 0)
            measured =
                static_cast<int>(label.size()) *
                Cu(8.0f);
        const int width = std::max(
            Cu(76.0f), measured + Cu(24.0f));
        widths.push_back(width);
    }

    return snowdesktop::collection_group_rules::
        DistributeWidthsToFill(
            std::move(widths), availableWidth);
}

void ScrollingItemWidget::DrawCategorizedTab(
    ID2D1DeviceContext* context,
    RECT visibleTabRect,
    RECT layoutTabRect,
    const std::wstring& label,
    bool active,
    bool hovered,
    bool keyboardSelected) const
{
    if (!context || !app_ ||
        IsRectEmptyRect(visibleTabRect) ||
        IsRectEmptyRect(layoutTabRect))
        return;
    const bool light = UsesLightContentTheme();
    app_->DrawD2DRoundedRectangle(
        context, layoutTabRect,
        static_cast<float>(Cu(8.0f)),
        active
            ? (light
                ? D2D1::ColorF(
                    0.0f, 0.0f, 0.0f, 0.12f)
                : D2D1::ColorF(
                    1.0f, 1.0f, 1.0f, 0.22f))
            : (hovered
                ? (light
                    ? D2D1::ColorF(
                        0.0f, 0.0f, 0.0f, 0.08f)
                    : D2D1::ColorF(
                        1.0f, 1.0f, 1.0f, 0.13f))
                : (light
                    ? D2D1::ColorF(
                        0.0f, 0.0f, 0.0f, 0.04f)
                    : D2D1::ColorF(
                        1.0f, 1.0f, 1.0f, 0.06f))),
        keyboardSelected
            ? D2D1::ColorF(
                0.39f, 0.66f, 1.0f, 0.90f)
            : active
            ? (light
                ? D2D1::ColorF(
                    0.0f, 0.0f, 0.0f, 0.52f)
                : D2D1::ColorF(
                    1.0f, 1.0f, 1.0f, 0.62f))
            : (light
                ? D2D1::ColorF(
                    0.0f, 0.0f, 0.0f, 0.14f)
                : D2D1::ColorF(
                    1.0f, 1.0f, 1.0f, 0.20f)),
        snowdesktop::widget_chrome_rules::
            CategorizedControlOutlineWidth(
                keyboardSelected));

    // Preserve the full tab geometry. The strip's opacity mask fades the
    // background, outline and text together without inventing a rounded end
    // or re-centering a partially visible label at the viewport boundary.
    RECT textRect = layoutTabRect;
    InflateRect(&textRect, -Cu(7.0f), 0);
    IDWriteTextFormat* tabFormat =
        GetCuTextFormat(
            GetCategorizedTabFontSize(),
            true, true);
    app_->DrawD2DText(
        context, label, textRect,
        tabFormat
            ? tabFormat
            : (app_->fileCategoryTabTextFormat_
                ? app_->fileCategoryTabTextFormat_.Get()
                : app_->listItemTextFormat_.Get()),
        light
            ? D2D1::ColorF(
                0.0f, 0.0f, 0.0f,
                active ? 0.88f : 0.74f)
            : D2D1::ColorF(
                1.0f, 1.0f, 1.0f,
                active ? 0.98f : 0.78f));
}

size_t ScrollingItemWidget::GetSearchSelectionStart() const
{
    return std::min(
        std::min(searchSelectionAnchor_, searchText_.size()),
        std::min(searchCursorPos_, searchText_.size()));
}

size_t ScrollingItemWidget::GetSearchSelectionEnd() const
{
    return std::max(
        std::min(searchSelectionAnchor_, searchText_.size()),
        std::min(searchCursorPos_, searchText_.size()));
}

bool ScrollingItemWidget::HasSearchSelection() const
{
    return GetSearchSelectionStart() != GetSearchSelectionEnd();
}

bool ScrollingItemWidget::EraseSearchSelection()
{
    if (!HasSearchSelection())
        return false;
    const size_t start = GetSearchSelectionStart();
    const size_t end = GetSearchSelectionEnd();
    searchText_.erase(start, end - start);
    searchCursorPos_ = start;
    searchSelectionAnchor_ = start;
    return true;
}

void ScrollingItemWidget::ReplaceSearchSelection(
    const std::wstring& text)
{
    ReplaceSearchRange(GetSearchSelectionStart(), GetSearchSelectionEnd(), text);
}

void ScrollingItemWidget::ReplaceSearchRange(
    size_t start, size_t end, std::wstring_view text)
{
    const snowdesktop::text_input::Snapshot before{searchText_, searchCursorPos_, searchSelectionAnchor_};
    searchText_.replace(start, end - start, text);
    searchCursorPos_ = start + text.size();
    searchSelectionAnchor_ = searchCursorPos_;
    FinishSearchEdit(before);
}

void ScrollingItemWidget::FinishSearchEdit(const snowdesktop::text_input::Snapshot& before)
{
    searchHistory_.Record(before, {searchText_, searchCursorPos_, searchSelectionAnchor_});
    if (searchText_.empty()) folderSearch_.reset();
    InvalidateSlots();
}

void ScrollingItemWidget::SetSearchText(
    const std::wstring& text)
{
    if (searchText_ == text) return;
    searchHistory_.Clear();
    searchText_ = text;
    searchCursorPos_ = searchText_.size();
    searchSelectionAnchor_ = searchCursorPos_;
    searchCompositionText_.clear();
    searchCompositionCursor_ = 0;
    if (searchText_.empty()) folderSearch_.reset();
    InvalidateSlots();
}

void ScrollingItemWidget::AppendSearchChar(wchar_t ch)
{
    if(!searchDuplicateImeResult_.empty()&&searchDuplicateImeResult_.front()==ch)
    {searchDuplicateImeResult_.erase(0,1);return;}
    searchDuplicateImeResult_.clear();
    if (ch >= 0xd800 && ch <= 0xdbff) { searchHighSurrogate_ = ch; return; }
    if (searchHighSurrogate_ && ch >= 0xdc00 && ch <= 0xdfff)
    {
        const wchar_t pair[]{searchHighSurrogate_, ch}; searchHighSurrogate_ = 0;
        ReplaceSearchSelection(std::wstring(pair, 2)); return;
    }
    searchHighSurrogate_ = 0;
    if (ch >= 0xdc00 && ch <= 0xdfff) return;
    searchCompositionText_.clear();
    searchCompositionCursor_ = 0;
    ReplaceSearchSelection(std::wstring(1, ch));
}

void ScrollingItemWidget::BackspaceSearchText(bool word)
{
    const snowdesktop::text_input::Snapshot before{searchText_, searchCursorPos_, searchSelectionAnchor_};
    searchCompositionText_.clear();
    searchCompositionCursor_ = 0;
    if(word&&!HasSearchSelection())searchSelectionAnchor_=snowdesktop::text_input::WordBoundary(searchText_,searchCursorPos_,false);
    if (!EraseSearchSelection() && searchCursorPos_ > 0)
    {
        const auto start = snowdesktop::text_input::PreviousBoundary(searchText_, searchCursorPos_);
        searchText_.erase(start, searchCursorPos_ - start);
        searchCursorPos_ = start;
        searchSelectionAnchor_ = searchCursorPos_;
    }
    searchHistory_.Record(before, {searchText_, searchCursorPos_, searchSelectionAnchor_});
    if (searchText_.empty()) folderSearch_.reset();
    InvalidateSlots();
}

void ScrollingItemWidget::DeleteSearchText(bool word)
{
    const snowdesktop::text_input::Snapshot before{searchText_, searchCursorPos_, searchSelectionAnchor_};
    searchCompositionText_.clear();
    searchCompositionCursor_ = 0;
    if(word&&!HasSearchSelection())searchSelectionAnchor_=snowdesktop::text_input::WordBoundary(searchText_,searchCursorPos_,true);
    if (!EraseSearchSelection() &&
        searchCursorPos_ < searchText_.size())
    {
        searchText_.erase(searchCursorPos_, snowdesktop::text_input::NextBoundary(searchText_, searchCursorPos_) - searchCursorPos_);
        searchSelectionAnchor_ = searchCursorPos_;
    }
    searchHistory_.Record(before, {searchText_, searchCursorPos_, searchSelectionAnchor_});
    if (searchText_.empty()) folderSearch_.reset();
    InvalidateSlots();
}

void ScrollingItemWidget::ClearSearchText()
{
    searchHistory_.Clear();
    searchText_.clear();
    searchCursorPos_ = 0;
    SetSearchFocused(false);
    if (searchText_.empty()) folderSearch_.reset();
    InvalidateSlots();
}

void ScrollingItemWidget::SetSearchFocused(bool focused)
{
    if (focused && !searchFocused_)
    {
        searchCursorPos_ = searchText_.size();
        searchSelectionAnchor_ = searchCursorPos_;
    }
    searchFocused_ = focused;
    if (!focused)
    {
        searchDuplicateImeResult_.clear();
        searchHighSurrogate_ = 0;
        searchSelectionAnchor_ = searchCursorPos_;
        EndSearchPointerSelection();
        CancelSearchComposition();
    }
}

void ScrollingItemWidget::SetSearchCursorPosition(
    size_t position)
{
    searchCursorPos_ = snowdesktop::text_input::SnapBoundary(searchText_,position);
    searchSelectionAnchor_ = searchCursorPos_;
}

void ScrollingItemWidget::SetSearchEditingState(
    bool focused,
    size_t cursor,
    size_t selectionAnchor,
    const std::wstring& compositionText,
    size_t compositionCursor)
{
    searchFocused_ = focused;
    searchCursorPos_ = std::min(cursor, searchText_.size());
    searchSelectionAnchor_ =
        std::min(selectionAnchor, searchText_.size());
    searchCompositionText_ = compositionText;
    searchCompositionCursor_ =
        std::min(compositionCursor, compositionText.size());
}

void ScrollingItemWidget::MoveCursorLeft(bool extendSelection)
{
    if (!extendSelection && HasSearchSelection())
        searchCursorPos_ = GetSearchSelectionStart();
    else if (searchCursorPos_ > 0)
        searchCursorPos_ = snowdesktop::text_input::PreviousBoundary(searchText_, searchCursorPos_);
    if (!extendSelection)
        searchSelectionAnchor_ = searchCursorPos_;
    ClearSearchComposition();
}

void ScrollingItemWidget::MoveCursorRight(bool extendSelection)
{
    if (!extendSelection && HasSearchSelection())
        searchCursorPos_ = GetSearchSelectionEnd();
    else if (searchCursorPos_ < searchText_.size())
        searchCursorPos_ = snowdesktop::text_input::NextBoundary(searchText_, searchCursorPos_);
    if (!extendSelection)
        searchSelectionAnchor_ = searchCursorPos_;
    ClearSearchComposition();
}

void ScrollingItemWidget::MoveCursorHome(bool extendSelection)
{
    searchCursorPos_ = 0;
    if (!extendSelection)
        searchSelectionAnchor_ = searchCursorPos_;
    ClearSearchComposition();
}

void ScrollingItemWidget::MoveCursorEnd(bool extendSelection)
{
    searchCursorPos_ = searchText_.size();
    if (!extendSelection)
        searchSelectionAnchor_ = searchCursorPos_;
    ClearSearchComposition();
}

snowdesktop::text_input::MenuState ScrollingItemWidget::GetSearchMenuState() const
{
    if (!searchFocused_ || IsSearchComposing()) return {};
    const bool selected = HasSearchSelection();
    return {searchHistory_.CanUndo(), searchHistory_.CanRedo(), selected, selected,
        IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE, !searchText_.empty()};
}

void ScrollingItemWidget::ExecuteSearchEditCommand(snowdesktop::text_input::MenuCommand command)
{
    using Command = snowdesktop::text_input::MenuCommand;
    if (!searchFocused_ || IsSearchComposing()) return;
    searchDuplicateImeResult_.clear();
    searchHighSurrogate_ = 0;

    if (command == Command::Undo || command == Command::Redo)
    {
        const bool changed = command == Command::Redo
            ? searchHistory_.Redo(searchText_, searchCursorPos_, searchSelectionAnchor_)
            : searchHistory_.Undo(searchText_, searchCursorPos_, searchSelectionAnchor_);
        if (changed)
        {
            ClearSearchComposition();
            if (searchText_.empty()) folderSearch_.reset();
            InvalidateSlots();
        }
        return;
    }
    searchCursorPos_ =
        std::min(searchCursorPos_, searchText_.size());
    searchSelectionAnchor_ =
        std::min(searchSelectionAnchor_, searchText_.size());
    EndSearchPointerSelection();

    if (command == Command::SelectAll)
    {
        searchSelectionAnchor_ = 0;
        searchCursorPos_ = searchText_.size();
        ClearSearchComposition();
        return;
    }
    if (command == Command::Copy || command == Command::Cut)
    {
        bool copied = false;
        if (HasSearchSelection() && app_ && app_->hwnd_ && OpenClipboard(app_->hwnd_))
        {
            const std::wstring selected =
                searchText_.substr(
                    GetSearchSelectionStart(),
                    GetSearchSelectionEnd() -
                        GetSearchSelectionStart());
            const SIZE_T bytes =
                (selected.size() + 1) * sizeof(wchar_t);
            HGLOBAL memory =
                GlobalAlloc(GMEM_MOVEABLE, bytes);
            if (memory)
            {
                if (void* destination = GlobalLock(memory))
                {
                    memcpy(destination, selected.c_str(), bytes);
                    GlobalUnlock(memory);
                    if (EmptyClipboard() && SetClipboardData(
                            CF_UNICODETEXT, memory))
                        copied = true;
                    else
                        GlobalFree(memory);
                }
                else
                    GlobalFree(memory);
            }
            CloseClipboard();
        }
        if (command == Command::Cut && copied)
        {
            const snowdesktop::text_input::Snapshot before{searchText_, searchCursorPos_, searchSelectionAnchor_};
            EraseSearchSelection();
            searchHistory_.Record(before, {searchText_, searchCursorPos_, searchSelectionAnchor_});
            if (searchText_.empty()) folderSearch_.reset();
            InvalidateSlots();
        }
        ClearSearchComposition();
        return;
    }
    if (command == Command::Paste)
    {
        std::wstring pasted;
        if (OpenClipboard(nullptr))
        {
            if (HANDLE data =
                    GetClipboardData(CF_UNICODETEXT))
            {
                const wchar_t* source =
                    static_cast<const wchar_t*>(
                        GlobalLock(data));
                if (source)
                {
                    const auto* end = source + GlobalSize(data) / sizeof(wchar_t);
                    const auto* terminator = std::find(source, end, L'\0');
                    if (terminator != end)
                        pasted = snowdesktop::text_input::NormalizeTransfer(
                            std::wstring_view(source, static_cast<size_t>(terminator - source)),
                            false);
                    GlobalUnlock(data);
                }
            }
            CloseClipboard();
        }
        if (!pasted.empty())
            ReplaceSearchSelection(pasted);
        ClearSearchComposition();
    }
}

bool ScrollingItemWidget::HandleSearchKey(WPARAM key)
{
    if (!searchFocused_) return false;
    searchDuplicateImeResult_.clear();
    if (IsSearchComposing()) return true;

    const bool control =
        (snowdesktop::private_pointer::KeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shift =
        (snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000) != 0;
    if (control)
    {
        using Command = snowdesktop::text_input::MenuCommand;
        switch (key)
        {
        case 'Z': ExecuteSearchEditCommand(shift ? Command::Redo : Command::Undo); return true;
        case 'Y': ExecuteSearchEditCommand(Command::Redo); return true;
        case 'A': ExecuteSearchEditCommand(Command::SelectAll); return true;
        case 'C': ExecuteSearchEditCommand(Command::Copy); return true;
        case 'X': ExecuteSearchEditCommand(Command::Cut); return true;
        case 'V': ExecuteSearchEditCommand(Command::Paste); return true;
        }
    }

    searchHighSurrogate_ = 0;
    searchCursorPos_ = std::min(searchCursorPos_, searchText_.size());
    searchSelectionAnchor_ = std::min(searchSelectionAnchor_, searchText_.size());
    searchPointerSelecting_ = false;

    if (key == VK_ESCAPE)
    {
        ClearSearchText();
        return true;
    }
    if (key == VK_BACK)
    {
        BackspaceSearchText(control);
        return true;
    }
    if (key == VK_DELETE)
    {
        DeleteSearchText(control);
        return true;
    }
    if (key == VK_LEFT)
    {
        if (control) { searchCursorPos_ = snowdesktop::text_input::WordBoundary(searchText_, searchCursorPos_, false); if (!shift) searchSelectionAnchor_ = searchCursorPos_; return true; }
        MoveCursorLeft(shift);
        return true;
    }
    if (key == VK_RIGHT)
    {
        if (control) { searchCursorPos_ = snowdesktop::text_input::WordBoundary(searchText_, searchCursorPos_, true); if (!shift) searchSelectionAnchor_ = searchCursorPos_; return true; }
        MoveCursorRight(shift);
        return true;
    }
    if (key == VK_HOME)
    {
        MoveCursorHome(shift);
        return true;
    }
    if (key == VK_END)
    {
        MoveCursorEnd(shift);
        return true;
    }
    return false;
}

std::wstring ScrollingItemWidget::BuildSearchDisplayText(
    size_t& displayCursor,
    size_t& compositionStart,
    size_t& compositionLength) const
{
    const size_t cursor =
        std::min(searchCursorPos_, searchText_.size());
    if (searchCompositionText_.empty())
    {
        displayCursor = cursor;
        compositionStart = 0;
        compositionLength = 0;
        return searchText_;
    }

    const size_t start = GetSearchSelectionStart();
    const size_t end = GetSearchSelectionEnd();
    std::wstring display = searchText_.substr(0, start);
    display.append(searchCompositionText_);
    display.append(searchText_.substr(end));
    displayCursor = start +
        std::min(searchCompositionCursor_,
            searchCompositionText_.size());
    compositionStart = start;
    compositionLength = searchCompositionText_.size();
    return display;
}

size_t ScrollingItemWidget::HitTestSearchTextPosition(
    POINT point, RECT* caret, std::optional<size_t>* hitCharacter) const
{
    if (!app_)
        return 0;
    RECT searchRect = GetSearchBoxRect();
    if (IsRectEmptyRect(searchRect))
        return 0;
    RECT textRect = MakeRect(
        searchRect.left + Cu(10.0f), searchRect.top,
        searchRect.right - Cu(10.0f), searchRect.bottom);
    IDWriteFactory* dwrite = app_->GetDWriteFactory();
    IDWriteTextFormat* format =
        GetCuTextFormat(GetCategorizedTabFontSize(), false, false);
    if (!dwrite || !format)
        return point.x <= textRect.left
            ? 0 : searchText_.size();

    ComPtr<IDWriteTextLayout> layout;
    const std::wstring_view text = searchText_.empty()
        ? std::wstring_view(L" ") : std::wstring_view(searchText_);
    if (FAILED(dwrite->CreateTextLayout(
            text.data(),
            static_cast<UINT32>(text.size()),
            format,
            static_cast<float>(std::max<LONG>(
                1, textRect.right - textRect.left)),
            static_cast<float>(std::max<LONG>(
                1, textRect.bottom - textRect.top)),
            &layout)) ||
        !layout)
        return searchText_.size();

    BOOL trailing = FALSE;
    BOOL inside = FALSE;
    DWRITE_HIT_TEST_METRICS metrics{};
    if (FAILED(layout->HitTestPoint(
            static_cast<float>(point.x - textRect.left),
            static_cast<float>(point.y - textRect.top),
            &trailing, &inside, &metrics)))
        return searchText_.size();
    const size_t rawPosition = static_cast<size_t>(metrics.textPosition) +
        (trailing ? static_cast<size_t>(metrics.length) : 0);
    const size_t position = snowdesktop::text_input::SnapBoundary(searchText_, rawPosition);
    if (hitCharacter && inside && metrics.isText && metrics.textPosition < searchText_.size())
        *hitCharacter = metrics.textPosition;
    if (caret && !IsRectEmpty(&textRect))
    {
        const bool useHitEdge = !searchText_.empty() && position == rawPosition;
        float x = 0.0f;
        float y = 0.0f;
        if (SUCCEEDED(layout->HitTestTextPosition(
                useHitEdge ? metrics.textPosition : static_cast<UINT32>(position),
                useHitEdge && trailing, &x, &y, &metrics)))
        {
            const LONG left = std::clamp(textRect.left + std::lround(x),
                textRect.left, textRect.right - 1);
            const LONG top = std::max(textRect.top, textRect.top + std::lround(y));
            *caret = {left, top, left + 1, std::min(textRect.bottom,
                textRect.top + std::lround(y + metrics.height))};
        }
    }
    return position;
}

void ScrollingItemWidget::BeginSearchPointerSelection(
    POINT point, bool extendSelection)
{
    const bool mayDrag = searchFocused_ && !IsSearchComposing() &&
        !extendSelection && HasSearchSelection() && !snowdesktop::private_pointer::Active();
    SetSearchFocused(true);
    CancelSearchComposition();
    std::optional<size_t> hitCharacter;
    const size_t position = HitTestSearchTextPosition(
        point, nullptr, mayDrag ? &hitCharacter : nullptr);
    searchSelectionDragArmed_ = hitCharacter &&
        *hitCharacter >= GetSearchSelectionStart() && *hitCharacter < GetSearchSelectionEnd();
    if (!searchSelectionDragArmed_)
    {
        if (!extendSelection)
            searchSelectionAnchor_ = position;
        searchCursorPos_ = position;
    }
    searchPointerSelecting_ = true;
}

bool ScrollingItemWidget::UpdateSearchPointerSelection(
    POINT point)
{
    if (!searchPointerSelecting_ || searchSelectionDragArmed_)
        return false;
    const size_t position = HitTestSearchTextPosition(point);
    if (position == searchCursorPos_)
        return false;
    searchCursorPos_ = position;
    return true;
}

void ScrollingItemWidget::FinishSearchPointerSelection(POINT point)
{
    if (searchSelectionDragArmed_)
        SetSearchCursorPosition(HitTestSearchTextPosition(point));
    else
        UpdateSearchPointerSelection(point);
    EndSearchPointerSelection();
}

void ScrollingItemWidget::EndSearchPointerSelection()
{
    searchPointerSelecting_ = false;
    searchSelectionDragArmed_ = false;
}

std::optional<snowdesktop::text_input::DragSelection> ScrollingItemWidget::TakeSearchTextDrag()
{
    if (!searchPointerSelecting_ || !searchSelectionDragArmed_ ||
        IsSearchComposing() || !HasSearchSelection())
        return std::nullopt;
    EndSearchPointerSelection();
    return snowdesktop::text_input::DragSelection{
        searchText_, GetSearchSelectionStart(), GetSearchSelectionEnd()};
}

bool ScrollingItemWidget::GetSearchTextDropCaret(POINT point, RECT& caret,
    const snowdesktop::text_input::DragSelection* move) const
{
    caret = {};
    const RECT box = GetSearchBoxRect();
    if (IsSearchComposing() || !PtInRect(&box, point)) return false;
    const auto position = HitTestSearchTextPosition(point, &caret);
    return !IsRectEmpty(&caret) && (!move || move->CanMove(searchText_, position));
}

bool ScrollingItemWidget::DropSearchText(POINT point, std::wstring_view text,
    const snowdesktop::text_input::DragSelection* move)
{
    const RECT box = GetSearchBoxRect();
    if (IsSearchComposing() || !PtInRect(&box, point)) return false;
    const auto normalized = move ? std::wstring{} :
        snowdesktop::text_input::NormalizeTransfer(text, false);
    if (!move && normalized.empty()) return false;
    RECT caret{};
    const auto position = HitTestSearchTextPosition(point, &caret);
    if (IsRectEmpty(&caret) || (move && !move->CanMove(searchText_, position)))
        return false;
    SetSearchFocused(true);
    EndSearchPointerSelection();
    searchHighSurrogate_ = 0;
    searchDuplicateImeResult_.clear();
    if (move)
    {
        const snowdesktop::text_input::Snapshot before{
            searchText_, searchCursorPos_, searchSelectionAnchor_};
        const auto cursor = move->Move(searchText_, position);
        if (!cursor) return false;
        searchCursorPos_ = searchSelectionAnchor_ = *cursor;
        FinishSearchEdit(before);
    }
    else
        ReplaceSearchRange(position, position, normalized);
    return true;
}

void ScrollingItemWidget::SetSearchComposition(
    HWND inputWindow, const std::wstring& text, size_t cursor)
{
    if (!searchFocused_)
        return;
    searchImeWindow_ = inputWindow;
    searchCompositionText_ = text;
    searchCompositionCursor_ =
        std::min(cursor, text.size());
}

void ScrollingItemWidget::CommitSearchComposition(
    const std::wstring& text)
{
    if (!searchFocused_)
        return;
    ReplaceSearchSelection(text);
    searchDuplicateImeResult_=text;
    searchCompositionText_.clear();
    searchCompositionCursor_ = 0;
}

void ScrollingItemWidget::ClearSearchComposition()
{
    searchImeWindow_ = nullptr;
    searchCompositionText_.clear();
    searchCompositionCursor_ = 0;
}

void ScrollingItemWidget::CancelSearchComposition()
{
    // The shared input proxy can keep Win32 focus after this editor blurs.
    // Clear the local composition before notifying the IME, which can send messages back.
    const HWND inputWindow = searchImeWindow_;
    ClearSearchComposition();
    if (!inputWindow) return;
    if (const HIMC ime = ImmGetContext(inputWindow))
    {
        ImmNotifyIME(ime, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
        ImmNotifyIME(ime, NI_CLOSECANDIDATE, 0, 0);
        ImmReleaseContext(inputWindow, ime);
    }
}

void ScrollingItemWidget::BeginSearchComposition(HWND inputWindow)
{
    searchImeWindow_ = inputWindow;
    searchCompositionText_.clear();
    searchCompositionCursor_ = 0;
    searchDuplicateImeResult_.clear();
}

bool ScrollingItemWidget::GetSearchCaretRect(
    RECT& rect) const
{
    rect = {};
    if (!searchFocused_ || !app_)
        return false;
    RECT searchRect = GetSearchBoxRect();
    if (IsRectEmptyRect(searchRect))
        return false;
    RECT textRect = MakeRect(
        searchRect.left + Cu(10.0f), searchRect.top,
        searchRect.right - Cu(10.0f), searchRect.bottom);
    IDWriteFactory* dwrite = app_->GetDWriteFactory();
    IDWriteTextFormat* format =
        GetCuTextFormat(GetCategorizedTabFontSize(), false, false);
    if (!dwrite || !format)
        return false;

    size_t displayCursor = 0;
    size_t compositionStart = 0;
    size_t compositionLength = 0;
    const std::wstring display = BuildSearchDisplayText(
        displayCursor, compositionStart, compositionLength);
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite->CreateTextLayout(
            display.c_str(),
            static_cast<UINT32>(display.size()),
            format,
            static_cast<float>(std::max<LONG>(
                1, textRect.right - textRect.left)),
            static_cast<float>(std::max<LONG>(
                1, textRect.bottom - textRect.top)),
            &layout)) ||
        !layout)
        return false;

    const size_t safeCursor =
        std::min(displayCursor, display.size());
    UINT32 hitPosition = 0;
    BOOL trailing = FALSE;
    if (!display.empty())
    {
        if (safeCursor >= display.size())
        {
            hitPosition =
                static_cast<UINT32>(display.size() - 1);
            trailing = TRUE;
        }
        else
            hitPosition =
                static_cast<UINT32>(safeCursor);
    }
    float caretX = 0.0f;
    float caretY = 0.0f;
    DWRITE_HIT_TEST_METRICS metrics{};
    if (FAILED(layout->HitTestTextPosition(
            hitPosition, trailing, &caretX, &caretY,
            &metrics)))
        return false;

    rect.left = textRect.left +
        static_cast<LONG>(std::lround(caretX));
    rect.top = textRect.top +
        static_cast<LONG>(std::lround(caretY));
    rect.right = rect.left + 1;
    rect.bottom = rect.top +
        std::max<LONG>(1,
            static_cast<LONG>(std::lround(
                std::max(metrics.height, FontCu(GetCategorizedTabFontSize())))));
    return true;
}

/**
 * @brief 绘制可滚动组件共用的搜索框。
 */
void ScrollingItemWidget::DrawSearchBox(ID2D1DeviceContext* context)
{
    if (!context || !app_) return;
    RECT searchRect = GetSearchBoxRect();
    if (IsRectEmptyRect(searchRect)) return;

    const bool light = UsesLightContentTheme();
    const bool hovered =
        IsPreviewInteractive() && PtInRect(&searchRect, GetRenderPointer()) != FALSE;
    const bool keyboardSelected =
        snowdesktop::widget_chrome_rules::
            UsesCategorizedControlAccentOutline(
                app_->keyboardNavVisualFocus_,
                app_->keyboardNavSearchBox_ &&
                    app_->OwnsWidgetKeyboardNavigation(this));
    const D2D1_COLOR_F foreground = light
        ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.90f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.97f);
    const D2D1_COLOR_F placeholder = light
        ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.52f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.64f);
    const D2D1_COLOR_F stateColor = light
        ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f);
    app_->DrawD2DRoundedRectangle(
        context, searchRect,
        static_cast<float>(Cu(8.0f)),
        D2D1::ColorF(
            stateColor.r, stateColor.g, stateColor.b,
            searchFocused_
                ? (light ? 0.10f : 0.12f)
                : (hovered
                    ? (light ? 0.06f : 0.08f)
                    : (light ? 0.035f : 0.05f))),
        keyboardSelected
            ? D2D1::ColorF(
                0.39f, 0.66f, 1.0f, 0.90f)
            : D2D1::ColorF(
                stateColor.r, stateColor.g, stateColor.b,
                searchFocused_
                    ? (light ? 0.52f : 0.62f)
                    : (light ? 0.14f : 0.20f)),
        snowdesktop::widget_chrome_rules::
            CategorizedControlOutlineWidth(
                keyboardSelected));

    IDWriteTextFormat* format =
        GetCuTextFormat(GetCategorizedTabFontSize(), false, false);
    IDWriteFactory* dwrite = app_->GetDWriteFactory();
    if (!format || !dwrite)
        return;
    RECT textRect = MakeRect(
        searchRect.left + Cu(10.0f), searchRect.top,
        searchRect.right - Cu(10.0f), searchRect.bottom);

    size_t displayCursor = 0;
    size_t compositionStart = 0;
    size_t compositionLength = 0;
    const bool showingPlaceholder =
        searchText_.empty() && !searchFocused_;
    const std::wstring display = showingPlaceholder
        ? _LW("widget.categories.search_hint")
        : BuildSearchDisplayText(
            displayCursor,
            compositionStart,
            compositionLength);

    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite->CreateTextLayout(
            display.c_str(),
            static_cast<UINT32>(display.size()),
            format,
            static_cast<float>(std::max<LONG>(
                1, textRect.right - textRect.left)),
            static_cast<float>(std::max<LONG>(
                1, textRect.bottom - textRect.top)),
            &layout)) ||
        !layout)
        return;

    context->PushAxisAlignedClip(
        D2D1::RectF(
            static_cast<float>(textRect.left),
            static_cast<float>(textRect.top),
            static_cast<float>(textRect.right),
            static_cast<float>(textRect.bottom)),
        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    if (searchFocused_ &&
        searchCompositionText_.empty() &&
        HasSearchSelection())
    {
        UINT32 count = 0;
        const UINT32 start =
            static_cast<UINT32>(GetSearchSelectionStart());
        const UINT32 length = static_cast<UINT32>(
            GetSearchSelectionEnd() -
                GetSearchSelectionStart());
        layout->HitTestTextRange(
            start, length, 0.0f, 0.0f,
            nullptr, 0, &count);
        if (count > 0)
        {
            std::vector<DWRITE_HIT_TEST_METRICS>
                metrics(count);
            if (SUCCEEDED(layout->HitTestTextRange(
                    start, length, 0.0f, 0.0f,
                    metrics.data(), count, &count)))
            {
                auto selectionBrush =
                    app_->drawing_.GetSolidBrush(context, D2D1::ColorF(
                        stateColor.r,
                        stateColor.g,
                        stateColor.b,
                        light ? 0.18f : 0.24f));
                if (selectionBrush)
                {
                    for (UINT32 i = 0; i < count; ++i)
                    {
                        const auto& hit = metrics[i];
                        context->FillRectangle(
                            D2D1::RectF(
                                textRect.left + hit.left,
                                textRect.top + hit.top,
                                textRect.left + hit.left +
                                    hit.width,
                                textRect.top + hit.top +
                                    hit.height),
                            selectionBrush.Get());
                    }
                }
            }
        }
    }

    if (auto textBrush =
            app_->drawing_.GetSolidBrush(context, showingPlaceholder
                ? placeholder : foreground))
    {
        snowdesktop::DrawColorTextLayout(context,
            D2D1::Point2F(
                static_cast<float>(textRect.left),
                static_cast<float>(textRect.top)),
            layout.Get(), textBrush.Get(),
            D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    if (searchFocused_ && compositionLength > 0)
    {
        UINT32 count = 0;
        layout->HitTestTextRange(
            static_cast<UINT32>(compositionStart),
            static_cast<UINT32>(compositionLength),
            0.0f, 0.0f, nullptr, 0, &count);
        if (count > 0)
        {
            std::vector<DWRITE_HIT_TEST_METRICS>
                metrics(count);
            if (SUCCEEDED(layout->HitTestTextRange(
                    static_cast<UINT32>(compositionStart),
                    static_cast<UINT32>(compositionLength),
                    0.0f, 0.0f,
                    metrics.data(), count, &count)))
            {
                auto underlineBrush =
                    app_->drawing_.GetSolidBrush(context, foreground);
                if (underlineBrush)
                {
                    for (UINT32 i = 0; i < count; ++i)
                    {
                        const auto& hit = metrics[i];
                        const float y = textRect.top +
                            hit.top +
                            std::max(1.0f,
                                hit.height - 1.5f);
                        context->FillRectangle(
                            D2D1::RectF(
                                textRect.left + hit.left,
                                y,
                                textRect.left + hit.left +
                                    std::max(1.5f, hit.width),
                                y + 1.5f),
                            underlineBrush.Get());
                    }
                }
            }
        }
    }

    if (searchFocused_)
    {
        const size_t safeCursor =
            std::min(displayCursor, display.size());
        UINT32 hitPosition = 0;
        BOOL trailing = FALSE;
        if (!display.empty())
        {
            if (safeCursor >= display.size())
            {
                hitPosition = static_cast<UINT32>(
                    display.size() - 1);
                trailing = TRUE;
            }
            else
                hitPosition =
                    static_cast<UINT32>(safeCursor);
        }
        float caretX = 0.0f;
        float caretY = 0.0f;
        DWRITE_HIT_TEST_METRICS metrics{};
        if (SUCCEEDED(layout->HitTestTextPosition(
                hitPosition, trailing,
                &caretX, &caretY, &metrics)))
        {
            auto caretBrush =
                app_->drawing_.GetSolidBrush(context, foreground);
            if (caretBrush)
            {
                context->FillRectangle(
                    D2D1::RectF(
                        textRect.left + caretX,
                        textRect.top + caretY,
                        textRect.left + caretX +
                            std::max(1.0f,
                                static_cast<float>(
                                    Cu(1.5f))),
                        textRect.top + caretY +
                            std::max(
                                metrics.height,
                                FontCu(15.0f))),
                    caretBrush.Get());
            }
        }
    }
    if (const auto* caret = app_->GetNativeSearchTextDropCaret(*this, searchRect))
    {
        const auto from = D2D1::Point2F(static_cast<float>(caret->left),
            static_cast<float>(caret->top));
        const auto to = D2D1::Point2F(static_cast<float>(caret->left),
            static_cast<float>(caret->bottom));
        if (auto halo = app_->drawing_.GetSolidBrush(context, D2D1::ColorF(0x0B1220, 0.72f)))
            context->DrawLine(from, to, halo.Get(), 4.0f);
        if (auto accent = app_->drawing_.GetSolidBrush(context, D2D1::ColorF(0x72C7FF)))
            context->DrawLine(from, to, accent.Get(), 2.0f);
    }
    context->PopAxisAlignedClip();
}

int ScrollingItemWidget::GetListRowHeight() const
{
    const float currentFont = app_
        ? FontCu(app_->listItemFontSizeCu_)
        : FontCu(kDefaultItemFontSizeCu);
    const float defaultFont = FontCu(kItemFontSize);
    const int textHeight = snowdesktop::list_detail_rules::RowHeight(
        Cu(36.0f), Cu(38.0f), currentFont, defaultFont);
    const int iconHeight = app_
        ? app_->GetItemVisualMetrics(GetFrameRect()).minimumListHeight
        : Cu(38.0f);
    return std::max(textHeight, iconHeight);
}

int ScrollingItemWidget::GetDetailsHeaderHeight() const
{
    const auto metrics =
        snowdesktop::collection_group_rules::
            ResolveCategorizedControlMetrics(
                GetCategorizedTabHeight());
    return Cu(metrics.detailsHeaderHeightCu);
}

bool ScrollingItemWidget::IsDetailsVisible() const
{
    const auto* view = GetContentViewData();
    if (!IsPopupHosted() && view && view == data_ &&
        snowdesktop::storage_title_bar::IsTitlelessScroll(*view))
        return false;
    return view && view->listMode &&
        snowdesktop::list_detail_rules::HasMetadataColumns(
            view->detailShowModified,
            view->detailShowType,
            view->detailShowSize);
}

RECT ScrollingItemWidget::ApplyDetailsHeaderToViewport(
    RECT viewport) const
{
    if (IsRectEmptyRect(viewport))
        return viewport;
    if (IsDetailsVisible())
        viewport.top = std::min<LONG>(
            viewport.bottom, viewport.top + GetDetailsHeaderHeight());
    return viewport;
}

RECT ScrollingItemWidget::GetDetailsHeaderRectFromViewport(
    RECT viewport) const
{
    if (!IsDetailsVisible()) return {};
    const LONG bottom = viewport.top;
    const LONG top = bottom - GetDetailsHeaderHeight();
    return MakeRect(viewport.left, top, viewport.right, bottom);
}

snowdesktop::list_detail_rules::Columns
ScrollingItemWidget::GetDetailsColumns(
    int availableWidth) const
{
    const auto* view = GetContentViewData();
    return snowdesktop::list_detail_rules::BuildColumns(
        std::max(1, availableWidth),
        view && view->detailShowModified,
        view && view->detailShowType,
        view && view->detailShowSize,
        view ? view->detailModifiedPosition :
            snowdesktop::list_detail_rules::kDefaultModifiedPosition,
        view ? view->detailTypePosition :
            snowdesktop::list_detail_rules::kDefaultTypePosition,
        view ? view->detailSizePosition :
            snowdesktop::list_detail_rules::kDefaultSizePosition);
}

const DesktopWidget* ScrollingItemWidget::GetDetailsSortData() const
{
    return data_;
}

void ScrollingItemWidget::DrawDetailsHeader(
    ID2D1DeviceContext* context, RECT itemViewport,
    std::optional<bool> lightTheme) const
{
    if (!app_ || !context || !IsDetailsVisible()) return;
    RECT header = GetDetailsHeaderRectFromViewport(itemViewport);
    if (IsRectEmptyRect(header)) return;

    const bool light = lightTheme.value_or(
        UsesLightContentTheme());
    RECT separator = MakeRect(
        header.left, header.bottom - 1,
        header.right, header.bottom);
    app_->DrawD2DFilledRectangle(
        context, separator,
        light
            ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.12f)
            : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f),
        D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    const auto columns = GetDetailsColumns(
        header.right - header.left);
    LONG left = header.left;
    RECT name = MakeRect(
        left, header.top, left + columns.nameWidth, header.bottom);
    left = name.right;
    RECT modified = columns.showModified
        ? MakeRect(left, header.top,
            left + columns.modifiedWidth, header.bottom)
        : RECT{};
    left = modified.right > modified.left ? modified.right : left;
    RECT type = columns.showType
        ? MakeRect(left, header.top,
            left + columns.typeWidth, header.bottom)
        : RECT{};
    left = type.right > type.left ? type.right : left;
    RECT size = columns.showSize
        ? MakeRect(left, header.top, header.right, header.bottom)
        : RECT{};

    const D2D1_COLOR_F separatorColor = light
        ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.12f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f);
    const auto drawDivider = [&](const RECT& column) {
        if (IsRectEmptyRect(column)) return;
        const RECT divider = MakeRect(
            column.left, header.top + Cu(5.0f),
            column.left + 1, header.bottom - Cu(5.0f));
        app_->DrawD2DFilledRectangle(
            context, divider, separatorColor,
            D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    };
    drawDivider(modified);
    drawDivider(type);
    drawDivider(size);

    const DesktopWidget* sortData = GetDetailsSortData();
    const bool datesOnly = sortData && sortData->dateHeaders;
    const auto sorted = datesOnly ? snowdesktop::list_detail_rules::Column::Modified : sortData
        ? sortData->contentSortColumn
        : snowdesktop::list_detail_rules::Column::None;
    const bool ascending = datesOnly ? sortData->dateSortAscending : sortData
        ? sortData->contentSortAscending
        : true;
    const auto label = [&](const char* key,
                           snowdesktop::list_detail_rules::Column column) {
        std::wstring value = _LW(key);
        if (sorted == column)
            value += ascending ? L" \u25B2" : L" \u25BC";
        return value;
    };

    IDWriteTextFormat* format = GetCuTextFormatWeight(
        GetCategorizedTabFontSize(),
        DWRITE_FONT_WEIGHT_SEMI_BOLD, false);
    if (!format) format = app_->itemTitleRenderer_.ListFormat();
    const D2D1_COLOR_F color = light
        ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.72f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.72f);
    const int pad = Cu(7.0f);
    auto secondaryColor = color;
    if (datesOnly) secondaryColor.a *= 0.55f;
    name.left += pad;
    name.right -= pad;
    app_->DrawD2DTextEllipsis(
        context,
        label("widget.details.name",
            snowdesktop::list_detail_rules::Column::Name),
        name, format, secondaryColor,
        DWRITE_TEXT_ALIGNMENT_LEADING,
        DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    if (!IsRectEmptyRect(modified))
    {
        modified.left += pad;
        modified.right -= pad;
        app_->DrawD2DTextEllipsis(
            context,
            label("widget.details.modified",
                snowdesktop::list_detail_rules::Column::Modified),
            modified, format, color,
            DWRITE_TEXT_ALIGNMENT_LEADING,
            DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    }
    if (!IsRectEmptyRect(type))
    {
        type.left += pad;
        type.right -= pad;
        app_->DrawD2DTextEllipsis(
            context,
            label("widget.details.type",
                snowdesktop::list_detail_rules::Column::Type),
            type, format, secondaryColor,
            DWRITE_TEXT_ALIGNMENT_LEADING,
            DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    }
    if (!IsRectEmptyRect(size))
    {
        size.left += pad;
        size.right -= pad;
        app_->DrawD2DTextEllipsis(
            context,
            label("widget.details.size",
                snowdesktop::list_detail_rules::Column::Size),
            size, format, secondaryColor,
            DWRITE_TEXT_ALIGNMENT_TRAILING,
            DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    }
}

WidgetHit ScrollingItemWidget::HitTestDetailsHeader(
    POINT point, RECT itemViewport) const
{
    RECT header = GetDetailsHeaderRectFromViewport(itemViewport);
    if (!IsDetailsVisible() ||
        IsRectEmptyRect(header) || !PtInRect(&header, point))
        return WidgetHit::None;
    const auto columns = GetDetailsColumns(
        header.right - header.left);
    switch (snowdesktop::list_detail_rules::HitDivider(
        columns, point.x - header.left, Cu(4.0f)))
    {
    case snowdesktop::list_detail_rules::Column::Modified:
        return WidgetHit::DetailsModifiedDivider;
    case snowdesktop::list_detail_rules::Column::Type:
        return WidgetHit::DetailsTypeDivider;
    case snowdesktop::list_detail_rules::Column::Size:
        return WidgetHit::DetailsSizeDivider;
    default:
        break;
    }
    switch (snowdesktop::list_detail_rules::HitColumn(
        columns, point.x - header.left))
    {
    case snowdesktop::list_detail_rules::Column::Modified:
        return WidgetHit::DetailsModifiedHeader;
    case snowdesktop::list_detail_rules::Column::Type:
        return WidgetHit::DetailsTypeHeader;
    case snowdesktop::list_detail_rules::Column::Size:
        return WidgetHit::DetailsSizeHeader;
    default:
        return WidgetHit::DetailsNameHeader;
    }
}

static std::wstring FormatListModifiedTime(
    const std::optional<FILETIME>& value)
{
    if (!value ||
        (value->dwLowDateTime == 0 && value->dwHighDateTime == 0))
        return L"";
    FILETIME local{};
    SYSTEMTIME time{};
    if (!FileTimeToLocalFileTime(&*value, &local) ||
        !FileTimeToSystemTime(&local, &time))
        return L"";
    wchar_t date[96]{};
    wchar_t clock[64]{};
    if (!GetDateFormatEx(
            LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE,
            &time, nullptr, date,
            static_cast<int>(std::size(date)), nullptr) ||
        !GetTimeFormatEx(
            LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS,
            &time, nullptr, clock,
            static_cast<int>(std::size(clock))))
        return L"";
    return std::wstring(date) + L" " + clock;
}

static std::wstring FormatListFileSize(
    const std::optional<std::uint64_t>& value)
{
    if (!value) return L"";
    wchar_t buffer[64]{};
    return StrFormatByteSizeW(
        static_cast<LONGLONG>(*value),
        buffer, static_cast<UINT>(std::size(buffer)))
        ? std::wstring(buffer)
        : std::to_wstring(*value);
}

RECT ScrollingItemWidget::GetListItemTextRect(RECT cell) const
{
    if (IsDetailsVisible())
        cell.right = std::min<LONG>(cell.right,
            cell.left + GetDetailsColumns(cell.right - cell.left).nameWidth);
    const RECT icon = snowdesktop::ResolveListItemIconRect(
        cell, cell.left + Cu(4.0f), GetItemVisualMetrics());
    return MakeRect(icon.right + Cu(6.0f), cell.top + Cu(2.0f),
        cell.right - Cu(6.0f), cell.bottom - Cu(2.0f));
}

void ScrollingItemWidget::DrawListItemTitle(ID2D1DeviceContext* context,
    RECT cell, RECT iconRect, const std::wstring& title,
    bool lightTheme, RECT hoverRect, std::wstring_view identity) const
{
    if (!app_ || !context || title.empty()) return;
    const RECT textRect = MakeRect(iconRect.right + Cu(6.0f), cell.top + Cu(2.0f),
        cell.right - Cu(6.0f), cell.bottom - Cu(2.0f));
    const float scale = GetCellScale();
    snowdesktop::ItemTitleRenderer::ScrollOffset scrollOffset;
    if (!IsPreviewRendering() && data_ && PtInRect(&hoverRect, app_->lastMousePoint_))
    {
        scrollOffset = [&](float naturalWidth, float viewportWidth) {
            std::wstring owner = data_->id;
            const size_t groupIndex = app_->FindFileGroupIndexForChild(owner);
            if (groupIndex < app_->widgets_.size()) owner = app_->widgets_[groupIndex].id;
            const std::wstring key = (identity.empty()
                ? std::to_wstring(hoverRect.left) + L"," + std::to_wstring(hoverRect.top)
                : std::wstring(identity)) + L"\x1f" + title;
            return app_->ResolveListTitleHover(owner, key, hoverRect,
                IsPopupHosted(), naturalWidth, viewportWidth, scale);
        };
    }
    app_->DrawComponentListTitle(context, textRect, title, scale, FontCu(app_->listItemFontSizeCu_),
        lightTheme, scrollOffset);
}

void ScrollingItemWidget::DrawMemberCells(ID2D1DeviceContext* context, RECT viewport,
    size_t memberCount, const MemberPaint& paint, const std::function<void()>& drawBeforeCells)
{
    const int scroll = GetScrollOffset();
    const float fadeLength = static_cast<float>(Cu(16.0f));
    const int contentHeight = GetTotalContentHeight();
    std::optional<snowdesktop::ScrollContentClip> contentClip(std::in_place,
        context, scrollContentFadeCache_, viewport, scroll, contentHeight, fadeLength);
    if (drawBeforeCells) drawBeforeCells();
    if (memberCount == 0) return;

    const POINT pointer = GetRenderPointer();
    const bool interactive = !IsPreviewRendering() && PtInRect(&viewport, pointer);
    const bool useDemoIdentity = paint.listMode && paint.demoCollection &&
        app_->ShouldUseDemoCollectionIdentity(paint.demoCollection);
    const auto& drag = app_->fileDropDrag_;
    const bool hideOutput = !drag.result.empty() && !IsPreviewRendering() && drag.InMemberView(GetContentViewData());
    std::vector<std::pair<Item*, RECT>> foregroundTitles;
    for (const auto& slot : GetSlots())
    {
        if (!slot || slot->GetIndex() >= memberCount) continue;
        const RECT cell = slot->GetBounds();
        RECT visible{};
        if (!IntersectRect(&visible, &cell, &viewport)) continue;
        Item* item = slot->GetItem();
        if (!item)
        {
            if (paint.showLoadingSlots)
            {
                if (paint.listMode)
                    DrawListItem(context, cell, nullptr, -1, L"", false, false);
                else
                    app_->DrawPlaceholderIcon(context, -1,
                        app_->GetItemIconRect(cell, app_->ResolveItemTitleLines(data_, IsPopupHosted())), MemberIconOpacity());
            }
            continue;
        }
        if (hideOutput)
        {
            const auto* icon = dynamic_cast<const DesktopIcon*>(item);
            const auto* desktop = icon ? icon->GetDesktopItem() : nullptr;
            if (desktop ? drag.HidesOutput(desktop->layoutKey) : drag.HidesOutput(item->GetPath())) continue;
        }
        const bool hovered = interactive && PtInRect(&cell, pointer);
        // Native matches use the view's presentation even when the search owns their backing entry.
        const bool detailedSearchResult = item->IsSearchResult() &&
            (!folderSearch_ || slot->GetIndex() >= folderSearch_->rows.size() ||
                folderSearch_->rows[slot->GetIndex()].indexed);
        if (paint.privacy || paint.listMode || detailedSearchResult)
        {
            const auto presentation = item->GetMemberListPresentation();
            if (paint.privacy)
                DrawPrivacyPlaceholder(context, cell, item->GetTitle(), presentation.details.isDirectory);
            else if (detailedSearchResult)
                DrawFolderSearchResult(context, cell, *item, presentation, paint.light, hovered);
            else
                DrawListItem(context, cell, item->GetIconBitmap(), presentation.systemIcon,
                    item->GetTitle(), item->IsSelected(), presentation.thumbnail,
                    useDemoIdentity ? presentation.demoIdentity : std::wstring_view{}, paint.demoCollection,
                    presentation.details, paint.light, presentation.drawTitle, presentation.iconIdentity, viewport);
            continue;
        }
        const bool selected = item->IsSelected();
        const auto titles = snowdesktop::item_render_layer_rules::ResolveTitleLayerPlan(selected);
        item->DrawMemberIcon(context, cell, selected ? 2 : hovered ? 1 : 0,
            paint.light, titles.drawWithItem, paint.demoCollection);
        if (titles.drawInForeground) foregroundTitles.emplace_back(item, cell);
    }
    if (foregroundTitles.empty()) return;
    contentClip.reset();
    const auto titleClip = snowdesktop::ScrollContentClip::ForExpandedTitles(
        context, scrollContentFadeCache_, viewport, GetFrameRect().bottom, scroll, contentHeight, fadeLength);
    for (const auto& [item, cell] : foregroundTitles)
        item->DrawTitle(context, cell, true, 1.0f, paint.light, paint.demoCollection);
}

/**
 * @brief 绘制列表模式下的单个项目（图标+文字）
 * @param context D2D 设备上下文
 * @param cell 项目单元格区域
 * @param iconBitmap 图标位图
 * @param sysIconIndex 系统图标索引，用于位图不可用时的回退绘制
 * @param name 项目名称
 * @param selected 是否选中
 * @param iconIsMediaThumbnail 当前位图是否为应保持原样的内容型缩略图
 */
void ScrollingItemWidget::DrawListItem(ID2D1DeviceContext* context, RECT cell,
    HBITMAP iconBitmap, int sysIconIndex,
    const std::wstring& name, bool selected,
    bool iconIsMediaThumbnail, std::wstring_view demoIdentity,
    const DesktopWidget* demoCollection,
    const ListItemDetails& details,
    std::optional<bool> lightTheme, bool drawTitle, std::wstring_view iconIdentity,
    std::optional<RECT> hoverViewport) const
{
    if (!app_ || !context || IsRectEmptyRect(cell)) return;

    const bool light = lightTheme.value_or(
        UsesLightContentTheme());
    const POINT pointer = GetRenderPointer();
    const bool hovered = PtInRect(&cell, pointer) && (!hoverViewport || PtInRect(&*hoverViewport, pointer));
    if (hovered && !selected)
    {
        app_->DrawD2DRoundedRectangle(context, cell, static_cast<float>(Cu(6.0f)),
            light ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.06f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f),
            light ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.12f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.20f));
    }
    if (selected)
        app_->DrawD2DRoundedRectangle(context, cell, static_cast<float>(Cu(6.0f)),
            D2D1::ColorF(0.55f, 0.55f, 0.55f, 0.30f),
            D2D1::ColorF(0.78f, 0.78f, 0.78f, 0.48f));

    RECT nameCell = cell;
    const auto columns = GetDetailsColumns(
        cell.right - cell.left);
    if (IsDetailsVisible())
        nameCell.right = std::min<LONG>(
            cell.right, cell.left + columns.nameWidth);

    const auto visualMetrics = GetItemVisualMetrics();
    RECT iconRect = snowdesktop::ResolveListItemIconRect(
        nameCell, nameCell.left + Cu(4.0f), visualMetrics);

    const float iconOpacity = MemberIconOpacity() * (details.isCut ? 0.4f : 1.0f);
    const auto drawIcon = [&](ID2D1DeviceContext* drawing) {
        if (!demoIdentity.empty())
        {
            if (demoCollection)
                app_->DrawDemoCollectionIdentityIcon(
                    drawing, *demoCollection, demoIdentity, iconRect, iconOpacity);
            else
                app_->DrawDemoIdentityIcon(drawing, demoIdentity, iconRect, iconOpacity);
        }
        else if (auto custom = app_->GetSmallCustomIcon(drawing, iconIdentity, iconRect.right - iconRect.left))
            app_->DrawIconBitmap(drawing, custom, iconRect, iconOpacity);
        else if (ID2D1Bitmap* bmp = app_->GetTargetIconBitmap(drawing, iconBitmap, iconIdentity, iconIsMediaThumbnail))
        {
            app_->DrawIconBitmap(drawing, bmp, iconRect, iconOpacity,
                reinterpret_cast<std::uintptr_t>(iconBitmap));
        }
        else
        {
            app_->DrawPlaceholderIcon(drawing, sysIconIndex, iconRect, iconOpacity);
        }
    };
    app_->DrawIconWithShadows(context, iconRect, GetCellScale(),
        IsPopupHosted() ? app_->iconShadows_.PopupStrength() : app_->iconShadows_.WidgetStrength(), drawIcon);

    const std::wstring title = demoIdentity.empty()
        ? name
        : (demoCollection
            ? app_->GetDemoCollectionIdentityTitle(
                *demoCollection, demoIdentity)
            : app_->GetDemoIdentityTitle(demoIdentity));
    if (drawTitle)
    {
        RECT hoverRect{};
        const RECT viewport = hoverViewport ? *hoverViewport : GetContentViewportRect();
        IntersectRect(&hoverRect, &cell, &viewport);
        DrawListItemTitle(context, nameCell, iconRect, title, light, hoverRect, iconIdentity);
    }

    if (!IsDetailsVisible() || !demoIdentity.empty()) return;

    LONG left = nameCell.right;
    RECT modified = columns.showModified
        ? MakeRect(left, cell.top,
            left + columns.modifiedWidth, cell.bottom)
        : RECT{};
    left = modified.right > modified.left ? modified.right : left;
    RECT type = columns.showType
        ? MakeRect(left, cell.top,
            left + columns.typeWidth, cell.bottom)
        : RECT{};
    left = type.right > type.left ? type.right : left;
    RECT size = columns.showSize
        ? MakeRect(left, cell.top, cell.right, cell.bottom)
        : RECT{};

    IDWriteTextFormat* format = GetCuTextFormatWeight(
        app_->listItemFontSizeCu_, static_cast<DWRITE_FONT_WEIGHT>(
            snowdesktop::font_weight_rules::RenderedWeight(
                app_->itemFontWeight_, light)), false);
    if (!format) format = app_->itemTitleRenderer_.ListFormat();
    const D2D1_COLOR_F color = light
        ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.66f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.66f);
    const int pad = Cu(7.0f);
    if (!IsRectEmptyRect(modified))
    {
        modified.left += pad;
        modified.right -= pad;
        app_->DrawD2DTextEllipsis(
            context, FormatListModifiedTime(details.modifiedTime),
            modified, format, color,
            DWRITE_TEXT_ALIGNMENT_LEADING,
            DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    }
    if (!IsRectEmptyRect(type))
    {
        type.left += pad;
        type.right -= pad;
        app_->DrawD2DTextEllipsis(
            context, details.typeName,
            type, format, color,
            DWRITE_TEXT_ALIGNMENT_LEADING,
            DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    }
    if (!IsRectEmptyRect(size))
    {
        size.left += pad;
        size.right -= pad;
        app_->DrawD2DTextEllipsis(
            context, details.isDirectory
                ? L"" : FormatListFileSize(details.fileSize),
            size, format, color,
            DWRITE_TEXT_ALIGNMENT_TRAILING,
            DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    }
}

void ScrollingItemWidget::DrawPrivacyPlaceholder(ID2D1DeviceContext* context, RECT rect,
    const std::wstring& name, bool isDir, bool showLabel,
    bool centerIconVertically, int forcedIconSize) const
{
    if (!app_ || !context || IsRectEmptyRect(rect)) return;
    (void)name;

    const auto drawIcon = [&](RECT icon) {
        app_->DrawIconWithShadows(context, icon, GetCellScale(),
            IsPopupHosted() ? app_->iconShadows_.PopupStrength() : app_->iconShadows_.WidgetStrength(),
            [&](auto* drawing) { app_->DrawPrivacyFaIcon(drawing, icon, isDir, true, MemberIconOpacity()); });
    };

    const std::wstring label = isDir ? _LW("widget.base.folder_type") : _LW("widget.base.file_type");
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;

    if (forcedIconSize > 0)
    {
        const RECT iconRect = snowdesktop::ResolveCenteredIconRect(
            rect, forcedIconSize);
        drawIcon(iconRect);
        if (showLabel)
            app_->DrawItemText(context, rect, label, false, 1.0f,
                UsesLightContentTheme(), true, app_->ResolveItemTitleLines(data_, IsPopupHosted()));
        return;
    }

    if (width > height * 2)
    {
        const auto visualMetrics = GetItemVisualMetrics();
        RECT iconRect = snowdesktop::ResolveListItemIconRect(
            rect, rect.left + Cu(4.0f), visualMetrics);
        drawIcon(iconRect);
        if (showLabel)
            DrawListItemTitle(
                context, rect, iconRect, label,
                UsesLightContentTheme(), RECT{}, {});
        return;
    }

    const float layoutScale = app_->GetItemLayoutScale(rect);
    const int regularLayoutThreshold = static_cast<int>(
        std::round(50.0f * layoutScale));
    if (height >= regularLayoutThreshold)
    {
        RECT iconRect = app_->GetItemIconRect(rect, app_->ResolveItemTitleLines(data_, IsPopupHosted()));
        if (centerIconVertically)
            iconRect = snowdesktop::ResolveVerticallyCenteredIconRect(
                rect, iconRect);
        drawIcon(iconRect);
        if (showLabel)
            app_->DrawItemText(context, rect, label, false, 1.0f,
                UsesLightContentTheme(), true, app_->ResolveItemTitleLines(data_, IsPopupHosted()));
        return;
    }

    if (!showLabel)
    {
        const int iconSize = std::max(1, std::min(width - Cu(4.0f), height - Cu(4.0f)));
        const RECT iconRect = MakeRect(
            rect.left + (width - iconSize) / 2,
            rect.top + (height - iconSize) / 2,
            rect.left + (width + iconSize) / 2,
            rect.top + (height + iconSize) / 2);
        drawIcon(iconRect);
        return;
    }

    const int titleHeight = std::max(1, std::min(Cu(14.0f), height / 3));
    const int iconSize = std::max(1, std::min(
        std::max(1, width - Cu(4.0f)),
        std::max(1, height - titleHeight - Cu(2.0f))));
    const int iconTop = rect.top + std::max(0,
        (height - titleHeight - iconSize - Cu(2.0f)) / 2);
    RECT iconRect = MakeRect(rect.left + (width - iconSize) / 2,
        iconTop, rect.left + (width + iconSize) / 2, iconTop + iconSize);
    drawIcon(iconRect);

    RECT titleRect = MakeRect(rect.left + Cu(1.0f), iconRect.bottom + Cu(2.0f),
        rect.right - Cu(1.0f), rect.bottom);
    const bool lt = UsesLightContentTheme();
    IDWriteTextFormat* titleFormat = lt
        ? GetCuTextFormatWeight(12.0f, DWRITE_FONT_WEIGHT_LIGHT, true)
        : GetCuTextFormat(12.0f, false, true);
    app_->DrawD2DText(context, label, titleRect,
        titleFormat ? titleFormat : app_->listItemTextFormat_.Get(),
        lt ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.88f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.88f));
}

// ── Scrollbar helper (free function, shared by WidgetContainer and popup) ─

/**
 * @brief 共享滚动条绘制函数（被 WidgetContainer 和 Collection 弹出面板共用）
 * @param context D2D 设备上下文
 * @param body 内容区域边界
 * @param contentHeight 内容总高度
 * @param visibleHeight 可见区域高度
 * @param scrollOffset 当前滚动偏移
 * @param hovered 鼠标是否悬停在滚动区域
 */
void DrawScrollbarAt(ID2D1DeviceContext* context, RECT body, int contentHeight,
    int visibleHeight, int scrollOffset, bool hovered, bool lightTheme, float cellScale)
{
    if (contentHeight <= visibleHeight || visibleHeight <= 0) return;
    if (!hovered) return;

    const auto geometry = snowdesktop::widget_scroll_rules::
        ResolveScrollbarAxisGeometry(
            body.top, body.bottom, contentHeight,
            visibleHeight, scrollOffset, cellScale);
    if (geometry.maximum <= 0 || geometry.TrackExtent() <= 0) return;

    const int trackWidth = std::max(2, static_cast<int>(std::round(5.0f * cellScale)));
    const int trackMargin = std::max(1, static_cast<int>(std::round(2.0f * cellScale)));
    int trackLeft = body.right - trackWidth - trackMargin;
    const int trackTop = geometry.trackStart;
    const int trackBottom = geometry.trackEnd;

    // Track background
    RECT trackRect = MakeRect(trackLeft, trackTop, trackLeft + trackWidth, trackBottom);
    ComPtr<ID2D1SolidColorBrush> trackBrush;
    context->CreateSolidColorBrush(
        lightTheme ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.08f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f), &trackBrush);
    if (trackBrush)
    {
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            D2D1::RectF((float)trackRect.left, (float)trackRect.top,
                        (float)trackRect.right, (float)trackRect.bottom),
            (float)trackWidth / 2.0f, (float)trackWidth / 2.0f);
        context->FillRoundedRectangle(rr, trackBrush.Get());
    }

    RECT thumbRect = MakeRect(trackLeft, geometry.thumbStart,
        trackLeft + trackWidth, geometry.thumbEnd);

    ComPtr<ID2D1SolidColorBrush> thumbBrush;
    context->CreateSolidColorBrush(
        lightTheme ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.28f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.35f), &thumbBrush);
    if (thumbBrush)
    {
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            D2D1::RectF((float)thumbRect.left, (float)thumbRect.top,
                        (float)thumbRect.right, (float)thumbRect.bottom),
            (float)trackWidth / 2.0f, (float)trackWidth / 2.0f);
        context->FillRoundedRectangle(rr, thumbBrush.Get());
    }
}

void DrawHorizontalScrollbarAt(ID2D1DeviceContext* context, RECT body,
    int contentWidth, int visibleWidth, int scrollOffset, bool hovered,
    bool lightTheme, float cellScale)
{
    if (contentWidth <= visibleWidth || visibleWidth <= 0 || !hovered) return;

    const auto geometry = snowdesktop::widget_scroll_rules::
        ResolveScrollbarAxisGeometry(
            body.left, body.right, contentWidth,
            visibleWidth, scrollOffset, cellScale);
    if (geometry.maximum <= 0 || geometry.TrackExtent() <= 0) return;

    const int trackHeight = std::max(
        2, static_cast<int>(std::round(5.0f * cellScale)));
    const int trackMargin = std::max(
        1, static_cast<int>(std::round(2.0f * cellScale)));
    const int trackLeft = geometry.trackStart;
    const int trackRight = geometry.trackEnd;
    const int trackTop = body.bottom - trackHeight - trackMargin;

    ComPtr<ID2D1SolidColorBrush> trackBrush;
    context->CreateSolidColorBrush(
        lightTheme ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.08f)
                   : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f),
        &trackBrush);
    if (trackBrush)
    {
        const auto track = D2D1::RoundedRect(D2D1::RectF(
            static_cast<float>(trackLeft), static_cast<float>(trackTop),
            static_cast<float>(trackRight),
            static_cast<float>(trackTop + trackHeight)),
            static_cast<float>(trackHeight) * 0.5f,
            static_cast<float>(trackHeight) * 0.5f);
        context->FillRoundedRectangle(track, trackBrush.Get());
    }

    ComPtr<ID2D1SolidColorBrush> thumbBrush;
    context->CreateSolidColorBrush(
        lightTheme ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.28f)
                   : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.35f),
        &thumbBrush);
    if (thumbBrush)
    {
        const auto thumb = D2D1::RoundedRect(D2D1::RectF(
            static_cast<float>(geometry.thumbStart), static_cast<float>(trackTop),
            static_cast<float>(geometry.thumbEnd),
            static_cast<float>(trackTop + trackHeight)),
            static_cast<float>(trackHeight) * 0.5f,
            static_cast<float>(trackHeight) * 0.5f);
        context->FillRoundedRectangle(thumb, thumbBrush.Get());
    }
}

/**
 * @brief 绘制组件滚动条（通过 DrawScrollbarAt 实现）
 * @param context D2D 设备上下文
 * @param hovered 鼠标是否悬停在组件上
 */
void WidgetContainer::DrawScrollbar(ID2D1DeviceContext* context, bool hovered) const
{
    const RECT viewport = GetScrollbarViewportRect();
    const int visible = GetVisibleContentHeight();
    const int content = std::max(
        GetTotalContentHeight(), visible + GetMaxScrollOffset());
    const bool active = app_ &&
        app_->widgetScrollbarDragging_ &&
        app_->widgetScrollbarDragContainer_ == this;
    DrawScrollbarAt(context, viewport, content,
        visible, GetScrollOffset(), hovered || active,
        UsesLightContentTheme(), GetCellScale());
}

// ── Cached clip geometry ─────────────────────────────────────

ID2D1Geometry* WidgetContainer::GetCachedClipGeometry(
    ID2D1Factory1* factory, const RECT& frame, float radius)
{
    return snowdesktop::ResolveWidgetClipGeometry(factory, frame, radius,
        cachedClipGeometry_, cachedClipFrame_, cachedClipRadius_);
}

// ── DrawChrome ────────────────────────────────────────────────

/**
 * @brief 绘制组件装饰层（背景、边框、内容、渐变底栏、标题、缩放手柄、按钮、滚动条）
 * @param context D2D 设备上下文
 * @param mousePt 当前鼠标位置
 */
void WidgetContainer::DrawHoverRollSnapshot(ID2D1DeviceContext* context, POINT mousePt)
{
    const DesktopApp::InlineFolderPreviewProjection projection(!IsPreviewRendering() ? app_ : nullptr,
        data_ ? data_->id : std::wstring{});
    const bool showingFolderPreview = !IsPreviewRendering() && app_ && data_ && app_->GetInlineFolderPreviewData(*data_);
    const int previousScroll = showingFolderPreview ? app_->popupScrollOffset_ : 0;
    const int previousModelScroll = showingFolderPreview ? app_->dockFolderPopupWidget_.scrollOffset : 0;
    struct SnapshotScope
    {
        bool& drawing;
        ~SnapshotScope() { drawing = false; }
    };
    {
        const SnapshotScope snapshot{drawingHoverRollSnapshot_};
        drawingHoverRollSnapshot_ = true;
        DrawChrome(context, mousePt);
    }
    if (showingFolderPreview)
    {
        // The expanded image is clipped by the roll animation. Keep the live
        // interaction bounds and scroll position for the next normal frame.
        app_->folderPreview_->SetInlineGeometry(*this);
        app_->popupRect_ = app_->dockFolderPopupWidget_.bounds = *app_->folderPreview_->inlineBounds;
        app_->popupScrollOffset_ = previousScroll;
        app_->dockFolderPopupWidget_.scrollOffset = previousModelScroll;
    }
}

void WidgetContainer::DrawChrome(ID2D1DeviceContext* context, POINT mousePt)
{
    if (!data_ || !context || !app_) return;
    if (IsPopupHosted() && (!app_->IsGroupedWidget(*data_) || app_->IsPresentedStackStorage(*data_)) &&
        (snowdesktop::single_cell_widget::IsDesktopSingleCell(*data_) || UsesNativeDragPresentation()))
    {
        ScopedDesktopFrame desktop(hostedFrameActive_, popupFrameActive_);
        DrawChrome(context, mousePt);
        return;
    }

    if (IsSingleCellIconMode())
    {
        const RECT frame = IsPreviewRendering() ? GetFrameRect() : data_->bounds;
        const RECT icon = GetSingleCellIconRect();
        if (IsRectEmpty(&frame) || IsRectEmpty(&icon)) return;
        const bool desktopMarquee = !IsPreviewRendering() && app_->marqueeActive_ &&
            !app_->marqueeDockFolderPopup_ && app_->marqueeWidgetIndex_ >= app_->widgets_.size();
        Widget::Draw(context, frame,
            desktopMarquee ? 0 : data_->selected ? 2 : PtInRect(&frame, mousePt) ? 1 : 0);

        if (desktopMarquee || snowdesktop::lua_stack::PositionLocked(app_->widgets_, *data_)) return;

        const auto arc = snowdesktop::single_cell_widget::ResolveArc(icon, GetCellScale());
        const bool handleHovered = PtInRect(&frame, mousePt) ||
            snowdesktop::single_cell_widget::HitArc(arc, mousePt);
        if (!handleHovered) return;
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> path;
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        auto* factory = app_->GetD2DFactory();
        if (factory && SUCCEEDED(factory->CreatePathGeometry(&path)) &&
            SUCCEEDED(path->Open(&sink)))
        {
            sink->BeginFigure(D2D1::Point2F(arc.centerX + arc.radius, arc.centerY), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(arc.centerX, arc.centerY + arc.radius),
                D2D1::SizeF(arc.radius, arc.radius), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            if (SUCCEEDED(sink->Close()))
            {
                Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
                Microsoft::WRL::ComPtr<ID2D1StrokeStyle> stroke;
                auto properties = D2D1::StrokeStyleProperties();
                properties.startCap = properties.endCap = D2D1_CAP_STYLE_ROUND;
                const auto color = app_->IsLightContentTheme()
                    ? D2D1::ColorF(0.12f, 0.16f, 0.22f, 0.95f)
                    : D2D1::ColorF(1, 1, 1, 0.95f);
                if (SUCCEEDED(context->CreateSolidColorBrush(color, &brush)) &&
                    SUCCEEDED(factory->CreateStrokeStyle(properties, nullptr, 0, &stroke)))
                    context->DrawGeometry(path.Get(), brush.Get(), arc.stroke, stroke.Get());
            }
        }
        return;
    }

    RECT frame = GetFrameRect();
    RECT body = GetBodyRect();
    if (frame.right <= frame.left || body.bottom <= body.top) return;
    std::optional<snowdesktop::ItemTitleRenderer::GridTitlePaint> gridTitles;
    if (!IsPreviewRendering() && !drawingHoverRollSnapshot_)
        gridTitles.emplace(app_->itemTitleRenderer_, context, data_->id,
            snowdesktop::ItemTitleRenderer::GridTitleSurface::Widget);
    const DesktopApp::InlineFolderPreviewProjection previewProjection(!IsPreviewRendering() ? app_ : nullptr, data_->id);
    const auto& preview = app_->folderPreview_;
    const bool showingFolderPreview = !IsPreviewRendering() && preview && preview->inlineBounds && preview->hostWidgetId == data_->id;
    if (showingFolderPreview && !IsPreviewRendering())
    {
        const RECT titleBar = GetMoveHandleRect();
        const RECT title = GetTitleRect();
        const RECT resize = GetResizeHandleRect();
        if (!EqualRect(&frame, &*preview->inlineBounds) || !EqualRect(&titleBar, &preview->inlineTitleBar) ||
            !EqualRect(&title, &preview->inlineTitle) || !EqualRect(&resize, &preview->inlineResizeHandle) ||
            GetCellScale() != preview->inlineScale)
        {
            app_->folderPreview_->SetInlineGeometry(*this);
            app_->dockFolderPopupWidget_.bounds = frame;
            app_->dockFolderPopupWidget_.gridSpan = data_->ViewSpan();
            app_->popupPageId_ = data_->gridCell.pageId;
        }
    }

    const bool selected = data_->selected;
    const bool ownsPopup = !app_->popupAnimation_.IsHidden() &&
        app_->IsCollectionPopupHostedByFloatingWindow() &&
        (app_->GetOpenPopupWidget() == data_ ||
            (app_->dockFolderPopupOpen_ && app_->dockFolderPopupMappingWidgetId_ == data_->id));
    const bool hoverExpandable = !IsHosted() && UsesTopTitleBar() &&
        data_->ViewCollapsed() && data_->ViewExpandOnHover();
    const bool retainSelectionOutline = data_->ViewHoverOnly() || hoverExpandable || data_->privacyMode ||
        (app_->keyboardNavVisualFocus_ && !app_->keyboardNavInsideWidget_);
    const bool drawFocusOutline = !IsPreviewRendering() &&
        (ownsPopup || (selected && retainSelectionOutline));
    const bool hovered = IsPreviewInteractive() &&
        PtInRect(&frame, mousePt) != FALSE;
    const bool lightTheme = UsesLightContentTheme();

    const auto& borderAppearance = app_->CurrentPersonalization();
    const D2D1::ColorF fillColor(borderAppearance.widgetBgR, borderAppearance.widgetBgG,
        borderAppearance.widgetBgB, borderAppearance.widgetAlpha);
    const D2D1::ColorF borderColor(borderAppearance.widgetBorderR, borderAppearance.widgetBorderG,
        borderAppearance.widgetBorderB, borderAppearance.widgetBorderAlpha);
    const float gradientEndA = borderAppearance.gradientEndA;
    const float radius = static_cast<float>(Cu(borderAppearance.cornerRadius));
    const float configuredStroke = std::clamp(
        borderAppearance.widgetBorderWidth,
        kMinimumWidgetBorderWidth, kMaximumWidgetBorderWidth);
    const float strokeW = drawFocusOutline
        ? std::max(1.6f, configuredStroke) : configuredStroke;

    // ── 1. Background (defer the outline until after content) ──
    PersonalizationSettings backgroundAppearance = borderAppearance;
    backgroundAppearance.widgetEdgeHighlightEnabled = false;
    const D2D1_COLOR_F transparentBorder = D2D1::ColorF(0, 0.0f);
    app_->DrawWidgetPanelBackground(context, frame, radius, fillColor, transparentBorder,
        false, strokeW, &backgroundAppearance, ShouldRegisterBackdrop());

    // ── 2. Content (clipped to rounded frame via cached geometry) ──
    if (!IsCollapsed())
    {
        auto* factory = app_->GetD2DFactory();
        ID2D1Geometry* clipGeo = GetCachedClipGeometry(factory, frame, radius);
        const snowdesktop::ScopedIconBackdropClip nativeIconClip(context, frame, clipGeo);
        if (clipGeo)
            context->PushLayer(D2D1::LayerParameters(
                D2D1::RectF((float)frame.left, (float)frame.top, (float)frame.right, (float)frame.bottom),
                clipGeo), nullptr);

        if (showingFolderPreview)
            app_->DrawCollectionPopup(context, false, &*preview->inlineBounds);
        else if (IsSingleCellPresentation()) DrawSingleCellContents(context, body);
        else DrawContent(context, body);
        if (!showingFolderPreview && !IsPreviewRendering())
            app_->DrawFileDropPlaceholders(context, data_, this);

        if (clipGeo) context->PopLayer();
    }

    const bool largeFolder = IsLargeFolderMode();
    // Large folders omit the bottom title only while the inline Show all cell
    // (or a titleless grid) already owns the name; an ordinary final cell keeps
    // the bottom title as the collection's only visible name. The bar overlays
    // the content edge instead of reserving height.
    const bool bottomBarTitle = !HidesBottomBarTitle();
    // Paint the footer over the unchanged cells. HitTestWidget owns input in the bar.
    // ── 3. Gradient bottom bar (reuses cached geometry for clip) ──
    const bool locked = snowdesktop::lua_stack::PositionLocked(app_->widgets_, *data_);
    const bool showBar = HasPersistentStorageBar(*data_) || (hovered && !locked);
    const bool showGradient = bottomBarTitle && showBar;
    if (showGradient)
    {
        const bool topTitle = UsesTopTitleBar();
        RECT gradRect = topTitle
            ? RECT{frame.left, frame.top, frame.right, body.top}
            : RECT{frame.left,
                std::max<LONG>(body.top, frame.bottom - Cu(GetBarHeight() * 1.5f)),
                frame.right, frame.bottom};
        if (gradRect.bottom > gradRect.top && !IsRectEmptyRect(gradRect))
        {
            ComPtr<ID2D1GradientStopCollection> stops;
            D2D1_GRADIENT_STOP sd[] = {
                { 0.0f, D2D1::ColorF(fillColor.r, fillColor.g, fillColor.b, topTitle ? gradientEndA : 0.0f) },
                { 1.0f, D2D1::ColorF(fillColor.r, fillColor.g, fillColor.b, topTitle ? 0.0f : gradientEndA) },
            };
            if (SUCCEEDED(context->CreateGradientStopCollection(sd, 2, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &stops)) && stops)
            {
                ComPtr<ID2D1LinearGradientBrush> brush;
                if (SUCCEEDED(context->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(
                        D2D1::Point2F(0.0f, (float)gradRect.top),
                        D2D1::Point2F(0.0f, (float)gradRect.bottom)),
                    stops.Get(), &brush)) && brush)
                {
                    auto* factory = app_->GetD2DFactory();
                    ID2D1Geometry* clipGeo = GetCachedClipGeometry(factory, frame, radius);
                    bool pushed = false;
                    if (clipGeo)
                    {
                        context->PushLayer(D2D1::LayerParameters(
                            D2D1::RectF((float)frame.left, (float)frame.top, (float)frame.right, (float)frame.bottom),
                            clipGeo), nullptr);
                        pushed = true;
                    }
                    context->FillRectangle(
                        D2D1::RectF((float)gradRect.left, (float)gradRect.top,
                                     (float)gradRect.right, (float)gradRect.bottom),
                        brush.Get());
                    if (pushed) context->PopLayer();
                }
            }
        }
    }

    // ── 4. Bottom-bar items (on top of gradient, visibility per bottomBarHover) ──
    // Large folders without a bottom title show only the resize dot over their
    // content on hover. Otherwise the regular title-bar rules apply, so an
    // exactly filled collection keeps its bottom title and rename anchor.
    const bool showHandle = showingFolderPreview || (bottomBarTitle ? showBar : hovered && !locked);

    if (showHandle)
    {
        // Top title: larger centered text, without a shadow.
        const bool demoCollectionTitle =
            app_->ShouldUseDemoCollectionIdentity(data_);
        const std::wstring displayTitle = showingFolderPreview ? app_->dockFolderPopupWidget_.title : demoCollectionTitle
            ? app_->GetDemoCollectionCategoryTitle(*data_)
            : data_->title;
        if (bottomBarTitle && !displayTitle.empty() && (showingFolderPreview || data_->showTitle))
        {
            RECT titleRect = GetTitleRect();
            LONG tw = titleRect.right - titleRect.left;
            LONG th = titleRect.bottom - titleRect.top;
            if (tw > 0 && th > 0 && app_->GetDWriteFactory())
            {
                auto* dwrite = app_->GetDWriteFactory();
                auto titleWeight = static_cast<DWRITE_FONT_WEIGHT>(
                    snowdesktop::font_weight_rules::RenderedWeight(
                        UsesTopTitleBar() ? DWRITE_FONT_WEIGHT_SEMI_BOLD
                            : app_->GetItemFontWeight(), lightTheme));
                IDWriteTextFormat* fmt = GetCuTextFormatWeight(UsesTopTitleBar()
                    ? GetBarHeight() * 18.0f / 34.0f
                    : GetBarHeight() * 0.542f, titleWeight, UsesTopTitleBar());
                if (fmt)
                {
                    ComPtr<IDWriteTextLayout> layout;
                    dwrite->CreateTextLayout(displayTitle.c_str(),
                        static_cast<UINT32>(displayTitle.size()), fmt,
                        (float)tw, (float)th, &layout);
                    if (layout)
                    {
                        layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                        ComPtr<IDWriteInlineObject> ellipsis;
                        if (SUCCEEDED(dwrite->CreateEllipsisTrimmingSign(fmt, &ellipsis)))
                            layout->SetTrimming(&trimming, ellipsis.Get());
                        if (!lightTheme && !UsesTopTitleBar())
                        {
                            if (auto shadowBrush = app_->drawing_.GetSolidBrush(
                                context, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.72f)))
                                context->DrawTextLayout(
                                    D2D1::Point2F((float)titleRect.left + Cu(1.0f), (float)titleRect.top + Cu(1.0f)),
                                    layout.Get(), shadowBrush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                        }

                        if (auto textBrush = app_->drawing_.GetSolidBrush(context, lightTheme
                            ? D2D1::ColorF(0.11f, 0.13f, 0.17f, 0.82f)
                            : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f)))
                            snowdesktop::DrawColorTextLayout(context,
                                D2D1::Point2F((float)titleRect.left, (float)titleRect.top),
                                layout.Get(), textBrush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                }
            }
        }

        // Resize handle dot
        if (!locked && !IsCollapsed())
        {
            RECT rh = GetResizeHandleRect();
            const int dot = Cu(GetResizeBarHeight() * 0.333f);
            int cx = rh.left + (rh.right - rh.left) / 2;
            int cy = rh.top + (rh.bottom - rh.top) / 2;
            D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(
                D2D1::RectF((float)(cx - dot/2), (float)(cy - dot/2),
                             (float)(cx + dot/2), (float)(cy + dot/2)),
                static_cast<float>(Cu(4.0f * GetResizeBarHeight() / 24.0f)), static_cast<float>(Cu(4.0f * GetResizeBarHeight() / 24.0f)));
            D2D1::ColorF dotFill = selected
                ? D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.62f)
                : (lightTheme
                    ? D2D1::ColorF(0.06f, 0.08f, 0.12f, 0.34f)
                    : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.34f));
            D2D1::ColorF dotStroke = lightTheme
                ? D2D1::ColorF(0.06f, 0.08f, 0.12f, 0.50f)
                : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.50f);

            if (auto b = app_->drawing_.GetSolidBrush(context, dotFill))
                context->FillRoundedRectangle(pill, b.Get());
            if (auto b = app_->drawing_.GetSolidBrush(context, dotStroke))
                context->DrawRoundedRectangle(pill, b.Get(), 1.0f);
        }

        if (UsesTopTitleBar())
        {
            const RECT button = GetCollapseButtonRect();
            const bool hot = !IsPreviewRendering() && PtInRect(&button, mousePt);
            const auto color = lightTheme
                ? D2D1::ColorF(0.11f, 0.13f, 0.17f, hot ? 1.0f : 0.72f)
                : D2D1::ColorF(1.0f, 1.0f, 1.0f, hot ? 1.0f : 0.80f);
            const bool hoverExpanded = !IsHosted() && data_->ViewExpandOnHover() &&
                app_->CanFoldWidget(*data_) && app_->widgetHoverExpansion_.contains(data_->id);
            D2D1_MATRIX_3X2_F previousTransform;
            context->GetTransform(&previousTransform);
            if (!hoverExpanded && !IsCollapsed())
                context->SetTransform(D2D1::Matrix3x2F::Rotation(90.0f,
                    D2D1::Point2F((button.left + button.right) * 0.5f,
                        (button.top + button.bottom) * 0.5f)) * previousTransform);
            if (auto* format = GetCuFluentTextFormat(14.0f * GetBarScale()))
                app_->DrawD2DText(context,
                    hoverExpanded ? snowdesktop::menu_fluent_glyphs::kPin
                                  : snowdesktop::menu_fluent_glyphs::kChevronRight,
                    button, format, color);
            context->SetTransform(previousTransform);
        }

        // Subclass buttons
        {
            RECT handle = GetMoveHandleRect();
            if (!largeFolder && !IsSingleCellPresentation())
                DrawButtons(context, handle, hovered);
        }
    }

    // ── Scrollbar (on top of everything, hover only) ──────────
    if (!showingFolderPreview && !IsCollapsed() && !IsSingleCellPresentation())
        DrawScrollbar(context, hovered);

    // Draw the outline once, above content and the title gradient. Translucent
    // borders would darken if drawn both below and above these layers.
    app_->DrawWidgetPanelBorder(context, frame, radius,
        borderColor, drawFocusOutline, strokeW);
    if (!drawFocusOutline)
        (void)app_->DrawWidgetPanelEdgeHighlight(
            context, frame, radius, fillColor, &borderAppearance);
}

void WidgetContainer::DrawPreview(ID2D1DeviceContext* context, RECT frame,
    const snowdesktop::WidgetRenderOptions& options)
{
    const auto* previous = renderOptions_;
    renderOptions_ = &options;
    SetHostedFrame(&frame);
    DrawChrome(context, options.pointer);
    SetHostedFrame(nullptr);
    renderOptions_ = previous;
}

WidgetHit WidgetContainer::HitTestRendererFrame(POINT pt) const
{
    return app_->HitTestStandaloneWidget(app_->FindWidgetIndexById(data_->id), pt);
}

template<typename Native>
static std::unique_ptr<Widget> CreateStorageWidget(DesktopWidget* data, DesktopApp* app)
{
    if (data->HasCollectionRenderer()) return std::make_unique<ScriptedStorage<Native>>(data, app);
    return std::make_unique<Native>(data, app);
}

// ── Factory ─────────────────────────────────────────────────

/**
 * @brief 组件工厂函数，根据类型创建对应的具体组件实例
 * @param data 桌面组件数据
 * @param app 桌面应用实例
 * @return 组件实例的唯一指针，类型不匹配时返回 nullptr
 */
std::unique_ptr<Widget> CreateWidget(DesktopWidget* data, DesktopApp* app)
{
    if (!data) return nullptr;
    switch (data->type)
    {
    case DesktopWidgetType::Collection:
        return CreateStorageWidget<Collection>(data, app);
    case DesktopWidgetType::CollectionGroup:
        return CreateStorageWidget<CollectionGroup>(data, app);
    case DesktopWidgetType::FileGroup:
        return CreateStorageWidget<FileGroup>(data, app);
    case DesktopWidgetType::FileCategories:
        return CreateStorageWidget<FileCategories>(data, app);
    case DesktopWidgetType::FolderMapping:
        return CreateStorageWidget<FolderMapping>(data, app);
    case DesktopWidgetType::LuaScript:
    case DesktopWidgetType::LuaStack:
        return std::make_unique<LuaScript>(data, app);
    case DesktopWidgetType::Guide:
        return std::make_unique<GuideWidget>(data, app);
    }
    return nullptr;
}
