#include "portable_data_migration.h"
#include "drag_drop/drop_staging.h"
#include "platform/process_lifetime.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <fstream>
#include <string_view>
#include <system_error>
#include <thread>

namespace snowdesktop::migration
{
namespace
{
constexpr wchar_t kPendingMarker[] = L"pending.txt";
constexpr char kCancelledError[] = "operation cancelled";

bool StopRequested(const CancellationContext& cancellation)
{
    return cancellation.stopToken.stop_requested();
}

bool BeginNonInterruptible(
    const CancellationContext& cancellation)
{
    if (StopRequested(cancellation))
        return false;
    return !cancellation.beginNonInterruptible ||
        cancellation.beginNonInterruptible();
}

std::filesystem::path ExtendedLengthPath(
    const std::filesystem::path& path, std::error_code& ec)
{
    ec.clear();
    std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    if (ec)
        return {};

    const std::wstring value = absolute.lexically_normal().wstring();
    if (value.starts_with(LR"(\\?\)"))
        return std::filesystem::path(value);
    if (value.starts_with(LR"(\\)"))
        return std::filesystem::path(
            std::wstring(LR"(\\?\UNC\)") + value.substr(2));
    return std::filesystem::path(std::wstring(LR"(\\?\)") + value);
}

std::string PathForError(const std::filesystem::path& path)
{
    const std::wstring value = path.wstring();
    if (value.empty())
        return {};
    const int required = WideCharToMultiByte(CP_UTF8, 0,
        value.data(), static_cast<int>(value.size()),
        nullptr, 0, nullptr, nullptr);
    if (required <= 0)
        return "<unprintable path>";
    std::string result(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(CP_UTF8, 0,
        value.data(), static_cast<int>(value.size()),
        result.data(), required, nullptr, nullptr);
    return result;
}

void SetCopyError(CopyResult& result, const char* operation,
    const std::filesystem::path& path, const std::error_code& ec = {})
{
    result.error = operation;
    if (!path.empty())
        result.error += " [" + PathForError(path) + "]";
    if (ec)
        result.error += ": " + ec.message();
}

bool IsReparsePoint(const std::filesystem::path& path,
    CopyResult& result)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
        SetCopyError(result, "cannot inspect migration source", path,
            std::error_code(static_cast<int>(GetLastError()),
                std::system_category()));
        return true;
    }
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
    {
        SetCopyError(result,
            "migration source contains a forbidden reparse point", path);
        return true;
    }
    return false;
}

std::filesystem::path MigrationRoot(const std::filesystem::path& stateRoot)
{
    return stateRoot / L"TempState" / L"PortableMigration";
}

bool IsSafeToken(const std::wstring& token)
{
    return !token.empty() && token.size() <= 96 &&
        std::all_of(token.begin(), token.end(), [](wchar_t ch) {
            return (ch >= L'0' && ch <= L'9') || ch == L'-';
        });
}

bool LooksLikeDataDirectory(const std::filesystem::path& path)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(path, ec))
        return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
    {
        return false;
    }
    return std::filesystem::is_regular_file(
               path / L"SnowDesktop.layout.json", ec) ||
        std::filesystem::is_regular_file(
            path / L"SnowDesktop.general.json", ec) ||
        std::filesystem::is_directory(path / L"widgets", ec) ||
        std::filesystem::is_directory(path / L"backups", ec);
}

bool FinalizeMarker(const std::filesystem::path& marker,
    const std::filesystem::path& migrationRoot, const std::wstring& token,
    std::string& error)
{
    const auto completed =
        migrationRoot / (std::wstring(L"completed-") + token + L".txt");
    if (MoveFileExW(marker.c_str(), completed.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        return true;
    }
    const DWORD moveError = GetLastError();
    if (DeleteFileW(marker.c_str()))
        return true;
    error = "data migration completed but marker cleanup failed: " +
        std::to_string(moveError) + "/" + std::to_string(GetLastError());
    return false;
}

bool ParsePendingToken(std::string_view text, std::wstring& token, std::string& error)
{
    while (!text.empty() &&
        (text.back() == '\r' || text.back() == '\n' ||
            std::isspace(static_cast<unsigned char>(text.back()))))
    {
        text.remove_suffix(1);
    }
    token.assign(text.begin(), text.end());
    if (!IsSafeToken(token))
    {
        error = "pending migration marker contains an invalid token";
        return false;
    }
    return true;
}

bool ReadPendingToken(const std::filesystem::path& marker,
    std::wstring& token, std::string& error)
{
    std::ifstream input(marker, std::ios::binary);
    if (!input)
    {
        error = "cannot read pending migration marker";
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(input)),
        std::istreambuf_iterator<char>());
    return ParsePendingToken(text, token, error);
}

std::wstring_view BackupTokenOwner(std::wstring_view token)
{
    // TimestampToken: YYYYMMDD-HHMMSS-mmm-pid-tick-sequence.
    constexpr std::array<std::size_t, 6> lengths{8, 6, 3, 10, 20, 20};
    std::wstring_view owner;
    for (std::size_t part = 0; part < lengths.size(); ++part)
    {
        const auto separator = token.find(L'-');
        if ((separator == token.npos) != (part == lengths.size() - 1)) return {};
        const auto field = token.substr(0, separator);
        if (field.empty() || field.size() > lengths[part] ||
            (part < 3 && field.size() != lengths[part]) ||
            field.find_first_not_of(L"0123456789") != field.npos) return {};
        if (part == 3) owner = field;
        if (separator != token.npos) token.remove_prefix(separator + 1);
    }
    return owner;
}

bool RegularDirectory(const std::filesystem::path& path)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY;
}

class PendingMarkerLock
{
public:
    PendingMarkerLock(const std::filesystem::path& root, bool wait)
    {
        const auto path = root / L".pending.lock";
        using namespace std::chrono;
        const auto deadline = steady_clock::now() + seconds(2);
        do
        {
            handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr,
                OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
            if (handle_ != INVALID_HANDLE_VALUE)
            {
                BY_HANDLE_FILE_INFORMATION info{};
                if (!GetFileInformationByHandle(handle_, &info) ||
                    (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
                {
                    CloseHandle(handle_);
                    handle_ = INVALID_HANDLE_VALUE;
                }
                return;
            }
            const DWORD failure = GetLastError();
            if (!wait || (failure != ERROR_SHARING_VIOLATION && failure != ERROR_ACCESS_DENIED)) return;
            std::this_thread::sleep_for(milliseconds(10));
        } while (steady_clock::now() < deadline);
    }
    ~PendingMarkerLock() { if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_); }
    PendingMarkerLock(const PendingMarkerLock&) = delete;
    PendingMarkerLock& operator=(const PendingMarkerLock&) = delete;
    explicit operator bool() const { return handle_ != INVALID_HANDLE_VALUE; }
private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
};

bool PendingToken(const std::filesystem::path& directory, std::wstring& token)
{
    const PendingMarkerLock lock(directory, false);
    if (!lock) return false;
    const auto marker = directory / kPendingMarker;
    // MoveFileExW cannot replace an open target even with delete sharing.
    // Keep this read under the same short transaction as Queue and ApplyPending.
    const HANDLE file = CreateFileW(marker.c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }
    BY_HANDLE_FILE_INFORMATION attributes{};
    std::array<char, 129> text{};
    DWORD read = 0;
    const bool readable = GetFileInformationByHandle(file, &attributes) &&
        !(attributes.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        !attributes.nFileSizeHigh && attributes.nFileSizeLow < text.size() &&
        ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &read, nullptr) &&
        read == attributes.nFileSizeLow;
    CloseHandle(file);
    std::string error;
    return readable && ParsePendingToken(std::string_view(text.data(), read), token, error);
}
}

std::size_t CollectAbandonedScratch(const std::filesystem::path& stateRoot, std::stop_token stop)
{
    if (stateRoot.empty() || stop.stop_requested()) return 0;
    using namespace std::chrono;
    enum class Kind { Backup, Migration, ImportExport };
    struct ScratchRoot { std::filesystem::path directory; std::wstring_view prefix; Kind kind; };
    std::error_code error;
    auto root = ExtendedLengthPath(stateRoot, error);
    if (error || !RegularDirectory(root)) return 0;
    const auto temp = root / L"TempState";
    const auto now = std::filesystem::file_time_type::clock::now();
    std::size_t removed = 0;
    for (const auto& [directory, prefix, kind] : std::array{
            ScratchRoot{root / L"FullBackups", L".staging-", Kind::Backup},
            ScratchRoot{MigrationRoot(root), L"staging-", Kind::Migration},
            ScratchRoot{temp / L"BackupImport", L"", Kind::ImportExport},
            ScratchRoot{temp / L"BackupExport", L"", Kind::ImportExport}})
    {
        if ((kind != Kind::Backup && !RegularDirectory(temp)) || !RegularDirectory(directory)) continue;
        error.clear();
        for (std::filesystem::directory_iterator entry(directory, error), end;
            !error && entry != end; entry.increment(error))
        {
            if (stop.stop_requested()) return removed;
            const auto path = entry->path();
            const auto filename = path.filename().native();
            const std::wstring_view name(filename);
            const bool completed = kind == Kind::Migration && name.starts_with(L"completed-") &&
                name.ends_with(L".txt");
            if (!completed && !name.starts_with(prefix)) continue;
            const auto token = completed ? name.substr(10, name.size() - 14) : name.substr(prefix.size());
            const auto owner = BackupTokenOwner(token);
            if (owner.empty()) continue;
            const DWORD attributes = GetFileAttributesW(path.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
                ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == completed) continue;
            std::error_code stampError;
            const auto stamp = entry->last_write_time(stampError);
            if (stampError || now - stamp < (completed ? days(30) : days(1)) ||
                !process_lifetime::Exited(owner)) continue;
            if (kind == Kind::Migration && !completed)
            {
                std::wstring pending;
                if (!PendingToken(directory, pending) || token == pending) continue;
            }
            if (drop_staging::RemoveTree(path)) ++removed;
        }
    }
    return removed;
}

CopyResult CopyDataTree(const std::filesystem::path& source,
    const std::filesystem::path& destination,
    const CancellationContext& cancellation)
{
    CopyResult result;
    std::error_code ec;
    const bool destinationExisted =
        std::filesystem::exists(destination, ec);
    const bool cleanupDestinationOnCancel =
        !ec && !destinationExisted;
    std::filesystem::path cleanupDestination = destination;
    ec.clear();
    const auto cancel = [&]() -> CopyResult {
        result.ok = false;
        result.cancelled = true;
        result.error = kCancelledError;
        if (cleanupDestinationOnCancel)
        {
            std::error_code cleanupError;
            std::filesystem::remove_all(
                cleanupDestination, cleanupError);
        }
        return result;
    };
    if (StopRequested(cancellation))
        return cancel();

    const auto extendedSource = ExtendedLengthPath(source, ec);
    if (ec)
    {
        SetCopyError(result, "cannot resolve migration source", source, ec);
        return result;
    }
    const auto extendedDestination = ExtendedLengthPath(destination, ec);
    if (ec)
    {
        SetCopyError(result, "cannot resolve migration destination",
            destination, ec);
        return result;
    }
    cleanupDestination = extendedDestination;

    if (IsReparsePoint(extendedSource, result))
        return result;

    const auto sourceStatus =
        std::filesystem::symlink_status(extendedSource, ec);
    if (ec || !std::filesystem::is_directory(sourceStatus))
    {
        SetCopyError(result, "migration source is not a directory",
            source, ec);
        return result;
    }

    std::filesystem::create_directories(extendedDestination, ec);
    if (ec)
    {
        SetCopyError(result, "cannot create migration staging directory",
            destination, ec);
        return result;
    }

    std::filesystem::recursive_directory_iterator entry(
        extendedSource, ec);
    const std::filesystem::recursive_directory_iterator end;
    if (ec)
    {
        SetCopyError(result, "cannot enumerate migration source",
            source, ec);
        return result;
    }

    while (entry != end)
    {
        if (StopRequested(cancellation))
            return cancel();

        const auto current = entry->path();
        if (IsReparsePoint(current, result))
            return result;

        const auto status = entry->symlink_status(ec);
        if (ec)
        {
            SetCopyError(result, "cannot inspect migration source item",
                current, ec);
            return result;
        }
        if (std::filesystem::is_symlink(status))
        {
            SetCopyError(result,
                "migration source contains a forbidden symbolic link",
                current);
            return result;
        }

        const auto relative =
            current.lexically_relative(extendedSource);
        if (relative.empty() ||
            relative.native().starts_with(L".."))
        {
            SetCopyError(result, "migration source path escaped its root",
                current);
            return result;
        }
        const auto target = extendedDestination / relative;

        if (std::filesystem::is_directory(status))
        {
            std::filesystem::create_directories(target, ec);
            if (ec)
            {
                SetCopyError(result,
                    "cannot create migration staging subdirectory",
                    target, ec);
                return result;
            }
        }
        else if (std::filesystem::is_regular_file(status))
        {
            std::filesystem::create_directories(
                target.parent_path(), ec);
            if (ec)
            {
                SetCopyError(result,
                    "cannot create migration staging parent",
                    target.parent_path(), ec);
                return result;
            }
            std::ifstream input(current, std::ios::binary);
            std::ofstream output(target,
                std::ios::binary | std::ios::trunc);
            if (!input || !output)
            {
                SetCopyError(result,
                    "cannot open migration source or staging file",
                    current);
                return result;
            }
            std::array<char, 64 * 1024> buffer{};
            std::uintmax_t copiedBytes = 0;
            while (input)
            {
                if (StopRequested(cancellation))
                {
                    input.close();
                    output.close();
                    return cancel();
                }
                input.read(buffer.data(), buffer.size());
                const auto count = input.gcount();
                if (StopRequested(cancellation))
                {
                    input.close();
                    output.close();
                    return cancel();
                }
                if (count > 0)
                {
                    output.write(buffer.data(), count);
                    copiedBytes += static_cast<std::uintmax_t>(count);
                }
            }
            output.flush();
            if (!input.eof() || !output)
            {
                SetCopyError(result,
                    "cannot copy migration source file", current);
                return result;
            }
            ++result.files;
            result.bytes += copiedBytes;
        }
        else
        {
            SetCopyError(result,
                "migration source contains an unsupported file type",
                current);
            return result;
        }

        entry.increment(ec);
        if (ec)
        {
            SetCopyError(result, "cannot continue migration enumeration",
                current, ec);
            return result;
        }
    }

    if (StopRequested(cancellation))
        return cancel();
    result.ok = true;
    return result;
}

bool Queue(const std::filesystem::path& stateRoot,
    const std::wstring& token, std::string& error,
    const CancellationContext& cancellation, bool* cancelled)
{
    error.clear();
    if (cancelled)
        *cancelled = false;
    if (StopRequested(cancellation))
    {
        if (cancelled)
            *cancelled = true;
        error = kCancelledError;
        return false;
    }
    if (!IsSafeToken(token))
    {
        error = "invalid migration token";
        return false;
    }
    const auto root = MigrationRoot(stateRoot);
    const auto staging =
        root / (std::wstring(L"staging-") + token);
    if (!LooksLikeDataDirectory(staging))
    {
        error = "staged portable data is missing or invalid";
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    if (ec)
    {
        error = "cannot create migration state directory: " + ec.message();
        return false;
    }
    const PendingMarkerLock lock(root, true);
    if (!lock)
    {
        error = "portable migration state is busy or unavailable";
        return false;
    }
    const auto temporary = root / L"pending.tmp";
    {
        std::ofstream output(temporary,
            std::ios::binary | std::ios::trunc);
        if (!output)
        {
            error = "cannot create pending migration marker";
            return false;
        }
        for (const wchar_t ch : token)
            output.put(static_cast<char>(ch));
        output.put('\n');
        output.flush();
        if (!output)
        {
            error = "cannot write pending migration marker";
            std::filesystem::remove(temporary, ec);
            return false;
        }
    }
    const auto marker = root / kPendingMarker;
    if (!BeginNonInterruptible(cancellation))
    {
        if (cancelled)
            *cancelled = true;
        error = kCancelledError;
        std::filesystem::remove(temporary, ec);
        return false;
    }
    if (!MoveFileExW(temporary.c_str(), marker.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        error = "cannot publish pending migration marker: " +
            std::to_string(GetLastError());
        std::filesystem::remove(temporary, ec);
        return false;
    }
    return true;
}

ApplyResult ApplyPending(const std::filesystem::path& stateRoot)
{
    ApplyResult result;
    const auto root = MigrationRoot(stateRoot);
    const auto marker = root / kPendingMarker;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(marker, ec))
        return result;

    const PendingMarkerLock lock(root, true);
    if (!lock)
    {
        result.ok = false;
        result.pending = true;
        result.error = "portable migration state is busy or unavailable";
        return result;
    }
    if (!std::filesystem::is_regular_file(marker, ec))
        return result;
    result.pending = true;
    std::wstring token;
    if (!ReadPendingToken(marker, token, result.error))
    {
        result.ok = false;
        return result;
    }

    const auto staging =
        root / (std::wstring(L"staging-") + token);
    const auto backup =
        root / (std::wstring(L"backup-") + token);
    const auto data = stateRoot / L"data";
    result.backup = backup;

    const bool stagingExists =
        std::filesystem::is_directory(staging, ec);
    ec.clear();
    const bool backupExists =
        std::filesystem::is_directory(backup, ec);
    ec.clear();
    const bool dataExists =
        std::filesystem::is_directory(data, ec);
    ec.clear();

    // A previous startup may have committed the directory exchange and then
    // terminated before retiring the marker. Finalize that transaction.
    if (!stagingExists && backupExists && dataExists)
    {
        result.applied = true;
        result.ok = FinalizeMarker(
            marker, root, token, result.error);
        return result;
    }
    if (!stagingExists || !LooksLikeDataDirectory(staging))
    {
        result.ok = false;
        result.error = "staged portable data is missing or invalid";
        return result;
    }
    if (backupExists && dataExists)
    {
        result.ok = false;
        result.error = "migration backup and active data both already exist";
        return result;
    }

    bool movedCurrent = false;
    if (!backupExists && dataExists)
    {
        std::filesystem::rename(data, backup, ec);
        if (ec)
        {
            result.ok = false;
            result.error = "cannot back up active data: " + ec.message();
            return result;
        }
        movedCurrent = true;
    }

    std::filesystem::rename(staging, data, ec);
    if (ec)
    {
        result.ok = false;
        result.error = "cannot activate staged portable data: " + ec.message();
        if (movedCurrent)
        {
            std::error_code rollbackError;
            std::filesystem::rename(backup, data, rollbackError);
            if (rollbackError)
            {
                result.error += "; rollback failed: " +
                    rollbackError.message();
            }
        }
        return result;
    }

    result.applied = true;
    result.ok = FinalizeMarker(marker, root, token, result.error);
    return result;
}
}
