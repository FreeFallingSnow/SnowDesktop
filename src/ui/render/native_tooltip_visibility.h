#pragma once

#include <windows.h>

namespace snowdesktop::native_tooltip_visibility
{
inline constexpr UINT kSetFeedbackRetention = WM_APP + 0x69d;

// Explicit feedback expires when its caller dismisses it. Hover tooltips
// retain their normal window and pointer lifetime.
inline void SetFeedbackRetention(HWND tooltip, bool retain)
{
    if (tooltip) SendMessageW(tooltip, kSetFeedbackRetention, retain ? TRUE : FALSE, 0);
}

// The native desktop can restack a popup's owner without notifying each
// popup individually. Recheck active feedback on the tooltip UI thread.
void QueueFeedbackOrderCheck();
}
