#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <vector>

namespace snowdesktop::diagnostics
{
enum class FileGroup { Runtime, CrashLog, Dumps, Logs, All };

struct DiagnosticFile
{
    FileGroup group;
    std::filesystem::path relative;
    std::uintmax_t bytes;
    std::uint64_t modified;
    std::uint64_t fileId;
    std::uint32_t volume;
};
struct Inventory
{
    std::vector<DiagnosticFile> files;
    bool incomplete = false;
};

Inventory InspectFiles(const std::filesystem::path& data, FileGroup group, std::stop_token stop = {});
bool ClearFiles(const std::filesystem::path& data, FileGroup group) noexcept;
std::size_t PruneDumps(const std::filesystem::path& data, std::stop_token stop = {}) noexcept;
}
