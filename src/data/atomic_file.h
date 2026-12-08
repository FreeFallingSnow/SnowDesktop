#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace snowdesktop::atomic_file
{
bool ReadAll(const std::filesystem::path& path, std::string& contents,
    std::string* error = nullptr);

bool WriteAll(const std::filesystem::path& path, std::string_view contents,
    const std::filesystem::path& backupPath = {},
    std::string* error = nullptr);

std::filesystem::path RecoveryPath(const std::filesystem::path& path);

// Publish the caller-validated document to both files. If replacing the
// primary fails, restore the prior recovery file before returning failure.
bool WriteWithRecovery(const std::filesystem::path& path,
    std::string_view contents, std::string* error = nullptr);
}
