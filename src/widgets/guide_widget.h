#pragma once

#include "core/widget.h"

#include <array>
#include <cstdint>
#include <string>
#include <wrl/client.h>

/**
 * @class GuideWidget
 * @brief 分页系统使用指南组件
 *
 * GuideWidget 继承 WidgetContainer，作为新页面的欢迎卡片和操作入口。
 * 无子项、不接受拖放；删除卡片后，现有空页清理流程会移除该页面。
 */
class GuideWidget : public WidgetContainer
{
protected:
    void CollectControlRegions(std::vector<WidgetControlRegion>& regions) const override;
public:
    using WidgetContainer::WidgetContainer;

    snowdesktop::slot_contract::SlotSurfaceKind
        GetSlotSurfaceKind() const override
    {
        return snowdesktop::slot_contract::
            SurfaceForWidgetType(
                DesktopWidgetType::Guide);
    }
    size_t GetSlotCount() const override { return 0; }
    std::vector<std::unique_ptr<Slot>> BuildSlots() override { return {}; }
    void DrawContent(ID2D1DeviceContext* context, RECT body) override;
    WidgetHit HitTestWidget(POINT pt) const override;
    int GetMaxScrollOffset() const override { return 0; }
    HitRegion HitTestDrag(POINT /*pt*/, Slot*& outSlot) override { outSlot = nullptr; return HitRegion::None; }
    std::wstring GetDragHint(Slot*, HitRegion, const std::vector<Item*>&, Container*, int) const override { return L""; }
    DropReceipt OnItemsDropped(const ItemDrop&) override { return {}; }
    std::vector<Item*> GetSelectedItems() const override { return {}; }
    void ToggleDetails() { detailsExpanded_ = !detailsExpanded_; }

private:
    struct TextLine
    {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> text;
        RECT bounds{};
        LONG height = 0;
    };

    struct Layout
    {
        RECT body{};
        std::uint64_t revision = 0;
        float fontScale = 0;
        std::string language;
        bool details = false;
        TextLine title;
        TextLine status;
        std::array<TextLine, 3> descriptions;
        TextLine footer;
        TextLine primaryLabel;
        TextLine secondaryLabel;
        RECT primaryButton{};
        RECT secondaryButton{};
    };

    const Layout& GetLayout(RECT body) const;
    mutable Layout layout_;
    bool detailsExpanded_ = false;
};
