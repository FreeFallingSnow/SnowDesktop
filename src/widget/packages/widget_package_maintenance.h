#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

namespace snowdesktop::widget
{
// Reclaim disposable package copies below the deployment's quarantine root.
std::size_t CleanWidgetPackageQuarantine(const std::filesystem::path& quarantine,
    std::string& error);

std::size_t CleanWidgetPackageStaging(const std::filesystem::path& staging,
    std::string& error);
}
