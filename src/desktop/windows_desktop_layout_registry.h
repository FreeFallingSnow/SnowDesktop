#pragma once

namespace snowdesktop::windows_desktop_layout
{
inline constexpr wchar_t kDesktopLayoutRegistryKey[] = L"Software\\Microsoft\\Windows\\Shell\\Bags\\1\\Desktop";
inline constexpr wchar_t kDesktopLayoutRegistryValue[] = L"IconLayouts";

// Checks Explorer's saved layout cache without changing its desktop view.
bool HasMultipleSavedIconLayouts() noexcept;
}
