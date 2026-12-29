#pragma once

#include "layout/popup_motion_curve.h"

#include <windows.h>

namespace snowdesktop::popup_resize_transition
{
struct Geometry
{
    RECT panel{};
    RECT content{};
};

class Transition final
{
public:
    Transition(Geometry from, Geometry target, double now, double durationScale);
    bool Advance(double now);
    bool Targets(const Geometry& geometry) const;
    RECT Panel(RECT target) const;
    RECT ReservedPanel(RECT target) const;
    const RECT& RimReference() const;
    RECT Content(RECT target, RECT layoutPanel) const;

private:
    Geometry from_;
    Geometry target_;
    double startedMs_;
    popup_motion_curve::CubicSegment motion_;
    float amount_ = 0.f;
};
}
