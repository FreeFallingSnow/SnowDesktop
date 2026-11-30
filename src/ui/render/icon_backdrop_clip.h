#pragma once

#include <d2d1.h>
#include <wrl/client.h>

#include <cmath>
#include <memory>
#include <optional>
#include <utility>

namespace snowdesktop
{

// D2D clips do not constrain a separate Windows Composition backdrop target.
// Capture the same logical-coordinate masks while collecting native icon glass.
struct IconBackdropGeometryClip
{
    Microsoft::WRL::ComPtr<ID2D1Geometry> geometry;
    std::shared_ptr<const IconBackdropGeometryClip> parent;
};

struct IconBackdropClip
{
    RECT bounds{};
    std::shared_ptr<const IconBackdropGeometryClip> geometry;
    POINT geometryOffset{};
    bool preserveCorners = false;
};

inline bool SameIconBackdropClip(const std::optional<IconBackdropClip>& left,
    const std::optional<IconBackdropClip>& right)
{
    if (left.has_value() != right.has_value()) return false;
    if (!left) return true;
    if (!EqualRect(&left->bounds, &right->bounds) ||
        left->preserveCorners != right->preserveCorners) return false;
    if (left->geometryOffset.x != right->geometryOffset.x ||
        left->geometryOffset.y != right->geometryOffset.y) return false;
    auto a = left->geometry;
    auto b = right->geometry;
    while (a != b)
    {
        if (!a || !b || a->geometry.Get() != b->geometry.Get()) return false;
        a = a->parent;
        b = b->parent;
    }
    return true;
}

// The local icon transform excludes the render target's translation from
// logical desktop coordinates into its backing surface.
class ScopedIconBackdropPlacement
{
public:
    ScopedIconBackdropPlacement(ID2D1RenderTarget* target, const D2D1_MATRIX_3X2_F& placement)
        : target_(target), placement_(placement), previous_(current_) { current_ = this; }
    ~ScopedIconBackdropPlacement() { current_ = previous_; }
    ScopedIconBackdropPlacement(const ScopedIconBackdropPlacement&) = delete;
    ScopedIconBackdropPlacement& operator=(const ScopedIconBackdropPlacement&) = delete;

    static const D2D1_MATRIX_3X2_F* Current(ID2D1RenderTarget* target)
    {
        for (auto* scope = current_; scope; scope = scope->previous_)
            if (scope->target_ == target) return &scope->placement_;
        return nullptr;
    }

    static RECT MapBounds(const RECT& bounds, const D2D1_MATRIX_3X2_F* placement)
    {
        if (!placement || IsRectEmpty(&bounds)) return bounds;
        return {std::lround(bounds.left * placement->_11 + placement->_31),
            std::lround(bounds.top * placement->_22 + placement->_32),
            std::lround(bounds.right * placement->_11 + placement->_31),
            std::lround(bounds.bottom * placement->_22 + placement->_32)};
    }

private:
    ID2D1RenderTarget* target_;
    D2D1_MATRIX_3X2_F placement_;
    ScopedIconBackdropPlacement* previous_;
    inline static thread_local ScopedIconBackdropPlacement* current_ = nullptr;
};

class ScopedIconBackdropClip
{
public:
    ScopedIconBackdropClip(ID2D1RenderTarget* target, const RECT& bounds,
        ID2D1Geometry* geometry = nullptr, bool preserveCorners = false)
        : target_(target), previous_(current_)
    {
        const auto* placement = ScopedIconBackdropPlacement::Current(target);
        const RECT placed = ScopedIconBackdropPlacement::MapBounds(bounds, placement);
        clip_ = Current(target).value_or(IconBackdropClip{placed, {}});
        clip_.preserveCorners |= preserveCorners;
        RECT intersection{};
        IntersectRect(&intersection, &clip_.bounds, &placed);
        clip_.bounds = intersection;
        if (geometry)
        {
            auto mask = std::make_shared<IconBackdropGeometryClip>();
            mask->geometry = geometry;
            if (placement)
            {
                Microsoft::WRL::ComPtr<ID2D1Factory> factory;
                Microsoft::WRL::ComPtr<ID2D1TransformedGeometry> transformed;
                geometry->GetFactory(&factory);
                if (factory && SUCCEEDED(factory->CreateTransformedGeometry(geometry, placement, &transformed)))
                    mask->geometry = transformed;
            }
            mask->parent = clip_.geometry;
            clip_.geometry = std::move(mask);
        }
        current_ = this;
    }

    ~ScopedIconBackdropClip() { current_ = previous_; }
    ScopedIconBackdropClip(const ScopedIconBackdropClip&) = delete;
    ScopedIconBackdropClip& operator=(const ScopedIconBackdropClip&) = delete;

    static std::optional<IconBackdropClip> Current(ID2D1RenderTarget* target)
    {
        for (auto* scope = current_; scope; scope = scope->previous_)
            if (scope->target_ == target) return scope->clip_;
        return std::nullopt;
    }

private:
    ID2D1RenderTarget* target_;
    IconBackdropClip clip_;
    ScopedIconBackdropClip* previous_;
    inline static thread_local ScopedIconBackdropClip* current_ = nullptr;
};

} // namespace snowdesktop
