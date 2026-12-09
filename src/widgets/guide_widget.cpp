/**
 * @file guide_widget.cpp
 * @brief GuideWidget —— 新页面欢迎卡片的实现
 */

#include "guide_widget.h"
#include "ui/render/d2d_color_text.h"
#include "app/app.h"
#include "common/utils.h"
#include "common/l10n.h"

#include <algorithm>
#include <cmath>

const GuideWidget::Layout& GuideWidget::GetLayout(RECT body) const
{
    auto* factory = app_ ? app_->GetDWriteFactory() : nullptr;
    const LONG width = body.right - body.left;
    const LONG height = body.bottom - body.top;
    auto& layout = layout_;
    if (!factory || !data_ || width < 4 || height < 4)
    {
        layout = {};
        return layout;
    }
    const auto* language = Locale::Instance().GetLanguage();
    const float fontScale = FontCu(1.0f);
    if (EqualRect(&layout.body, &body) && layout.revision == app_->layoutPassRevision_ &&
        layout.details == detailsExpanded_ && layout.fontScale == fontScale && layout.language == language)
        return layout;

    layout = {};
    layout.body = body;
    layout.revision = app_->layoutPassRevision_;
    layout.details = detailsExpanded_;
    layout.fontScale = fontScale;
    layout.language = language;

    const bool compact = width < Cu(270.0f) || height < Cu(160.0f);
    const LONG insetX = std::min<LONG>(Cu(22.0f), width / 10);
    const LONG insetY = std::min<LONG>(Cu(16.0f), height / 12);
    const LONG contentWidth = std::min<LONG>(width - 2 * insetX, Cu(410.0f));
    const LONG left = body.left + (width - contentWidth) / 2;
    const LONG right = left + contentWidth;
    const LONG availableHeight = height - 2 * insetY;
    const auto measure = [&](TextLine& line, const std::wstring& value,
                             IDWriteTextFormat* format, LONG lineWidth) {
        if (!format || value.empty() || lineWidth <= 0) return;
        if (FAILED(factory->CreateTextLayout(value.c_str(), static_cast<UINT32>(value.size()),
                format, static_cast<float>(lineWidth), 4096.0f, &line.text))) return;
        line.text->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        line.text->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        DWRITE_TEXT_METRICS metrics{};
        if (SUCCEEDED(line.text->GetMetrics(&metrics)))
            line.height = static_cast<LONG>(std::ceil(metrics.height));
    };

    const auto page = std::find(app_->savedPageIds_.begin(), app_->savedPageIds_.end(), data_->gridCell.pageId);
    const auto pageIndex = page == app_->savedPageIds_.end() ? 0 : static_cast<int>(page - app_->savedPageIds_.begin());
    const auto pageName = app_->GetPageDisplayName(pageIndex);
    const std::wstring title = detailsExpanded_ ? std::wstring(_LW("guide.details_title"))
        : app_->savedPageNames_.contains(data_->gridCell.pageId) ? pageName
        : _LFW("guide.new_page_title", std::to_wstring(pageIndex + 1));
    measure(layout.title, title, GetCuTextFormatWeight(compact ? 19.0f : 24.0f,
        DWRITE_FONT_WEIGHT_SEMI_BOLD, false), contentWidth);
    auto* smallFormat = GetCuTextFormatWeight(12.0f, DWRITE_FONT_WEIGHT_NORMAL, false);
    auto* bodyFormat = GetCuTextFormatWeight(compact ? 13.0f : 15.0f, DWRITE_FONT_WEIGHT_NORMAL, false);
    if (detailsExpanded_)
    {
        measure(layout.status, _LFW("guide.named_page_status", pageName,
            std::to_wstring(std::max<size_t>(1, app_->savedPageIds_.size())),
            std::to_wstring(app_->gridPages_.size())), smallFormat, contentWidth);
        constexpr std::array keys{"guide.details_pages", "guide.details_drag", "guide.details_remove"};
        for (size_t i = 0; i < keys.size(); ++i)
            measure(layout.descriptions[i], std::wstring(L"•  ") + _LW(keys[i]), bodyFormat, contentWidth);
    }
    else
    {
        measure(layout.descriptions.front(), _LW("guide.new_page_subtitle"), bodyFormat, contentWidth);
        measure(layout.footer, _LW("guide.remove_hint"), smallFormat, contentWidth);
    }

    const LONG buttonGap = std::min<LONG>(Cu(8.0f), contentWidth / 5);
    const bool stacked = contentWidth < Cu(214.0f) && height >= Cu(210.0f);
    const LONG firstWidth = stacked ? contentWidth : (contentWidth - buttonGap) / 2;
    const LONG secondWidth = stacked ? contentWidth : contentWidth - buttonGap - firstWidth;
    const LONG labelInset = std::min<LONG>(Cu(8.0f), firstWidth / 5);
    auto* buttonFormat = GetCuTextFormatWeight(compact ? 13.0f : 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, true);
    measure(layout.primaryLabel, _LW("guide.add_widget"), buttonFormat, firstWidth - 2 * labelInset);
    measure(layout.secondaryLabel, detailsExpanded_ ? _LW("guide.back") : _LW("guide.learn_more"),
        buttonFormat, secondWidth - 2 * labelInset);
    const LONG buttonHeight = std::min<LONG>(availableHeight / (stacked ? 4 : 3),
        std::max<LONG>(Cu(compact ? 34.0f : 38.0f),
            std::max(layout.primaryLabel.height, layout.secondaryLabel.height) + Cu(10.0f)));
    const LONG actionsHeight = stacked ? 2 * buttonHeight + buttonGap : buttonHeight;

    const LONG rowGap = Cu(compact ? 5.0f : 7.0f);
    const LONG actionGap = Cu(compact ? 10.0f : 14.0f);
    const LONG footerGap = Cu(7.0f);
    const std::array rows{&layout.title, &layout.status, &layout.descriptions[0],
        &layout.descriptions[1], &layout.descriptions[2]};
    LONG textHeight = 0;
    for (const auto* row : rows)
        if (row->height > 0) textHeight += row->height + (textHeight > 0 ? rowGap : 0);
    const LONG availableForText = std::max<LONG>(0, availableHeight - actionsHeight - actionGap);
    const bool showFooter = layout.footer.height > 0 &&
        textHeight + footerGap + layout.footer.height <= availableForText;
    const LONG footerHeight = showFooter ? footerGap + layout.footer.height : 0;
    textHeight = std::min(textHeight, availableForText - footerHeight);
    const LONG actionsGap = textHeight > 0 ? actionGap : 0;
    const LONG contentHeight = textHeight + actionsGap + actionsHeight + footerHeight;
    LONG y = body.top + (height - contentHeight) / 2;
    const LONG textBottom = y + textHeight;
    const auto placeLine = [](TextLine& line, RECT rect) {
        if (!line.text || IsRectEmpty(&rect)) return;
        line.bounds = rect;
        line.text->SetMaxHeight(static_cast<float>(rect.bottom - rect.top));
    };
    for (auto* row : rows)
    {
        if (row->height <= 0 || y >= textBottom) continue;
        const LONG bottom = std::min(textBottom, y + row->height);
        placeLine(*row, {left, y, right, bottom});
        y = bottom + rowGap;
    }
    y = textBottom + actionsGap;
    layout.primaryButton = {left, y, left + firstWidth, y + buttonHeight};
    const LONG secondTop = stacked ? y + buttonHeight + buttonGap : y;
    layout.secondaryButton = {right - secondWidth, secondTop, right, secondTop + buttonHeight};
    const auto placeLabel = [&](TextLine& label, RECT button) {
        if (!label.text) return;
        label.text->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        InflateRect(&button, -labelInset, 0);
        placeLine(label, button);
    };
    placeLabel(layout.primaryLabel, layout.primaryButton);
    placeLabel(layout.secondaryLabel, layout.secondaryButton);
    if (showFooter)
    {
        y = layout.secondaryButton.bottom + footerGap;
        placeLine(layout.footer, {left, y, right, y + layout.footer.height});
    }
    return layout;
}

void GuideWidget::CollectControlRegions(std::vector<WidgetControlRegion>& regions) const
{
    WidgetContainer::CollectControlRegions(regions);
    const auto& layout = GetLayout(GetBodyRect());
    AddControlRegion(regions, L"add", L"Add widget", layout.primaryButton, WidgetHit::GuideAddWidgetBtn);
    AddControlRegion(regions, L"details", L"Details", layout.secondaryButton, WidgetHit::GuideDetailsBtn);
}

WidgetHit GuideWidget::HitTestWidget(POINT pt) const
{
    const WidgetHit base = WidgetContainer::HitTestWidget(pt);
    if (base != WidgetHit::Content)
        return base;

    const auto& layout = GetLayout(GetBodyRect());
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

    const auto& layout = GetLayout(body);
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

    const auto drawLine = [&](const TextLine& line, const D2D1_COLOR_F& color) {
        if (!line.text || IsRectEmpty(&line.bounds)) return;
        const auto brush = app_->drawing_.GetSolidBrush(context, color);
        if (brush)
            snowdesktop::DrawColorTextLayout(context, D2D1::Point2F(static_cast<float>(line.bounds.left),
                static_cast<float>(line.bounds.top)), line.text.Get(), brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    drawLine(layout.title, primaryText);
    drawLine(layout.status, hintText);
    for (const auto& description : layout.descriptions) drawLine(description, secondaryText);
    drawLine(layout.primaryLabel, primaryButtonText);
    drawLine(layout.secondaryLabel, primaryText);
    drawLine(layout.footer, hintText);
}
