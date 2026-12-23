#pragma once

#include "item_text_layout_cache.h"
#include "ui/render/scroll_content_clip.h"

#include <d2d1_1.h>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace snowdesktop
{
class D2DDrawing;

class ItemTitleRenderer
{
    struct GridTitleItemState
    {
        std::wstring_view identity;
        std::uintptr_t selectionId = 0;
    };

    struct GridTitleRegion
    {
        RECT titleRect;
        RECT viewport;
        std::wstring identity;
        std::wstring text;
        std::uintptr_t selectionId;
        float offset;
        float maximum;
        float wheelStep;
    };
    using GridTitleRegions = std::unordered_map<std::wstring, std::vector<GridTitleRegion>>;

public:
    enum class GridTitleSurface { Widget, Popup };

    struct Effects
    {
        float opacity = 1.0f;
        float shadowStrength = 1.0f;
        bool operator==(const Effects&) const = default;
    };
    Effects desktopEffects;
    Effects widgetEffects;

    // Popup snapshots and live paints both use the original title style.
    class PopupScope
    {
    public:
        PopupScope(ItemTitleRenderer& renderer, bool popup)
            : renderer_(renderer), previous_(std::exchange(renderer.popup_, popup)) {}
        ~PopupScope() { renderer_.popup_ = previous_; }
        PopupScope(const PopupScope&) = delete;
        PopupScope& operator=(const PopupScope&) = delete;
    private:
        ItemTitleRenderer& renderer_;
        bool previous_;
    };

    class GridTitleItem
    {
    public:
        GridTitleItem(ItemTitleRenderer& renderer, std::wstring_view identity, const bool& selection)
            : renderer_(renderer), previous_(std::exchange(renderer.gridTitleItem_,
                GridTitleItemState{identity, reinterpret_cast<std::uintptr_t>(&selection)})) {}
        ~GridTitleItem() { renderer_.gridTitleItem_ = previous_; }
        GridTitleItem(const GridTitleItem&) = delete;
        GridTitleItem& operator=(const GridTitleItem&) = delete;

    private:
        ItemTitleRenderer& renderer_;
        GridTitleItemState previous_;
    };

    class GridTitlePaint
    {
    public:
        GridTitlePaint(ItemTitleRenderer& renderer, ID2D1RenderTarget* target,
            const std::wstring& owner, GridTitleSurface surface);
        ~GridTitlePaint();
        void LimitBottom(LONG y) { bottom_ = y; }
        GridTitlePaint(const GridTitlePaint&) = delete;
        GridTitlePaint& operator=(const GridTitlePaint&) = delete;

    private:
        friend class ItemTitleRenderer;
        GridTitleRegion* Track(RECT titleRect, const std::wstring& text,
            float naturalTop, float naturalHeight, float lineHeight);

        ItemTitleRenderer& renderer_;
        ID2D1RenderTarget* target_;
        const std::wstring& owner_;
        GridTitleRegions& regions_;
        GridTitlePaint* previousPaint_;
        LONG bottom_ = LONG_MAX;
        std::vector<GridTitleRegion> previousRegions_;
    };

    bool TryScrollGridTitle(const std::wstring& owner, GridTitleSurface surface,
        POINT point, int wheelDelta, RECT& damage);
    void DiscardGridTitleScroll(const bool& selection);
    void ClearPopupGridTitleScroll();

    struct GridStyle
    {
        float fontSize;
        float fontScale;
        int titleHeight;
        int lines;
        float opacity;
        bool selected;
        bool lightTheme;
        bool componentPanel;
        bool ellipsis;
    };

    struct LayoutCacheUsage
    {
        size_t entries = 0;
        size_t inputBytes = 0;
    };

    using ScrollOffset = std::function<std::optional<float>(float naturalWidth, float viewportWidth)>;

    void RecreateGridFormat(IDWriteFactory* factory, float fontSize, DWRITE_FONT_WEIGHT weight);
    void RecreateListFormat(IDWriteFactory* factory, float fontSize, DWRITE_FONT_WEIGHT weight);
    void InvalidateTitles();
    void ReleaseDeviceResources();

    IDWriteTextFormat* GridFormat() const { return gridFormat_.Get(); }
    IDWriteTextFormat* ListFormat() const { return listFormat_.Get(); }
    LayoutCacheUsage GetLayoutCacheUsage(bool componentList) const;
    void VisitShadowBitmaps(bool componentList, const std::function<void(ID2D1Bitmap*)>& visit) const;

    void DrawGrid(ID2D1RenderTarget* context, D2DDrawing& drawing, ID2D1Device* device,
        IDWriteFactory* factory, RECT textRect, const std::wstring& text,
        const GridStyle& style, DWRITE_FONT_WEIGHT weight, bool glassEnabled);
    void DrawList(ID2D1DeviceContext* context, D2DDrawing& drawing, ID2D1Device* device,
        IDWriteFactory* factory, RECT textRect, const std::wstring& text,
        float scale, float fontSize, DWRITE_FONT_WEIGHT weight, bool lightTheme,
        bool glassEnabled, const ScrollOffset& scrollOffset);

private:
    enum class LabelSurface { Desktop, WidgetGrid, WidgetList };
    bool popup_ = false;
    void DrawStyledLayout(ID2D1RenderTarget* context, D2DDrawing& drawing, ID2D1Device* device,
        IDWriteTextLayout* layout, const std::wstring& shadowKey,
        D2D1_POINT_2F origin, D2D1_SIZE_F layoutSize, float layoutScale, float opacity,
        bool lightTheme, bool lightPanelShadow, LabelSurface surface);

    Microsoft::WRL::ComPtr<IDWriteTextFormat> gridFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> listFormat_;
    GridTitleRegions widgetGridTitleRegions_;
    GridTitleRegions popupGridTitleRegions_;
    GridTitlePaint* gridTitlePaint_ = nullptr;
    GridTitleItemState gridTitleItem_;
    ScrollContentFadeCache gridTitleFade_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> effectContext_;
    std::unordered_map<std::wstring, ItemTextLayoutCacheEntry> gridLayouts_;
    std::unordered_map<std::wstring, Microsoft::WRL::ComPtr<IDWriteTextLayout>> listLayouts_;
    std::unordered_map<std::wstring, Microsoft::WRL::ComPtr<ID2D1Bitmap1>> gridShadows_;
    std::unordered_map<std::wstring, Microsoft::WRL::ComPtr<ID2D1Bitmap1>> listShadows_;
};
}
