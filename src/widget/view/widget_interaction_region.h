#pragma once

#include "widget_interaction_types.h"

#include <map>
#include <cstdint>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace snowdesktop::widget_runtime
{
bool ShouldShowInteractionFocusCue(std::string_view source,
    bool textEntry = false) noexcept;

enum class InteractionControlKind
{
    None,
    Toggle,
    Checkbox,
    Radio,
    SelectionSingle,
    SelectionMultiple,
    Slider,
};

struct InteractionResolvedAction
{
    InteractionAction action;
    std::string eventName;
    std::optional<bool> previousChecked;
    std::optional<bool> checked;
    std::optional<bool> previousIndeterminate;
    std::optional<bool> indeterminate;
    std::optional<float> previousControlValue;
    std::optional<float> controlValue;
    std::optional<std::string> previousSelection;
    std::optional<std::string> selection;
    std::optional<std::vector<std::string>> previousSelectedKeys;
    std::optional<std::vector<std::string>> selectedKeys;
    std::optional<bool> previousExpanded;
    std::optional<bool> expanded;
};

enum class InteractionShapeType
{
    Rect,
    RoundedRect,
    Circle,
};

enum class AccessibilityLive
{
    Off,
    Polite,
    Assertive,
};

struct InteractionShape
{
    InteractionShapeType type = InteractionShapeType::Rect;
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float radius = 0.0f;

    bool Contains(float pointX, float pointY) const noexcept;
    bool operator==(const InteractionShape&) const = default;
};

struct InteractionClipRect
{
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;

    bool Contains(float pointX, float pointY) const noexcept
    {
        return pointX >= x && pointY >= y &&
            pointX <= x + width && pointY <= y + height;
    }

    bool operator==(const InteractionClipRect&) const = default;
};

struct InteractionAffineTransform
{
    // Direct2D-compatible row-vector affine matrix:
    // x' = x*m11 + y*m21 + dx; y' = x*m12 + y*m22 + dy.
    float m11 = 1.0f;
    float m12 = 0.0f;
    float m21 = 0.0f;
    float m22 = 1.0f;
    float dx = 0.0f;
    float dy = 0.0f;

    bool operator==(const InteractionAffineTransform&) const = default;
};

struct InteractionRegion
{
    std::string key;
    InteractionShape shape;
    // Optional exact hit fragments for wrapped inline content. `shape` remains
    // the stable union bounds used by accessibility and diagnostics.
    std::vector<InteractionShape> hitFragments;
    // Declarative affine transforms retain local geometry for exact inverse
    // hit testing while `shape`/`hitFragments` expose transformed AABBs.
    std::optional<InteractionShape> localHitShape;
    std::vector<InteractionShape> localHitFragments;
    std::optional<InteractionAffineTransform> hitTransform;
    std::optional<InteractionClipRect> clip;
    std::string cursor;
    std::string dragImage;
    std::string tooltipTitle;
    std::string tooltip;
    std::optional<InteractionShape> tooltipAnchor;
    std::string accessKey;
    std::string acceleratorText;
    std::map<std::string, InteractionAction, std::less<>> events;
    std::string accessibilityRole;
    std::string accessibilityLabel;
    std::string accessibilityValue;
    std::string accessibilityHint;
    AccessibilityLive accessibilityLive = AccessibilityLive::Off;
    int accessibilityHeadingLevel = 0;
    int accessibilityPositionInSet = 0;
    int accessibilitySetSize = 0;
    bool accessibilityHidden = false;
    bool capturePointer = false;
    bool dragWindow = false;
    InteractionControlKind controlKind = InteractionControlKind::None;
    bool checked = false;
    bool indeterminate = false;
    float controlValue = 0.0f;
    float minimum = 0.0f;
    float maximum = 1.0f;
    float step = 0.01f;
    float controlStart = 0.0f;
    float controlLength = 0.0f;
    bool hasControlAxis = false;
    float controlStartX = 0.0f;
    float controlStartY = 0.0f;
    float controlEndX = 0.0f;
    float controlEndY = 0.0f;
    bool vertical = false;
    std::string currentSelection;
    std::string proposedSelection;
    // Host-generated select option ownership; independent of author key syntax.
    std::string keyboardNavigationGroup;
    // Host-generated scroll ownership, outermost first. Pointer clips stay exact.
    std::vector<std::string> keyboardScrollAncestors;
    std::vector<std::string> currentSelectedKeys;
    std::string proposedSelectedKey;
    bool hasExpandedProposal = false;
    bool expanded = false;
    bool enabled = true;
    std::optional<bool> focusable;
    int tabIndex = 0;

    bool operator==(const InteractionRegion&) const = default;
};

struct InteractionHoverTransition
{
    std::string leftKey;
    std::string enteredKey;

    bool Changed() const noexcept
    {
        return leftKey != enteredKey;
    }
};

struct InteractionPointerResult
{
    std::string targetKey;
    std::string clickTargetKey;
};

/**
 * Host-owned, frame-transactional hit regions for immediate-mode widgets.
 * A failed render can abort its staging set without disturbing the last
 * successfully rendered geometry or stable-key pointer state.
 */
class WidgetInteractionRegions
{
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t kMaximumRegions = 256;
    static constexpr std::size_t kMaximumHitFragments = 64;

    const std::vector<InteractionRegion>& Regions() const noexcept { return active_; }
    void BeginFrame();
    bool Submit(InteractionRegion region, std::string& error);
    InteractionHoverTransition CommitFrame();
    void AbortFrame() noexcept;

    InteractionHoverTransition UpdateHover(float x, float y);
    InteractionHoverTransition ClearHover();
    InteractionPointerResult PointerDown(float x, float y, int button);
    InteractionPointerResult PointerUp(float x, float y, int button);
    void CancelPointerPress() noexcept;
    bool HasPointerCapture() const noexcept;
    std::string_view PressedDragImage() const noexcept;
    std::string ConsumeClickTarget(float x, float y);
    std::string TargetAt(float x, float y) const;
    std::string PointerMoveTarget(float x, float y);

    const InteractionRegion* Find(std::string_view key) const noexcept;
    const InteractionAction* FindAction(
        std::string_view key, std::string_view eventName) const noexcept;
    const InteractionAction* FindTransitionAction(
        std::string_view key, std::string_view eventName) const noexcept;
    bool HasTransitionAction(
        const InteractionHoverTransition& transition) const noexcept;
    std::optional<InteractionResolvedAction> ResolveAction(
        std::string_view key, std::string_view eventName,
        float x = 0.0f, float y = 0.0f, int button = 0) const;
    std::optional<InteractionResolvedAction> ResolveKeyboardStep(
        std::string_view key, int direction) const;
    std::optional<InteractionResolvedAction> ResolveRangeValue(
        std::string_view key, float value) const;
    const InteractionAction* ActionAt(
        float x, float y, std::string_view eventName,
        std::string* targetKey = nullptr) const noexcept;
    const InteractionAction* FullFrameClickAction(float width, float height,
        std::string* targetKey = nullptr) const;
    const InteractionAction* ContextMenuActionAt(
        float x, float y, bool componentScopeOnly,
        std::string* targetKey = nullptr) const noexcept;
    const InteractionAction* FileDropActionAt(float x, float y,
        std::string* targetKey = nullptr) const noexcept;

    std::vector<std::string> KeyboardFocusableKeys(std::string_view focused = {}) const;
    std::string ReconcileKeyboardFocus(std::string_view current) const;
    const InteractionRegion* ExpandedSelectForFocus(std::string_view current) const noexcept;
    std::vector<std::string> ExpandedSelectKeysOutside(
        std::string_view targetKey,
        std::optional<Clock::time_point> openedBefore = std::nullopt) const;
    std::optional<std::string> SelectKeyboardTarget(
        std::string_view current, int direction, bool endpoint = false) const;
    const InteractionRegion* FindAccessKey(
        char key) const noexcept;
    std::vector<InteractionRegion> AccessibilityRegions() const;
    bool IsKeyboardFocusable(std::string_view key) const noexcept;
    bool IsHovered(std::string_view key) const noexcept;
    bool IsPressed(std::string_view key) const noexcept;
    const std::string& HoveredKey() const noexcept;
    const std::string& PressedKey() const noexcept;
    bool LastPointer(float& x, float& y) const noexcept;
    std::uint64_t Generation() const noexcept;
    bool FrameOpen() const noexcept;
    std::string CursorAt(float x, float y) const;
    bool Empty() const noexcept;
    void ForgetExpandedSelects() noexcept;
    void Reset() noexcept;

private:
    const InteractionRegion* HitTest(float x, float y) const noexcept;
    bool ContainsKey(std::string_view key) const noexcept;
    bool PointerPressExpired() const noexcept;

    std::vector<InteractionRegion> active_;
    std::vector<InteractionRegion> staging_;
    bool frameOpen_ = false;
    bool pointerKnown_ = false;
    float pointerX_ = 0.0f;
    float pointerY_ = 0.0f;
    std::string hoveredKey_;
    std::string pressedKey_;
    std::string pressedDragImage_;
    std::string clickCandidateKey_;
    std::unordered_map<std::string, Clock::time_point> expandedSince_;
    std::optional<InteractionRegion> retiredHoverRegion_;
    int pressedButton_ = -1;
    std::chrono::steady_clock::time_point pointerPressStarted_{};
    std::uint64_t generation_ = 0;
};

bool IsWidgetMenuSelectionCurrent(
    const WidgetInteractionRegions& regions,
    std::string_view targetKey,
    std::uint64_t capturedRuntimeToken,
    std::uint64_t currentRuntimeToken) noexcept;

bool IsWidgetFileDropTargetCurrent(const WidgetInteractionRegions& regions,
    std::string_view targetKey, const InteractionAction& capturedAction,
    std::uint64_t capturedRuntimeToken, std::uint64_t currentRuntimeToken) noexcept;
}
