#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace snowdesktop::staged_file_move
{
bool IsFilePath(const std::filesystem::path& path);
bool CanRemove(const std::filesystem::path& path);
std::string FileIdentity(const std::filesystem::path& path, bool includeWriteTime);
bool SameEntries(const std::filesystem::path& left, const std::filesystem::path& right);
std::filesystem::path UniqueDestination(const std::filesystem::path& directory, const std::filesystem::path& name);
std::filesystem::path StageDirectory(const std::filesystem::path& directory, std::wstring_view prefix);
bool PrepareStage(const std::filesystem::path& stage, const std::filesystem::path& fileName,
    std::string_view owner);
void CleanStage(const std::filesystem::path& stage);
}
