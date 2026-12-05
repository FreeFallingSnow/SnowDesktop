#pragma once

#include <algorithm>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace snowdesktop::widget
{
using SteamWorkshopSubscriptionHistory =
    std::unordered_map<std::string, std::vector<std::string>>;

// Private host registry metadata, independent of the public package manifest.
using SteamLibrarySubscriptions =
    std::unordered_map<std::string, std::vector<std::string>>;
using SteamLibrarySubscriptionHistory =
    std::unordered_map<std::string, SteamLibrarySubscriptions>;

// A locally uninstalled Workshop item and its previous enabled state.
using SteamWorkshopOfflineUninstalls = std::map<std::string, bool>;

inline std::string SteamPublishedFileId(std::string_view externalItemId)
{
    const auto id = externalItemId.substr(0, externalItemId.find('@'));
    const bool valid = !id.empty() && std::all_of(id.begin(), id.end(),
        [](char character) { return character >= '0' && character <= '9'; });
    return valid ? std::string(id) : std::string{};
}
}
