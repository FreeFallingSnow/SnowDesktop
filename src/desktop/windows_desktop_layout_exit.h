#pragma once

#include "windows_desktop_layout.h"

#include <optional>

namespace snowdesktop::windows_desktop_layout
{
std::optional<Snapshot> CaptureAndSaveCurrentIconLayout(DWORD explorerProcessId, std::chrono::milliseconds budget);

// Projects a fresh exit capture into the work area left by our AppBars.
HRESULT HandOffIconLayoutOnExit(Snapshot captured, std::chrono::steady_clock::time_point deadline) noexcept;
}
