#pragma once

#include "diagnostic_files.h"
#include <filesystem>

namespace snowdesktop::diagnostics
{
enum class LogExportStatus { Cancelled, Saved, Partial, Empty, Failed };

// Collect files belonging to the active profile and publish a local ZIP.
[[nodiscard]] LogExportStatus ExportLogs(const std::filesystem::path& runtimeLog,
    const std::filesystem::path& destination, FileGroup group = FileGroup::All) noexcept;
}
