#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace snowdesktop::calendar
{
bool SaveProtected(const std::filesystem::path& path, std::string& text);
std::optional<std::string> LoadProtected(const std::filesystem::path& path, std::size_t limit);
}
