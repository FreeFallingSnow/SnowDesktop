#pragma once

#include "common/l10n.h"
#include "core/container.h"
#include "core/drop_model.h"
#include "core/slot.h"
#include "collection_renderer_binding.h"

#include <functional>
#include <utility>

namespace snowdesktop::collection_renderer
{
// The unbound renderer is an ingress to a native collection. It owns no
// member slots and cannot produce a drag source.
class InitialDropTarget final : public Container
{
public:
    using OwnsPoint = std::function<bool(POINT)>;
    using SubmitDrop = std::function<bool(const ItemDrop&)>;

    InitialDropTarget(DesktopWidget& renderer, const widget::CollectionDropCreation& creation,
        OwnsPoint ownsPoint, SubmitDrop submit)
        : renderer_(renderer), rootType_(creation.type), itemDestination_(creation.ItemDestination()),
          ownsPoint_(std::move(ownsPoint)), submit_(std::move(submit)) {}

    DesktopWidget* Renderer() const { return &renderer_; }
    DesktopWidgetType ItemDestination() const { return itemDestination_; }
    std::wstring GetTitle() const override { return renderer_.title; }
    RECT GetBounds() const override { return renderer_.bounds; }
    BarStyle GetInsertionStyle() const override { return BarStyle::VBar; }
    slot_contract::SlotSurfaceKind GetSlotSurfaceKind() const override
    {
        using Kind = slot_contract::SlotSurfaceKind;
        switch (itemDestination_)
        {
        case DesktopWidgetType::FolderMapping: return Kind::FolderMapping;
        case DesktopWidgetType::FileCategories: return Kind::FileCategories;
        default: return Kind::Collection;
        }
    }
    bool AcceptsDragPayload(slot_contract::DragPayloadKind payload, size_t count) const override
    {
        using Payload = slot_contract::DragPayloadKind;
        return count != 0 && (payload == Payload::DesktopItem || payload == Payload::FolderEntry ||
            payload == Payload::ExternalFile || payload == Payload::SearchResult);
    }
    std::vector<std::unique_ptr<Slot>> BuildSlots() override { return {}; }
    HitRegion HitTestDrag(POINT point, Slot*& slot) override
    {
        slot = nullptr;
        const RECT bounds = GetBounds();
        return PtInRect(&bounds, point) && ownsPoint_(point) ? HitRegion::Empty : HitRegion::None;
    }
    DropReceipt OnItemsDropped(const ItemDrop& drop) override
    {
        const auto submit = submit_; // A successful commit rebuilds this container.
        const auto action = drop.preview.action;
        return DropReceipt::Submitted(drop.Allows(action) && submit(drop), action);
    }
    std::wstring GetDragHint(Slot*, HitRegion, const std::vector<Item*>&, Container*, int) const override
    {
        return _LFW("app.collection_renderer.create_on_drop", _LW(StorageTypeTitleKey(rootType_)));
    }

private:
    DesktopWidget& renderer_;
    DesktopWidgetType rootType_;
    DesktopWidgetType itemDestination_;
    OwnsPoint ownsPoint_;
    SubmitDrop submit_;
};
}
