#pragma once

#include "desktop_backdrop_compositor.h"
#include "desktop_backdrop_update_rules.h"
#include "icons/icon_beautify.h"
#include "ui/render/icon_backdrop_clip.h"

#include <memory>
#include <map>
#include <utility>
#include <vector>

namespace snowdesktop
{

// A retained child surface owns its native icon glass. Collect requests without
// touching live visuals; publish only after the corresponding content succeeds.
class WidgetIconBackdrops
{
public:
    struct Request
    {
        RECT frame{};
        IconBeautifyShape shape{};
        float blurRadius = 0, opacity = 1;
        bool inheritedGlass = false;
        std::optional<IconBackdropClip> clip;
    };

    void BeginDraw(const RECT& bounds = {}) { candidateBounds_ = bounds; DiscardDraw(); }
    void Collect(Request request) { candidate_.push_back(std::move(request)); }
    void CollectShared(PanelBackdropIcon icon) { sharedCandidate_.push_back(std::move(icon)); }
    void CollectRearIcon(ID2D1Bitmap* bitmap, const RECT& bounds, float opacity, bool depthSorted = false);
    void DrawRearIconSample(ID2D1DeviceContext* context, ID2D1DeviceContext* recorder,
        const RECT& bounds, const RECT& clip, IconBeautifyShape shape, float blurRadius, float opacity,
        bool depthSorted = false);
    void DiscardDraw() { candidate_.clear(); sharedCandidate_.clear(); ClearRearScene(); }
    // An empty new draw can still owe removal of the previous icon glass.
    bool HasPublishedOrPendingGlass() const noexcept
    {
        return !panels_.empty() || !candidate_.empty() || sharedRegistered_ ||
            !sharedIcons_.empty() || !sharedCandidate_.empty();
    }

    template<class Compositor>
    void Publish(Compositor& compositor, float opacity = 1.0f,
        std::uintptr_t panelKey = 0, ID2D1Device* drawDevice = nullptr, float configuredIconBlur = 0.f)
    {
        configuredIconBlur_ = configuredIconBlur;
        while (panels_.size() > candidate_.size())
        {
            Remove(compositor, *panels_.back());
            panels_.pop_back();
        }
        while (panels_.size() < candidate_.size())
            panels_.push_back(std::make_unique<Panel>());
        for (std::size_t i = 0; i < candidate_.size(); ++i)
            panels_[i]->request = std::move(candidate_[i]);
        candidate_.clear();
        sharedBounds_ = candidateBounds_;
        sharedIcons_.swap(sharedCandidate_);
        sharedCandidate_.clear();
        ClearRearScene();
        Restore(compositor, opacity, panelKey, drawDevice);
    }

    template<class Compositor>
    void Restore(Compositor& compositor, float opacity = 1.0f,
        std::uintptr_t panelKey = 0, ID2D1Device* drawDevice = nullptr) const
    {
        std::vector<PanelBackdropIcon> inherited;
        for (const auto& panel : panels_)
        {
            const auto& r = panel->request;
            if (r.inheritedGlass && panelKey)
            {
                Remove(compositor, *panel);
                inherited.push_back({r.frame, r.shape, r.blurRadius, r.clip});
                continue;
            }
            desktop_backdrop_update_rules::ReconcileIconPanel(compositor,
                r.frame, r.shape, r.blurRadius, r.opacity * opacity, Key(*panel),
                r.inheritedGlass, r.clip ? &*r.clip : nullptr);
        }
        if (panelKey && !compositor.SetPanelIconRegions(panelKey, drawDevice, inherited, false, configuredIconBlur_))
            (void)compositor.SetPanelIconRegions(panelKey, drawDevice, {}, false);
        // A moving collection renderer uses one live backdrop with opacity
        // painted into its icon mask. Its foreground keeps the Lua draw order.
        if (!sharedIcons_.empty() && !IsRectEmpty(&sharedBounds_) && opacity > 0.f && drawDevice)
        {
            sharedRegistered_ = compositor.AddPanel(sharedBounds_, 0.f, 0.f, SharedKey());
            if (sharedRegistered_ && compositor.SetPanelIconRegions(SharedKey(), drawDevice, sharedIcons_, false, 0.f, true))
            {
                (void)compositor.SetPanelOpacity(sharedBounds_, opacity, SharedKey());
                return;
            }
            (void)compositor.RemovePanel(sharedBounds_, SharedKey());
            sharedRegistered_ = false;
        }
        else if (std::exchange(sharedRegistered_, false))
            (void)compositor.RemovePanel(sharedBounds_, SharedKey());
    }

    template<class Compositor>
    void Hide(Compositor& compositor) const
    {
        for (const auto& panel : panels_) Remove(compositor, *panel);
        if (std::exchange(sharedRegistered_, false)) (void)compositor.RemovePanel(sharedBounds_, SharedKey());
    }

    bool StartFadeOut(DesktopBackdropCompositor& compositor, float fromOpacity,
        UINT durationMilliseconds, float normalizedStartSlope) const
    {
        for (const auto& panel : panels_)
            if (!compositor.StartOwnerFadeOut(Key(*panel), fromOpacity * panel->request.opacity,
                    durationMilliseconds, normalizedStartSlope)) return false;
        if (sharedRegistered_)
            return compositor.StartOwnerFadeOut(SharedKey(), fromOpacity, durationMilliseconds, normalizedStartSlope);
        return true;
    }

private:
    struct RearIcon
    {
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
        RECT bounds;
        float opacity;
    };
    void ClearRearScene();
    struct Panel { Request request; };
    static std::uintptr_t Key(const Panel& panel)
    {
        return reinterpret_cast<std::uintptr_t>(&panel) | 1u;
    }
    std::uintptr_t SharedKey() const { return reinterpret_cast<std::uintptr_t>(&sharedIcons_); }
    template<class Compositor>
    static void Remove(Compositor& compositor, const Panel& panel)
    {
        (void)compositor.RemoveIconPanel(panel.request.frame, Key(panel));
    }

    std::vector<std::unique_ptr<Panel>> panels_;
    std::vector<Request> candidate_;
    RECT candidateBounds_{}, sharedBounds_{};
    std::vector<PanelBackdropIcon> sharedCandidate_, sharedIcons_;
    mutable bool sharedRegistered_ = false;
    RECT rearBounds_{};
    std::vector<RearIcon> rearIcons_;
    Microsoft::WRL::ComPtr<ID2D1CommandList> rearInk_;
    std::map<int, Microsoft::WRL::ComPtr<ID2D1Effect>> rearBlurs_;
    float configuredIconBlur_ = 0.f;
};

} // namespace snowdesktop
