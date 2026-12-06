/**
 * @file steam_workshop_cache.h
 * @brief Read-only Steam Workshop cache discovery without starting SteamAPI.
 */

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace snowdesktop::widget
{
struct SteamWorkshopCachedItem
{
    std::string publishedFileId;
    std::filesystem::path contentDirectory;
};

struct SteamWorkshopLocalCache
{
    bool authoritative = false;
    // Reports skipped roots separately from the successfully parsed local
    // manifest's authority. An entirely unreadable scan is not authoritative.
    bool partial = false;
    std::vector<std::string> subscribedPublishedFileIds;
    // Nonzero account IDs recorded in subscribedby, keyed by PublishedFileId.
    std::unordered_map<std::string, std::vector<std::string>> subscriberAccountIds;
    // Only successfully parsed manifests appear here, including empty manifests.
    std::unordered_map<std::string, std::vector<std::string>> librarySubscriptions;
    std::vector<std::string> locallyUnsubscribedPublishedFileIds;
    std::vector<std::string> unverifiedPublishedFileIds;
    std::vector<SteamWorkshopCachedItem> readyItems;
    std::vector<std::string> skippedLibraries;
    std::string error;
};

std::string ReadSteamActiveUserAccountId();
std::string ReadSteamActiveUserSteamId();
// Return every registered library plus the Steam installation root, deduplicated.
// appId only prioritizes matching apps maps; missing registration never excludes
// a library from Workshop cache discovery or directory watching.
std::vector<std::filesystem::path> DiscoverSteamLibraryRoots(
    std::uint32_t appId, std::string& error);
SteamWorkshopLocalCache ReadSteamWorkshopLocalCache(
    const std::vector<std::filesystem::path>& libraryRoots,
    std::uint32_t appId);
}
