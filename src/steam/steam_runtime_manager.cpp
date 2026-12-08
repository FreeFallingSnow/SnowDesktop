#include "steam_runtime_manager.h"

#include "common/json_value.h"
#include "steam_runtime_context.h"
#include "steam_runtime_publish.h"
#include "steam_runtime_flush.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <thread>
#include <vector>

namespace
{
using snowdesktop::steam_runtime::ApplyResult;
using snowdesktop::steam_runtime::PruneResult;
using snowdesktop::steam_runtime::RuntimeFileRole;

constexpr wchar_t kDistributionDirectory[] = L"distribution";
constexpr wchar_t kStateDirectory[] = L".snowdesktop";
constexpr wchar_t kRuntimeDirectory[] = L"runtime";
constexpr wchar_t kCurrentRuntimeFilename[] = L"current-runtime.txt";
constexpr wchar_t kConfirmedRuntimeFilename[] = L"confirmed-runtime.txt";
constexpr wchar_t kFailedManifestFilename[] = L"failed-launch-manifest.txt";
constexpr wchar_t kLaunchHistoryFilename[] = L"launch-history.txt";
constexpr wchar_t kCompleteFilename[] = L".snowdesktop-runtime-complete";
constexpr wchar_t kRuntimeManifestFilename[] =
    L".snowdesktop-runtime-manifest.json";
constexpr wchar_t kUpdateLockFilename[] = L"update.lock";
constexpr std::uint64_t kMaximumManifestBytes = 16ULL * 1024ULL * 1024ULL;
constexpr double kMaximumExactJsonInteger = 9007199254740991.0;

struct DistributionFile
{
    std::filesystem::path relativePath;
    std::uint64_t size = 0;
    std::string sha256;
};

struct DistributionManifest
{
    std::string version;
    std::string buildId;
    std::vector<DistributionFile> files;
    std::string digest;
    std::string contents;
    unsigned launcherProtocol = 0;
};

struct PayloadCheck
{
    bool allowMissingOptional = false;
    std::set<std::filesystem::path> missingFiles;
    std::set<std::filesystem::path> missingOptionalFiles;
};

enum class PayloadFileState { Present, MissingOptional, Invalid };

bool IsFileNotFound(DWORD error) noexcept
{
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

std::wstring ExactPathKey(const std::filesystem::path& path)
{
    std::wstring key = path.generic_wstring();
    std::transform(key.begin(), key.end(), key.begin(),
        [](wchar_t value) { return static_cast<wchar_t>(towlower(value)); });
    return key;
}

struct OptionalRuntimeModule
{
    std::wstring_view path;
    RuntimeFileRole role;
};

// Feature binaries loaded by the host, companion tools or SDK features on demand.
constexpr OptionalRuntimeModule kOptionalRuntimeModules[] = {
    {L"SnowDesktopSteamBridge.exe", RuntimeFileRole::Steam},
    {L"SnowDesktop.Runtime/steam_api64.dll", RuntimeFileRole::Steam},
    {L"SnowDesktopWorkshopManager.exe", RuntimeFileRole::Workshop},
    {L"snowwidget.exe", RuntimeFileRole::WidgetTool},
    {L"widgets/snowdesktop-lua-widget/bin/SnowDesktopSteamBridge.exe", RuntimeFileRole::WidgetTool},
    {L"widgets/snowdesktop-lua-widget/bin/snowwidget.exe", RuntimeFileRole::WidgetTool},
    {L"widgets/snowdesktop-lua-widget/bin/steam_api64.dll", RuntimeFileRole::WidgetTool},
    {L"SnowDesktop.Runtime/SnowDesktopDockMinimizeHook.dll", RuntimeFileRole::Dock},
    {L"SnowDesktop.Runtime/SnowDesktopDockMinimizeHook32.dll", RuntimeFileRole::Dock},
    {L"SnowDesktop.Runtime/SnowDesktopDockMinimizeHost32.exe", RuntimeFileRole::Dock},
    {L"SnowDesktop.Runtime/SnowDesktopHookEntry.dll", RuntimeFileRole::Shell},
    {L"SnowDesktop.Runtime/SnowDesktopHookEntry32.dll", RuntimeFileRole::Shell},
    {L"SnowDesktop.Runtime/SnowDesktopTaskbarHook.dll", RuntimeFileRole::Shell},
    {L"SnowDesktop.Runtime/SnowDesktopWallpaperHook.dll", RuntimeFileRole::Wallpaper64},
    {L"SnowDesktop.Runtime/SnowDesktopWallpaperHook32.dll", RuntimeFileRole::Wallpaper32},
    {L"SnowDesktop.Runtime/SnowDesktopWallpaperInjector32.exe", RuntimeFileRole::Wallpaper32},
    {L"SnowDesktop.Runtime/SnowDesktopWindowHelper.exe", RuntimeFileRole::WindowSupport},
    {L"SnowDesktop.Runtime/CoreMessagingXP.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/dcompi.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/dwmcorei.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/DwmSceneI.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/DWriteCore.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/marshal.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.DirectManipulation.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.Graphics.Display.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.Graphics.Imaging.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.InputStateManager.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.UI.Composition.OSSupport.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.UI.Designer.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.UI.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.UI.Input.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.UI.Windowing.Core.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.UI.Windowing.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.UI.Xaml.Controls.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.UI.Xaml.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.UI.Xaml.Internal.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.UI.Xaml.Phone.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.UI.Xaml.resources.19h1.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.UI.Xaml.resources.common.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/Microsoft.Windows.ApplicationModel.Resources.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/MRM.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/WinUIEdit.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/wuceffectsi.dll", RuntimeFileRole::WinUI},
    {L"SnowDesktop.Runtime/DirectML.dll", RuntimeFileRole::WindowsAI},
    {L"SnowDesktop.Runtime/Microsoft.Windows.AI.AICapabilities.dll", RuntimeFileRole::WindowsAI},
    {L"SnowDesktop.Runtime/Microsoft.Windows.AI.ContentSafety.dll", RuntimeFileRole::WindowsAI},
    {L"SnowDesktop.Runtime/Microsoft.Windows.AI.Imaging.dll", RuntimeFileRole::WindowsAI},
    {L"SnowDesktop.Runtime/Microsoft.Windows.AI.MachineLearning.dll", RuntimeFileRole::WindowsAI},
    {L"SnowDesktop.Runtime/Microsoft.Windows.AI.Text.dll", RuntimeFileRole::WindowsAI},
    {L"SnowDesktop.Runtime/Microsoft.Windows.AI.Video.dll", RuntimeFileRole::WindowsAI},
    {L"SnowDesktop.Runtime/NPUDetect.dll", RuntimeFileRole::WindowsAI},
    {L"SnowDesktop.Runtime/onnxruntime.dll", RuntimeFileRole::WindowsAI},
    {L"SnowDesktop.Runtime/Microsoft.Web.WebView2.Core.dll", RuntimeFileRole::WebView},
    {L"SnowDesktop.Runtime/Microsoft.Windows.Search.dll", RuntimeFileRole::WindowsServices},
    {L"SnowDesktop.Runtime/Microsoft.Windows.Widgets.dll", RuntimeFileRole::WindowsServices},
    {L"SnowDesktop.Runtime/Microsoft.Windows.Workloads.dll", RuntimeFileRole::WindowsServices},
    {L"SnowDesktop.Runtime/Microsoft.Windows.Workloads.Resources_ec.dll", RuntimeFileRole::WindowsServices},
    {L"SnowDesktop.Runtime/Microsoft.Windows.Workloads.Resources.dll", RuntimeFileRole::WindowsServices},
    {L"SnowDesktop.Runtime/Microsoft.WindowsAppRuntime.Bootstrap.dll", RuntimeFileRole::WindowsServices},
    {L"SnowDesktop.Runtime/PerceptiveStreaming.dll", RuntimeFileRole::WindowsServices},
    {L"SnowDesktop.Runtime/PushNotificationsLongRunningTask.ProxyStub.dll", RuntimeFileRole::WindowsServices},
    {L"SnowDesktop.Runtime/RestartAgent.exe", RuntimeFileRole::WindowsServices},
    {L"SnowDesktop.Runtime/SessionHandleIPCProxyStub.dll", RuntimeFileRole::WindowsServices},
};

const OptionalRuntimeModule* FindOptionalRuntimeModule(const std::filesystem::path& relative)
{
    const auto key = ExactPathKey(relative);
    for (const auto& module : kOptionalRuntimeModules)
        if (key == ExactPathKey(module.path))
            return &module;
    return nullptr;
}

PayloadFileState CheckPayloadFile(const std::filesystem::path& path,
    const std::filesystem::path& relative, PayloadCheck& check,
    std::string& error)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
            FILE_ATTRIBUTE_DEVICE)) == 0)
        return PayloadFileState::Present;

    if (attributes == INVALID_FILE_ATTRIBUTES && IsFileNotFound(GetLastError()))
    {
        check.missingFiles.insert(relative);
        const auto* optional = FindOptionalRuntimeModule(relative);
        if (check.allowMissingOptional && optional)
        {
            check.missingOptionalFiles.emplace(optional->path);
            error.clear();
            return PayloadFileState::MissingOptional;
        }
        const auto utf8 = path.u8string();
        error = "Steam payload file is missing: " + std::string(utf8.begin(), utf8.end());
    }
    else
    {
        const auto utf8 = path.u8string();
        error = "Steam payload file is inaccessible or is not a plain file: " +
            std::string(utf8.begin(), utf8.end());
    }
    return PayloadFileState::Invalid;
}

class FileHandle final
{
public:
    FileHandle() = default;
    explicit FileHandle(HANDLE value) noexcept : value_(value) {}
    ~FileHandle() noexcept
    {
        if (value_ != INVALID_HANDLE_VALUE)
            CloseHandle(value_);
    }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
    FileHandle(FileHandle&& other) noexcept : value_(other.value_)
    {
        other.value_ = INVALID_HANDLE_VALUE;
    }
    FileHandle& operator=(FileHandle&& other) noexcept
    {
        if (this == &other)
            return *this;
        if (value_ != INVALID_HANDLE_VALUE)
            CloseHandle(value_);
        value_ = other.value_;
        other.value_ = INVALID_HANDLE_VALUE;
        return *this;
    }
    [[nodiscard]] bool valid() const noexcept
    {
        return value_ != INVALID_HANDLE_VALUE;
    }
    [[nodiscard]] HANDLE get() const noexcept { return value_; }

private:
    HANDLE value_ = INVALID_HANDLE_VALUE;
};

bool IsAsciiAlphaNumeric(unsigned char value) noexcept
{
    return (value >= '0' && value <= '9') ||
        (value >= 'A' && value <= 'Z') ||
        (value >= 'a' && value <= 'z');
}

bool IsReservedDeviceName(std::wstring_view value) noexcept
{
    const std::size_t dot = value.find(L'.');
    std::wstring base(value.substr(0, dot));
    std::transform(base.begin(), base.end(), base.begin(),
        [](wchar_t character) {
            return static_cast<wchar_t>(towupper(character));
        });
    if (base == L"CON" || base == L"PRN" || base == L"AUX" ||
        base == L"NUL")
    {
        return true;
    }
    return base.size() == 4 &&
        (base.starts_with(L"COM") || base.starts_with(L"LPT")) &&
        base[3] >= L'1' && base[3] <= L'9';
}

bool IsSafeIdentifier(std::string_view value) noexcept
{
    if (value.empty() || value.size() > 96 ||
        !IsAsciiAlphaNumeric(static_cast<unsigned char>(value.front())) ||
        value.back() == '.')
    {
        return false;
    }
    for (const unsigned char character : value)
    {
        if (!IsAsciiAlphaNumeric(character) && character != '-' &&
            character != '_' && character != '.')
        {
            return false;
        }
    }
    return !IsReservedDeviceName(std::wstring(value.begin(), value.end()));
}

std::wstring Utf8ToWide(std::string_view value)
{
    if (value.empty())
        return {};
    const int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (required <= 0)
        return {};
    std::wstring result(static_cast<std::size_t>(required), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            value.data(), static_cast<int>(value.size()), result.data(),
            required) != required)
    {
        return {};
    }
    return result;
}

std::string ReadFile(const std::filesystem::path& path,
    std::uint64_t maximumBytes, std::string& error)
{
    std::error_code fileError;
    const std::uint64_t size = std::filesystem::file_size(path, fileError);
    if (fileError || size > maximumBytes)
    {
        error = "file is missing or exceeds its size limit: " +
            path.string();
        return {};
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        error = "cannot open file: " + path.string();
        return {};
    }
    std::string contents(static_cast<std::size_t>(size), '\0');
    if (size != 0 && !stream.read(contents.data(),
            static_cast<std::streamsize>(contents.size())))
    {
        error = "cannot read file: " + path.string();
        return {};
    }
    return contents;
}

std::optional<std::string> Sha256(const std::filesystem::path& path,
    std::string& error)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD objectSize = 0;
    DWORD hashSize = 0;
    DWORD written = 0;
    std::vector<UCHAR> object;
    std::vector<UCHAR> digest;
    auto cleanup = [&] {
        if (hash)
            BCryptDestroyHash(hash);
        if (algorithm)
            BCryptCloseAlgorithmProvider(algorithm, 0);
    };
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
            nullptr, 0) < 0 ||
        BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
            reinterpret_cast<PUCHAR>(&objectSize), sizeof(objectSize),
            &written, 0) < 0 ||
        BCryptGetProperty(algorithm, BCRYPT_HASH_LENGTH,
            reinterpret_cast<PUCHAR>(&hashSize), sizeof(hashSize),
            &written, 0) < 0)
    {
        cleanup();
        error = "cannot initialize SHA-256";
        return std::nullopt;
    }
    object.resize(objectSize);
    digest.resize(hashSize);
    if (BCryptCreateHash(algorithm, &hash, object.data(), objectSize,
            nullptr, 0, 0) < 0)
    {
        cleanup();
        error = "cannot create SHA-256 state";
        return std::nullopt;
    }

    // Request large sequential reads directly so cold runtime verification
    // can use filesystem read-ahead without the C runtime's stream buffer.
    const FileHandle file(CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file.valid())
    {
        cleanup();
        error = "cannot hash file: " + path.string();
        return std::nullopt;
    }
    // Keep the hashing buffer off the launcher's default 1 MiB thread stack.
    constexpr DWORD readSize = 1024 * 1024;
    std::vector<UCHAR> buffer(readSize);
    for (;;)
    {
        DWORD count = 0;
        if (!::ReadFile(file.get(), buffer.data(), readSize, &count, nullptr))
        {
            cleanup();
            error = "cannot read file for SHA-256: " + path.string();
            return std::nullopt;
        }
        if (count == 0)
            break;
        if (BCryptHashData(hash, buffer.data(), count, 0) < 0)
        {
            cleanup();
            error = "cannot update SHA-256 for: " + path.string();
            return std::nullopt;
        }
    }
    if (BCryptFinishHash(hash, digest.data(), hashSize, 0) < 0)
    {
        cleanup();
        error = "cannot finish SHA-256 for: " + path.string();
        return std::nullopt;
    }
    cleanup();

    std::ostringstream text;
    text << std::hex << std::setfill('0');
    for (const UCHAR byte : digest)
        text << std::setw(2) << static_cast<unsigned>(byte);
    return text.str();
}

std::optional<std::string> Sha256Contents(std::string_view contents,
    std::string& error)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD objectSize = 0;
    DWORD hashSize = 0;
    DWORD written = 0;
    std::vector<UCHAR> object;
    std::vector<UCHAR> digest;
    auto cleanup = [&] {
        if (hash)
            BCryptDestroyHash(hash);
        if (algorithm)
            BCryptCloseAlgorithmProvider(algorithm, 0);
    };
    if (contents.size() > std::numeric_limits<ULONG>::max() ||
        BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
            nullptr, 0) < 0 ||
        BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
            reinterpret_cast<PUCHAR>(&objectSize), sizeof(objectSize),
            &written, 0) < 0 ||
        BCryptGetProperty(algorithm, BCRYPT_HASH_LENGTH,
            reinterpret_cast<PUCHAR>(&hashSize), sizeof(hashSize),
            &written, 0) < 0)
    {
        cleanup();
        error = "cannot initialize SHA-256";
        return std::nullopt;
    }
    object.resize(objectSize);
    digest.resize(hashSize);
    if (BCryptCreateHash(algorithm, &hash, object.data(), objectSize,
            nullptr, 0, 0) < 0 ||
        (!contents.empty() && BCryptHashData(hash,
            reinterpret_cast<PUCHAR>(const_cast<char*>(contents.data())),
            static_cast<ULONG>(contents.size()), 0) < 0) ||
        BCryptFinishHash(hash, digest.data(), hashSize, 0) < 0)
    {
        cleanup();
        error = "cannot hash distribution manifest contents";
        return std::nullopt;
    }
    cleanup();

    std::ostringstream text;
    text << std::hex << std::setfill('0');
    for (const UCHAR byte : digest)
        text << std::setw(2) << static_cast<unsigned>(byte);
    return text.str();
}

bool IsLowerHexSha256(std::string_view value) noexcept
{
    if (value.size() != 64)
        return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char value) {
        return (value >= '0' && value <= '9') ||
            (value >= 'a' && value <= 'f');
    });
}

bool IsSafeRelativePath(const std::filesystem::path& path) noexcept
{
    if (path.empty() || path.is_absolute() || path.has_root_name() ||
        path.has_root_directory())
    {
        return false;
    }
    for (const auto& part : path)
    {
        const std::wstring component = part.wstring();
        if (component.empty() || component == L"." || component == L".." ||
            component.size() > 255 || component.back() == L'.' ||
            component.back() == L' ' || IsReservedDeviceName(component))
        {
            return false;
        }
        for (const wchar_t character : component)
        {
            if (character < 32 || character == L'<' || character == L'>' ||
                character == L':' || character == L'"' ||
                character == L'|' || character == L'?' ||
                character == L'*')
            {
                return false;
            }
        }
    }
    return true;
}

bool IsReservedRuntimePath(std::wstring_view path) noexcept
{
    return path == L".snowdesktop-runtime-complete" ||
        path == L".snowdesktop-runtime-manifest.json" ||
        path == L"snowdesktop.runtime-context.json";
}

bool ValidatePlainDirectoryNoReparse(const std::filesystem::path& path,
    std::string_view label, std::string& error, bool* missing = nullptr)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (missing && attributes == INVALID_FILE_ATTRIBUTES && IsFileNotFound(GetLastError()))
        *missing = true;
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
        (attributes & FILE_ATTRIBUTE_DEVICE) != 0)
    {
        error = std::string(label) +
            " is missing, is not a directory, or is a reparse point";
        return false;
    }
    return true;
}

bool EnsurePlainDirectoryNoReparse(const std::filesystem::path& path,
    std::string_view label, std::string& error)
{
    if (!CreateDirectoryW(path.c_str(), nullptr))
    {
        const DWORD createError = GetLastError();
        if (createError != ERROR_ALREADY_EXISTS)
        {
            error = "cannot create " + std::string(label) +
                " (Win32 error " + std::to_string(createError) + ')';
            return false;
        }
    }
    return ValidatePlainDirectoryNoReparse(path, label, error);
}

const JsonValue* RequiredField(const JsonValue& object,
    std::string_view name, JsonValue::Type type) noexcept
{
    const JsonValue* value = object.Find(name);
    return value && value->type == type ? value : nullptr;
}

std::optional<DistributionManifest> ReadManifest(
    const std::filesystem::path& manifestPath, std::string& error)
{
    const std::string contents = ReadFile(
        manifestPath, kMaximumManifestBytes, error);
    if (!error.empty())
        return std::nullopt;

    JsonValue root;
    std::string parseError;
    if (!ParseJson(contents, root, &parseError) || !root.IsObject())
    {
        error = "distribution manifest is invalid JSON: " + parseError;
        return std::nullopt;
    }
    const JsonValue* schema = RequiredField(
        root, "schemaVersion", JsonValue::Type::Number);
    const JsonValue* kind = RequiredField(
        root, "kind", JsonValue::Type::String);
    const JsonValue* version = RequiredField(
        root, "version", JsonValue::Type::String);
    const JsonValue* buildId = RequiredField(
        root, "buildId", JsonValue::Type::String);
    const JsonValue* distributionDirectory = RequiredField(
        root, "distributionDirectory", JsonValue::Type::String);
    const JsonValue* runtimeDirectory = RequiredField(
        root, "runtimeDirectory", JsonValue::Type::String);
    const JsonValue* dataDirectory = RequiredField(
        root, "dataDirectory", JsonValue::Type::String);
    const JsonValue* files = RequiredField(
        root, "files", JsonValue::Type::Array);
    if (!schema || schema->number != 1.0 || !kind ||
        kind->string != "steam-managed" || !version || !buildId ||
        !IsSafeIdentifier(buildId->string) || !distributionDirectory ||
        distributionDirectory->string != "distribution" ||
        !runtimeDirectory || runtimeDirectory->string != ".snowdesktop/runtime" ||
        !dataDirectory || dataDirectory->string != "data" ||
        !files || files->array.empty())
    {
        error = "distribution manifest has missing or unsupported fields";
        return std::nullopt;
    }

    DistributionManifest manifest;
    if (const JsonValue* protocol = root.Find("launcherProtocol"))
    {
        if (!protocol->IsNumber() || protocol->number != 1.0)
        {
            error = "distribution requires an unsupported launcher protocol";
            return std::nullopt;
        }
        manifest.launcherProtocol = 1;
    }
    manifest.version = version->string;
    manifest.buildId = buildId->string;
    std::set<std::wstring> uniquePaths;
    bool hasHost = false;
    for (const JsonValue& item : files->array)
    {
        if (!item.IsObject())
        {
            error = "distribution manifest contains a non-object file entry";
            return std::nullopt;
        }
        const JsonValue* pathValue = RequiredField(
            item, "path", JsonValue::Type::String);
        const JsonValue* sizeValue = RequiredField(
            item, "size", JsonValue::Type::Number);
        const JsonValue* hashValue = RequiredField(
            item, "sha256", JsonValue::Type::String);
        if (!pathValue || !sizeValue || !hashValue ||
            sizeValue->number < 0 || !std::isfinite(sizeValue->number) ||
            std::floor(sizeValue->number) != sizeValue->number ||
            sizeValue->number > kMaximumExactJsonInteger ||
            !IsLowerHexSha256(hashValue->string))
        {
            error = "distribution manifest contains an invalid file entry";
            return std::nullopt;
        }
        const std::wstring widePath = Utf8ToWide(pathValue->string);
        const std::filesystem::path relative(widePath);
        if ((pathValue->string.size() != 0 && widePath.empty()) ||
            !IsSafeRelativePath(relative))
        {
            error = "distribution manifest contains an unsafe file path";
            return std::nullopt;
        }
        const auto key = ExactPathKey(relative);
        if (IsReservedRuntimePath(key))
        {
            error = "distribution manifest contains a reserved runtime path";
            return std::nullopt;
        }
        if (!uniquePaths.insert(key).second)
        {
            error = "distribution manifest contains a duplicate file path";
            return std::nullopt;
        }
        if (relative == L"SnowDesktop.exe")
            hasHost = true;
        manifest.files.push_back({relative,
            static_cast<std::uint64_t>(sizeValue->number),
            hashValue->string});
    }
    if (!hasHost)
    {
        error = "distribution manifest does not contain SnowDesktop.exe";
        return std::nullopt;
    }
    const auto digest = Sha256Contents(contents, error);
    if (!digest)
        return std::nullopt;
    manifest.digest = *digest;
    manifest.contents = contents;
    return manifest;
}

bool ValidateFile(const std::filesystem::path& path,
    const DistributionFile& expected, PayloadCheck& check, std::string& error,
    bool verifyHash = true)
{
    const auto state = CheckPayloadFile(path, expected.relativePath, check, error);
    if (state != PayloadFileState::Present)
        return state == PayloadFileState::MissingOptional;

    std::error_code fileError;
    const auto size = std::filesystem::file_size(path, fileError);
    if (fileError)
    {
        error = "cannot read Steam payload file size: " +
            expected.relativePath.string();
        return CheckPayloadFile(path, expected.relativePath, check, error) ==
            PayloadFileState::MissingOptional;
    }
    if (size != expected.size)
    {
        error = "distribution file has the wrong size: " +
            expected.relativePath.string();
        return false;
    }
    if (!verifyHash)
        return true;

    const auto hash = Sha256(path, error);
    if (!hash)
        return CheckPayloadFile(path, expected.relativePath, check, error) ==
            PayloadFileState::MissingOptional;
    if (*hash != expected.sha256)
    {
        error = "distribution file hash mismatch: " +
            expected.relativePath.string();
        return false;
    }
    return true;
}

bool NormalizeStagedFileAttributes(const std::filesystem::path& path,
    std::string& error)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
        (attributes & FILE_ATTRIBUTE_DEVICE) != 0)
    {
        error = "staged Steam runtime file is not a plain file";
        return false;
    }
    DWORD normalized = attributes & ~FILE_ATTRIBUTE_READONLY;
    if (normalized == 0)
        normalized = FILE_ATTRIBUTE_NORMAL;
    if (normalized != attributes &&
        !SetFileAttributesW(path.c_str(), normalized))
    {
        error = "cannot make a staged Steam runtime file writable";
        return false;
    }
    return true;
}

bool ValidatePlainFileNoReparse(const std::filesystem::path& path,
    std::string_view label, std::string& error);

bool WriteTextAtomically(const std::filesystem::path& path,
    std::string_view value, std::string& error)
{
    std::filesystem::path temporary;
    HANDLE file = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0; attempt < 64; ++attempt)
    {
        std::array<UCHAR, 8> randomBytes{};
        if (BCryptGenRandom(nullptr, randomBytes.data(),
                static_cast<ULONG>(randomBytes.size()),
                BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        {
            error = "cannot create a random temporary state filename";
            return false;
        }

        std::wostringstream suffix;
        suffix << std::hex << std::setfill(L'0');
        for (const UCHAR byte : randomBytes)
            suffix << std::setw(2) << static_cast<unsigned>(byte);
        temporary = path.wstring() + L".tmp." + suffix.str();
        file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH,
            nullptr);
        if (file != INVALID_HANDLE_VALUE)
            break;
        const DWORD createError = GetLastError();
        if (createError != ERROR_FILE_EXISTS &&
            createError != ERROR_ALREADY_EXISTS)
        {
            error = "cannot create a temporary state file (Win32 error " +
                std::to_string(createError) + ')';
            return false;
        }
    }
    if (file == INVALID_HANDLE_VALUE)
    {
        error = "cannot allocate a unique temporary state file";
        return false;
    }

    std::size_t offset = 0;
    DWORD operationError = ERROR_SUCCESS;
    while (offset < value.size() && operationError == ERROR_SUCCESS)
    {
        const DWORD request = static_cast<DWORD>(std::min<std::size_t>(
            value.size() - offset,
            static_cast<std::size_t>(std::numeric_limits<DWORD>::max())));
        DWORD written = 0;
        if (!WriteFile(file, value.data() + offset, request,
                &written, nullptr))
        {
            operationError = GetLastError();
        }
        else if (written != request)
        {
            operationError = ERROR_WRITE_FAULT;
        }
        offset += written;
    }
    if (operationError == ERROR_SUCCESS && !FlushFileBuffers(file))
        operationError = GetLastError();
    const bool closed = CloseHandle(file) != FALSE;
    const DWORD closeError = closed ? ERROR_SUCCESS : GetLastError();
    if (operationError != ERROR_SUCCESS || !closed)
    {
        DeleteFileW(temporary.c_str());
        error = "cannot durably write state file: " + path.string() +
            " (Win32 error " + std::to_string(
                operationError != ERROR_SUCCESS ?
                    operationError : closeError) + ')';
        return false;
    }

    if (!MoveFileExW(temporary.c_str(), path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        const DWORD moveError = GetLastError();
        DeleteFileW(temporary.c_str());
        error = "cannot publish state file: " + path.string() +
            " (Win32 error " + std::to_string(moveError) + ')';
        return false;
    }
    return ValidatePlainFileNoReparse(path,
        "published Steam state file", error);
}

std::string RuntimeContextJson()
{
    return "{\n"
        "  \"schemaVersion\": 1,\n"
        "  \"kind\": \"steam-managed\",\n"
        "  \"installRootRelative\": \"../../..\",\n"
        "  \"dataRootRelative\": \"data\",\n"
        "  \"launcherRelative\": \"SnowDesktopLauncher.exe\"\n"
        "}\n";
}

bool IsInertRuntimeResidue(const std::filesystem::path& relative)
{
    // Only loose root-level documentation/logs are ignored. Never relax DLL,
    // script, component, language, or other resource discovery directories.
    if (relative.has_parent_path())
        return false;
    const auto key = ExactPathKey(relative);
    const auto extension = ExactPathKey(relative.extension());
    return extension == L".txt" || extension == L".md" ||
        extension == L".log" || key == L"imgui.ini";
}

bool ValidatePlainFileNoReparse(const std::filesystem::path& path,
    std::string_view label, std::string& error)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
        (attributes & FILE_ATTRIBUTE_DEVICE) != 0)
    {
        error = std::string(label) +
            " is missing, is not a regular file, or is a reparse point";
        return false;
    }
    return true;
}

bool ValidateExactPayloadTree(const std::filesystem::path& root,
    const DistributionManifest& manifest, bool includeRuntimeMetadata,
    bool ignoreUnexpectedEntries, PayloadCheck& check, std::string& error)
{
    bool missingRoot = false;
    if (!ValidatePlainDirectoryNoReparse(root, "Steam payload root", error, &missingRoot))
    {
        if (ignoreUnexpectedEntries && missingRoot)
            for (const auto& file : manifest.files)
                check.missingFiles.insert(file.relativePath);
        return false;
    }

    std::map<std::wstring, std::filesystem::path> expectedFiles;
    std::set<std::wstring> expectedDirectories;
    for (const DistributionFile& file : manifest.files)
    {
        expectedFiles.emplace(ExactPathKey(file.relativePath), file.relativePath);
        for (std::filesystem::path parent = file.relativePath.parent_path();
             !parent.empty(); parent = parent.parent_path())
        {
            expectedDirectories.insert(ExactPathKey(parent));
        }
    }
    if (includeRuntimeMetadata)
    {
        expectedFiles.emplace(ExactPathKey(kCompleteFilename), kCompleteFilename);
        expectedFiles.emplace(ExactPathKey(kRuntimeManifestFilename), kRuntimeManifestFilename);
        const auto& contextFile = snowdesktop::deployment::kSteamRuntimeContextFilename;
        expectedFiles.emplace(ExactPathKey(contextFile), contextFile);
    }

    if (ignoreUnexpectedEntries)
    {
        // Reconstruction and startup diagnostics check the manifest paths.
        // Verify their parent directories without inspecting unrelated entries.
        for (const std::wstring& directory : expectedDirectories)
        {
            bool missingDirectory = false;
            if (!ValidatePlainDirectoryNoReparse(root / directory,
                    "Steam distribution directory", error, &missingDirectory) &&
                !missingDirectory)
            {
                return false;
            }
        }
    }

    std::set<std::wstring> actualFiles;
    std::error_code iteratorError;
    const std::filesystem::recursive_directory_iterator end;
    auto iterator = ignoreUnexpectedEntries ? end :
        std::filesystem::recursive_directory_iterator(
            root, std::filesystem::directory_options::none, iteratorError);
    if (iteratorError)
    {
        error = "cannot enumerate the Steam payload tree";
        return false;
    }
    while (iterator != end)
    {
        const std::filesystem::path entryPath = iterator->path();
        const std::filesystem::path relative =
            entryPath.lexically_relative(root);
        const std::wstring key = ExactPathKey(relative);
        const DWORD attributes = GetFileAttributesW(entryPath.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            (attributes & FILE_ATTRIBUTE_DEVICE) != 0)
        {
            error = "Steam payload contains an inaccessible or reparse-point entry: " +
                relative.string();
            return false;
        }

        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        {
            if (!expectedDirectories.contains(key))
            {
                error = "Steam payload contains an unexpected directory: " +
                    relative.string();
                return false;
            }
        }
        else
        {
            if (!expectedFiles.contains(key))
            {
                if (IsInertRuntimeResidue(relative))
                {
                    iterator.increment(iteratorError);
                    if (iteratorError)
                    {
                        error = "cannot enumerate the complete Steam payload tree";
                        return false;
                    }
                    continue;
                }
                error = "Steam payload contains an unexpected file: " +
                    relative.string();
                return false;
            }
            actualFiles.insert(key);
        }

        iterator.increment(iteratorError);
        if (iteratorError)
        {
            error = "cannot enumerate the complete Steam payload tree";
            return false;
        }
    }

    std::string firstFileError;
    for (const auto& [key, file] : expectedFiles)
    {
        if (actualFiles.contains(key))
            continue;
        std::string fileError;
        const auto state = CheckPayloadFile(root / file, file, check, fileError);
        if (state == PayloadFileState::MissingOptional ||
            (state == PayloadFileState::Present && ignoreUnexpectedEntries))
            continue;
        if (firstFileError.empty())
            firstFileError = fileError.empty() ? "Steam payload tree changed during validation" :
                std::move(fileError);
    }
    error = std::move(firstFileError);
    return error.empty();
}

bool DirectoryIdMatchesManifest(std::string_view directoryId,
    const DistributionManifest& manifest) noexcept
{
    if (directoryId == manifest.buildId)
        return true;
    const std::string recoveryPrefix = "recovery-" + manifest.digest;
    if (directoryId == recoveryPrefix)
        return true;
    if (!directoryId.starts_with(recoveryPrefix) ||
        directoryId.size() <= recoveryPrefix.size() + 1 ||
        directoryId[recoveryPrefix.size()] != '-')
    {
        return false;
    }
    const std::string_view suffix =
        directoryId.substr(recoveryPrefix.size() + 1);
    if (suffix.front() < '1' || suffix.front() > '9')
        return false;
    std::uint64_t attempt = 0;
    const auto parsed = std::from_chars(
        suffix.data(), suffix.data() + suffix.size(), attempt, 10);
    return parsed.ec == std::errc{} &&
        parsed.ptr == suffix.data() + suffix.size() && attempt != 0 &&
        std::to_string(attempt) == suffix;
}

bool SameManifest(const DistributionManifest& left,
    const DistributionManifest& right) noexcept
{
    if (left.version != right.version || left.buildId != right.buildId ||
        left.launcherProtocol != right.launcherProtocol ||
        left.digest != right.digest || left.contents != right.contents ||
        left.files.size() != right.files.size())
    {
        return false;
    }
    for (std::size_t index = 0; index < left.files.size(); ++index)
    {
        const DistributionFile& leftFile = left.files[index];
        const DistributionFile& rightFile = right.files[index];
        if (leftFile.relativePath != rightFile.relativePath ||
            leftFile.size != rightFile.size ||
            leftFile.sha256 != rightFile.sha256)
        {
            return false;
        }
    }
    return true;
}

std::optional<DistributionManifest> ValidatePublishedRuntime(
    const std::filesystem::path& runtime,
    const DistributionManifest* expectedManifest, std::string& error,
    bool verifyPayloadHashes = true, PayloadCheck* payloadCheck = nullptr)
{
    PayloadCheck strict;
    auto& check = payloadCheck ? *payloadCheck : strict;
    check.missingOptionalFiles.clear();
    const DWORD runtimeAttributes = GetFileAttributesW(runtime.c_str());
    if (runtimeAttributes == INVALID_FILE_ATTRIBUTES ||
        (runtimeAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (runtimeAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
    {
        error = "published Steam runtime is missing, is not a directory, or is a reparse point";
        return std::nullopt;
    }

    std::string boundaryError;
    if (CheckPayloadFile(runtime / kRuntimeManifestFilename,
            kRuntimeManifestFilename, check, boundaryError) != PayloadFileState::Present)
    {
        error = std::move(boundaryError);
        return std::nullopt;
    }

    auto manifest = ReadManifest(runtime / kRuntimeManifestFilename, error);
    if (!manifest)
    {
        if (error.empty())
            error = "published Steam runtime manifest is invalid";
        return std::nullopt;
    }
    if (expectedManifest && !SameManifest(*manifest, *expectedManifest))
    {
        error = "published Steam runtime manifest does not match the distribution";
        return std::nullopt;
    }

    if (!ValidateExactPayloadTree(
            runtime, *manifest, true, false, check, error))
    {
        return std::nullopt;
    }

    std::string sidecarError;
    const std::string sidecar = ReadFile(runtime /
            snowdesktop::deployment::kSteamRuntimeContextFilename,
        4096, sidecarError);
    if (!sidecarError.empty() || sidecar != RuntimeContextJson())
    {
        error = "published Steam runtime context is invalid";
        return std::nullopt;
    }

    check.missingOptionalFiles.clear();
    for (const DistributionFile& file : manifest->files)
    {
        if (!ValidateFile(runtime / file.relativePath, file, check, error,
                verifyPayloadHashes))
            return std::nullopt;
    }

    // The completion marker records a verified publication. Reuse it after
    // matching the manifest and the installed file metadata.
    std::string markerError;
    const std::string marker = ReadFile(
        runtime / kCompleteFilename, 256, markerError);
    if (!markerError.empty() || marker != manifest->digest + "\n")
    {
        error = "published Steam runtime completion marker is invalid";
        return std::nullopt;
    }
    return manifest;
}

struct RuntimeDestination
{
    std::filesystem::path path;
    std::string directoryId;
    bool alreadyPublished = false;
};

std::optional<RuntimeDestination> SelectRecoveryDestination(
    const std::filesystem::path& runtimeRoot,
    const DistributionManifest& manifest, PayloadCheck& check, std::string& error)
{
    const std::string base = "recovery-" + manifest.digest;
    for (std::uint64_t attempt = 0;; ++attempt)
    {
        const std::string directoryId = attempt == 0 ? base :
            base + "-" + std::to_string(attempt);
        const std::filesystem::path candidate = runtimeRoot /
            Utf8ToWide(directoryId);
        const DWORD attributes = GetFileAttributesW(candidate.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES)
        {
            const DWORD inspectError = GetLastError();
            if (inspectError == ERROR_FILE_NOT_FOUND ||
                inspectError == ERROR_PATH_NOT_FOUND)
            {
                return RuntimeDestination{candidate, directoryId, false};
            }
            error = "cannot inspect a Steam runtime recovery directory";
            return std::nullopt;
        }

        std::string validationError;
        if (ValidatePublishedRuntime(candidate, &manifest, validationError, true, &check))
            return RuntimeDestination{candidate, directoryId, true};

        if (attempt == std::numeric_limits<std::uint64_t>::max())
        {
            error = "cannot allocate a unique Steam runtime recovery directory";
            return std::nullopt;
        }
    }
}

std::optional<std::filesystem::path> CreateUniqueStagingDirectory(
    const std::filesystem::path& runtimeRoot, std::string& error)
{
    const std::wstring prefix = L".staging." +
        std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetTickCount64());
    for (std::uint32_t attempt = 0;; ++attempt)
    {
        const std::filesystem::path candidate = runtimeRoot /
            (attempt == 0 ? prefix : prefix + L"." +
                std::to_wstring(attempt));
        std::error_code fileError;
        if (std::filesystem::create_directory(candidate, fileError))
            return candidate;
        if (fileError)
        {
            error = "cannot create a staged Steam runtime";
            return std::nullopt;
        }
        if (attempt == std::numeric_limits<std::uint32_t>::max())
        {
            error = "cannot allocate a unique staged Steam runtime";
            return std::nullopt;
        }
    }
}

std::optional<std::filesystem::path> SelectUniqueStagingPath(
    const std::filesystem::path& runtimeRoot, std::string& error)
{
    const std::wstring prefix = L".staging." +
        std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetTickCount64());
    for (std::uint32_t attempt = 0;; ++attempt)
    {
        const std::filesystem::path candidate = runtimeRoot /
            (attempt == 0 ? prefix : prefix + L"." +
                std::to_wstring(attempt));
        const DWORD attributes = GetFileAttributesW(candidate.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES)
        {
            const DWORD inspectError = GetLastError();
            if (inspectError == ERROR_FILE_NOT_FOUND ||
                inspectError == ERROR_PATH_NOT_FOUND)
            {
                return candidate;
            }
            error = "cannot inspect a retired Steam runtime staging path";
            return std::nullopt;
        }
        if (attempt == std::numeric_limits<std::uint32_t>::max())
        {
            error = "cannot allocate a unique retired Steam runtime staging path";
            return std::nullopt;
        }
    }
}

bool RemoveStagingDirectorySafely(const std::filesystem::path& staging,
    const std::filesystem::path& runtimeRoot, std::string& error) noexcept
{
    if (staging.parent_path() != runtimeRoot)
    {
        error = "refusing to clean a staged runtime outside the runtime root";
        return false;
    }
    std::string boundaryError;
    if (!ValidatePlainDirectoryNoReparse(
            runtimeRoot, "Steam runtime directory", boundaryError) ||
        !ValidatePlainDirectoryNoReparse(
            staging, "staged Steam runtime", boundaryError))
    {
        error = std::move(boundaryError);
        return false;
    }

    struct CleanupEntry
    {
        std::filesystem::path path;
        DWORD attributes = 0;
    };
    std::vector<CleanupEntry> entries;
    std::error_code iteratorError;
    std::filesystem::recursive_directory_iterator iterator(
        staging, std::filesystem::directory_options::none, iteratorError);
    const std::filesystem::recursive_directory_iterator end;
    if (iteratorError)
    {
        error = "cannot enumerate a staged runtime for cleanup";
        return false;
    }
    while (iterator != end)
    {
        const std::filesystem::path entry = iterator->path();
        const DWORD attributes = GetFileAttributesW(entry.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            (attributes & FILE_ATTRIBUTE_DEVICE) != 0)
        {
            error = "refusing to clean a staged runtime containing a reparse or device entry";
            return false;
        }
        if ((attributes & FILE_ATTRIBUTE_READONLY) != 0 &&
            (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
        {
            HANDLE file = CreateFileW(entry.c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                error = "cannot inspect a read-only staged runtime entry";
                return false;
            }
            BY_HANDLE_FILE_INFORMATION information{};
            const bool inspected =
                GetFileInformationByHandle(file, &information) != FALSE;
            const DWORD inspectError =
                inspected ? ERROR_SUCCESS : GetLastError();
            const bool closed = CloseHandle(file) != FALSE;
            const DWORD closeError = closed ? ERROR_SUCCESS : GetLastError();
            if (!inspected || !closed)
            {
                error = "cannot inspect a read-only staged runtime link (Win32 error " +
                    std::to_string(!inspected ? inspectError : closeError) + ')';
                return false;
            }
            if (information.nNumberOfLinks > 1)
            {
                error = "refusing to change attributes through a staged runtime hardlink";
                return false;
            }
        }
        entries.push_back({entry, attributes});
        iterator.increment(iteratorError);
        if (iteratorError)
        {
            error = "cannot enumerate the complete staged runtime for cleanup";
            return false;
        }
    }

    for (const CleanupEntry& entry : entries)
    {
        if ((entry.attributes & FILE_ATTRIBUTE_READONLY) == 0)
            continue;
        DWORD normalized = entry.attributes & ~FILE_ATTRIBUTE_READONLY;
        if (normalized == 0)
            normalized = FILE_ATTRIBUTE_NORMAL;
        if (!SetFileAttributesW(entry.path.c_str(), normalized))
        {
            error = "cannot clear a read-only staged runtime entry";
            return false;
        }
    }

    const DWORD stagingAttributes = GetFileAttributesW(staging.c_str());
    if (stagingAttributes == INVALID_FILE_ATTRIBUTES)
    {
        error = "cannot inspect the staged runtime before cleanup";
        return false;
    }
    if ((stagingAttributes & FILE_ATTRIBUTE_READONLY) != 0)
    {
        DWORD normalized = stagingAttributes & ~FILE_ATTRIBUTE_READONLY;
        if (normalized == 0)
            normalized = FILE_ATTRIBUTE_NORMAL;
        if (!SetFileAttributesW(staging.c_str(), normalized))
        {
            error = "cannot clear the read-only staged runtime root";
            return false;
        }
    }

    std::error_code cleanupError;
    std::filesystem::remove_all(staging, cleanupError);
    if (cleanupError)
    {
        error = "cannot remove the staged Steam runtime: " +
            cleanupError.message();
        return false;
    }
    return true;
}

bool ParseCanonicalUnsigned(std::wstring_view text, std::uint64_t maximum,
    bool requireNonZero, std::uint64_t& value) noexcept
{
    if (text.empty() || (text.size() > 1 && text.front() == L'0'))
        return false;
    std::uint64_t parsed = 0;
    for (const wchar_t character : text)
    {
        if (character < L'0' || character > L'9')
            return false;
        const std::uint64_t digit =
            static_cast<std::uint64_t>(character - L'0');
        if (parsed > (maximum - digit) / 10)
            return false;
        parsed = parsed * 10 + digit;
    }
    if (requireNonZero && parsed == 0)
        return false;
    value = parsed;
    return true;
}

bool IsLowerHex(std::wstring_view text, std::size_t expectedSize) noexcept
{
    return text.size() == expectedSize &&
        std::all_of(text.begin(), text.end(), [](wchar_t character) {
            return (character >= L'0' && character <= L'9') ||
                (character >= L'a' && character <= L'f');
        });
}

bool IsPackagedRuntimeDirectoryName(std::wstring_view name) noexcept
{
    const std::size_t digestSeparator = name.rfind(L'-');
    if (digestSeparator == std::wstring_view::npos ||
        !IsLowerHex(name.substr(digestSeparator + 1), 16))
    {
        return false;
    }

    std::wstring_view version = name.substr(0, digestSeparator);
    std::array<std::uint64_t, 4> components{};
    for (std::size_t index = 0; index < components.size(); ++index)
    {
        const std::size_t separator = version.find(L'.');
        const bool finalComponent = index + 1 == components.size();
        if ((finalComponent && separator != std::wstring_view::npos) ||
            (!finalComponent && separator == std::wstring_view::npos))
        {
            return false;
        }
        const std::wstring_view component = finalComponent
            ? version : version.substr(0, separator);
        if (!ParseCanonicalUnsigned(component, 65535,
                index == 0, components[index]))
        {
            return false;
        }
        if (!finalComponent)
            version.remove_prefix(separator + 1);
    }
    return components[3] == 0;
}

bool IsRecoveryRuntimeDirectoryName(std::wstring_view name) noexcept
{
    constexpr std::wstring_view prefix = L"recovery-";
    if (!name.starts_with(prefix))
        return false;
    name.remove_prefix(prefix.size());
    if (name.size() < 64 || !IsLowerHex(name.substr(0, 64), 64))
        return false;
    name.remove_prefix(64);
    if (name.empty())
        return true;
    if (name.front() != L'-')
        return false;
    name.remove_prefix(1);
    std::uint64_t attempt = 0;
    return ParseCanonicalUnsigned(name,
        std::numeric_limits<std::uint64_t>::max(), true, attempt);
}

bool IsLauncherOwnedRuntimeDirectoryName(std::wstring_view name) noexcept
{
    return IsPackagedRuntimeDirectoryName(name) ||
        IsRecoveryRuntimeDirectoryName(name);
}

bool IsStagingDirectoryName(std::wstring_view name) noexcept
{
    constexpr std::wstring_view prefix = L".staging.";
    if (!name.starts_with(prefix))
        return false;
    name.remove_prefix(prefix.size());

    const std::size_t firstSeparator = name.find(L'.');
    if (firstSeparator == std::wstring_view::npos)
        return false;
    const std::wstring_view process = name.substr(0, firstSeparator);
    name.remove_prefix(firstSeparator + 1);
    const std::size_t secondSeparator = name.find(L'.');
    const std::wstring_view tick = name.substr(0, secondSeparator);
    const std::wstring_view attempt = secondSeparator ==
            std::wstring_view::npos ? std::wstring_view{} :
        name.substr(secondSeparator + 1);
    if (secondSeparator != std::wstring_view::npos &&
        attempt.find(L'.') != std::wstring_view::npos)
    {
        return false;
    }

    std::uint64_t parsed = 0;
    return ParseCanonicalUnsigned(process,
               std::numeric_limits<std::uint32_t>::max(), true, parsed) &&
        ParseCanonicalUnsigned(tick,
            std::numeric_limits<std::uint64_t>::max(), false, parsed) &&
        (secondSeparator == std::wstring_view::npos ||
            ParseCanonicalUnsigned(attempt,
                std::numeric_limits<std::uint32_t>::max(), true, parsed));
}

bool CleanupAbandonedStagingDirectories(
    const std::filesystem::path& runtimeRoot, std::string& error)
{
    if (!ValidatePlainDirectoryNoReparse(
            runtimeRoot, "Steam runtime directory", error))
    {
        return false;
    }

    std::vector<std::filesystem::path> abandoned;
    std::error_code iteratorError;
    std::filesystem::directory_iterator iterator(
        runtimeRoot, std::filesystem::directory_options::none, iteratorError);
    const std::filesystem::directory_iterator end;
    if (iteratorError)
    {
        error = "cannot enumerate the Steam runtime directory for abandoned staging data";
        return false;
    }
    while (iterator != end)
    {
        const std::filesystem::path entry = iterator->path();
        if (IsStagingDirectoryName(entry.filename().wstring()))
        {
            const DWORD attributes = GetFileAttributesW(entry.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES ||
                (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
                (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
                (attributes & FILE_ATTRIBUTE_DEVICE) != 0)
            {
                error = "an abandoned staging name is not a plain directory";
                return false;
            }
            abandoned.push_back(entry);
        }
        iterator.increment(iteratorError);
        if (iteratorError)
        {
            error = "cannot enumerate the complete Steam runtime directory for abandoned staging data";
            return false;
        }
    }

    for (const auto& entry : abandoned)
    {
        std::string cleanupError;
        if (!RemoveStagingDirectorySafely(
                entry, runtimeRoot, cleanupError))
        {
            if (!error.empty())
                error += "; ";
            error += "cannot clean abandoned Steam staging data: " +
                entry.filename().string() + ": " + cleanupError;
        }
    }
    return error.empty();
}

FileHandle AcquireUpdateLock(const std::filesystem::path& lockPath,
    std::string& error)
{
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::seconds(30);
    DWORD openError = ERROR_SUCCESS;
    const auto describe = [&](std::string_view operation, DWORD code) {
        return std::string(operation) + " (Win32 error " +
            std::to_string(code) + "); path: " + lockPath.string();
    };
    do
    {
        HANDLE value = CreateFileW(lockPath.c_str(),
            GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
            FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (value != INVALID_HANDLE_VALUE)
        {
            BY_HANDLE_FILE_INFORMATION attributes{};
            if (!GetFileInformationByHandle(value, &attributes))
            {
                error = describe("cannot inspect the Steam runtime lock file",
                    GetLastError());
            }
            else if ((attributes.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY |
                    FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) != 0)
            {
                error = describe("the Steam runtime lock is not a plain file",
                    ERROR_INVALID_DATA);
            }
            else
            {
                return FileHandle(value);
            }
            CloseHandle(value);
            return {};
        }
        openError = GetLastError();
        if (openError != ERROR_SHARING_VIOLATION &&
            openError != ERROR_LOCK_VIOLATION)
        {
            error = describe("cannot open the Steam runtime lock file", openError);
            return {};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    } while (std::chrono::steady_clock::now() < deadline);
    error = describe("timed out waiting for the Steam runtime lock", openError);
    return {};
}

std::optional<std::string> ReadSelection(
    const std::filesystem::path& pointer, std::string& error)
{
    if (!ValidatePlainFileNoReparse(
            pointer, "active Steam runtime selection", error))
        return std::nullopt;
    std::string directoryId = ReadFile(pointer, 256, error);
    while (!directoryId.empty() &&
        (directoryId.back() == '\r' || directoryId.back() == '\n'))
    {
        directoryId.pop_back();
    }
    if (!error.empty() || !IsSafeIdentifier(directoryId))
    {
        error = "the active Steam runtime selection is invalid";
        return std::nullopt;
    }
    return directoryId;
}

struct LaunchHistory
{
    std::string runtime;
    std::string token;
};

std::optional<LaunchHistory> ReadLaunchHistory(
    const std::filesystem::path& stateRoot, std::string& error)
{
    const auto path = stateRoot / kLaunchHistoryFilename;
    if (!ValidatePlainFileNoReparse(path, "Steam launch history", error))
        return std::nullopt;
    std::istringstream input(ReadFile(path, 512, error));
    LaunchHistory history;
    std::string extra;
    if (!error.empty() || !std::getline(input, history.runtime) ||
        !std::getline(input, history.token) || std::getline(input, extra) ||
        !IsSafeIdentifier(history.runtime) || !IsSafeIdentifier(history.token))
    {
        error = "the Steam launch history is invalid";
        return std::nullopt;
    }
    return history;
}

bool WriteLaunchHistory(const std::filesystem::path& stateRoot,
    std::string_view runtime, std::string_view token, std::string& error)
{
    return WriteTextAtomically(stateRoot / kLaunchHistoryFilename,
        std::string(runtime) + "\n" + std::string(token) + "\n", error);
}

std::optional<ApplyResult> ReadNamedRuntime(
    const std::filesystem::path& runtimeRoot, const std::string& directoryId,
    std::string& validationError, std::string_view excludedManifest = {},
    PayloadCheck* check = nullptr, bool verifyPayloadHashes = true)
{
    const std::filesystem::path runtime = runtimeRoot /
        Utf8ToWide(directoryId);
    if (!excludedManifest.empty())
    {
        if (!ValidatePlainDirectoryNoReparse(runtime, "preserved runtime", validationError) ||
            !ValidatePlainFileNoReparse(runtime / kRuntimeManifestFilename, "preserved manifest", validationError))
            return std::nullopt;
        const auto recorded = ReadManifest(runtime / kRuntimeManifestFilename, validationError);
        if (!recorded || recorded->digest == excludedManifest)
        {
            validationError = "the recorded runtime is the rejected distribution";
            return std::nullopt;
        }
    }
    auto manifest = ValidatePublishedRuntime(
        runtime, nullptr, validationError, verifyPayloadHashes, check);
    if (!manifest)
        return std::nullopt;
    if (!DirectoryIdMatchesManifest(directoryId, *manifest))
    {
        validationError =
            "the active Steam runtime directory does not match its manifest";
        return std::nullopt;
    }
    ApplyResult result;
    result.ok = true;
    result.usedFallback = true;
    result.executable = runtime / L"SnowDesktop.exe";
    result.buildId = manifest->buildId;
    result.manifestDigest = manifest->digest;
    result.launcherProtocol = manifest->launcherProtocol;
    if (check)
        result.missingOptionalFiles.assign(
            check->missingOptionalFiles.begin(), check->missingOptionalFiles.end());
    return result;
}

std::optional<ApplyResult> ReadFallback(const std::filesystem::path& stateRoot,
    const std::filesystem::path& runtimeRoot, std::string& validationError,
    std::string_view excludedManifest, PayloadCheck& check)
{
    if (!ValidatePlainDirectoryNoReparse(
            stateRoot, "Steam runtime state directory", validationError) ||
        !ValidatePlainDirectoryNoReparse(
            runtimeRoot, "Steam runtime directory", validationError))
        return std::nullopt;
    std::string historyError;
    const auto history = ReadLaunchHistory(stateRoot, historyError);
    std::string selectionError;
    const auto current = ReadSelection(stateRoot / kCurrentRuntimeFilename, selectionError);
    // A prepared selection can be newer than the last process launch. Neither
    // confirmed nor previous proves that shared data is still safe for it.
    std::set<std::string> visited;
    for (const auto& id : {current, history ? std::optional(history->runtime) : std::nullopt})
    {
        std::string error;
        if (id && visited.insert(*id).second)
        {
            if (auto runtime = ReadNamedRuntime(runtimeRoot, *id, error, excludedManifest, &check))
                return runtime;
        }
        if (validationError.empty() && !error.empty())
            validationError = std::move(error);
    }
    if (validationError.empty())
        validationError = "no selected or last-launched runtime can be recovered: " +
            selectionError + "; " + historyError;
    return std::nullopt;
}

ApplyResult FailureOrFallback(const std::filesystem::path& stateRoot,
    const std::filesystem::path& runtimeRoot, PayloadCheck& check, std::string error,
    std::string_view excludedManifest = {})
{
    ApplyResult result;
    result.error = std::move(error);
    std::string fallbackError;
    if (const auto fallback = ReadFallback(
            stateRoot, runtimeRoot, fallbackError, excludedManifest, check))
    {
        const std::string originalError = std::move(result.error);
        result = *fallback;
        result.error = originalError;
    }
    else if (!fallbackError.empty())
    {
        result.error += "; fallback rejected: " + fallbackError;
    }
    result.missingFiles.assign(check.missingFiles.begin(), check.missingFiles.end());
    return result;
}

ApplyResult ApplyDistributionLocked(const std::filesystem::path& installRoot,
    const std::filesystem::path& stateRoot, const std::filesystem::path& runtimeRoot,
    bool repair, PayloadCheck& check, std::string_view expectedDigest = {})
{
    const auto fail = [&](std::string error, std::string_view excludedManifest = {}) {
        return FailureOrFallback(stateRoot, runtimeRoot, check,
            std::move(error), excludedManifest);
    };
    std::error_code fileError;
    std::string error;
    const std::filesystem::path manifestPath =
        installRoot / snowdesktop::steam_runtime::kDistributionManifestFilename;
    if (CheckPayloadFile(manifestPath, manifestPath.filename(), check,
            error) != PayloadFileState::Present)
    {
        return fail(error);
    }
    const auto manifest = ReadManifest(manifestPath, error);
    if (!manifest)
        return fail(error);
    if (!expectedDigest.empty() && manifest->digest != expectedDigest)
    {
        ApplyResult result;
        result.error = "the Steam distribution changed before startup repair";
        return result;
    }

    // Keep unsafe staging entries untouched and report cleanup warnings
    // even when a valid runtime can be activated.
    std::string cleanupWarning;
    CleanupAbandonedStagingDirectories(runtimeRoot, cleanupWarning);

    std::string failureRecordError;
    if (!repair && ValidatePlainFileNoReparse(
            stateRoot / kFailedManifestFilename, "failed launch record", failureRecordError) &&
        ReadFile(stateRoot / kFailedManifestFilename, 256, failureRecordError) == manifest->digest + "\n")
    {
        const std::string fallbackReason =
            "the distribution previously failed before data access; using the preserved runtime";
        // A completed rollback selects the last-launched runtime. Resume it
        // as a normal startup once its publication and file metadata agree.
        if (!check.allowMissingOptional)
        {
            std::string reuseError;
            const auto current = ReadSelection(stateRoot / kCurrentRuntimeFilename, reuseError);
            reuseError.clear();
            const auto history = ReadLaunchHistory(stateRoot, reuseError);
            if (current && history && *current == history->runtime)
            {
                auto reused = ReadNamedRuntime(runtimeRoot, *current, reuseError,
                    manifest->digest, &check, false);
                if (reused)
                {
                    reused->error = fallbackReason;
                    return *reused;
                }
            }
        }
        auto fallback = fail(fallbackReason, manifest->digest);
        if (fallback.ok && fallback.missingOptionalFiles.empty())
        {
            // A crash after persisting rejection but before restoring the
            // pointer must not keep selecting the rejected publication.
            std::string selectionError;
            const auto current = ReadSelection(stateRoot / kCurrentRuntimeFilename, selectionError);
            const auto id = fallback.executable.parent_path().filename().string();
            if ((!current || *current != id) &&
                !WriteTextAtomically(stateRoot / kCurrentRuntimeFilename, id + "\n", selectionError))
                fallback.error += "; selection recovery failed: " + selectionError;
        }
        return fallback;
    }

    auto activate = [&](const RuntimeDestination& selected) {
        ApplyResult result;
        result.ok = true;
        result.executable = selected.path / L"SnowDesktop.exe";
        result.buildId = manifest->buildId;
        result.manifestDigest = manifest->digest;
        result.error = cleanupWarning;
        result.launcherProtocol = manifest->launcherProtocol;
        result.missingOptionalFiles.assign(
            check.missingOptionalFiles.begin(), check.missingOptionalFiles.end());
        // Leave runtime selection and launch history alone until the user agrees.
        if (!result.missingOptionalFiles.empty())
            return result;

        if (!ValidatePlainDirectoryNoReparse(
                stateRoot, "Steam runtime state directory", error) ||
            !ValidatePlainDirectoryNoReparse(
                runtimeRoot, "Steam runtime directory", error))
        {
            return fail(error);
        }
        std::string ignored;
        const auto current = ReadSelection(stateRoot / kCurrentRuntimeFilename, ignored);
        ignored.clear();
        if (!ReadLaunchHistory(stateRoot, ignored))
        {
            // Seed legacy installations from their current selection. A corrupt
            // history has no trustworthy predecessor: only this new candidate
            // may be used in that case.
            const DWORD attributes = GetFileAttributesW((stateRoot / kLaunchHistoryFilename).c_str());
            const DWORD inspectError = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
            const bool missing = inspectError == ERROR_FILE_NOT_FOUND || inspectError == ERROR_PATH_NOT_FOUND;
            if (!WriteLaunchHistory(stateRoot,
                    missing ? current.value_or(selected.directoryId) : selected.directoryId,
                    "prepared", error))
                return fail(error);
        }
        if ((!current || *current != selected.directoryId) &&
            !WriteTextAtomically(stateRoot / kCurrentRuntimeFilename,
                selected.directoryId + "\n", error))
        {
            return fail(error);
        }
        return result;
    };

    if (!repair && !check.allowMissingOptional)
    {
        std::string validationError;
        const auto current = ReadSelection(stateRoot / kCurrentRuntimeFilename, validationError);
        if (current && DirectoryIdMatchesManifest(*current, *manifest))
        {
            const auto runtime = runtimeRoot / Utf8ToWide(*current);
            if (ValidatePublishedRuntime(runtime, &*manifest, validationError, false, &check))
                return activate({runtime, *current, true});
        }
    }

    RuntimeDestination destination{
        runtimeRoot / Utf8ToWide(manifest->buildId), manifest->buildId, false};
    const DWORD primaryAttributes = GetFileAttributesW(destination.path.c_str());
    const bool primaryExists = primaryAttributes != INVALID_FILE_ATTRIBUTES;
    if (!primaryExists)
    {
        const DWORD inspectError = GetLastError();
        if (inspectError != ERROR_FILE_NOT_FOUND &&
            inspectError != ERROR_PATH_NOT_FOUND)
        {
            return fail(
                "cannot inspect the Steam runtime target");
        }
    }
    if (primaryExists)
    {
        std::string validationError;
        if (ValidatePublishedRuntime(
                destination.path, &*manifest, validationError, true, &check))
        {
            destination.alreadyPublished = true;
            return activate(destination);
        }

        // Published runtimes are immutable. A missing marker, damaged file,
        // or reused build ID must never turn repair into an in-place delete.
        // Instead, either reuse an already verified recovery publication or
        // reserve a new content-addressed recovery directory.
        auto recovery = SelectRecoveryDestination(
            runtimeRoot, *manifest, check, error);
        if (!recovery)
            return fail(error);
        destination = std::move(*recovery);
        if (destination.alreadyPublished)
            return activate(destination);
    }

    const std::filesystem::path distribution =
        installRoot / kDistributionDirectory;
    if (!ValidateExactPayloadTree(
            distribution, *manifest, false, true, check, error))
    {
        return fail(error);
    }

    if (!ValidatePlainDirectoryNoReparse(
            stateRoot, "Steam runtime state directory", error) ||
        !ValidatePlainDirectoryNoReparse(
            runtimeRoot, "Steam runtime directory", error))
    {
        return fail(error);
    }
    const auto stagingValue = CreateUniqueStagingDirectory(
        runtimeRoot, error);
    if (!stagingValue)
        return fail(error);
    const std::filesystem::path staging = *stagingValue;

    bool staged = true;
    for (const DistributionFile& file : manifest->files)
    {
        const std::filesystem::path source =
            distribution / file.relativePath;
        const std::filesystem::path fileDestination =
            staging / file.relativePath;
        const auto sourceState = CheckPayloadFile(source, file.relativePath, check, error);
        if (sourceState == PayloadFileState::MissingOptional)
            continue;
        if (sourceState == PayloadFileState::Invalid)
        {
            staged = false;
            break;
        }
        std::filesystem::create_directories(
            fileDestination.parent_path(), fileError);
        const auto utf8Destination = fileDestination.u8string();
        const std::string destinationText(utf8Destination.begin(), utf8Destination.end());
        if (fileError)
        {
            error = "cannot create runtime directory: " + fileError.message();
            staged = false;
            break;
        }
        if (!CopyFileW(source.c_str(), fileDestination.c_str(), FALSE))
        {
            const DWORD copyError = GetLastError();
            if (IsFileNotFound(copyError))
            {
                std::string probeError;
                if (CheckPayloadFile(source, file.relativePath, check, probeError) ==
                    PayloadFileState::MissingOptional)
                    continue;
            }
            error = "cannot stage Steam runtime file (Win32 error " +
                std::to_string(copyError) + "); path: " + destinationText;
            staged = false;
            break;
        }
        if (!NormalizeStagedFileAttributes(fileDestination, error))
        {
            if (CheckPayloadFile(fileDestination, file.relativePath, check, error) ==
                PayloadFileState::MissingOptional)
                continue;
            staged = false;
            break;
        }
        if (!ValidateFile(fileDestination, file, check, error))
        {
            staged = false;
            break;
        }
        const auto flushed = snowdesktop::steam_runtime::detail::FlushRuntimePayload(fileDestination);
        if (flushed.error != ERROR_SUCCESS)
        {
            if (IsFileNotFound(flushed.error))
            {
                if (CheckPayloadFile(fileDestination, file.relativePath, check,
                        error) == PayloadFileState::MissingOptional)
                    continue;
            }
            const std::string detail = "runtime payload flush unavailable (Win32 error " +
                std::to_string(flushed.error) + ", attempts " +
                  std::to_string(flushed.attempts) + "); path: " + destinationText;
            if (!flushed.WarningOnly()) { error = detail; staged = false; break; }
            // The immutable payload was copied and hash-verified. Its source
            // remains available for repair.
            // A scanning reader must not prevent first launch. Metadata still
            // uses durable atomic writes; never apply this policy to user data.
            if (!cleanupWarning.empty()) cleanupWarning += "; ";
            cleanupWarning += detail;
        }
    }
    if (staged)
    {
        staged = WriteTextAtomically(staging / kRuntimeManifestFilename,
            manifest->contents, error);
    }
    if (staged)
    {
        staged = WriteTextAtomically(staging /
                snowdesktop::deployment::kSteamRuntimeContextFilename,
            RuntimeContextJson(), error) &&
            WriteTextAtomically(staging / kCompleteFilename,
                manifest->digest + "\n", error);
    }
    if (staged)
    {
        std::string validationError;
        if (!ValidatePublishedRuntime(staging, &*manifest, validationError,
                check.allowMissingOptional, &check))
        {
            error = "staged Steam runtime validation failed: " +
                validationError;
            staged = false;
        }
    }
    if (!staged)
    {
        std::string cleanupError;
        if (!RemoveStagingDirectorySafely(
                staging, runtimeRoot, cleanupError))
        {
            error += "; staged cleanup failed: " + cleanupError;
        }
        return fail(error);
    }

    const auto publication = snowdesktop::steam_runtime::detail::PublishRuntimeDirectory(
        staging, destination.path);
    if (publication.error != ERROR_SUCCESS)
    {
        std::string publishError =
            "cannot publish the staged Steam runtime (Win32 error " +
            std::to_string(publication.error) + ", attempts " +
            std::to_string(publication.attempts) + "); source: " +
            staging.string() + "; destination: " + destination.path.string();
        std::string cleanupError;
        if (!RemoveStagingDirectorySafely(
                staging, runtimeRoot, cleanupError))
        {
            publishError += "; staged cleanup failed: " + cleanupError;
        }
        return fail(std::move(publishError));
    }

    std::string publishedError;
    if (!ValidatePublishedRuntime(
            destination.path, &*manifest, publishedError, check.allowMissingOptional, &check))
    {
        return fail(
            "published Steam runtime validation failed: " + publishedError);
    }
    return activate(destination);
}

ApplyResult ApplyDistributionWithPolicy(const std::filesystem::path& installRoot,
    bool retryFailedLaunch, bool allowMissingOptional)
{
    const auto stateRoot = installRoot / kStateDirectory;
    const auto runtimeRoot = stateRoot / kRuntimeDirectory;
    ApplyResult result;
    if (!ValidatePlainDirectoryNoReparse(installRoot, "Steam install root", result.error) ||
        !EnsurePlainDirectoryNoReparse(stateRoot, "Steam runtime state directory", result.error) ||
        !EnsurePlainDirectoryNoReparse(runtimeRoot, "Steam runtime directory", result.error) ||
        !EnsurePlainDirectoryNoReparse(installRoot / L"data", "Steam data directory", result.error))
        return result;

    PayloadCheck check;
    auto lock = AcquireUpdateLock(stateRoot / kUpdateLockFilename, result.error);
    if (!lock.valid())
        return FailureOrFallback(stateRoot, runtimeRoot, check,
            "cannot acquire the Steam runtime update lock: " + result.error);

    check.allowMissingOptional = allowMissingOptional;
    return ApplyDistributionLocked(installRoot, stateRoot, runtimeRoot, retryFailedLaunch, check);
}
}

namespace snowdesktop::steam_runtime
{
RuntimeFileRole GetRuntimeFileRole(const std::filesystem::path& relative)
{
    if (const auto* optional = FindOptionalRuntimeModule(relative))
        return optional->role;
    const auto key = ExactPathKey(relative);
    if (key == L"snowdesktop.exe")
        return RuntimeFileRole::Desktop;
    // The SDK's registration-free WinRT initializer runs before wWinMain
    // and loads WindowsAppRuntime, which imports FrameworkUdk.
    if (key == L"snowdesktop.runtime/microsoft.windowsappruntime.dll" ||
        key == L"snowdesktop.runtime/microsoft.internal.frameworkudk.dll")
        return RuntimeFileRole::WindowsRuntimeStartup;
    if (key == L"snowdesktop.steam.json" || key == kRuntimeManifestFilename ||
        key == kCompleteFilename || key == L"snowdesktop.runtime-context.json" ||
        key == L"snowdesktop.runtime/snowdesktop.runtime.manifest")
        return RuntimeFileRole::RuntimeManifest;
    return RuntimeFileRole::Required;
}

LaunchPreparation ApplyDistribution(const std::filesystem::path& installRoot,
    bool retryFailedLaunch, bool offerIncompleteRuntime)
{
    auto strict = ApplyDistributionWithPolicy(installRoot, retryFailedLaunch, false);
    if (!offerIncompleteRuntime || strict.missingFiles.empty() ||
        (strict.ok && !strict.usedFallback))
        return {std::move(strict), std::nullopt};

    auto candidate = ApplyDistributionWithPolicy(installRoot, retryFailedLaunch, true);
    if (!candidate.ok || (strict.ok && candidate.usedFallback))
        return {std::move(strict), std::nullopt};
    if (candidate.missingOptionalFiles.empty())
        return {std::move(candidate), std::nullopt};

    candidate.missingFiles = candidate.missingOptionalFiles;
    candidate.error = strict.error;
    if (strict.ok && strict.manifestDigest != candidate.manifestDigest)
        return {std::move(candidate), std::move(strict)};
    return {std::move(candidate), std::nullopt};
}

std::vector<std::filesystem::path> FindMissingRuntimeFiles(const ApplyResult& applied)
{
    const auto runtime = applied.executable.parent_path();
    PayloadCheck check;
    std::string error;
    bool missingRuntime = false;
    if (!ValidatePlainDirectoryNoReparse(runtime, "Steam runtime", error, &missingRuntime))
        return missingRuntime ? std::vector{applied.executable.filename()} :
            std::vector<std::filesystem::path>{};

    const auto manifestPath = runtime / kRuntimeManifestFilename;
    if (CheckPayloadFile(manifestPath, kRuntimeManifestFilename, check, error) ==
        PayloadFileState::Present)
    {
        const auto manifest = ReadManifest(manifestPath, error);
        if (manifest && manifest->digest == applied.manifestDigest)
        {
            // An unrelated entry can prevent strict validation before it checks for missing files.
            ValidateExactPayloadTree(runtime, *manifest, /*includeRuntimeMetadata=*/true,
                /*ignoreUnexpectedEntries=*/true, check, error);
        }
    }
    for (const auto& file : applied.missingOptionalFiles)
        check.missingFiles.erase(file);
    return {check.missingFiles.begin(), check.missingFiles.end()};
}

bool BeginRuntimeLaunch(const std::filesystem::path& installRoot,
    const ApplyResult& applied, LaunchAttempt& attempt, std::string& error,
    bool revalidate)
{
    const auto& executable = applied.executable;
    const auto context = snowdesktop::deployment::ResolveRuntimeDeploymentContext(executable, false);
    std::error_code pathError;
    if (context.kind != snowdesktop::deployment::RuntimeDeploymentKind::SteamManaged ||
        !std::filesystem::equivalent(installRoot, context.installRoot, pathError) || pathError)
    {
        error = "cannot record a launch outside its managed installation";
        return false;
    }
    const auto stateRoot = installRoot / kStateDirectory;
    if (!ValidatePlainDirectoryNoReparse(stateRoot, "Steam runtime state directory", error) ||
        !ValidatePlainDirectoryNoReparse(stateRoot / kRuntimeDirectory, "Steam runtime directory", error))
        return false;
    auto lock = AcquireUpdateLock(stateRoot / kUpdateLockFilename, error);
    if (!lock.valid()) return false;
    const auto id = executable.parent_path().filename().string();
    std::string ignored;
    const auto history = ReadLaunchHistory(stateRoot, ignored);
    ignored.clear();
    const auto current = ReadSelection(stateRoot / kCurrentRuntimeFilename, ignored);
    const bool selected = (current && *current == id) || (history && history->runtime == id);
    const bool incomplete = !applied.missingOptionalFiles.empty();
    if (revalidate || incomplete)
    {
        PayloadCheck check;
        check.allowMissingOptional = incomplete;
        const auto manifest = ValidatePublishedRuntime(
            executable.parent_path(), nullptr, error, true, &check);
        if (!manifest)
            return false;
        if (!DirectoryIdMatchesManifest(id, *manifest) ||
            manifest->digest != applied.manifestDigest ||
            !std::ranges::equal(check.missingOptionalFiles, applied.missingOptionalFiles))
        {
            error = "Steam runtime files changed while waiting for startup confirmation";
            return false;
        }
        ignored.clear();
        if (ValidatePlainFileNoReparse(stateRoot / kFailedManifestFilename,
                "failed launch record", ignored) &&
            ReadFile(stateRoot / kFailedManifestFilename, 256, ignored) == manifest->digest + "\n")
        {
            error = "the Steam runtime was rejected after a startup failure";
            return false;
        }
        if (!selected && incomplete && !applied.usedFallback)
        {
            const auto manifestPath = installRoot / kDistributionManifestFilename;
            if (!ValidatePlainFileNoReparse(manifestPath, "Steam distribution manifest", error))
                return false;
            const auto source = ReadManifest(manifestPath, error);
            if (!source)
                return false;
            if (!SameManifest(*source, *manifest))
            {
                error = "the Steam distribution changed while waiting for startup confirmation";
                return false;
            }
        }
    }
    if (!selected && (!incomplete || applied.usedFallback))
    {
        error = "runtime selection changed before process creation";
        return false;
    }
    std::array<UCHAR, 16> randomBytes{};
    if (BCryptGenRandom(nullptr, randomBytes.data(), static_cast<ULONG>(randomBytes.size()),
            BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    {
        error = "cannot create a Steam startup attempt identity";
        return false;
    }
    std::ostringstream token;
    for (const auto byte : randomBytes)
        token << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(byte);
    attempt.token = token.str();
    attempt.previousRuntime = history ? history->runtime : id;
    if ((!current || *current != id) &&
        !WriteTextAtomically(stateRoot / kCurrentRuntimeFilename, id + "\n", error))
        return false;
    return WriteLaunchHistory(stateRoot, id, attempt.token, error);
}

bool ConfirmRuntimeStarted(const std::filesystem::path& installRoot,
    const std::filesystem::path& executable, std::string& error)
{
    const auto context = snowdesktop::deployment::ResolveRuntimeDeploymentContext(executable, false);
    std::error_code pathError;
    if (context.kind != snowdesktop::deployment::RuntimeDeploymentKind::SteamManaged ||
        !std::filesystem::equivalent(installRoot, context.installRoot, pathError) || pathError)
    {
        error = "cannot confirm a runtime outside its managed installation";
        return false;
    }
    const auto stateRoot = installRoot / kStateDirectory;
    const auto runtimeRoot = stateRoot / kRuntimeDirectory;
    if (!ValidatePlainDirectoryNoReparse(stateRoot, "Steam runtime state directory", error) ||
        !ValidatePlainDirectoryNoReparse(runtimeRoot, "Steam runtime directory", error))
        return false;
    auto lock = AcquireUpdateLock(stateRoot / kUpdateLockFilename, error);
    if (!lock.valid()) return false;
    std::string ignored;
    const auto current = ReadSelection(stateRoot / kCurrentRuntimeFilename, ignored);
    const auto id = executable.parent_path().filename().string();
    if (current && *current != id)
    {
        error = "a newer runtime selection superseded this startup acknowledgement";
        return false;
    }
    const auto manifest = ValidatePublishedRuntime(executable.parent_path(), nullptr, error, false);
    if (!manifest || !DirectoryIdMatchesManifest(id, *manifest)) return false;
    ignored.clear();
    const auto confirmed = ReadSelection(stateRoot / kConfirmedRuntimeFilename, ignored);
    if ((!current && !WriteTextAtomically(stateRoot / kCurrentRuntimeFilename, id + "\n", error)) ||
        ((!confirmed || *confirmed != id) &&
            !WriteTextAtomically(stateRoot / kConfirmedRuntimeFilename, id + "\n", error)))
        return false;
    // Do not remove a rejection record belonging to a different distribution.
    ignored.clear();
    if (ValidatePlainFileNoReparse(stateRoot / kFailedManifestFilename, "failed launch record", ignored) &&
        ReadFile(stateRoot / kFailedManifestFilename, 256, ignored) == manifest->digest + "\n")
        DeleteFileW((stateRoot / kFailedManifestFilename).c_str());
    return true;
}

ApplyResult RecoverAfterLaunchFailure(const std::filesystem::path& installRoot,
    const ApplyResult& failed, const LaunchAttempt& attempt)
{
    const auto& failedExecutable = failed.executable;
    ApplyResult failure;
    const auto stateRoot = installRoot / kStateDirectory;
    const auto runtimeRoot = stateRoot / kRuntimeDirectory;
    if (!ValidatePlainDirectoryNoReparse(stateRoot, "Steam runtime state directory", failure.error) ||
        !ValidatePlainDirectoryNoReparse(runtimeRoot, "Steam runtime directory", failure.error))
        return failure;
    auto lock = AcquireUpdateLock(stateRoot / kUpdateLockFilename, failure.error);
    if (!lock.valid()) return failure;
    const auto current = ReadSelection(stateRoot / kCurrentRuntimeFilename, failure.error);
    const auto failedId = failedExecutable.parent_path().filename().string();
    if (!current || *current != failedId ||
        failedExecutable.parent_path().parent_path().lexically_normal() != runtimeRoot.lexically_normal())
    {
        failure.error = "runtime selection changed before launch failure recovery";
        return failure;
    }
    const auto history = ReadLaunchHistory(stateRoot, failure.error);
    if (!history || history->runtime != failedId || history->token != attempt.token ||
        !IsSafeIdentifier(attempt.previousRuntime))
    {
        failure.error = "no unchanged pre-data startup attempt permits recovery";
        return failure;
    }
    if (attempt.previousRuntime == failedId)
    {
        if (failed.usedFallback || !failed.missingOptionalFiles.empty())
        {
            failure.error = "no preserved runtime is available after launch failure";
            return failure;
        }
        PayloadCheck check;
        auto repaired = ApplyDistributionLocked(
            installRoot, stateRoot, runtimeRoot, true, check, failed.manifestDigest);
        if (!repaired.ok)
            return repaired;
        if (repaired.executable == failedExecutable)
        {
            failure.error = "the Steam runtime passed full verification after the startup failure";
            return failure;
        }
        if (!repaired.error.empty())
            repaired.error += "; ";
        repaired.error += "repaired the Steam runtime after a pre-data startup failure";
        return repaired;
    }
    auto recovered = ReadNamedRuntime(runtimeRoot, attempt.previousRuntime, failure.error);
    if (!recovered)
    {
        failure.error = "no preserved runtime is available after launch failure: " + failure.error;
        return failure;
    }
    std::string manifestError;
    const auto failedManifest = ReadManifest(failedExecutable.parent_path() / kRuntimeManifestFilename, manifestError);
    if (!failedManifest ||
        !WriteLaunchHistory(stateRoot, attempt.previousRuntime, "recovered", failure.error) ||
        (failed.missingOptionalFiles.empty() &&
            !WriteTextAtomically(stateRoot / kFailedManifestFilename, failedManifest->digest + "\n", failure.error)) ||
        !WriteTextAtomically(stateRoot / kCurrentRuntimeFilename,
            recovered->executable.parent_path().filename().string() + "\n", failure.error))
        return failure;
    recovered->error = "recovered the preserved runtime after a pre-data startup failure";
    return *recovered;
}

PruneResult PruneInactiveRuntimes(
    const std::filesystem::path& installRoot,
    const std::filesystem::path& currentExecutable)
{
    PruneResult result;
    const auto context =
        snowdesktop::deployment::ResolveRuntimeDeploymentContext(
            currentExecutable, false);
    if (context.kind !=
            snowdesktop::deployment::RuntimeDeploymentKind::SteamManaged)
    {
        result.error =
            "refusing to prune runtimes outside a managed Steam deployment";
        return result;
    }

    std::error_code pathError;
    if (!std::filesystem::equivalent(
            installRoot, context.installRoot, pathError) || pathError)
    {
        result.error =
            "the selected Steam runtime does not belong to the install root";
        return result;
    }

    const std::filesystem::path stateRoot = installRoot / kStateDirectory;
    const std::filesystem::path runtimeRoot = stateRoot / kRuntimeDirectory;
    std::string error;
    if (!ValidatePlainDirectoryNoReparse(
            stateRoot, "Steam runtime state directory", error) ||
        !ValidatePlainDirectoryNoReparse(
            runtimeRoot, "Steam runtime directory", error))
    {
        result.error = std::move(error);
        return result;
    }

    std::string lockError;
    FileHandle lock = AcquireUpdateLock(
        stateRoot / kUpdateLockFilename, lockError);
    if (!lock.valid())
    {
        result.error = "cannot acquire the Steam runtime cleanup lock: " + lockError;
        return result;
    }
    if (!CleanupAbandonedStagingDirectories(runtimeRoot, error))
    {
        result.error = std::move(error);
        return result;
    }

    std::string pointerError;
    const auto active = ReadSelection(stateRoot / kCurrentRuntimeFilename, pointerError);
    pointerError.clear();
    const auto confirmed = ReadSelection(stateRoot / kConfirmedRuntimeFilename, pointerError);
    const auto currentId = currentExecutable.parent_path().filename().string();
    if (!active || !confirmed || *active != currentId || *confirmed != currentId)
    {
        // Old callers and superseded startup acknowledgements cannot retire
        // anything. In particular, preparation alone never enables cleanup.
        result.ok = true;
        return result;
    }
    const auto currentManifest = ValidatePublishedRuntime(
        currentExecutable.parent_path(), nullptr, error, false);
    if (!currentManifest || !DirectoryIdMatchesManifest(currentId, *currentManifest))
    {
        result.error = "cannot inspect the confirmed runtime: " + error;
        return result;
    }
    // Once this runtime has reported readiness, older runtimes no longer need
    // to be retained for startup recovery. Ignore legacy predecessor records.
    const std::filesystem::path currentRuntime =
        currentExecutable.parent_path();
    std::vector<std::filesystem::path> inactive;
    std::error_code iteratorError;
    std::filesystem::directory_iterator iterator(
        runtimeRoot, std::filesystem::directory_options::none, iteratorError);
    const std::filesystem::directory_iterator end;
    if (iteratorError)
    {
        result.error = "cannot enumerate Steam runtimes for cleanup";
        return result;
    }
    while (iterator != end)
    {
        const std::filesystem::path entry = iterator->path();
        pathError.clear();
        const bool isCurrent = std::filesystem::equivalent(
            entry, currentRuntime, pathError);
        if (!pathError && !isCurrent)
        {
            const DWORD attributes = GetFileAttributesW(entry.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES &&
                (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
                (attributes & (FILE_ATTRIBUTE_REPARSE_POINT |
                    FILE_ATTRIBUTE_DEVICE)) == 0 &&
                IsLauncherOwnedRuntimeDirectoryName(
                    entry.filename().wstring()))
            {
                inactive.push_back(entry);
            }
        }
        iterator.increment(iteratorError);
        if (iteratorError)
        {
            result.error =
                "cannot enumerate the complete Steam runtime directory for cleanup";
            return result;
        }
    }

    for (const std::filesystem::path& entry : inactive)
    {
        const auto staging = SelectUniqueStagingPath(runtimeRoot, error);
        if (!staging)
        {
            result.error = std::move(error);
            return result;
        }
        if (!MoveFileExW(entry.c_str(), staging->c_str(),
                MOVEFILE_WRITE_THROUGH))
        {
            const DWORD moveError = GetLastError();
            if (moveError == ERROR_ACCESS_DENIED ||
                moveError == ERROR_SHARING_VIOLATION ||
                moveError == ERROR_LOCK_VIOLATION)
            {
                ++result.retained;
                continue;
            }
            result.error =
                "cannot retire an inactive Steam runtime (Win32 error " +
                std::to_string(moveError) + ')';
            return result;
        }
        if (!RemoveStagingDirectorySafely(*staging, runtimeRoot, error))
        {
            if (!result.error.empty())
                result.error += "; ";
            result.error += "cannot remove a retired Steam runtime: " +
                staging->filename().string() + ": " + error;
            error.clear();
            ++result.retained;
            continue;
        }
        ++result.removed;
    }
    result.ok = result.error.empty();
    return result;
}
}
