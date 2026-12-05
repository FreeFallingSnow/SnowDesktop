/**
 * @file steam_workshop_cache.cpp
 * @brief Safe, read-only parsing of Steam's local Workshop KeyValues cache.
 */

#include "steam_workshop_cache.h"
#include "steam_workshop_account_cache.h"
#include "common/bounded_file_query.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cwctype>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <unordered_set>

namespace snowdesktop::widget
{
namespace
{
constexpr std::size_t kMaximumVdfBytes = 16u * 1024u * 1024u;

bool DigitsOnly(std::string_view value)
{
    return !value.empty() && std::all_of(value.begin(), value.end(),
        [](unsigned char character)
        {
            return character >= '0' && character <= '9';
        });
}

std::optional<std::vector<std::string>> ParseSubscriberAccountIds(
    std::string_view marker)
{
    std::vector<std::string> accounts;
    for (;;)
    {
        const auto separator = marker.find(',');
        auto token = marker.substr(0, separator);
        const auto first = token.find_first_not_of(" \t");
        if (first == std::string_view::npos) return std::nullopt;
        token = token.substr(first, token.find_last_not_of(" \t") - first + 1);
        if (!DigitsOnly(token)) return std::nullopt;
        const auto nonzero = token.find_first_not_of('0');
        if (nonzero != std::string_view::npos)
            accounts.emplace_back(token.substr(nonzero));
        if (separator == std::string_view::npos) return accounts;
        marker.remove_prefix(separator + 1);
    }
}

std::string LowerAscii(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
        [](unsigned char character)
        {
            return static_cast<char>(std::tolower(character));
        });
    return value;
}

std::optional<std::wstring> Utf8ToWide(std::string_view value)
{
    if (value.empty()) return std::wstring{};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (length <= 0) return std::nullopt;
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        value.data(), static_cast<int>(value.size()), result.data(),
        length) != length)
        return std::nullopt;
    return result;
}

bool ReadTextFile(const std::filesystem::path& path, std::string& text)
{
    std::error_code filesystemError;
    const auto size = std::filesystem::file_size(path, filesystemError);
    if (filesystemError || size > kMaximumVdfBytes) return false;
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    text.assign(std::istreambuf_iterator<char>(input), {});
    return input.good() || input.eof();
}

struct VdfObject;
struct VdfEntry
{
    std::string key;
    std::string value;
    std::unique_ptr<VdfObject> object;
};

struct VdfObject
{
    std::vector<VdfEntry> entries;
};

enum class TokenKind
{
    String,
    Open,
    Close,
    End,
    Invalid,
};

struct Token
{
    TokenKind kind = TokenKind::Invalid;
    std::string value;
};

class VdfParser
{
public:
    explicit VdfParser(std::string_view input) : input_(input) {}

    bool Parse(VdfObject& output, std::string& error)
    {
        if (!ParseObject(output, false, error)) return false;
        return true;
    }

private:
    void SkipTrivia()
    {
        while (position_ < input_.size())
        {
            const unsigned char character = input_[position_];
            if (std::isspace(character))
            {
                ++position_;
                continue;
            }
            if (character == '/' && position_ + 1 < input_.size() &&
                input_[position_ + 1] == '/')
            {
                position_ += 2;
                while (position_ < input_.size() &&
                    input_[position_] != '\n')
                    ++position_;
                continue;
            }
            break;
        }
    }

    Token Next()
    {
        SkipTrivia();
        if (position_ >= input_.size()) return { TokenKind::End, {} };
        const char first = input_[position_++];
        if (first == '{') return { TokenKind::Open, {} };
        if (first == '}') return { TokenKind::Close, {} };
        if (first == '"')
        {
            std::string value;
            while (position_ < input_.size())
            {
                const char character = input_[position_++];
                if (character == '"')
                    return { TokenKind::String, std::move(value) };
                if (character == '\\' && position_ < input_.size())
                {
                    const char escaped = input_[position_++];
                    if (escaped == '\\' || escaped == '"')
                        value.push_back(escaped);
                    else
                    {
                        value.push_back('\\');
                        value.push_back(escaped);
                    }
                    continue;
                }
                value.push_back(character);
            }
            return { TokenKind::Invalid, {} };
        }

        std::string value(1, first);
        while (position_ < input_.size())
        {
            const unsigned char character = input_[position_];
            if (std::isspace(character) || character == '{' ||
                character == '}')
                break;
            value.push_back(input_[position_++]);
        }
        return { TokenKind::String, std::move(value) };
    }

    bool ParseObject(VdfObject& output, bool expectsClose,
        std::string& error)
    {
        while (true)
        {
            Token key = Next();
            if (key.kind == TokenKind::End)
            {
                if (expectsClose)
                {
                    error = "unterminated Steam KeyValues object";
                    return false;
                }
                return true;
            }
            if (key.kind == TokenKind::Close)
            {
                if (!expectsClose)
                {
                    error = "unexpected closing brace in Steam KeyValues";
                    return false;
                }
                return true;
            }
            if (key.kind != TokenKind::String || key.value.empty())
            {
                error = "invalid key in Steam KeyValues";
                return false;
            }

            Token value = Next();
            VdfEntry entry;
            entry.key = LowerAscii(std::move(key.value));
            if (value.kind == TokenKind::String)
            {
                entry.value = std::move(value.value);
            }
            else if (value.kind == TokenKind::Open)
            {
                entry.object = std::make_unique<VdfObject>();
                if (!ParseObject(*entry.object, true, error)) return false;
            }
            else
            {
                error = "missing value in Steam KeyValues";
                return false;
            }
            output.entries.push_back(std::move(entry));
        }
    }

    std::string_view input_;
    std::size_t position_ = 0;
};

const VdfObject* FindObject(const VdfObject& object, std::string_view key)
{
    const std::string lowerKey = LowerAscii(std::string(key));
    for (const auto& entry : object.entries)
        if (entry.key == lowerKey && entry.object)
            return entry.object.get();
    return nullptr;
}

std::optional<std::string> FindValue(
    const VdfObject& object, std::string_view key)
{
    const std::string lowerKey = LowerAscii(std::string(key));
    for (const auto& entry : object.entries)
        if (entry.key == lowerKey && !entry.object)
            return entry.value;
    return std::nullopt;
}

bool ParseVdfFile(const std::filesystem::path& path, VdfObject& root,
    std::string& error)
{
    std::string text;
    if (!ReadTextFile(path, text))
    {
        error = "cannot read Steam KeyValues file";
        return false;
    }
    return VdfParser(text).Parse(root, error);
}

std::wstring ReadRegistryString(HKEY root, const wchar_t* subKey,
    const wchar_t* valueName)
{
    DWORD bytes = 0;
    if (RegGetValueW(root, subKey, valueName, RRF_RT_REG_SZ, nullptr,
        nullptr, &bytes) != ERROR_SUCCESS || bytes < sizeof(wchar_t))
        return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, subKey, valueName, RRF_RT_REG_SZ, nullptr,
        value.data(), &bytes) != ERROR_SUCCESS)
        return {};
    while (!value.empty() && value.back() == L'\0') value.pop_back();
    return value;
}

std::optional<DWORD> ReadRegistryDword(HKEY root, const wchar_t* subKey,
    const wchar_t* valueName)
{
    DWORD value = 0;
    DWORD bytes = sizeof(value);
    if (RegGetValueW(root, subKey, valueName, RRF_RT_REG_DWORD, nullptr,
        &value, &bytes) != ERROR_SUCCESS || bytes != sizeof(value))
        return std::nullopt;
    return value;
}

std::filesystem::path NormalizePath(const std::filesystem::path& input)
{
    std::error_code error;
    // Library discovery/de-duplication must not open every configured drive.
    // In particular weakly_canonical can wait indefinitely on an offline SMB
    // mapping. Content validation still checks actual filesystem identities.
    const auto result = std::filesystem::absolute(input, error);
    return error ? input.lexically_normal() : result.lexically_normal();
}

std::wstring PathKey(const std::filesystem::path& path)
{
    std::wstring key = NormalizePath(path).wstring();
    std::transform(key.begin(), key.end(), key.begin(),
        [](wchar_t character)
        {
            return static_cast<wchar_t>(std::towlower(character));
        });
    return key;
}

void AppendError(std::string& destination, std::string_view message)
{
    if (!destination.empty()) destination += " | ";
    destination += message;
}
}

std::string ReadSteamActiveUserAccountId()
{
    const auto activeUser = ReadRegistryDword(HKEY_CURRENT_USER,
        L"Software\\Valve\\Steam\\ActiveProcess", L"ActiveUser");
    return activeUser && *activeUser != 0
        ? std::to_string(*activeUser) : std::string{};
}

std::string ReadSteamActiveUserSteamId()
{
    const auto account = ReadSteamActiveUserAccountId();
    return account.empty() ? std::string{} :
        std::to_string(76561197960265728ull + std::stoull(account));
}

namespace
{
struct LibraryDiscovery
{
    std::vector<std::filesystem::path> libraries;
    std::string error;
};

std::vector<std::filesystem::path> DiscoverLibraries(
    const std::wstring& steamPath, std::uint32_t appId, std::string& error)
{

    std::vector<std::filesystem::path> libraries;
    std::unordered_set<std::wstring> seen;
    auto append = [&](const std::filesystem::path& path)
    {
        if (path.empty()) return;
        const auto normalized = NormalizePath(path);
        if (seen.insert(PathKey(normalized)).second)
            libraries.push_back(normalized);
    };
    const auto libraryFile = std::filesystem::path(steamPath) /
        L"steamapps" / L"libraryfolders.vdf";
    std::error_code filesystemError;
    if (!std::filesystem::is_regular_file(libraryFile, filesystemError))
    {
        append(steamPath);
        return libraries;
    }

    VdfObject root;
    std::string parseError;
    if (!ParseVdfFile(libraryFile, root, parseError))
    {
        error = "cannot parse Steam libraryfolders.vdf: " + parseError;
        append(steamPath);
        return libraries;
    }
    const VdfObject* folders = FindObject(root, "libraryfolders");
    if (!folders) folders = &root;
    const std::string expectedAppId = std::to_string(appId);
    std::vector<std::filesystem::path> otherLibraries;
    for (const auto& entry : folders->entries)
    {
        if (!DigitsOnly(entry.key)) continue;
        std::optional<std::string> path;
        bool appRegistered = false;
        if (entry.object)
        {
            path = FindValue(*entry.object, "path");
            const VdfObject* apps = FindObject(*entry.object, "apps");
            appRegistered = apps && FindValue(*apps, expectedAppId).has_value();
        }
        else
            path = entry.value;
        if (!path) continue;
        const auto wide = Utf8ToWide(*path);
        if (!wide || wide->empty()) continue;
        if (appRegistered || appId == 0)
            append(*wide);
        else
            otherLibraries.emplace_back(*wide);
    }
    // The apps map can omit an installed application while its subscribed
    // Workshop content is ready in that library. Use registration only to
    // prioritize roots, never to exclude them (including legacy path entries).
    // Cache readers still inspect only this application's Workshop manifest.
    for (const auto& library : otherLibraries) append(library);
    append(steamPath);
    return libraries;
}

bool HasNoWorkshopDataForApp(const std::filesystem::path& steamApps,
    std::uint32_t appId)
{
    std::error_code error;
    if (!std::filesystem::is_directory(steamApps, error) || error)
        return false;
    const auto app = std::to_wstring(appId);
    if (std::filesystem::exists(steamApps / (L"appmanifest_" + app + L".acf"), error) || error)
        return false;
    return !std::filesystem::exists(steamApps / L"workshop" / L"content" / app, error)
        && !error;
}

SteamWorkshopLocalCache ReadLocalCache(
    const std::vector<std::filesystem::path>& libraryRoots,
    std::uint32_t appId)
{
    SteamWorkshopLocalCache result;
    const std::string expectedAppId = std::to_string(appId);
    std::set<std::string> subscribed;
    std::set<std::string> unsubscribed;
    std::set<std::string> unverified;
    std::map<std::string, std::filesystem::path> ready;
    bool foundManifest = false;
    bool invalidManifest = false;

    for (const auto& library : libraryRoots)
    {
        const auto steamApps = library / L"steamapps";
        const auto workshopRoot = steamApps / L"workshop";
        const auto manifest = workshopRoot /
            (L"appworkshop_" + std::to_wstring(appId) + L".acf");
        std::error_code filesystemError;
        const auto manifestStatus = std::filesystem::status(manifest, filesystemError);
        if (!std::filesystem::is_regular_file(manifestStatus))
        {
            const bool missingManifest = manifestStatus.type() == std::filesystem::file_type::not_found;
            if (!missingManifest || !HasNoWorkshopDataForApp(steamApps, appId))
            {
                invalidManifest = true;
                AppendError(result.error, "cannot access Steam Workshop library: " +
                    (missingManifest ? "application Workshop manifest is missing" :
                        filesystemError ? filesystemError.message() : "Workshop manifest is not a regular file"));
            }
            continue;
        }
        foundManifest = true;

        VdfObject root;
        std::string parseError;
        if (!ParseVdfFile(manifest, root, parseError))
        {
            invalidManifest = true;
            AppendError(result.error,
                "cannot parse Steam Workshop cache: " + parseError);
            continue;
        }
        const VdfObject* app = FindObject(root, "appworkshop");
        if (!app || FindValue(*app, "appid").value_or("") != expectedAppId)
        {
            invalidManifest = true;
            AppendError(result.error,
                "Steam Workshop cache has an unexpected App ID");
            continue;
        }

        const VdfObject* installed =
            FindObject(*app, "workshopitemsinstalled");
        const VdfObject* details =
            FindObject(*app, "workshopitemdetails");
        std::vector<std::string> librarySubscriptions;
        bool incomplete = false;
        const auto skipEntry = [&](const VdfEntry& entry, std::string_view error) {
            incomplete = true;
            if (DigitsOnly(entry.key)) unverified.insert(entry.key);
            AppendError(result.error, error);
        };

        std::map<std::string, std::string> installedManifests;
        if (installed)
        {
            for (const auto& entry : installed->entries)
            {
                if (!DigitsOnly(entry.key) || !entry.object)
                {
                    skipEntry(entry,
                        "Steam Workshop cache contains an invalid installed item");
                    continue;
                }
                const auto itemManifest = FindValue(*entry.object, "manifest");
                if (itemManifest && DigitsOnly(*itemManifest))
                    installedManifests[entry.key] = *itemManifest;
            }
        }

        std::map<std::string, std::string> latestManifests;
        if (details)
        {
            for (const auto& entry : details->entries)
            {
                if (!DigitsOnly(entry.key) || !entry.object)
                {
                    skipEntry(entry,
                        "Steam Workshop cache contains an invalid item detail");
                    continue;
                }
                const auto subscribedBy =
                    FindValue(*entry.object, "subscribedby");
                if (subscribedBy || FindObject(*entry.object, "subscribedby"))
                {
                    const auto accounts = subscribedBy
                        ? ParseSubscriberAccountIds(*subscribedBy) : std::nullopt;
                    if (!accounts)
                    {
                        skipEntry(entry,
                            "Steam Workshop cache contains an invalid subscription marker");
                        continue;
                    }
                    // Steam can retain details and downloaded files after the
                    // last subscriber is gone. Legacy entries can omit the key.
                    if (accounts->empty())
                    {
                        unsubscribed.insert(entry.key);
                        continue;
                    }
                    auto& itemAccounts = result.subscriberAccountIds[entry.key];
                    itemAccounts.insert(itemAccounts.end(), accounts->begin(), accounts->end());
                }
                subscribed.insert(entry.key);
                librarySubscriptions.push_back(entry.key);
                const auto latest =
                    FindValue(*entry.object, "latest_manifest");
                if (latest && DigitsOnly(*latest))
                    latestManifests[entry.key] = *latest;
            }
        }

        for (const auto& [publishedFileId, installedManifest] :
            installedManifests)
        {
            const auto latest = latestManifests.find(publishedFileId);
            // NeedsDownload/NeedsUpdate are application-wide flags. One new
            // download must not demote every other current item to pending.
            if (!subscribed.contains(publishedFileId) ||
                latest == latestManifests.end() ||
                latest->second != installedManifest)
                continue;
            const auto content = workshopRoot / L"content" /
                std::to_wstring(appId) / Utf8ToWide(publishedFileId).value();
            if (std::filesystem::is_directory(content, filesystemError) &&
                !filesystemError)
                ready[publishedFileId] = content;
        }
        // Only a complete library scan can prove that a previously seen item
        // disappeared. Valid entries still contribute subscriptions and files.
        if (!incomplete)
        {
            const auto key = std::filesystem::path(PathKey(library)).generic_u8string();
            std::sort(librarySubscriptions.begin(), librarySubscriptions.end());
            librarySubscriptions.erase(std::unique(librarySubscriptions.begin(),
                librarySubscriptions.end()), librarySubscriptions.end());
            result.librarySubscriptions.emplace(std::string(key.begin(), key.end()),
                std::move(librarySubscriptions));
        }
    }

    result.authoritative = foundManifest && !invalidManifest;
    result.subscribedPublishedFileIds.assign(
        subscribed.begin(), subscribed.end());
    result.locallyUnsubscribedPublishedFileIds.assign(
        unsubscribed.begin(), unsubscribed.end());
    result.unverifiedPublishedFileIds.assign(unverified.begin(), unverified.end());
    for (auto& [publishedFileId, contentDirectory] : ready)
        result.readyItems.push_back(
            { std::move(publishedFileId), std::move(contentDirectory) });
    return result;
}
}

std::vector<std::filesystem::path> DiscoverSteamLibraryRoots(
    std::uint32_t appId, std::string& error)
{
    error.clear();
    auto steamPath = ReadRegistryString(HKEY_CURRENT_USER,
        L"Software\\Valve\\Steam", L"SteamPath");
    if (steamPath.empty())
        steamPath = ReadRegistryString(HKEY_LOCAL_MACHINE,
            L"Software\\WOW6432Node\\Valve\\Steam", L"InstallPath");
    if (steamPath.empty())
    {
        error = "Steam installation path is unavailable";
        return {};
    }
    auto& queries = BoundedFileQuery<LibraryDiscovery>::ForProcess();
    const auto job = queries.Request(PathKey(steamPath) + L":" + std::to_wstring(appId),
        [steamPath, appId] {
            LibraryDiscovery result;
            result.libraries = DiscoverLibraries(steamPath, appId, result.error);
            return result;
        });
    auto result = queries.Wait(job,
        std::chrono::steady_clock::now() + std::chrono::milliseconds(500));
    if (!result)
    {
        error = "Steam library metadata query timed out";
        return {NormalizePath(steamPath)};
    }
    error = std::move(result->error);
    return std::move(result->libraries);
}

SteamWorkshopLocalCache ReadSteamWorkshopLocalCache(
    const std::vector<std::filesystem::path>& libraryRoots,
    std::uint32_t appId)
{
    auto& queries = BoundedFileQuery<SteamWorkshopLocalCache>::ForProcess();
    std::vector<BoundedFileQuery<SteamWorkshopLocalCache>::Ticket> jobs;
    jobs.reserve(libraryRoots.size());
    // Start every root before waiting so a stalled first root cannot prevent
    // healthy local libraries from being queried within the same budget.
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(500);
    for (const auto& library : libraryRoots)
        jobs.push_back(queries.Request(PathKey(library) + L":" + std::to_wstring(appId),
            [library, appId] { return ReadLocalCache({library}, appId); }));

    SteamWorkshopLocalCache result;
    bool complete = true;
    std::set<std::string> subscribed;
    std::set<std::string> unsubscribed;
    std::set<std::string> unverified;
    std::map<std::string, std::filesystem::path> ready;
    for (std::size_t index = 0; index < jobs.size(); ++index)
    {
        const auto cache = queries.Wait(jobs[index], deadline);
        const auto utf8 = libraryRoots[index].generic_u8string();
        const std::string library(utf8.begin(), utf8.end());
        if (!cache)
        {
            complete = false;
            result.skippedLibraries.push_back(library + ": library query timed out");
            continue;
        }
        if (!cache->error.empty())
        {
            complete = false;
            result.skippedLibraries.push_back(library + ": " + cache->error);
        }
        // A readable root without this application's data contributes no
        // memberships and does not invalidate other libraries' manifests.
        if (!cache->authoritative)
            continue;
        result.authoritative = true;
        result.librarySubscriptions.insert(cache->librarySubscriptions.begin(),
            cache->librarySubscriptions.end());
        unsubscribed.insert(cache->locallyUnsubscribedPublishedFileIds.begin(),
            cache->locallyUnsubscribedPublishedFileIds.end());
        unverified.insert(cache->unverifiedPublishedFileIds.begin(),
            cache->unverifiedPublishedFileIds.end());
        subscribed.insert(cache->subscribedPublishedFileIds.begin(),
            cache->subscribedPublishedFileIds.end());
        for (const auto& [item, accounts] : cache->subscriberAccountIds)
        {
            auto& itemAccounts = result.subscriberAccountIds[item];
            itemAccounts.insert(itemAccounts.end(), accounts.begin(), accounts.end());
        }
        for (const auto& item : cache->readyItems)
            ready[item.publishedFileId] = item.contentDirectory;
    }
    // Successfully parsed local manifests remain the subscription authority.
    // Skipping an unusable root must not permanently disable unsubscribe sync
    // for the usable libraries. With no readable manifest, preserve packages.
    result.partial = result.authoritative && !complete;
    if (!result.authoritative && !result.partial)
    {
        for (const auto& skipped : result.skippedLibraries)
            AppendError(result.error, skipped);
        if (result.error.empty()) result.error = "Steam Workshop cache is unavailable";
    }
    result.subscribedPublishedFileIds.assign(subscribed.begin(), subscribed.end());
    result.locallyUnsubscribedPublishedFileIds.assign(
        unsubscribed.begin(), unsubscribed.end());
    result.unverifiedPublishedFileIds.assign(unverified.begin(), unverified.end());
    for (auto& [item, accounts] : result.subscriberAccountIds)
    {
        std::sort(accounts.begin(), accounts.end());
        accounts.erase(std::unique(accounts.begin(), accounts.end()), accounts.end());
    }
    for (auto& [id, directory] : ready)
        result.readyItems.push_back({std::move(id), std::move(directory)});
    return result;
}

std::filesystem::path CurrentSteamWorkshopAccountCachePath(std::uint32_t appId)
{
    const auto account = ReadSteamActiveUserAccountId();
    const auto steam = ReadRegistryString(HKEY_CURRENT_USER,
        L"Software\\Valve\\Steam", L"SteamPath");
    if (account.empty() || steam.empty()) return {};
    return std::filesystem::path(steam) / L"userdata" / account / L"ugc" /
        (std::to_wstring(appId) + L"_subscriptions.vdf");
}

namespace
{
bool PositiveInteger(std::string_view value)
{
    std::uint64_t number = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
    return DigitsOnly(value) && parsed.ec == std::errc{} &&
        parsed.ptr == value.data() + value.size() && number != 0;
}

void ApplyAccountMembership(const std::vector<std::string>& ids,
    SteamWorkshopLocalCache& cache)
{
    const std::set<std::string> subscribed(ids.begin(), ids.end());
    std::set<std::string> removed(cache.locallyUnsubscribedPublishedFileIds.begin(),
        cache.locallyUnsubscribedPublishedFileIds.end());
    for (const auto& id : cache.subscribedPublishedFileIds)
        if (!subscribed.contains(id)) removed.insert(id);
    for (const auto& id : subscribed) removed.erase(id);
    cache.subscribedPublishedFileIds.assign(subscribed.begin(), subscribed.end());
    cache.locallyUnsubscribedPublishedFileIds.assign(removed.begin(), removed.end());
    std::erase_if(cache.readyItems, [&](const auto& item) {
        return !subscribed.contains(item.publishedFileId);
    });
    for (auto& [root, members] : cache.librarySubscriptions)
    {
        (void)root;
        std::erase_if(members, [&](const auto& id) { return !subscribed.contains(id); });
    }
    // The account list is complete even if a content drive is unavailable.
    // Missing downloads remain pending; they are never evidence of retirement.
    cache.authoritative = true;
    cache.partial = false;
    cache.error.clear();
}
}

bool ApplySteamWorkshopAccountCache(const std::filesystem::path& path,
    std::uint32_t appId, SteamWorkshopLocalCache& cache)
{
    std::error_code ec;
    const auto before = std::filesystem::last_write_time(path, ec);
    if (ec) return false;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) return false;
    VdfObject root;
    std::string error;
    if (!ParseVdfFile(path, root, error) || root.entries.size() != 1) return false;
    const auto list = FindObject(root, "subscribedfiles");
    if (!list) return false;
    std::set<std::string> keys, ids;
    for (const auto& entry : list->entries)
    {
        if (!keys.insert(entry.key).second) return false;
        if (entry.key == "appid")
        {
            if (entry.object || entry.value != std::to_string(appId)) return false;
        }
        else if (entry.key == "time_last_updated")
        {
            if (entry.object || !PositiveInteger(entry.value)) return false;
        }
        else
        {
            if (!DigitsOnly(entry.key) || !entry.object) return false;
            std::set<std::string> fields;
            for (const auto& field : entry.object->entries)
                if (field.object || !fields.insert(field.key).second) return false;
            const auto id = FindValue(*entry.object, "publishedfileid");
            if (!id || !PositiveInteger(*id) || !ids.insert(*id).second) return false;
            // disabled_locally controls availability, not subscription membership.
        }
    }
    if (!keys.contains("appid") || !keys.contains("time_last_updated")) return false;
    if (std::filesystem::last_write_time(path, ec) != before || ec ||
        std::filesystem::file_size(path, ec) != size || ec) return false;
    ApplyAccountMembership({ids.begin(), ids.end()}, cache);
    return true;
}

SteamWorkshopLocalCache ReadCurrentSteamWorkshopLocalCache(
    const std::vector<std::filesystem::path>& libraryRoots, std::uint32_t appId)
{
    const auto account = ReadSteamActiveUserAccountId();
    const auto path = CurrentSteamWorkshopAccountCachePath(appId);
    auto& queries = BoundedFileQuery<SteamWorkshopLocalCache>::ForProcess();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(750);
    const auto job = queries.Request(L"account:" + PathKey(path), [path, appId] {
        SteamWorkshopLocalCache membership;
        if (!path.empty()) (void)ApplySteamWorkshopAccountCache(path, appId, membership);
        return membership;
    });
    auto cache = ReadSteamWorkshopLocalCache(libraryRoots, appId);
    const auto membership = queries.Wait(job, deadline);
    if (!account.empty() && account == ReadSteamActiveUserAccountId() &&
        membership && membership->authoritative)
        ApplyAccountMembership(membership->subscribedPublishedFileIds, cache);
    else
    {
        // Aggregate subscribedby markers do not identify the current account.
        // An unreadable/changing account list must preserve installed content.
        cache.authoritative = false;
        cache.partial = true;
        cache.error = "Steam account subscription cache is unavailable or changed";
    }
    return cache;
}

SteamWorkshopSubscriptionHistory MergeSteamWorkshopAccountSubscribers(SteamWorkshopLocalCache& cache,
    std::uint32_t appId)
{
    const auto steam = ReadRegistryString(HKEY_CURRENT_USER,
        L"Software\\Valve\\Steam", L"SteamPath");
    if (steam.empty()) return {};
    const auto activeAccount = ReadSteamActiveUserAccountId();
    const auto userdata = std::filesystem::path(steam) / L"userdata";
    const auto filename = std::to_wstring(appId) + L"_subscriptions.vdf";
    auto& queries = BoundedFileQuery<SteamWorkshopSubscriptionHistory>::ForProcess();
    const auto job = queries.Request(L"subscriber-accounts:" + PathKey(userdata) + L":" + filename,
        [userdata, filename, appId] {
            SteamWorkshopSubscriptionHistory accounts;
            std::error_code error;
            for (std::filesystem::directory_iterator item(userdata, error), end;
                !error && item != end; item.increment(error))
            {
                const auto name = item->path().filename().u8string();
                const std::string id(name.begin(), name.end());
                if (!DigitsOnly(id)) continue;
                SteamWorkshopLocalCache membership;
                if (ApplySteamWorkshopAccountCache(item->path() / L"ugc" / filename, appId, membership))
                    accounts.emplace(id, std::move(membership.subscribedPublishedFileIds));
            }
            return accounts;
        });
    auto accounts = queries.Wait(job, std::chrono::steady_clock::now() + std::chrono::milliseconds(750));
    if (!accounts || accounts->empty()) return {};

    if (!activeAccount.empty() && accounts->contains(activeAccount) &&
        activeAccount == ReadSteamActiveUserAccountId())
    {
        // The current account's list replaces its aggregate ACF marker.
        for (auto& entry : cache.subscriberAccountIds)
            std::erase(entry.second, activeAccount);
    }
    std::set<std::string> subscribed(cache.subscribedPublishedFileIds.begin(),
        cache.subscribedPublishedFileIds.end());
    for (const auto& [account, items] : *accounts)
    {
        for (const auto& item : items)
        {
            cache.subscriberAccountIds[item].push_back(account);
            subscribed.insert(item);
        }
    }
    for (auto& entry : cache.subscriberAccountIds)
    {
        auto& ids = entry.second;
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    }
    std::erase_if(cache.subscriberAccountIds, [](const auto& entry) { return entry.second.empty(); });
    cache.subscribedPublishedFileIds.assign(subscribed.begin(), subscribed.end());
    std::erase_if(cache.locallyUnsubscribedPublishedFileIds,
        [&](const auto& id) { return subscribed.contains(id); });
    return std::move(*accounts);
}
}
