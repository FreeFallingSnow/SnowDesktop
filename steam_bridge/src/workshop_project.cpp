// SPDX-FileCopyrightText: 2026 SnowDesktop contributors
// SPDX-License-Identifier: MIT

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <objbase.h>

#include "workshop_project.h"
#include "manager_workshop_item.h"
#include "bridge_json.h"
#include "workshop_staging.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <iterator>
#include <limits>
#include <system_error>
#include <unordered_set>

namespace snowdesktop::steam_bridge
{
namespace
{
bool IsReparsePoint(const std::filesystem::path& path);

std::string WideToUtf8(std::wstring_view value)
{
    if (value.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr,
        nullptr);
    if (length <= 0) return {};
    std::string result(static_cast<std::size_t>(length), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), result.data(), length, nullptr,
        nullptr) != length)
        return {};
    return result;
}

std::wstring Utf8ToWide(std::string_view value)
{
    if (value.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), result.data(), length) != length)
        return {};
    return result;
}

bool MoveDataFile(const std::filesystem::path& source,
    const std::filesystem::path& target, std::string& error)
{
    std::error_code ec;
    if (!std::filesystem::exists(source, ec)) return !ec;
    if (ec || !std::filesystem::is_regular_file(source, ec) || ec ||
        IsReparsePoint(source))
    {
        error = "legacy Workshop Manager data contains an unsafe file";
        return false;
    }
    if (std::filesystem::exists(target, ec))
        return !ec;
    if (ec)
    {
        error = "cannot inspect the Workshop Manager data target";
        return false;
    }
    std::filesystem::copy_file(source, target,
        std::filesystem::copy_options::none, ec);
    if (ec)
    {
        error = "cannot migrate Workshop Manager data into data directory";
        return false;
    }
    std::filesystem::remove(source, ec);
    if (ec)
    {
        error = "Workshop Manager data was copied but the legacy file could not be removed";
        return false;
    }
    return true;
}

bool IsReparsePoint(const std::filesystem::path& path)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool ReadStoreFile(const std::filesystem::path& path, std::optional<std::string>& text, std::string& error)
{
    text.reset();
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
        const auto status = GetLastError();
        if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return true;
        error = "cannot inspect projects.json"; return false;
    }
    if (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))
    { error = "projects.json cannot be a directory or reparse point"; return false; }
    std::error_code ec;
    if (std::filesystem::file_size(path, ec) > 4u * 1024u * 1024u || ec)
    { error = "projects.json exceeds the safety limit or cannot be read"; return false; }
    std::ifstream input(path, std::ios::binary);
    if (!input) { error = "cannot open projects.json"; return false; }
    text.emplace(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    if (input.bad()) { error = "cannot read projects.json"; return false; }
    return true;
}

bool WriteDurableFile(const std::filesystem::path& path, std::string_view bytes, DWORD disposition)
{
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, disposition,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    DWORD written = 0;
    const bool safe = GetFileInformationByHandle(file, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
    const bool result = safe && bytes.size() <= MAXDWORD && WriteFile(file, bytes.data(),
        static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size() && FlushFileBuffers(file);
    CloseHandle(file);
    return result;
}

std::filesystem::path CreationJournal(const std::filesystem::path& root, std::string_view id)
{
    if (id.size() != 36 || !std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == '-'; })) return {};
    return root / (L"creation-" + Utf8ToWide(id) + L".pending");
}

bool ContainsReparsePoint(const std::filesystem::path& absolutePath)
{
    std::filesystem::path current = absolutePath.root_path();
    for (const auto& component : absolutePath.relative_path())
    {
        current /= component;
        const DWORD attributes = GetFileAttributesW(current.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            return true;
    }
    return false;
}

bool IsBundledComponentDirectory(const std::filesystem::path& path)
{
    std::error_code error;
    const auto root = path.parent_path();
    return std::filesystem::is_regular_file(
        root / L"snowdesktop-lua-widget" / L"SKILL.md", error) && !error;
}

std::optional<std::filesystem::path> SafeDirectory(
    const std::filesystem::path& input, std::string& error)
{
    std::error_code ec;
    const auto absolute = std::filesystem::absolute(input, ec);
    if (ec || absolute.empty())
    {
        error = "cannot resolve the project directory";
        return std::nullopt;
    }
    const auto canonical = std::filesystem::weakly_canonical(absolute, ec);
    if (ec || !std::filesystem::is_directory(canonical, ec) || ec)
    {
        error = "project directory does not exist";
        return std::nullopt;
    }
    if (IsBundledComponentDirectory(canonical))
    {
        error = "bundled components are not creator projects";
        return std::nullopt;
    }
    if (ContainsReparsePoint(absolute) || ContainsReparsePoint(canonical))
    {
        error = "project directory cannot be a symbolic link or junction";
        return std::nullopt;
    }
    if (!std::filesystem::is_regular_file(canonical / L"widget.json", ec) || ec)
    {
        error = "project directory does not contain widget.json";
        return std::nullopt;
    }
    return canonical;
}

std::string NewUuid()
{
    GUID value{};
    if (FAILED(CoCreateGuid(&value))) return {};
    wchar_t text[40]{};
    if (StringFromGUID2(value, text, static_cast<int>(std::size(text))) <= 0)
        return {};
    std::wstring uuid(text);
    if (!uuid.empty() && uuid.front() == L'{') uuid.erase(uuid.begin());
    if (!uuid.empty() && uuid.back() == L'}') uuid.pop_back();
    return WideToUtf8(uuid);
}

JsonValue ProjectToJson(const WorkshopProject& project)
{
    JsonValue value = JsonValue::Object();
    value.object["localId"] = JsonValue::String(project.localId);
    value.object["sourceDirectory"] = JsonValue::String(
        WideToUtf8(project.sourceDirectory.wstring()));
    value.object["primaryPreview"] = JsonValue::String(
        WideToUtf8(project.primaryPreview.wstring()));
    JsonValue gallery;
    if (project.previewGallery)
    {
        gallery = JsonValue::Array();
        for (const auto& image : *project.previewGallery)
            gallery.array.push_back(JsonValue::String(WideToUtf8(image.wstring())));
    }
    value.object["previewGallery"] = std::move(gallery);
    JsonValue tags = JsonValue::Array();
    for (const auto& tag : project.tags)
        tags.array.push_back(JsonValue::String(tag));
    value.object["tags"] = std::move(tags);
    value.object["publishedFileId"] = project.publishedFileId
        ? JsonValue::String(std::to_string(*project.publishedFileId))
        : JsonValue{};
    value.object["packageId"] = JsonValue::String(project.packageId);
    value.object["lastPublishedVersion"] =
        JsonValue::String(project.lastPublishedVersion);
    value.object["lastPublishedSha256"] =
        JsonValue::String(project.lastPublishedSha256);
    value.object["lastPublishedAt"] =
        JsonValue::String(project.lastPublishedAt);
    JsonValue preferences = JsonValue::Object();
    preferences.object["textSource"] = JsonValue::String(
        std::string(WorkshopTextSourceName(
            project.publishPreferences.textSource)));
    preferences.object["previewSource"] = JsonValue::String(
        std::string(WorkshopAssetSourceName(
            project.publishPreferences.previewSource)));
    preferences.object["tagsSource"] = JsonValue::String(
        std::string(WorkshopAssetSourceName(
            project.publishPreferences.tagsSource)));
    preferences.object["manualEnglishTitle"] = JsonValue::String(
        project.publishPreferences.manualEnglishTitle);
    preferences.object["manualEnglishDescription"] = JsonValue::String(
        project.publishPreferences.manualEnglishDescription);
    value.object["publishPreferences"] = std::move(preferences);
    return value;
}

bool ReadRequiredString(const JsonValue& object, std::string_view key,
    std::string& output, std::string& error)
{
    const auto value = JsonString(object, key);
    if (!value)
    {
        error = "project store field is missing or invalid: " +
            std::string(key);
        return false;
    }
    output = *value;
    return true;
}

bool ProjectFromJson(const JsonValue& value, std::uint64_t schemaVersion,
    WorkshopProject& project, std::string& error)
{
    if (!value.IsObject())
    {
        error = "project store contains a non-object project";
        return false;
    }
    std::string source;
    std::string preview;
    if (!ReadRequiredString(value, "localId", project.localId, error) ||
        !ReadRequiredString(value, "sourceDirectory", source, error) ||
        !ReadRequiredString(value, "primaryPreview", preview, error) ||
        !ReadRequiredString(value, "packageId", project.packageId, error) ||
        !ReadRequiredString(value, "lastPublishedVersion",
            project.lastPublishedVersion, error) ||
        !ReadRequiredString(value, "lastPublishedSha256",
            project.lastPublishedSha256, error) ||
        !ReadRequiredString(value, "lastPublishedAt",
            project.lastPublishedAt, error))
        return false;
    project.sourceDirectory = Utf8ToWide(source);
    project.primaryPreview = Utf8ToWide(preview);
    if (const auto* gallery = value.Find("previewGallery"); gallery && !gallery->IsNull())
    {
        if (!gallery->IsArray() || gallery->array.size() > 7)
        { error = "project previewGallery must contain at most seven images"; return false; }
        project.previewGallery.emplace();
        for (const auto& image : gallery->array)
        {
            const auto path = image.IsString() ? Utf8ToWide(image.string) : std::wstring{};
            if (path.empty()) { error = "project previewGallery contains an invalid path"; return false; }
            project.previewGallery->emplace_back(path);
        }
    }
    if ((!source.empty() && project.sourceDirectory.empty()) ||
        (!preview.empty() && project.primaryPreview.empty()))
    {
        error = "project store contains invalid UTF-8 paths";
        return false;
    }
    const JsonValue* tags = value.Find("tags");
    if (!tags || !tags->IsArray())
    {
        error = "project store tags field is invalid";
        return false;
    }
    for (const auto& tag : tags->array)
    {
        if (!tag.IsString())
        {
            error = "project store contains an invalid tag";
            return false;
        }
        project.tags.push_back(tag.string);
    }
    const JsonValue* itemId = value.Find("publishedFileId");
    if (!itemId)
    {
        error = "project store publishedFileId field is missing";
        return false;
    }
    if (itemId->IsString() && !itemId->string.empty())
    {
        try
        {
            std::size_t consumed = 0;
            const auto parsed = std::stoull(itemId->string, &consumed);
            if (parsed == 0 || consumed != itemId->string.size())
                throw std::invalid_argument("id");
            project.publishedFileId = parsed;
        }
        catch (...)
        {
            error = "project store contains an invalid PublishedFileId";
            return false;
        }
    }
    else if (!itemId->IsNull())
    {
        error = "project store publishedFileId must be a string or null";
        return false;
    }
    if (schemaVersion == 1)
    {
        if (project.publishedFileId)
        {
            project.publishPreferences.textSource =
                WorkshopTextSource::Steam;
            project.publishPreferences.previewSource =
                WorkshopAssetSource::Steam;
            project.publishPreferences.tagsSource =
                WorkshopAssetSource::Steam;
        }
    }
    else
    {
        const JsonValue* preferences = value.Find("publishPreferences");
        if (!preferences || !preferences->IsObject())
        {
            error = "project store publishPreferences field is invalid";
            return false;
        }
        const auto textSource = JsonString(*preferences, "textSource");
        const auto previewSource = JsonString(*preferences, "previewSource");
        const auto tagsSource = JsonString(*preferences, "tagsSource");
        if (!textSource || !previewSource || !tagsSource ||
            !ReadRequiredString(*preferences, "manualEnglishTitle",
                project.publishPreferences.manualEnglishTitle, error) ||
            !ReadRequiredString(*preferences, "manualEnglishDescription",
                project.publishPreferences.manualEnglishDescription, error))
            return false;
        if (*textSource == "package")
            project.publishPreferences.textSource =
                WorkshopTextSource::Package;
        else if (*textSource == "steam")
            project.publishPreferences.textSource =
                WorkshopTextSource::Steam;
        else if (*textSource == "manual-english")
            project.publishPreferences.textSource =
                WorkshopTextSource::ManualEnglish;
        else
        {
            error = "project store textSource field is invalid";
            return false;
        }
        const auto parseAssetSource = [&](std::string_view source,
            WorkshopAssetSource& output, std::string_view field)
        {
            if (source == "local") output = WorkshopAssetSource::Local;
            else if (source == "steam") output = WorkshopAssetSource::Steam;
            else
            {
                error = "project store " + std::string(field) +
                    " field is invalid";
                return false;
            }
            return true;
        };
        if (!parseAssetSource(*previewSource,
                project.publishPreferences.previewSource,
                "previewSource") ||
            !parseAssetSource(*tagsSource,
                project.publishPreferences.tagsSource, "tagsSource"))
            return false;
    }
    return !project.localId.empty();
}
}

std::string_view WorkshopTextSourceName(WorkshopTextSource source)
{
    switch (source)
    {
    case WorkshopTextSource::Package: return "package";
    case WorkshopTextSource::Steam: return "steam";
    case WorkshopTextSource::ManualEnglish: return "manual-english";
    }
    return "package";
}

std::string_view WorkshopAssetSourceName(WorkshopAssetSource source)
{
    switch (source)
    {
    case WorkshopAssetSource::Local: return "local";
    case WorkshopAssetSource::Steam: return "steam";
    }
    return "local";
}

ProjectStore::ProjectStore(std::filesystem::path root)
    : root_(std::move(root))
{
}

std::filesystem::path WorkshopManagerDataRoot(
    const std::filesystem::path& dataDirectory)
{
    if (dataDirectory.empty()) return {};
    return dataDirectory / L"SteamWorkshopManager";
}

std::filesystem::path LegacyWorkshopManagerDataRoot()
{
    PWSTR value = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,
            KF_FLAG_DEFAULT, nullptr, &value)))
        return {};
    const std::filesystem::path result =
        std::filesystem::path(value) / L"SnowDesktop" /
        L"SteamWorkshopManager";
    CoTaskMemFree(value);
    return result;
}

bool MigrateWorkshopManagerData(const std::filesystem::path& legacyRoot,
    const std::filesystem::path& targetRoot, std::string& error)
{
    if (legacyRoot.empty() || targetRoot.empty() ||
        legacyRoot == targetRoot)
        return true;

    std::error_code ec;
    if (!std::filesystem::exists(legacyRoot, ec)) return !ec;
    if (ec || !std::filesystem::is_directory(legacyRoot, ec) || ec ||
        IsReparsePoint(legacyRoot) || IsReparsePoint(targetRoot))
    {
        error = "Workshop Manager data directory is unavailable or unsafe";
        return false;
    }
    std::filesystem::create_directories(targetRoot, ec);
    if (ec)
    {
        error = "cannot create Workshop Manager data directory";
        return false;
    }

    for (const wchar_t* filename : { L"projects.json",
             L"projects.json.bak", L"projects.json.tmp" })
    {
        if (!MoveDataFile(legacyRoot / filename,
                targetRoot / filename, error))
            return false;
    }

    const auto legacyCache = legacyRoot / L"preview-cache";
    if (std::filesystem::exists(legacyCache, ec))
    {
        if (ec || !std::filesystem::is_directory(legacyCache, ec) || ec ||
            IsReparsePoint(legacyCache))
        {
            error = "legacy Workshop Manager preview cache is unsafe";
            return false;
        }
        const auto targetCache = targetRoot / L"preview-cache";
        std::filesystem::create_directories(targetCache, ec);
        if (ec)
        {
            error = "cannot create Workshop Manager preview cache";
            return false;
        }
        for (std::filesystem::directory_iterator iterator(legacyCache,
                 std::filesystem::directory_options::skip_permission_denied,
                 ec), end;
             !ec && iterator != end; iterator.increment(ec))
        {
            if (!iterator->is_regular_file(ec) || ec ||
                IsReparsePoint(iterator->path()))
            {
                error = "legacy Workshop Manager preview cache contains an unsafe entry";
                return false;
            }
            if (!MoveDataFile(iterator->path(),
                    targetCache / iterator->path().filename(), error))
                return false;
        }
        if (ec)
        {
            error = "cannot enumerate legacy Workshop Manager preview cache";
            return false;
        }
        std::filesystem::remove(legacyCache, ec);
    }
    ec.clear();
    std::filesystem::remove(legacyRoot, ec);
    ec.clear();
    std::filesystem::remove(legacyRoot.parent_path(), ec);
    return true;
}

bool MigrateWorkshopManagerDataOnce(
    const std::filesystem::path& targetRoot, std::string& error,
    std::optional<std::filesystem::path> legacyRoot)
{
    error.clear();
    if (targetRoot.empty() || IsReparsePoint(targetRoot))
    {
        error = "Workshop Manager data directory is unavailable or unsafe";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(targetRoot, ec);
    if (ec || IsReparsePoint(targetRoot))
    {
        error = "cannot create Workshop Manager data directory";
        return false;
    }
    const auto marker = targetRoot /
        L".legacy-localappdata-migrated-v1";
    if (std::filesystem::exists(marker, ec))
    {
        if (!ec && std::filesystem::is_regular_file(marker, ec) && !ec &&
            !IsReparsePoint(marker))
            return true;
        error = "Workshop Manager migration marker is unsafe";
        return false;
    }
    if (ec)
    {
        error = "cannot inspect Workshop Manager migration state";
        return false;
    }

    if (!legacyRoot)
    {
        const auto resolved = LegacyWorkshopManagerDataRoot();
        if (resolved.empty())
        {
            error = "cannot resolve the legacy Workshop Manager data directory";
            return false;
        }
        legacyRoot = resolved;
    }
    if (!MigrateWorkshopManagerData(*legacyRoot, targetRoot, error))
        return false;

    HANDLE file = CreateFileW(marker.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        if (GetLastError() == ERROR_FILE_EXISTS &&
            !IsReparsePoint(marker))
            return true;
        error = "cannot record Workshop Manager data migration";
        return false;
    }
    static constexpr char content[] = "completed\n";
    DWORD written = 0;
    const bool saved = WriteFile(file, content,
        static_cast<DWORD>(sizeof(content) - 1), &written, nullptr) &&
        written == static_cast<DWORD>(sizeof(content) - 1);
    CloseHandle(file);
    if (!saved)
    {
        DeleteFileW(marker.c_str());
        error = "cannot record Workshop Manager data migration";
        return false;
    }
    return true;
}

std::filesystem::path ProjectStore::StorePath() const
{
    return root_ / L"projects.json";
}

namespace
{
bool ReadPublishedBaselines(const std::optional<std::string>& text,
    std::unordered_set<std::wstring>& retained)
{
    if (!text) return true;
    JsonValue root;
    std::string error;
    if (!ParseJson(*text, root, error) || !root.IsObject()) return false;
    const auto schema = JsonUnsigned(root, "schemaVersion");
    const auto* projects = root.Find("projects");
    if (!schema || (*schema != 1 && *schema != 2 && *schema != kProjectStoreSchemaVersion) ||
        !projects || !projects->IsArray()) return false;
    for (const auto& value : projects->array)
    {
        WorkshopProject project;
        if (!ProjectFromJson(value, *schema, project, error)) return false;
        retained.insert(Utf8ToWide(project.lastPublishedSha256));
    }
    return true;
}

// The caller holds the same store lock used by baseline creation and project commits.
void CollectPublishedBaselines(const std::filesystem::path& root, const std::optional<std::string>& current)
{
    if (!current) return;
    const auto directory = root / L"published-packages";
    const DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != FILE_ATTRIBUTE_DIRECTORY) return;

    std::unordered_set<std::wstring> retained;
    std::string readError;
    std::optional<std::string> backup;
    if (!ReadStoreFile(root / L"projects.json.bak", backup, readError) ||
        !ReadPublishedBaselines(current, retained) || !ReadPublishedBaselines(backup, retained)) return;

    const auto cutoff = std::filesystem::file_time_type::clock::now() - std::chrono::days(7);
    std::error_code error;
    for (std::filesystem::directory_iterator entry(directory, error), end; !error && entry != end; entry.increment(error))
    {
        const auto path = entry->path();
        const auto hash = path.stem().native();
        if (path.extension() != L".snowwidget" || hash.size() != 64 ||
            hash.find_first_not_of(L"0123456789abcdef") != hash.npos || retained.contains(hash)) continue;
        const DWORD fileAttributes = GetFileAttributesW(path.c_str());
        if (fileAttributes == INVALID_FILE_ATTRIBUTES ||
            (fileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE))) continue;
        std::error_code stampError;
        if (entry->last_write_time(stampError) < cutoff && !stampError) DeleteFileW(path.c_str());
    }
}
}

bool ProjectStore::Load(std::string& error)
{
    error.clear();
    projects_.clear();
    loaded_ = false;
    loadFailed_ = true;
    if (root_.empty() || IsReparsePoint(root_))
    {
        error = "project store directory is unavailable or unsafe";
        return false;
    }
    {
        WorkshopFileLock lock(root_);
        if (!lock || !ReadStoreFile(StorePath(), baseline_, error))
        { if (error.empty()) error = "project store is busy"; return false; }
        CollectPublishedBaselines(root_, baseline_);
    }
    if (!baseline_) { loaded_ = true; loadFailed_ = false; return true; }
    const std::string& text = *baseline_;
    JsonValue root;
    if (!ParseJson(text, root, error) || !root.IsObject())
    {
        if (error.empty()) error = "projects.json root must be an object";
        return false;
    }
    const auto schema = JsonUnsigned(root, "schemaVersion");
    const JsonValue* projects = root.Find("projects");
    if (!schema || (*schema != 1 && *schema != 2 &&
            *schema != kProjectStoreSchemaVersion) ||
        !projects || !projects->IsArray())
    {
        error = "unsupported or malformed project store schema";
        return false;
    }
    for (const auto& value : projects->array)
    {
        WorkshopProject project;
        if (!ProjectFromJson(value, *schema, project, error))
        {
            projects_.clear();
            return false;
        }
        if (IsBundledComponentDirectory(project.sourceDirectory))
            continue;
        if (std::any_of(projects_.begin(), projects_.end(),
            [&](const WorkshopProject& current)
            { return current.localId == project.localId; }))
        {
            error = "project store contains duplicate local IDs";
            projects_.clear();
            return false;
        }
        projects_.push_back(std::move(project));
    }
    loaded_ = true; loadFailed_ = false;
    bool recovered = false;
    std::vector<std::filesystem::path> recoveredJournals;
    for (auto& project : projects_)
    {
        const auto path = CreationJournal(root_, project.localId);
        if (path.empty()) continue;
        std::optional<std::string> journal;
        if (!ReadStoreFile(path, journal, error)) { loadFailed_ = true; return false; }
        if (!journal || *journal == "pending") continue;
        std::uint64_t id = 0;
        const auto parsed = std::from_chars(journal->data(), journal->data() + journal->size(), id);
        if (parsed.ec != std::errc{} || parsed.ptr != journal->data() + journal->size() || !id ||
            (project.publishedFileId && *project.publishedFileId != id))
        { error = "Workshop creation journal needs manual reconciliation"; loadFailed_ = true; return false; }
        project.publishedFileId = id; recovered = true; recoveredJournals.push_back(path);
    }
    if ((*schema == 1 || recovered) && !Save(error))
    {
        projects_.clear();
        loadFailed_ = true;
        return false;
    }
    for (const auto& path : recoveredJournals) DeleteFileW(path.c_str());
    return true;
}

bool ProjectStore::Save(std::string& error) const
{
    error.clear();
    if (loadFailed_) { error = "project store load failed; reload successfully before modifying it"; return false; }
    if (root_.empty())
    {
        error = "SnowDesktop data directory is unavailable";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(root_, ec);
    if (ec || IsReparsePoint(root_))
    {
        error = "project store directory is unavailable or is a reparse point";
        return false;
    }
    WorkshopFileLock lock(root_);
    if (!lock) { error = "project store is busy"; return false; }
    std::optional<std::string> current;
    if (!ReadStoreFile(StorePath(), current, error)) return false;
    if ((!loaded_ && current) || current != baseline_)
    { error = "project store changed in another process; reload before saving"; return false; }
    JsonValue root = JsonValue::Object();
    root.object["schemaVersion"] =
        JsonValue::Number(kProjectStoreSchemaVersion);
    JsonValue projects = JsonValue::Array();
    for (const auto& project : projects_)
        projects.array.push_back(ProjectToJson(project));
    root.object["projects"] = std::move(projects);
    const std::string serialized = WriteJson(root, 2) + "\n";
    const auto target = StorePath();
    const auto temporary = root_ / L"projects.json.tmp";
    const auto backup = root_ / L"projects.json.bak";
    if (IsReparsePoint(target) || IsReparsePoint(temporary) ||
        IsReparsePoint(backup))
    {
        error = "project store files cannot be symbolic links or reparse points";
        return false;
    }
    if (!WriteDurableFile(temporary, serialized, CREATE_ALWAYS))
    { error = "cannot durably write projects.json.tmp"; return false; }
    if (std::filesystem::exists(target, ec) &&
        !CopyFileW(target.c_str(), backup.c_str(), FALSE))
    {
        std::filesystem::remove(temporary, ec);
        error = "cannot create projects.json.bak";
        return false;
    }
    if (!MoveFileExW(temporary.c_str(), target.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        std::filesystem::remove(temporary, ec);
        error = "cannot atomically replace projects.json";
        return false;
    }
    baseline_ = serialized; loaded_ = true;
    return true;
}

bool ProjectStore::Writable(std::string& error)
{
    if (loadFailed_) { error = "project store load failed; reload successfully before modifying it"; return false; }
    return loaded_ || Load(error);
}

bool ProjectStore::AddDirectory(const std::filesystem::path& source,
    WorkshopProject*& project, std::string& error)
{
    error.clear();
    project = nullptr;
    if (!Writable(error)) return false;
    const auto safe = SafeDirectory(source, error);
    if (!safe) return false;
    const auto found = std::find_if(projects_.begin(), projects_.end(),
        [&](const WorkshopProject& current)
        { return current.sourceDirectory == *safe; });
    if (found != projects_.end())
    {
        project = &*found;
        return true;
    }
    WorkshopProject added;
    added.localId = NewUuid();
    added.sourceDirectory = *safe;
    if (added.localId.empty())
    {
        error = "cannot generate a local project UUID";
        return false;
    }
    projects_.push_back(std::move(added));
    project = &projects_.back();
    return true;
}

bool ProjectStore::Discover(const std::filesystem::path& developmentRoot,
    std::size_t& added, std::string& error)
{
    error.clear();
    added = 0;
    if (!Writable(error)) return false;
    std::error_code ec;
    if (!std::filesystem::is_directory(developmentRoot, ec) || ec)
        return true;
    if (IsReparsePoint(developmentRoot))
    {
        error = "development root cannot be a symbolic link or junction";
        return false;
    }
    if (std::filesystem::is_regular_file(developmentRoot /
            L"snowdesktop-lua-widget" / L"SKILL.md", ec) && !ec)
        return true;
    for (std::filesystem::directory_iterator iterator(developmentRoot,
             std::filesystem::directory_options::skip_permission_denied, ec),
         end; iterator != end; iterator.increment(ec))
    {
        if (ec) break;
        if (!iterator->is_directory(ec) || ec ||
            IsReparsePoint(iterator->path()))
            continue;
        if (!std::filesystem::is_regular_file(
                iterator->path() / L"widget.json", ec) || ec)
            continue;
        const auto before = projects_.size();
        WorkshopProject* project = nullptr;
        std::string addError;
        if (AddDirectory(iterator->path(), project, addError) &&
            projects_.size() != before)
            ++added;
    }
    if (ec)
    {
        error = "cannot enumerate the development root";
        return false;
    }
    return true;
}

bool ProjectStore::Remove(std::string_view localId, std::string& error)
{
    error.clear();
    if (!Writable(error)) return false;
    const auto found = std::find_if(projects_.begin(), projects_.end(),
        [&](const WorkshopProject& project)
        { return project.localId == localId; });
    if (found == projects_.end())
    {
        error = "local project record was not found";
        return false;
    }
    projects_.erase(found);
    return true;
}

bool ProjectStore::BeginCreation(std::string_view localId, std::string& error)
{
    error.clear();
    if (!Writable(error)) return false;
    WorkshopFileLock lock(root_);
    if (!lock) { error = "project store is busy"; return false; }
    std::optional<std::string> current;
    if (!ReadStoreFile(StorePath(), current, error)) return false;
    if (current != baseline_)
    { error = "project store changed before creation; reload before publishing"; return false; }
    const auto found = std::find_if(projects_.begin(), projects_.end(), [&](const auto& project) { return project.localId == localId; });
    const auto path = CreationJournal(root_, localId);
    if (found == projects_.end() || found->publishedFileId || path.empty())
    { error = "cannot create a Workshop item for this project"; return false; }
    if (!WriteDurableFile(path, "pending", CREATE_NEW))
    { error = "Workshop creation is pending or its journal cannot be saved; reconcile it before creating another item"; return false; }
    return true;
}

bool ProjectStore::PersistCreatedItem(std::string_view localId, std::uint64_t id, std::string& error)
{
    error.clear();
    const auto found = std::find_if(projects_.begin(), projects_.end(), [&](const auto& project) { return project.localId == localId; });
    const auto path = CreationJournal(root_, localId);
    if (found == projects_.end() || !id || path.empty() || IsReparsePoint(path))
    { error = "cannot record the newly created Workshop item"; return false; }
    found->publishedFileId = id;
    auto temporary = path; temporary += L".tmp";
    if (!WriteDurableFile(temporary, std::to_string(id), CREATE_ALWAYS) ||
        !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    { error = "cannot persist created Workshop ID " + std::to_string(id) + "; upload was stopped"; return false; }
    if (!Save(error)) { error += " (created Workshop ID " + std::to_string(id) + ")"; return false; }
    DeleteFileW(path.c_str());
    return true;
}

std::string BuildWorkshopMetadata(
    std::string_view packageId, std::string_view version)
{
    JsonValue root = JsonValue::Object();
    root.object["format"] = JsonValue::String("snowdesktop-widget");
    root.object["artifact"] = JsonValue::String("package.snowwidget");
    root.object["protocolVersion"] = JsonValue::Number(1);
    root.object["packageId"] = JsonValue::String(std::string(packageId));
    root.object["version"] = JsonValue::String(std::string(version));
    return WriteJson(root, -1);
}

std::optional<WorkshopMetadata> ParseWorkshopMetadata(
    std::string_view metadata, std::string& error)
{
    error.clear();
    const auto item = DescribeManagerWorkshopItem(metadata);
    if (item.kind != ManagerWorkshopItemKind::Widget || !item.Complete())
    {
        error = "Workshop metadata is not a complete SnowDesktop component association";
        return std::nullopt;
    }
    return WorkshopMetadata{ item.identity, item.version };
}

bool CanBindWorkshopItem(const WorkshopProject& project,
    std::string_view metadata, std::uint64_t ownerSteamId,
    std::uint64_t currentSteamId, std::uint32_t consumerAppId,
    std::uint32_t currentAppId, std::string& error)
{
    if (ownerSteamId == 0 || ownerSteamId != currentSteamId)
    {
        error = "Workshop item is not owned by the current Steam user";
        return false;
    }
    if (consumerAppId == 0 || consumerAppId != currentAppId)
    {
        error = "Workshop item belongs to a different Consumer App ID";
        return false;
    }
    const auto parsed = ParseWorkshopMetadata(metadata, error);
    if (!parsed) return false;
    if (!ManagerWorkshopUuid(project.packageId) ||
        parsed->packageId != project.packageId)
    {
        error = "Workshop metadata packageId does not match the local component UUID";
        return false;
    }
    return true;
}
}
