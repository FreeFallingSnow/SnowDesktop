#pragma once

#include <filesystem>
#include <string>

namespace snowdesktop::backup
{
// Archive a private directory of stable, preselected files. The writer
// publishes the result only after completing and checking the archive.
bool WriteStoredZipArchive(const std::filesystem::path& source,
    const std::filesystem::path& destination, std::string& error);
}
