#include "widget_interaction_region.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <utility>

namespace snowdesktop::widget_runtime
{
namespace
{
constexpr float kMaximumCoordinate = 1000000.0f;

bool IsFiniteCoordinate(float value) noexcept
{
    return std::isfinite(value) && std::abs(value) <= kMaximumCoordinate;
}

bool IsValidShape(const InteractionShape& shape) noexcept
{
    if (!IsFiniteCoordinate(shape.x) || !IsFiniteCoordinate(shape.y))
        return false;
    if (shape.type == InteractionShapeType::Circle)
        return IsFiniteCoordinate(shape.radius) && shape.radius > 0.0f;
    return IsFiniteCoordinate(shape.width) &&
        IsFiniteCoordinate(shape.height) && shape.width > 0.0f &&
        shape.height > 0.0f &&
        (shape.type != InteractionShapeType::RoundedRect ||
            (IsFiniteCoordinate(shape.radius) && shape.radius >= 0.0f));
}

bool IsValidTransform(const InteractionAffineTransform& transform) noexcept
{
    const bool finite = IsFiniteCoordinate(transform.m11) &&
        IsFiniteCoordinate(transform.m12) &&
        IsFiniteCoordinate(transform.m21) &&
        IsFiniteCoordinate(transform.m22) &&
        IsFiniteCoordinate(transform.dx) &&
        IsFiniteCoordinate(transform.dy);
    const double determinant =
        static_cast<double>(transform.m11) * transform.m22 -
        static_cast<double>(transform.m12) * transform.m21;
    return finite && std::isfinite(determinant) &&
        std::abs(determinant) >= 1.0e-8;
}

bool InverseTransformPoint(const InteractionAffineTransform& transform,
    float x, float y, float& localX, float& localY) noexcept
{
    const double determinant =
        static_cast<double>(transform.m11) * transform.m22 -
        static_cast<double>(transform.m12) * transform.m21;
    if (!std::isfinite(determinant) || std::abs(determinant) < 1.0e-8)
        return false;
    const double translatedX = x - transform.dx;
    const double translatedY = y - transform.dy;
    localX = static_cast<float>((translatedX * transform.m22 -
        translatedY * transform.m21) / determinant);
    localY = static_cast<float>((translatedY * transform.m11 -
        translatedX * transform.m12) / determinant);
    return std::isfinite(localX) && std::isfinite(localY);
}

bool ContainsPoint(const InteractionRegion& region,
    float x, float y) noexcept
{
    const bool insideBounds = region.hitFragments.empty()
        ? region.shape.Contains(x, y)
        : std::any_of(region.hitFragments.begin(),
              region.hitFragments.end(), [x, y](const auto& fragment) {
                  return fragment.Contains(x, y);
              });
    if ((region.clip && !region.clip->Contains(x, y)) || !insideBounds)
        return false;
    if (!region.hitTransform || !region.localHitShape) return true;

    float localX = 0.0f;
    float localY = 0.0f;
    if (!InverseTransformPoint(
            *region.hitTransform, x, y, localX, localY))
        return false;
    return region.localHitFragments.empty()
        ? region.localHitShape->Contains(localX, localY)
        : std::any_of(region.localHitFragments.begin(),
              region.localHitFragments.end(),
              [localX, localY](const auto& fragment) {
                  return fragment.Contains(localX, localY);
              });
}

bool IsSupportedCursor(std::string_view cursor) noexcept
{
    return cursor.empty() || cursor == "default" || cursor == "hand" ||
        cursor == "text" || cursor == "crosshair";
}

bool IsSupportedEvent(std::string_view eventName) noexcept
{
    return eventName == "pointerEnter" || eventName == "pointerLeave" ||
        eventName == "pointerDown" || eventName == "pointerUp" ||
        eventName == "pointerMove" || eventName == "click" || eventName == "dragStart" ||
        eventName == "doubleClick" || eventName == "fileDrop" || eventName == "wheel" ||
        eventName == "contextMenu" || eventName == "keyDown" ||
        eventName == "keyUp" || eventName == "change" ||
        eventName == "scrollEnd";
}

bool IsTextEntryRole(std::string_view role) noexcept
{
    return role == "textbox" || role == "searchbox" ||
        role == "spinbutton";
}

bool IsPotentiallyKeyboardFocusableRegion(
    const InteractionRegion& region) noexcept
{
    return region.focusable.value_or(
        region.controlKind != InteractionControlKind::None ||
            region.events.contains("click") ||
            IsTextEntryRole(region.accessibilityRole));
}

bool IsKeyboardFocusableRegion(const InteractionRegion& region) noexcept
{
    return region.enabled &&
        IsPotentiallyKeyboardFocusableRegion(region);
}

char NormalizeAccessKey(char key) noexcept
{
    return key >= 'a' && key <= 'z'
        ? static_cast<char>(key - 'a' + 'A') : key;
}

bool IsAccessKeyCharacter(char key) noexcept
{
    key = NormalizeAccessKey(key);
    return (key >= 'A' && key <= 'Z') ||
        (key >= '0' && key <= '9');
}
}

bool ShouldShowInteractionFocusCue(std::string_view source,
    bool textEntry) noexcept
{
    return textEntry || source == "keyboard" || source == "accessKey" ||
        source == "accessibility" || source == "programmatic";
}

bool InteractionShape::Contains(float pointX, float pointY) const noexcept
{
    if (type == InteractionShapeType::Circle)
    {
        const float dx = pointX - x;
        const float dy = pointY - y;
        return dx * dx + dy * dy <= radius * radius;
    }
    if (pointX < x || pointY < y || pointX > x + width ||
        pointY > y + height)
        return false;
    if (type != InteractionShapeType::RoundedRect || radius <= 0.0f)
        return true;

    const float effectiveRadius = std::min(
        radius, std::min(width, height) * 0.5f);
    const float nearestX = std::clamp(
        pointX, x + effectiveRadius, x + width - effectiveRadius);
    const float nearestY = std::clamp(
        pointY, y + effectiveRadius, y + height - effectiveRadius);
    const float dx = pointX - nearestX;
    const float dy = pointY - nearestY;
    return dx * dx + dy * dy <= effectiveRadius * effectiveRadius;
}

void WidgetInteractionRegions::BeginFrame()
{
    staging_.clear();
    frameOpen_ = true;
}

bool WidgetInteractionRegions::Submit(
    InteractionRegion region, std::string& error)
{
    error.clear();
    if (!frameOpen_)
    {
        error = "interaction.region may only be called during render";
        return false;
    }
    if (staging_.size() >= kMaximumRegions)
    {
        error = "interaction region limit exceeded (256)";
        return false;
    }
    if (region.key.empty() || region.key.size() > 128)
    {
        error = "interaction region key must contain 1 to 128 bytes";
        return false;
    }
    if (std::any_of(staging_.begin(), staging_.end(),
            [&region](const InteractionRegion& candidate) {
                return candidate.key == region.key;
            }))
    {
        error = "duplicate interaction region key: " + region.key;
        return false;
    }
    if (!IsSupportedCursor(region.cursor))
    {
        error = "unsupported interaction cursor";
        return false;
    }
    if (!region.accessKey.empty())
    {
        if (region.accessKey.size() != 1 ||
            !IsAccessKeyCharacter(region.accessKey[0]))
        {
            error = "interaction access key must be one ASCII letter or digit";
            return false;
        }
        region.accessKey[0] = NormalizeAccessKey(region.accessKey[0]);
        if (std::any_of(staging_.begin(), staging_.end(),
                [&region](const InteractionRegion& candidate) {
                    return !candidate.accessKey.empty() &&
                        NormalizeAccessKey(candidate.accessKey[0]) ==
                            region.accessKey[0];
                }))
        {
            error = "duplicate interaction access key";
            return false;
        }
    }
    if (region.acceleratorText.size() > 64)
    {
        error = "interaction accelerator text must contain at most 64 bytes";
        return false;
    }
    if (!IsValidShape(region.shape))
    {
        error = "interaction region shape must be finite and positive";
        return false;
    }
    if (region.hitFragments.size() > kMaximumHitFragments)
    {
        error = "interaction region hit fragment limit exceeded (64)";
        return false;
    }
    if (std::any_of(region.hitFragments.begin(),
            region.hitFragments.end(), [](const InteractionShape& shape) {
                return !IsValidShape(shape);
            }))
    {
        error = "interaction region hit fragments must be finite and positive";
        return false;
    }
    if (region.localHitFragments.size() > kMaximumHitFragments ||
        std::any_of(region.localHitFragments.begin(),
            region.localHitFragments.end(), [](const InteractionShape& shape) {
                return !IsValidShape(shape);
            }) ||
        (region.localHitShape && !IsValidShape(*region.localHitShape)) ||
        region.localHitShape.has_value() != region.hitTransform.has_value() ||
        (!region.localHitFragments.empty() && !region.localHitShape) ||
        (region.localHitShape &&
            region.localHitFragments.size() != region.hitFragments.size()) ||
        (region.hitTransform && !IsValidTransform(*region.hitTransform)))
    {
        error = "interaction transformed hit geometry is invalid";
        return false;
    }
    if (region.clip && (!IsFiniteCoordinate(region.clip->x) ||
            !IsFiniteCoordinate(region.clip->y) ||
            !IsFiniteCoordinate(region.clip->width) ||
            !IsFiniteCoordinate(region.clip->height) ||
            region.clip->width < 0.0f || region.clip->height < 0.0f ||
            ((region.clip->width == 0.0f || region.clip->height == 0.0f) &&
                region.keyboardScrollAncestors.empty())))
    {
        error = "interaction clip geometry must be finite and positive";
        return false;
    }
    for (const auto& [eventName, action] : region.events)
    {
        if (!IsSupportedEvent(eventName))
        {
            error = "unsupported interaction event: " + eventName;
            return false;
        }
        if (action.id.empty() || action.id.size() > 128)
        {
            error = "interaction action id must contain 1 to 128 bytes";
            return false;
        }
    }
    if (region.tabIndex < -1 || region.tabIndex > 32767)
    {
        error = "interaction tab index must be between -1 and 32767";
        return false;
    }
    if ((region.events.contains("keyDown") ||
            region.events.contains("keyUp")) &&
        !IsPotentiallyKeyboardFocusableRegion(region))
    {
        error = "interaction key events require a focusable region";
        return false;
    }
    if (region.capturePointer &&
        !region.events.contains("pointerMove") &&
        !region.events.contains("pointerUp"))
    {
        error = "interaction pointer capture requires pointerMove or pointerUp";
        return false;
    }
    if (region.tabIndex != 0 &&
        !IsPotentiallyKeyboardFocusableRegion(region))
    {
        error = "interaction tab index requires a focusable region";
        return false;
    }
    if (region.tooltipTitle.size() > 256 || region.tooltip.size() > 4096)
    {
        error = "interaction tooltip title/body must contain at most 256/4096 bytes";
        return false;
    }
    if (region.tooltipAnchor && (region.tooltip.empty() || !IsValidShape(*region.tooltipAnchor)))
        region.tooltipAnchor.reset();
    if (region.accessibilityRole.size() > 128 ||
        region.accessibilityLabel.size() > 4096 ||
        region.accessibilityValue.size() > 4096 ||
        region.accessibilityHint.size() > 4096 ||
        region.accessibilityLabel.size() +
                region.accessibilityValue.size() +
                region.accessibilityHint.size() > 8192 ||
        region.accessibilityHeadingLevel < 0 ||
        region.accessibilityHeadingLevel > 9 ||
        region.accessibilityPositionInSet < 0 ||
        region.accessibilityPositionInSet > 32767 ||
        region.accessibilitySetSize < 0 ||
        region.accessibilitySetSize > 32767 ||
        (region.accessibilityPositionInSet != 0 &&
            region.accessibilitySetSize != 0 &&
            region.accessibilityPositionInSet >
                region.accessibilitySetSize))
    {
        error = "interaction accessibility metadata is invalid or exceeds its limits";
        return false;
    }
    if (region.accessibilityHidden &&
        (IsPotentiallyKeyboardFocusableRegion(region) ||
            !region.events.empty() ||
            region.controlKind != InteractionControlKind::None))
    {
        error = "accessibility.hidden cannot conceal an interactive region";
        return false;
    }
    const bool controlled = region.controlKind !=
        InteractionControlKind::None;
    if (controlled && (!region.events.contains("change") ||
            region.events.contains("click")))
    {
        error = "controlled interaction regions require change and reject click";
        return false;
    }
    if (!controlled && region.events.contains("change"))
    {
        error = "change is reserved for controlled interaction regions";
        return false;
    }
    if (region.controlKind == InteractionControlKind::Slider &&
        (!std::isfinite(region.minimum) ||
            !std::isfinite(region.maximum) ||
            !std::isfinite(region.controlValue) ||
            !std::isfinite(region.step) ||
            region.minimum >= region.maximum || region.step <= 0.0f ||
            region.step > region.maximum - region.minimum ||
            region.controlValue < region.minimum ||
            region.controlValue > region.maximum))
    {
        error = "slider interaction values are invalid";
        return false;
    }
    if (region.hasControlAxis &&
        (region.controlKind != InteractionControlKind::Slider ||
            !IsFiniteCoordinate(region.controlStartX) ||
            !IsFiniteCoordinate(region.controlStartY) ||
            !IsFiniteCoordinate(region.controlEndX) ||
            !IsFiniteCoordinate(region.controlEndY) ||
            (std::abs(region.controlEndX - region.controlStartX) < 1.0e-6f &&
                std::abs(region.controlEndY - region.controlStartY) < 1.0e-6f)))
    {
        error = "slider interaction axis is invalid";
        return false;
    }
    if (region.controlKind == InteractionControlKind::Radio &&
        region.proposedSelection.empty())
    {
        error = "radio interaction regions require a proposed selection";
        return false;
    }
    if (region.controlKind == InteractionControlKind::SelectionSingle ||
        region.controlKind == InteractionControlKind::SelectionMultiple)
    {
        if (region.proposedSelectedKey.empty() ||
            region.proposedSelectedKey.size() > 128 ||
            region.currentSelectedKeys.size() > kMaximumRegions ||
            (region.controlKind == InteractionControlKind::SelectionSingle &&
                region.currentSelectedKeys.size() > 1))
        {
            error = "collection selection region has invalid selected keys";
            return false;
        }
        std::unordered_set<std::string> keys;
        for (const auto& key : region.currentSelectedKeys)
        {
            if (key.empty() || key.size() > 128 ||
                !keys.insert(key).second)
            {
                error = "collection selection keys must be unique and bounded";
                return false;
            }
        }
    }
    staging_.push_back(std::move(region));
    return true;
}

InteractionHoverTransition WidgetInteractionRegions::CommitFrame()
{
    if (!frameOpen_) return {};
    frameOpen_ = false;
    const std::string previousHover = hoveredKey_;
    retiredHoverRegion_.reset();
    if (!previousHover.empty())
    {
        if (const InteractionRegion* previous = Find(previousHover))
            retiredHoverRegion_ = *previous;
    }
    const bool semanticSetChanged = active_ != staging_;
    active_ = std::move(staging_);
    staging_.clear();
    if (semanticSetChanged) ++generation_;
    std::unordered_map<std::string, Clock::time_point> expandedSince;
    const auto openedAt = Clock::now();
    for (const auto& region : active_)
    {
        if (!region.enabled || !region.hasExpandedProposal || !region.expanded)
            continue;
        const auto previous = expandedSince_.find(region.key);
        expandedSince.emplace(region.key,
            previous != expandedSince_.end() ? previous->second : openedAt);
    }
    expandedSince_ = std::move(expandedSince);

    // A later frame may re-enable the same key before pointer up. A disabled
    // target must lose the old press even when its identity is retained.
    const auto unavailable = [this](std::string_view key) {
        if (key.empty()) return false;
        const auto* target = Find(key);
        return !target || !target->enabled;
    };
    if (unavailable(pressedKey_))
        CancelPointerPress();
    if (unavailable(clickCandidateKey_))
        clickCandidateKey_.clear();
    const InteractionRegion* hovered = pointerKnown_
        ? HitTest(pointerX_, pointerY_) : nullptr;
    hoveredKey_ = hovered ? hovered->key : std::string{};
    return { previousHover, hoveredKey_ };
}

void WidgetInteractionRegions::AbortFrame() noexcept
{
    staging_.clear();
    frameOpen_ = false;
}

InteractionHoverTransition WidgetInteractionRegions::UpdateHover(
    float x, float y)
{
    pointerKnown_ = true;
    retiredHoverRegion_.reset();
    pointerX_ = x;
    pointerY_ = y;
    const std::string previous = hoveredKey_;
    const InteractionRegion* hovered = HitTest(x, y);
    hoveredKey_ = hovered ? hovered->key : std::string{};
    return { previous, hoveredKey_ };
}

InteractionHoverTransition WidgetInteractionRegions::ClearHover()
{
    pointerKnown_ = false;
    retiredHoverRegion_.reset();
    const std::string previous = hoveredKey_;
    hoveredKey_.clear();
    return { previous, {} };
}

InteractionPointerResult WidgetInteractionRegions::PointerDown(
    float x, float y, int button)
{
    UpdateHover(x, y);
    pressedKey_ = hoveredKey_;
    const auto* region = button == 1 ? Find(pressedKey_) : nullptr;
    pressedDragImage_ = region && region->enabled ? region->dragImage : std::string{};
    pressedButton_ = button;
    pointerPressStarted_ = pressedKey_.empty()
        ? std::chrono::steady_clock::time_point{}
        : std::chrono::steady_clock::now();
    clickCandidateKey_.clear();
    return { pressedKey_, {} };
}

InteractionPointerResult WidgetInteractionRegions::PointerUp(
    float x, float y, int button)
{
    if (PointerPressExpired()) CancelPointerPress();
    const bool captured = HasPointerCapture();
    const std::string capturedKey = captured ? pressedKey_ : std::string{};
    UpdateHover(x, y);
    InteractionPointerResult result;
    result.targetKey = captured ? capturedKey : hoveredKey_;
    if (button == pressedButton_ && !pressedKey_.empty() &&
        pressedKey_ == hoveredKey_)
    {
        clickCandidateKey_ = pressedKey_;
        result.clickTargetKey = clickCandidateKey_;
    }
    else
        clickCandidateKey_.clear();
    pressedKey_.clear();
    pressedDragImage_.clear();
    pressedButton_ = -1;
    pointerPressStarted_ = {};
    return result;
}

std::optional<InteractionResolvedAction>
WidgetInteractionRegions::ResolveKeyboardStep(
    std::string_view key, int direction) const
{
    const InteractionRegion* region = Find(key);
    if (!region || !region->enabled || direction == 0 ||
        region->controlKind != InteractionControlKind::Slider)
        return std::nullopt;
    const auto action = region->events.find("change");
    if (action == region->events.end()) return std::nullopt;

    InteractionResolvedAction result;
    result.action = action->second;
    result.eventName = "change";
    result.previousControlValue = region->controlValue;
    result.controlValue = std::clamp(
        region->controlValue +
            (direction < 0 ? -region->step : region->step),
        region->minimum, region->maximum);
    return result;
}

std::optional<InteractionResolvedAction>
WidgetInteractionRegions::ResolveRangeValue(
    std::string_view key, float value) const
{
    const InteractionRegion* region = Find(key);
    if (!region || !region->enabled || !std::isfinite(value) ||
        region->controlKind != InteractionControlKind::Slider ||
        value < region->minimum || value > region->maximum)
        return std::nullopt;
    const auto action = region->events.find("change");
    if (action == region->events.end()) return std::nullopt;

    float proposed = region->minimum + std::round(
        (value - region->minimum) / region->step) * region->step;
    if (value <= region->minimum) proposed = region->minimum;
    if (value >= region->maximum) proposed = region->maximum;

    InteractionResolvedAction result;
    result.action = action->second;
    result.eventName = "change";
    result.previousControlValue = region->controlValue;
    result.controlValue = std::clamp(
        proposed, region->minimum, region->maximum);
    return result;
}

void WidgetInteractionRegions::CancelPointerPress() noexcept
{
    pressedKey_.clear();
    pressedDragImage_.clear();
    clickCandidateKey_.clear();
    pressedButton_ = -1;
    pointerPressStarted_ = {};
}

bool WidgetInteractionRegions::HasPointerCapture() const noexcept
{
    if (pressedKey_.empty() || pressedButton_ != 1 ||
        PointerPressExpired()) return false;
    const InteractionRegion* pressed = Find(pressedKey_);
    return pressed && pressed->enabled && pressed->capturePointer;
}

std::string_view WidgetInteractionRegions::PressedDragImage() const noexcept
{
    if (pressedDragImage_.empty() || PointerPressExpired()) return {};
    const auto* region = Find(pressedKey_);
    return region && region->enabled && region->dragImage == pressedDragImage_
        ? std::string_view(pressedDragImage_) : std::string_view{};
}

std::string WidgetInteractionRegions::ConsumeClickTarget(float x, float y)
{
    UpdateHover(x, y);
    std::string result;
    if (!clickCandidateKey_.empty() &&
        clickCandidateKey_ == hoveredKey_ && ContainsKey(clickCandidateKey_))
        result = clickCandidateKey_;
    clickCandidateKey_.clear();
    return result;
}

std::string WidgetInteractionRegions::TargetAt(float x, float y) const
{
    const InteractionRegion* target = HitTest(x, y);
    return target ? target->key : std::string{};
}

std::string WidgetInteractionRegions::PointerMoveTarget(
    float x, float y)
{
    if (PointerPressExpired()) CancelPointerPress();
    if (HasPointerCapture()) return pressedKey_;
    if (!pressedKey_.empty() && pressedButton_ == 1)
    {
        const InteractionRegion* pressed = Find(pressedKey_);
        if (pressed && pressed->enabled && pressed->controlKind ==
                InteractionControlKind::Slider)
            return pressedKey_;
    }
    return TargetAt(x, y);
}

bool WidgetInteractionRegions::PointerPressExpired() const noexcept
{
    constexpr auto kMaximumPointerPress = std::chrono::seconds(30);
    return !pressedKey_.empty() &&
        pointerPressStarted_ != std::chrono::steady_clock::time_point{} &&
        std::chrono::steady_clock::now() - pointerPressStarted_ >=
            kMaximumPointerPress;
}

const InteractionRegion* WidgetInteractionRegions::Find(
    std::string_view key) const noexcept
{
    const auto found = std::find_if(active_.begin(), active_.end(),
        [key](const InteractionRegion& candidate) {
            return candidate.key == key;
        });
    return found == active_.end() ? nullptr : &*found;
}

const InteractionAction* WidgetInteractionRegions::FindAction(
    std::string_view key, std::string_view eventName) const noexcept
{
    const InteractionRegion* region = Find(key);
    if (!region) return nullptr;
    const auto action = region->events.find(eventName);
    return action == region->events.end() ? nullptr : &action->second;
}

const InteractionAction* WidgetInteractionRegions::FindTransitionAction(
    std::string_view key, std::string_view eventName) const noexcept
{
    if (const InteractionAction* action = FindAction(key, eventName))
        return action;
    if (!retiredHoverRegion_ || retiredHoverRegion_->key != key)
        return nullptr;
    const auto action = retiredHoverRegion_->events.find(eventName);
    return action == retiredHoverRegion_->events.end()
        ? nullptr : &action->second;
}

std::optional<InteractionResolvedAction>
WidgetInteractionRegions::ResolveAction(
    std::string_view key, std::string_view eventName,
    float x, float y, int button) const
{
    const InteractionRegion* region = Find(key);
    if (!region) return std::nullopt;
    std::string_view resolvedName = eventName;
    const bool sliderChange = region->controlKind ==
            InteractionControlKind::Slider &&
        ((eventName == "pointerDown" && button == 1 &&
                pressedKey_ == key && pressedButton_ == 1) ||
            (eventName == "pointerMove" && pressedKey_ == key &&
                pressedButton_ == 1));
    if ((eventName == "click" && region->controlKind !=
            InteractionControlKind::None && region->controlKind !=
                InteractionControlKind::Slider) || sliderChange)
        resolvedName = "change";
    const auto action = region->events.find(resolvedName);
    if (action == region->events.end()) return std::nullopt;
    InteractionResolvedAction result;
    result.action = action->second;
    result.eventName = resolvedName;
    if (resolvedName == "change" &&
        (region->controlKind == InteractionControlKind::Toggle ||
            region->controlKind == InteractionControlKind::Checkbox))
    {
        result.previousChecked = region->checked;
        result.checked = region->indeterminate ? true : !region->checked;
        if (region->controlKind == InteractionControlKind::Checkbox)
        {
            result.previousIndeterminate = region->indeterminate;
            result.indeterminate = false;
        }
    }
    else if (resolvedName == "change" &&
        region->controlKind == InteractionControlKind::Radio)
    {
        result.previousSelection = region->currentSelection;
        result.selection = region->proposedSelection;
    }
    else if (resolvedName == "change" &&
        (region->controlKind == InteractionControlKind::SelectionSingle ||
            region->controlKind ==
                InteractionControlKind::SelectionMultiple))
    {
        result.previousSelectedKeys = region->currentSelectedKeys;
        std::vector<std::string> proposed = region->currentSelectedKeys;
        const auto found = std::find(proposed.begin(), proposed.end(),
            region->proposedSelectedKey);
        if (region->controlKind == InteractionControlKind::SelectionSingle)
            proposed = { region->proposedSelectedKey };
        else if (found == proposed.end())
            proposed.push_back(region->proposedSelectedKey);
        else
            proposed.erase(found);
        result.selectedKeys = std::move(proposed);
    }
    else if (resolvedName == "change" &&
        region->controlKind == InteractionControlKind::Slider)
    {
        float normalized = 0.0f;
        if (region->hasControlAxis)
        {
            const float axisX = region->controlEndX - region->controlStartX;
            const float axisY = region->controlEndY - region->controlStartY;
            const float lengthSquared = axisX * axisX + axisY * axisY;
            normalized = lengthSquared > 0.0f
                ? ((x - region->controlStartX) * axisX +
                    (y - region->controlStartY) * axisY) / lengthSquared
                : 0.0f;
        }
        else
        {
            const float start = region->controlLength > 0.0f
                ? region->controlStart
                : (region->vertical ? region->shape.y : region->shape.x);
            const float length = region->controlLength > 0.0f
                ? region->controlLength
                : (region->vertical ? region->shape.height :
                    region->shape.width);
            normalized = length > 0.0f
                ? ((region->vertical ? y : x) - start) / length : 0.0f;
        }
        if (region->vertical) normalized = 1.0f - normalized;
        normalized = std::clamp(normalized, 0.0f, 1.0f);
        const float raw = region->minimum + normalized *
            (region->maximum - region->minimum);
        float proposed = region->minimum + std::round(
            (raw - region->minimum) / region->step) * region->step;
        if (normalized <= 0.0f) proposed = region->minimum;
        if (normalized >= 1.0f) proposed = region->maximum;
        result.previousControlValue = region->controlValue;
        result.controlValue = std::clamp(
            proposed, region->minimum, region->maximum);
    }
    else if (resolvedName == "click" && region->hasExpandedProposal)
    {
        result.previousExpanded = region->expanded;
        result.expanded = !region->expanded;
    }
    return result;
}

const InteractionAction* WidgetInteractionRegions::ActionAt(
    float x, float y, std::string_view eventName,
    std::string* targetKey) const noexcept
{
    const InteractionRegion* region = HitTest(x, y);
    if (!region) return nullptr;
    if (targetKey) *targetKey = region->key;
    const auto action = region->events.find(eventName);
    return action == region->events.end() ? nullptr : &action->second;
}

const InteractionAction* WidgetInteractionRegions::FullFrameClickAction(
    float width, float height, std::string* targetKey) const
{
    if (width <= 0.f || height <= 0.f) return nullptr;
    const auto covers = [width, height](const auto& bounds) {
        return bounds.x <= 0.f && bounds.y <= 0.f &&
            bounds.x + bounds.width >= width && bounds.y + bounds.height >= height;
    };
    for (auto region = active_.rbegin(); region != active_.rend(); ++region)
    {
        if (!region->enabled || region->shape.type != InteractionShapeType::Rect ||
            !region->hitFragments.empty() || region->hitTransform || !covers(region->shape) ||
            (region->clip && !covers(*region->clip))) continue;
        const auto action = region->events.find("click");
        if (action == region->events.end()) continue;
        if (targetKey) *targetKey = region->key;
        return &action->second;
    }
    return nullptr;
}

const InteractionAction* WidgetInteractionRegions::FileDropActionAt(
    float x, float y, std::string* targetKey) const noexcept
{
    // An enclosing drop zone remains reachable over non-drop child controls.
    for (auto region = active_.rbegin(); region != active_.rend(); ++region)
    {
        if (!region->enabled || !ContainsPoint(*region, x, y)) continue;
        const auto action = region->events.find("fileDrop");
        if (action == region->events.end()) continue;
        if (targetKey) *targetKey = region->key;
        return &action->second;
    }
    if (targetKey) targetKey->clear();
    return nullptr;
}

const InteractionAction* WidgetInteractionRegions::ContextMenuActionAt(
    float x, float y, bool componentScopeOnly,
    std::string* targetKey) const noexcept
{
    if (!componentScopeOnly)
    {
        std::string elementTargetKey;
        if (const auto* action = ActionAt(
                x, y, "contextMenu", &elementTargetKey))
        {
            if (targetKey) *targetKey = std::move(elementTargetKey);
            return action;
        }
    }

    for (const auto& region : active_)
    {
        if (!region.enabled) continue;
        const auto action = region.events.find("contextMenu");
        if (action == region.events.end() ||
            action->second.contextMenuScope !=
                InteractionAction::ContextMenuScope::Component)
            continue;
        if (targetKey) *targetKey = region.key;
        return &action->second;
    }
    if (targetKey) targetKey->clear();
    return nullptr;
}

std::vector<std::string>
WidgetInteractionRegions::KeyboardFocusableKeys(std::string_view focused) const
{
    std::vector<const InteractionRegion*> ordered;
    ordered.reserve(active_.size());
    for (const auto& region : active_)
        if (IsKeyboardFocusableRegion(region) &&
            (region.tabIndex >= 0 || region.key == focused))
            ordered.push_back(&region);
    std::stable_sort(ordered.begin(), ordered.end(),
        [](const InteractionRegion* left,
            const InteractionRegion* right) {
            const bool leftExplicit = left->tabIndex > 0;
            const bool rightExplicit = right->tabIndex > 0;
            if (leftExplicit != rightExplicit) return leftExplicit;
            return leftExplicit && left->tabIndex != right->tabIndex
                ? left->tabIndex < right->tabIndex : false;
        });
    std::vector<std::string> result;
    result.reserve(ordered.size());
    for (const auto* region : ordered) result.push_back(region->key);
    return result;
}

const InteractionRegion* WidgetInteractionRegions::ExpandedSelectForFocus(
    std::string_view current) const noexcept
{
    const auto* focused = Find(current);
    if (!focused) return nullptr;
    const auto* parent = focused->keyboardNavigationGroup.empty()
        ? focused : Find(focused->keyboardNavigationGroup);
    return parent && parent->enabled && parent->hasExpandedProposal &&
        parent->expanded ? parent : nullptr;
}

std::vector<std::string>
WidgetInteractionRegions::ExpandedSelectKeysOutside(
    std::string_view targetKey,
    std::optional<Clock::time_point> openedBefore) const
{
    const InteractionRegion* target = targetKey.empty()
        ? nullptr : Find(targetKey);
    std::vector<std::string> result;
    for (const auto& region : active_)
    {
        if (!region.enabled || !region.hasExpandedProposal ||
            !region.expanded || targetKey == region.key)
            continue;
        if (openedBefore)
        {
            const auto openedAt = expandedSince_.find(region.key);
            if (openedAt == expandedSince_.end() || openedAt->second > *openedBefore)
                continue;
        }
        if (target &&
            target->keyboardNavigationGroup == region.key)
            continue;
        result.push_back(region.key);
    }
    return result;
}

std::optional<std::string> WidgetInteractionRegions::SelectKeyboardTarget(
    std::string_view current, int direction, bool endpoint) const
{
    const auto* parent = ExpandedSelectForFocus(current);
    if (!parent) return std::nullopt;
    std::vector<const InteractionRegion*> options;
    for (const auto& region : active_)
        if (region.keyboardNavigationGroup == parent->key &&
            IsKeyboardFocusableRegion(region)) options.push_back(&region);
    if (options.empty()) return parent->key;
    if (endpoint) return direction < 0 ? options.front()->key : options.back()->key;
    const auto found = std::find_if(options.begin(), options.end(),
        [current](const auto* option) { return option->key == current; });
    if (found == options.end())
    {
        const auto selected = std::find_if(options.begin(), options.end(),
            [](const auto* option) { return option->checked; });
        return selected != options.end() ? (*selected)->key :
            (direction < 0 ? options.back()->key : options.front()->key);
    }
    const auto index = static_cast<std::size_t>(found - options.begin());
    return options[direction < 0 ? (index == 0 ? 0 : index - 1) :
        std::min(index + 1, options.size() - 1)]->key;
}

std::string WidgetInteractionRegions::ReconcileKeyboardFocus(
    std::string_view current) const
{
    if (IsKeyboardFocusable(current))
    {
        const auto* parent = ExpandedSelectForFocus(current);
        if (parent && parent->key == current)
            return SelectKeyboardTarget(current, 1).value_or(parent->key);
        return std::string(current);
    }
    // An option vanishes when a controlled select closes. Return to its owner
    // before falling back to the new page's first sequential target.
    const InteractionRegion* owner = nullptr;
    for (const auto& region : active_)
        if (region.hasExpandedProposal && IsKeyboardFocusableRegion(region) &&
            current.starts_with(region.key + "/") &&
            (!owner || region.key.size() > owner->key.size())) owner = &region;
    if (owner) return owner->key;
    const auto keys = KeyboardFocusableKeys();
    return keys.empty() ? std::string{} : keys.front();
}

const InteractionRegion* WidgetInteractionRegions::FindAccessKey(
    char key) const noexcept
{
    key = NormalizeAccessKey(key);
    if (!IsAccessKeyCharacter(key)) return nullptr;
    const auto found = std::find_if(active_.begin(), active_.end(),
        [key](const InteractionRegion& region) {
            return IsKeyboardFocusableRegion(region) &&
                region.accessKey.size() == 1 &&
                NormalizeAccessKey(region.accessKey[0]) == key;
        });
    return found == active_.end() ? nullptr : &*found;
}

std::vector<InteractionRegion>
WidgetInteractionRegions::AccessibilityRegions() const
{
    std::vector<InteractionRegion> result;
    result.reserve(active_.size());
    for (const auto& region : active_)
    {
        if (!region.accessibilityHidden &&
            (!region.accessibilityRole.empty() ||
                !region.accessibilityLabel.empty() ||
                !region.accessibilityValue.empty() ||
                !region.accessibilityHint.empty() ||
                region.accessibilityHeadingLevel != 0 ||
                region.accessibilityLive != AccessibilityLive::Off ||
                region.accessibilityPositionInSet != 0 ||
                region.accessibilitySetSize != 0))
            result.push_back(region);
    }
    return result;
}

bool WidgetInteractionRegions::IsKeyboardFocusable(
    std::string_view key) const noexcept
{
    const InteractionRegion* region = Find(key);
    return region && IsKeyboardFocusableRegion(*region);
}

bool WidgetInteractionRegions::IsHovered(std::string_view key) const noexcept
{
    return !key.empty() && hoveredKey_ == key;
}

bool WidgetInteractionRegions::IsPressed(std::string_view key) const noexcept
{
    return !key.empty() && pressedKey_ == key && !PointerPressExpired();
}

const std::string& WidgetInteractionRegions::HoveredKey() const noexcept
{
    return hoveredKey_;
}

const std::string& WidgetInteractionRegions::PressedKey() const noexcept
{
    return pressedKey_;
}

bool WidgetInteractionRegions::LastPointer(float& x, float& y) const noexcept
{
    if (!pointerKnown_) return false;
    x = pointerX_;
    y = pointerY_;
    return true;
}

std::uint64_t WidgetInteractionRegions::Generation() const noexcept
{
    return generation_;
}

bool WidgetInteractionRegions::FrameOpen() const noexcept
{
    return frameOpen_;
}

std::string WidgetInteractionRegions::CursorAt(float x, float y) const
{
    const InteractionRegion* region = HitTest(x, y);
    return region ? region->cursor : std::string{};
}

bool WidgetInteractionRegions::Empty() const noexcept
{
    return active_.empty();
}

bool IsWidgetMenuSelectionCurrent(
    const WidgetInteractionRegions& regions,
    std::string_view targetKey,
    std::uint64_t capturedRuntimeToken,
    std::uint64_t currentRuntimeToken) noexcept
{
    return capturedRuntimeToken != 0 &&
        capturedRuntimeToken == currentRuntimeToken &&
        !targetKey.empty() && regions.Find(targetKey) != nullptr;
}

bool IsWidgetFileDropTargetCurrent(const WidgetInteractionRegions& regions,
    std::string_view targetKey, const InteractionAction& capturedAction,
    std::uint64_t capturedRuntimeToken, std::uint64_t currentRuntimeToken) noexcept
{
    if (capturedRuntimeToken == 0 || capturedRuntimeToken != currentRuntimeToken)
        return false;
    const auto* region = regions.Find(targetKey);
    const auto* action = regions.FindAction(targetKey, "fileDrop");
    return region && region->enabled && action && *action == capturedAction;
}

void WidgetInteractionRegions::Reset() noexcept
{
    active_.clear();
    staging_.clear();
    frameOpen_ = false;
    pointerKnown_ = false;
    hoveredKey_.clear();
    expandedSince_.clear();
    CancelPointerPress();
    retiredHoverRegion_.reset();
    ++generation_;
}

void WidgetInteractionRegions::ForgetExpandedSelects() noexcept
{
    expandedSince_.clear();
}

const InteractionRegion* WidgetInteractionRegions::HitTest(
    float x, float y) const noexcept
{
    for (auto region = active_.rbegin(); region != active_.rend(); ++region)
    {
        if (!region->enabled || !ContainsPoint(*region, x, y)) continue;
        return &*region;
    }
    return nullptr;
}

bool WidgetInteractionRegions::HasTransitionAction(
    const InteractionHoverTransition& transition) const noexcept
{
    return (!transition.leftKey.empty() &&
            transition.leftKey != transition.enteredKey &&
            FindTransitionAction(
                transition.leftKey, "pointerLeave") != nullptr) ||
        (!transition.enteredKey.empty() &&
            transition.enteredKey != transition.leftKey &&
            FindTransitionAction(
                transition.enteredKey, "pointerEnter") != nullptr);
}

bool WidgetInteractionRegions::ContainsKey(std::string_view key) const noexcept
{
    return key.empty() || Find(key) != nullptr;
}
}
