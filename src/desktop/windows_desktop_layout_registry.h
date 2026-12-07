#pragma once

#include <cstdint>

namespace snowdesktop::windows_desktop_layout
{
inline constexpr wchar_t kDesktopLayoutRegistryKey[] = L"Software\\Microsoft\\Windows\\Shell\\Bags\\1\\Desktop";
inline constexpr wchar_t kDesktopLayoutRegistryValue[] = L"IconLayouts";

// Returns zero when Explorer's saved layout count cannot be read.
std::uint64_t CountSavedIconLayouts() noexcept;
}
