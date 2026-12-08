#include "widget_storage_persistence.h"

#include "common/json_value.h"
#include "data/atomic_file.h"

#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <utility>
#include <vector>

namespace snowdesktop::widget_runtime::storage_persistence
{
namespace
{
void AppendEscapedStorageJson(std::string& result, std::string_view value)
{
    static constexpr char hex[] = "0123456789abcdef";
    for (unsigned char ch : value)
    {
        switch (ch)
        {
        case '"': result += "\\\""; break;
        case '\\': result += "\\\\"; break;
        case '\b': result += "\\b"; break;
        case '\f': result += "\\f"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default:
            if (ch < 0x20)
            {
                result += "\\u00";
                result.push_back(hex[(ch >> 4) & 0x0f]);
                result.push_back(hex[ch & 0x0f]);
            }
            else result.push_back(static_cast<char>(ch));
            break;
        }
    }
}

bool ParseLegacyStorageText(std::string_view text, StorageMap& output)
{
    // Releases before package format v1 could write unescaped string values.
    // Only use the legacy reader for a document with both outer braces.
    size_t pos = text.find_first_not_of(" \t\r\n");
    if (pos == text.npos || text[pos] != '{' ||
        text[text.find_last_not_of(" \t\r\n")] != '}')
        return false;
    while (true)
    {
        pos = text.find('"', pos);
        if (pos == text.npos) break;
        const size_t keyEnd = text.find('"', pos + 1);
        if (keyEnd == text.npos) break;
        const auto key = text.substr(pos + 1, keyEnd - pos - 1);
        pos = text.find(':', keyEnd + 1);
        if (pos == text.npos) break;
        pos = text.find('"', pos + 1);
        if (pos == text.npos) break;
        const size_t valueEnd = text.find('"', pos + 1);
        if (valueEnd == text.npos) break;
        if (!key.empty())
            output[std::string(key)] = text.substr(pos + 1, valueEnd - pos - 1);
        pos = valueEnd + 1;
    }
    return !output.empty();
}

bool ParseStorageText(std::string_view text, StorageMap& storage, bool allowLegacy)
{
    JsonValue root;
    StorageMap parsed;
    if (ParseJson(text, root))
    {
        if (!root.IsObject()) return false;
        for (auto& [key, value] : root.object)
        {
            if (!value.IsString()) return false;
            parsed.emplace(key, std::move(value.string));
        }
    }
    else if (!allowLegacy || !ParseLegacyStorageText(text, parsed))
    {
        return false;
    }
    storage = std::move(parsed);
    return true;
}

std::string SerializeStorage(const StorageMap& storage)
{
    // The synchronous writer cannot mutate storage. Sort references rather
    // than copying every payload into another map-sized snapshot.
    std::vector<const StorageMap::value_type*> values;
    values.reserve(storage.size());
    std::size_t textSize = 3;
    for (const auto& entry : storage)
    {
        values.push_back(&entry);
        textSize += entry.first.size() + entry.second.size() + 10;
    }
    std::sort(values.begin(), values.end(),
        [](const auto* left, const auto* right) {
            return left->first < right->first;
        });
    std::string text;
    text.reserve(textSize);
    text.push_back('{');
    for (std::size_t index = 0; index < values.size(); ++index)
    {
        if (index) text.push_back(',');
        text += "\n  \"";
        AppendEscapedStorageJson(text, values[index]->first);
        text += "\": \"";
        AppendEscapedStorageJson(text, values[index]->second);
        text.push_back('"');
    }
    if (!values.empty()) text.push_back('\n');
    text += "}\n";
    return text;
}

enum class ReadStatus { Readable, Missing, Unavailable };

ReadStatus ReadDocument(const std::filesystem::path& path, std::string& contents)
{
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            return ReadStatus::Missing;
        return ReadStatus::Unavailable;
    }
    return atomic_file::ReadAll(path, contents)
        ? ReadStatus::Readable : ReadStatus::Unavailable;
}

bool Quarantine(const std::filesystem::path& path)
{
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t suffix[80]{};
    swprintf_s(suffix, L".corrupt-%04u%02u%02u-%02u%02u%02u-%03u-%lu.json",
        static_cast<unsigned>(now.wYear), static_cast<unsigned>(now.wMonth),
        static_cast<unsigned>(now.wDay), static_cast<unsigned>(now.wHour),
        static_cast<unsigned>(now.wMinute), static_cast<unsigned>(now.wSecond),
        static_cast<unsigned>(now.wMilliseconds), GetCurrentProcessId());
    auto quarantine = path;
    quarantine += suffix;
    return MoveFileExW(path.c_str(), quarantine.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
}
}

bool ReadStorageMap(const std::filesystem::path& path, StorageMap& storage)
{
    std::string contents;
    return ReadDocument(path, contents) == ReadStatus::Readable &&
        ParseStorageText(contents, storage, true);
}

bool LoadStorageMap(const std::filesystem::path& path, StorageMap& storage,
    std::string& diagnostic)
{
    diagnostic.clear();
    std::string primaryContents;
    const auto primary = ReadDocument(path, primaryContents);
    if (primary == ReadStatus::Unavailable)
    {
        diagnostic = "Cannot read the primary file. Storage writes are paused until reload.";
        return false;
    }

    const auto recoveryPath = atomic_file::RecoveryPath(path);
    std::string recoveryContents;
    const auto recovery = ReadDocument(recoveryPath, recoveryContents);
    StorageMap parsed;
    const bool validPrimary = primary == ReadStatus::Readable &&
        ParseStorageText(primaryContents, parsed, false);
    StorageMap recovered;
    const bool validRecovery = !validPrimary && recovery == ReadStatus::Readable &&
        ParseStorageText(recoveryContents, recovered, false);
    // Prefer a fully validated recovery document over a best-effort legacy parse.
    const bool legacyPrimary = !validPrimary && !validRecovery &&
        primary == ReadStatus::Readable && recovery != ReadStatus::Unavailable &&
        ParseStorageText(primaryContents, parsed, true);
    if (validPrimary || legacyPrimary)
    {
        storage = std::move(parsed);
        if (recovery == ReadStatus::Unavailable)
        {
            diagnostic = "Cannot read the last-good backup.";
            return true;
        }

        // Normalize legacy bytes before seeding the backup. A valid primary
        // also resolves a save interrupted between the two file replacements.
        const auto normalized = SerializeStorage(storage);
        std::string error;
        if (recoveryContents != normalized &&
            !atomic_file::WriteAll(recoveryPath, normalized, {}, &error))
            diagnostic = "Cannot refresh the last-good backup: " + error;
        return true;
    }

    if (recovery == ReadStatus::Unavailable)
    {
        diagnostic = "Cannot read the last-good backup. Storage writes are paused until reload.";
        return false;
    }
    if (primary == ReadStatus::Readable && !Quarantine(path))
    {
        diagnostic = "Cannot quarantine the invalid primary file. Storage writes are paused until reload.";
        return false;
    }
    if (validRecovery)
    {
        std::string error;
        if (!atomic_file::WriteAll(path, recoveryContents, {}, &error))
        {
            storage = std::move(recovered);
            diagnostic = "Loaded the last-good backup in memory but could not restore the primary: " + error;
            return false;
        }
        storage = std::move(recovered);
        diagnostic = "Restored the primary from the last-good backup.";
        return true;
    }

    storage.clear();
    if (primary == ReadStatus::Readable || recovery == ReadStatus::Readable)
        diagnostic = "No valid widget storage document is available. Using empty storage.";
    return true;
}

bool SaveStorageMap(const std::filesystem::path& path, const StorageMap& storage,
    std::string* error)
{
    return atomic_file::WriteWithRecovery(path, SerializeStorage(storage), error);
}

bool ReplaceStorageDocument(const std::filesystem::path& path,
    std::string_view contents, std::string* error)
{
    StorageMap parsed;
    if (!ParseStorageText(contents, parsed, false))
    {
        if (error) *error = "cannot replace widget storage with an invalid document";
        return false;
    }
    return SaveStorageMap(path, parsed, error);
}
}
