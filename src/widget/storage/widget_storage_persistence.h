#pragma once

#include "widget/preview/widget_preview_context.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace snowdesktop::widget_runtime::storage_persistence
{
bool ReadStorageMap(const std::filesystem::path& path, StorageMap& storage);

// A false result blocks writes until reload. Keep the last loaded map if
// neither file can be read safely, or use a validated backup in memory.
bool LoadStorageMap(const std::filesystem::path& path, StorageMap& storage,
    std::string& diagnostic);

bool SaveStorageMap(const std::filesystem::path& path, const StorageMap& storage,
    std::string* error = nullptr);

bool ReplaceStorageDocument(const std::filesystem::path& path,
    std::string_view contents, std::string* error = nullptr);
}
