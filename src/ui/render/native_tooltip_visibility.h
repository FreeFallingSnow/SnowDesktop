#pragma once

#include <windows.h>

namespace snowdesktop::native_tooltip_visibility
{
inline constexpr UINT kSetFeedbackRetention = WM_APP + 0x69d;

// Opt in when the caller owns the popup's dismissal, such as on timeout or
// when the pointer leaves a hot edge.
inline void SetFeedbackRetention(HWND tooltip, bool retain)
{
    if (tooltip) SendMessageW(tooltip, kSetFeedbackRetention, retain ? TRUE : FALSE, 0);
}

// The native desktop can restack a popup's owner without notifying each
// popup individually. Recheck active feedback on the tooltip UI thread.
void QueueFeedbackOrderCheck();
}
