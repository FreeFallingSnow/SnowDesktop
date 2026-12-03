/**
 * @file guide_widget.cpp
 * @brief GuideWidget —— 新页面欢迎卡片的实现
 */

#include "guide_widget.h"
#include "app/app.h"
#include "common/utils.h"
#include "common/l10n.h"

#include <algorithm>

GuideWidget::Layout GuideWidget::GetLayout(RECT body) const
{
    Layout layout{};
    const LONG width = body.right - body.left;
    const LONG height = body.bottom - body.top;
    if (width < 4 || height < 4) return layout;

    layout.compact = width < Cu(270.0f) || height < Cu(150.0f);
    const LONG insetX = std::min<LONG>(Cu(22.0f), width / 10);
    const LONG insetY = std::min<LONG>(Cu(16.0f), height / 12);
    const LONG left = body.left + insetX;
    const LONG right = body.right - insetX;
    const LONG top = body.top + insetY;
    const LONG bottom = body.bottom - insetY;
    const LONG gap = std::min<LONG>(Cu(8.0f), (right - left) / 5);
    const LONG buttonHeight = std::min<LONG>(Cu(layout.compact ? 34.0f : 38.0f), height / 3);
    const bool stackedButtons = right - left < Cu(210.0f) && height >= Cu(200.0f);
    const bool showFooter = !detailsExpanded_ && height >= Cu(136.0f);
    const LONG buttonsBottom = showFooter ? bottom - Cu(21.0f) : bottom;
    const LONG buttonTop = buttonsBottom - buttonHeight;

    if (stackedButtons)
    {
        layout.secondaryButton = {left, buttonTop, right, buttonsBottom};
        layout.primaryButton = {left, buttonTop - gap - buttonHeight, right, buttonTop - gap};
    }
    else
    {
        const LONG middle = left + (right - left - gap) / 2;
        layout.primaryButton = {left, buttonTop, middle, buttonsBottom};
        layout.secondaryButton = {middle + gap, buttonTop, right, buttonsBottom};
    }
    if (showFooter) layout.footer = {left, buttonsBottom + Cu(4.0f), right, bottom};

    const LONG textBottom = std::max<LONG>(top, layout.primaryButton.top - Cu(8.0f));
    layout.title = {left, top, right, std::min<LONG>(textBottom, top + Cu(layout.compact ? 28.0f : 34.0f))};
    layout.content = {left, std::min<LONG>(textBottom, layout.title.bottom + Cu(4.0f)), right, textBottom};
    return layout;
}

void GuideWidget::CollectControlRegions(std::vector<WidgetControlRegion>& regions) const
{
    WidgetContainer::CollectControlRegions(regions);
    const auto layout = GetLayout(GetBodyRect());
    AddControlRegion(regions, L"add", L"Add widget", layout.primaryButton, WidgetHit::GuideAddWidgetBtn);
    AddControlRegion(regions, L"details", L"Details", layout.secondaryButton, WidgetHit::GuideDetailsBtn);
}

WidgetHit GuideWidget::HitTestWidget(POINT pt) const
{
    const WidgetHit base = WidgetContainer::HitTestWidget(pt);
    if (base != WidgetHit::Content)
        return base;

    const auto layout = GetLayout(GetBodyRect());
    if (PtInRect(&layout.primaryButton, pt))
        return WidgetHit::GuideAddWidgetBtn;

    if (PtInRect(&layout.secondaryButton, pt))
        return WidgetHit::GuideDetailsBtn;

    return base;
}

void GuideWidget::DrawContent(ID2D1DeviceContext* context, RECT body)
{
    if (!context || !app_ || !data_ || IsRectEmptyRect(body))
        return;

    data_->scrollOffset = 0;

    const auto layout = GetLayout(body);
    if (IsRectEmptyRect(layout.primaryButton)) return;
    const bool lightTheme = UsesLightContentTheme();
    const D2D1_COLOR_F primaryText = lightTheme
        ? D2D1::ColorF(0.06f, 0.08f, 0.12f, 0.94f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f);
    const D2D1_COLOR_F secondaryText = lightTheme
        ? D2D1::ColorF(0.10f, 0.13f, 0.18f, 0.64f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.66f);
    const D2D1_COLOR_F hintText = lightTheme
        ? D2D1::ColorF(0.10f, 0.13f, 0.18f, 0.48f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.50f);
    const D2D1_COLOR_F primaryButtonText = lightTheme
        ? D2D1::ColorF(0.98f, 0.98f, 1.0f, 1.0f)
        : D2D1::ColorF(0.06f, 0.08f, 0.12f, 1.0f);

    size_t pageIndex = 0;
    const auto page = std::find(
        app_->savedPageIds_.begin(), app_->savedPageIds_.end(),
        data_->gridCell.pageId);
    if (page != app_->savedPageIds_.end())
        pageIndex = static_cast<size_t>(page - app_->savedPageIds_.begin());
    const size_t pageCount = std::max<size_t>(1, app_->savedPageIds_.size());
    const size_t monitorCount = app_->gridPages_.size();

    const RECT& primaryButton = layout.primaryButton;
    const RECT& secondaryButton = layout.secondaryButton;
    const bool primaryHovered =
        PtInRect(&primaryButton, app_->lastMousePoint_) != FALSE;
    const bool secondaryHovered =
        PtInRect(&secondaryButton, app_->lastMousePoint_) != FALSE;
    const bool primaryPressed = primaryHovered && app_->mouseDown_ &&
        app_->pendingWidgetButtonAction_ == WidgetHit::GuideAddWidgetBtn;
    const bool secondaryPressed = secondaryHovered && app_->mouseDown_ &&
        app_->pendingWidgetButtonAction_ == WidgetHit::GuideDetailsBtn;

    const D2D1_COLOR_F secondaryFill = lightTheme
        ? D2D1::ColorF(0.04f, 0.08f, 0.14f,
            secondaryPressed ? 0.16f : (secondaryHovered ? 0.11f : 0.065f))
        : D2D1::ColorF(1.0f, 1.0f, 1.0f,
            secondaryPressed ? 0.20f : (secondaryHovered ? 0.14f : 0.085f));
    const D2D1_COLOR_F secondaryStroke = lightTheme
        ? D2D1::ColorF(0.05f, 0.09f, 0.16f, 0.13f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.15f);
    auto primaryFill = primaryText;
    primaryFill.a = primaryPressed ? 0.74f : (primaryHovered ? 1.0f : 0.90f);
    app_->DrawD2DRoundedRectangle(
        context, primaryButton, static_cast<float>(Cu(8.0f)), primaryFill, secondaryStroke);
    app_->DrawD2DRoundedRectangle(
        context, secondaryButton, static_cast<float>(Cu(8.0f)),
        secondaryFill, secondaryStroke);

    IDWriteTextFormat* buttonFormat = GetCuTextFormatWeight(
        layout.compact ? 13.0f : 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, true);
    app_->DrawD2DText(
        context, _LW("guide.add_widget"), primaryButton, buttonFormat, primaryButtonText);
    app_->DrawD2DText(
        context,
        detailsExpanded_ ? _LW("guide.back") : _LW("guide.learn_more"),
        secondaryButton, buttonFormat, primaryText);

    if (!IsRectEmptyRect(layout.footer))
        app_->DrawD2DText(context, _LW("guide.remove_hint"), layout.footer,
            GetCuTextFormatWeight(12.0f, DWRITE_FONT_WEIGHT_NORMAL, false), hintText);

    if (!detailsExpanded_)
    {
        app_->DrawD2DText(
            context,
            app_->savedPageNames_.contains(data_->gridCell.pageId)
                ? app_->GetPageDisplayName(static_cast<int>(pageIndex))
                : _LFW("guide.new_page_title", std::to_wstring(pageIndex + 1)),
            layout.title,
            GetCuTextFormatWeight(layout.compact ? 19.0f : 24.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, false),
            primaryText);

        app_->DrawD2DText(
            context, _LW("guide.new_page_subtitle"), layout.content,
            GetCuTextFormatWeight(layout.compact ? 13.0f : 15.0f, DWRITE_FONT_WEIGHT_NORMAL, false),
            secondaryText, DWRITE_WORD_WRAPPING_WRAP);
        return;
    }

    app_->DrawD2DText(
        context, _LW("guide.details_title"), layout.title,
        GetCuTextFormatWeight(layout.compact ? 19.0f : 24.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, false),
        primaryText);

    RECT status = layout.content;
    status.bottom = std::min<LONG>(status.bottom, status.top + Cu(20.0f));
    app_->DrawD2DText(
        context,
        _LFW("guide.named_page_status",
            app_->GetPageDisplayName(static_cast<int>(pageIndex)),
            std::to_wstring(pageCount),
            std::to_wstring(monitorCount)),
        status,
        GetCuTextFormatWeight(12.5f, DWRITE_FONT_WEIGHT_NORMAL, false),
        hintText);

    const char* detailKeys[] = {
        "guide.details_pages",
        "guide.details_drag",
        "guide.details_remove",
    };
    constexpr size_t detailCount = sizeof(detailKeys) / sizeof(detailKeys[0]);
    const LONG detailTop = std::min<LONG>(layout.content.bottom, status.bottom + Cu(4.0f));
    const LONG rowHeight = (layout.content.bottom - detailTop) / static_cast<LONG>(detailCount);
    for (size_t i = 0; i < detailCount; ++i)
    {
        const LONG rowTop = detailTop + static_cast<LONG>(i) * rowHeight;
        RECT bullet{
            layout.content.left, rowTop, layout.content.right, rowTop + rowHeight,
        };
        std::wstring text = L"•  ";
        text += _LW(detailKeys[i]);
        app_->DrawD2DText(
            context, text, bullet,
            GetCuTextFormatWeight(layout.compact ? 12.0f : 14.0f, DWRITE_FONT_WEIGHT_NORMAL, false),
            secondaryText, DWRITE_WORD_WRAPPING_WRAP);
    }
}
