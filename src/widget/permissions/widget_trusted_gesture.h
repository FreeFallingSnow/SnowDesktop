#pragma once

#include <string_view>

namespace snowdesktop::widget_runtime
{
inline bool IsTrustedWidgetGestureCallback(
    std::string_view callback) noexcept
{
    return callback == "onClick" ||
        callback == "onPanelClick" ||
        callback == "onDialogClick" ||
        callback == "onPopoverClick" ||
        callback == "onDoubleClick" ||
        callback == "onMouseDown" ||
        callback == "onPanelMouseDown" ||
        callback == "onDialogMouseDown" ||
        callback == "onPopoverMouseDown" ||
        callback == "onMouseUp" ||
        callback == "onPanelMouseUp" ||
        callback == "onDialogMouseUp" ||
        callback == "onPopoverMouseUp" ||
        callback == "onWheel" ||
        callback == "onPanelWheel" ||
        callback == "onDialogWheel" ||
        callback == "onPopoverWheel";
}

class WidgetTrustedGestureState
{
public:
    bool Active() const noexcept
    {
        return active_;
    }

    bool IsActivation() const noexcept
    {
        return activation_;
    }

private:
    friend class WidgetTrustedGestureScope;
    bool active_ = false;
    bool activation_ = false;
};

class WidgetTrustedGestureScope
{
public:
    WidgetTrustedGestureScope(
        WidgetTrustedGestureState& state, bool trusted, bool activation = false) noexcept
        : state_(state), previous_(state.active_), previousActivation_(state.activation_)
    {
        state_.active_ = trusted;
        state_.activation_ = trusted && activation;
    }

    ~WidgetTrustedGestureScope()
    {
        state_.active_ = previous_;
        state_.activation_ = previousActivation_;
    }

    WidgetTrustedGestureScope(
        const WidgetTrustedGestureScope&) = delete;
    WidgetTrustedGestureScope& operator=(
        const WidgetTrustedGestureScope&) = delete;

private:
    WidgetTrustedGestureState& state_;
    bool previous_ = false;
    bool previousActivation_ = false;
};
}
