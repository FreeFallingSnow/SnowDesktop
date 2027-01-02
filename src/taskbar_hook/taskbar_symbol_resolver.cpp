#include "taskbar_symbol_resolver.h"
#include "platform/process_image.h"
#include <dbghelp.h>
#include <shellapi.h>
#include <winhttp.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cwchar>
#include <fstream>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace snowdesktop::taskbar_hook
{
namespace
{
struct Handle
{
    HANDLE value = nullptr;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
struct Internet
{
    HINTERNET value = nullptr;
    ~Internet() { if (value) WinHttpCloseHandle(value); }
};
struct View
{
    void* value = nullptr;
    ~View() { if (value) UnmapViewOfFile(value); }
};
struct SymbolExchange
{
    AutoHideResolution result;
    volatile LONG phase = static_cast<LONG>(SymbolPhase::Checking);
    volatile LONG received = 0;
    volatile LONG total = 0;
    // Written by the helper and inspected only after the process exits.
    SymbolStep step = SymbolStep::HelperStart;
};

struct SymbolTransfer
{
    Handle gate{CreateMutexW(nullptr, FALSE, nullptr)};
    std::mutex mutex;
    SymbolStatus status;

    void Publish(SymbolStatus value)
    {
        std::lock_guard lock(mutex);
        status = value;
    }
};

SymbolTransfer& Transfer(SymbolFile file)
{
    // The shell worker is detached and can unwind during process shutdown.
    static auto* const explorer = new SymbolTransfer;
    static auto* const taskbar = new SymbolTransfer;
    return file == SymbolFile::Explorer ? *explorer : *taskbar;
}

void SetPhase(SymbolExchange& exchange, SymbolPhase phase) noexcept
{
    InterlockedExchange(&exchange.phase, static_cast<LONG>(phase));
}

SymbolStatus ReadStatus(SymbolExchange& exchange) noexcept
{
    return {static_cast<SymbolPhase>(InterlockedCompareExchange(&exchange.phase, 0, 0)),
        static_cast<DWORD>(InterlockedCompareExchange(&exchange.received, 0, 0)),
        static_cast<DWORD>(InterlockedCompareExchange(&exchange.total, 0, 0))};
}

constexpr DWORD kMaximumPdbBytes = 32 * 1024 * 1024;
constexpr DWORD kSymbolIdleTimeoutMs = 30000;
constexpr DWORD kStatusIntervalMs = 250;

constexpr const char* kNames[] = {
    // Research reference: Windhawk taskbar-auto-hide-keyboard-only.wh.cpp
    // https://github.com/ramensoftware/windhawk-mods/blob/main/mods/taskbar-auto-hide-keyboard-only.wh.cpp
    // This independent resolver uses Microsoft PDB decorated names to check
    // the full ABI. It does not import Windhawk's keyboard-only reveal policy.
    "?Unhide@TrayUI@@UEAAXW4TrayUnhideFlags@TrayCommon@@W4UnhideRequest@3@@Z",
    "?_Unhide@CSecondaryTray@@AEAAXW4TrayUnhideFlags@TrayCommon@@W4UnhideRequest@3@@Z",
    "?SetFocusOnTaskbar@TaskbarHost@@QEAAXXZ",
    "?SetFocusWithCommand@TaskbarHost@@IEAA_NW4TaskbarCommand@Shell@UI@WindowsUdk@winrt@@_N@Z",
    "?HandleTaskbarHotkey@TrayUI@@UEAAX_K@Z",
    "?_OnFocusMsg@TrayUI@@QEAAXI_K_J@Z",
    "?WndProc@TrayUI@@UEAA_JPEAUHWND__@@I_K_JPEA_N@Z",
    "?v_WndProc@CSecondaryTray@@EEAA_JPEAUHWND__@@I_K_J@Z",
};
static_assert(std::size(kNames) == static_cast<std::size_t>(AutoHideSymbol::Count));

std::wstring SymbolKey(const AutoHideImageIdentity& image)
{
    const auto& g = image.pdb;
    wchar_t text[64]{};
    swprintf_s(text, L"%08lX%04X%04X%02X%02X%02X%02X%02X%02X%02X%02X%lX",
        g.Data1, g.Data2, g.Data3, g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
        g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7], image.age);
    return text;
}

struct WindowsSymbolImage
{
    std::filesystem::path path;
    Handle file, mapping;
    View view;
    std::span<const BYTE> bytes;
    std::optional<AutoHideImageIdentity> identity;

    DWORD Open(SymbolFile symbol, SymbolStep& step)
    {
        step = SymbolStep::SystemPath;
        wchar_t directory[MAX_PATH]{};
        const bool explorer = symbol == SymbolFile::Explorer;
        const UINT length = explorer ? GetWindowsDirectoryW(directory, MAX_PATH) :
            GetSystemDirectoryW(directory, MAX_PATH);
        if (!length || length >= MAX_PATH) return ERROR_BAD_PATHNAME;
        path = std::filesystem::path(directory) / (explorer ? L"explorer.exe" : L"Taskbar.dll");
        step = SymbolStep::OpenFile;
        file.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file.value == INVALID_HANDLE_VALUE) return GetLastError();
        step = SymbolStep::CreateMapping;
        mapping.value = CreateFileMappingW(file.value, nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr);
        if (!mapping.value) return GetLastError();
        step = SymbolStep::MapView;
        view.value = MapViewOfFile(mapping.value, FILE_MAP_READ, 0, 0, 0);
        if (!view.value) return GetLastError();
        const auto* base = static_cast<const BYTE*>(view.value);
        MEMORY_BASIC_INFORMATION region{};
        step = SymbolStep::QueryRegion;
        if (!VirtualQuery(base, &region, sizeof(region))) return ERROR_BAD_EXE_FORMAT;
        step = SymbolStep::ShortRegion;
        if (region.RegionSize < 4096) return ERROR_BAD_EXE_FORMAT;
        const AutoHideImageView header({base, 4096});
        IMAGE_DOS_HEADER dos{};
        IMAGE_NT_HEADERS64 nt{};
        step = SymbolStep::DosHeader;
        if (!header.Read(0, dos) || dos.e_lfanew <= 0) return ERROR_BAD_EXE_FORMAT;
        step = SymbolStep::NtHeader;
        if (!header.Read(static_cast<std::size_t>(dos.e_lfanew), nt)) return ERROR_BAD_EXE_FORMAT;
        step = SymbolStep::ImageSize;
        if (!nt.OptionalHeader.SizeOfImage || nt.OptionalHeader.SizeOfImage > 64 * 1024 * 1024)
            return ERROR_BAD_EXE_FORMAT;
        bytes = {base, nt.OptionalHeader.SizeOfImage};
        identity = AutoHideImageView(bytes).Identity(&step);
        return identity ? ERROR_SUCCESS : ERROR_BAD_EXE_FORMAT;
    }
};

DWORD DownloadPdb(const std::filesystem::path& destination, const std::wstring& key, SymbolExchange& exchange)
{
    SetPhase(exchange, SymbolPhase::Downloading);
    exchange.step = SymbolStep::Session;
    Internet session{WinHttpOpen(L"SnowDesktop taskbar symbols", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.value) return GetLastError();
    if (!WinHttpSetTimeouts(session.value, 5000, 5000, 5000, 5000)) return GetLastError();
    exchange.step = SymbolStep::Connect;
    Internet connection{WinHttpConnect(session.value, L"msdl.microsoft.com", INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!connection.value) return GetLastError();
    const auto filename = destination.filename().wstring();
    const std::wstring url = L"/download/symbols/" + filename + L"/" + key + L"/" + filename;
    exchange.step = SymbolStep::Request;
    Internet request{WinHttpOpenRequest(connection.value, L"GET", url.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
    if (!request.value) return GetLastError();
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    if (!WinHttpSetOption(request.value, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)))
        return GetLastError();
    exchange.step = SymbolStep::Send;
    if (!WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(request.value, nullptr)) return GetLastError();
    exchange.step = SymbolStep::Response;
    DWORD status = 0, length = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX)) return GetLastError();
    if (status == 404)
    {
        SetPhase(exchange, SymbolPhase::Missing);
        return ERROR_FILE_NOT_FOUND;
    }
    if (status != 200) return ERROR_WINHTTP_INVALID_SERVER_RESPONSE;
    exchange.step = SymbolStep::ContentLength;
    DWORD expected = 0;
    length = sizeof(expected);
    if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &expected, &length, WINHTTP_NO_HEADER_INDEX))
    {
        if (expected > kMaximumPdbBytes) return ERROR_FILE_TOO_LARGE;
        InterlockedExchange(&exchange.total, static_cast<LONG>(expected));
    }
    else expected = 0;
    exchange.step = SymbolStep::CreatePartial;
    const auto partial = destination.wstring() + L".partial-" + std::to_wstring(GetCurrentProcessId());
    struct RemovePartial
    {
        std::filesystem::path path;
        ~RemovePartial() { std::error_code ignored; std::filesystem::remove(path, ignored); }
    } remove{partial};
    std::ofstream file(partial, std::ios::binary | std::ios::trunc);
    if (!file) return ERROR_ACCESS_DENIED;
    std::array<char, 65536> buffer{};
    DWORD total = 0;
    for (;;)
    {
        exchange.step = SymbolStep::Receive;
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.value, &available)) return GetLastError();
        // Do not wait to fill a large read buffer on a slow connection.
        const DWORD count = (std::clamp)(available, 1ul, static_cast<DWORD>(buffer.size()));
        DWORD read = 0;
        if (!WinHttpReadData(request.value, buffer.data(), count, &read)) return GetLastError();
        if (!read) break;
        total += read;
        if (total > kMaximumPdbBytes) return ERROR_FILE_TOO_LARGE;
        exchange.step = SymbolStep::WritePartial;
        file.write(buffer.data(), read);
        if (!file) return ERROR_WRITE_FAULT;
        InterlockedExchange(&exchange.received, static_cast<LONG>(total));
    }
    exchange.step = SymbolStep::ClosePartial;
    file.close();
    if (!file) return ERROR_INVALID_DATA;
    exchange.step = SymbolStep::DownloadSize;
    if (!total || (expected && expected != total)) return ERROR_INVALID_DATA;
    exchange.step = SymbolStep::ReplaceCache;
    if (!MoveFileExW(partial.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return GetLastError();
    SetPhase(exchange, SymbolPhase::Checking);
    return ERROR_SUCCESS;
}

std::optional<DWORD> ResolveImageSymbol(HANDLE process, DWORD64 base, DWORD imageSize,
    const char* module, const char* decorated)
{
    alignas(SYMBOL_INFO) std::array<BYTE, sizeof(SYMBOL_INFO) + MAX_SYM_NAME> storage{};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(storage.data());
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = MAX_SYM_NAME;
    const std::string name = std::string(module) + "!" + decorated;
    if (!SymFromName(process, name.c_str(), symbol) || std::strcmp(symbol->Name, decorated) ||
        symbol->ModBase != base || symbol->Address <= base || symbol->Address - base >= imageSize)
        return {};
    return static_cast<DWORD>(symbol->Address - base);
}

void ReadThumbnailSymbols(std::span<const BYTE> bytes, const AutoHideImageIdentity& identity,
    AutoHideResolution& resolution, const auto& resolve, bool membershipOnly)
{
    using namespace thumbnail_toolbar;
    resolution.thumbnailError = ERROR_NOT_SUPPORTED;
    const auto window = resolve("??_7CTaskBand@@6BCImpWndProc@@@");
    const auto manager = resolve("??_7CTaskBand@@6BITaskListManager@@@");
    if (!window || !manager) return;
    Adapter thumbnail;
    thumbnail.image = identity;
    thumbnail.windowVtable = *window;
    thumbnail.managerVtable = *manager;
    constexpr std::array names{
        "?GetTaskFromWindow@CTaskBand@@UEAAJPEAUHWND__@@PEAPEAUITaskGroup@@PEAPEAUITaskItem@@@Z",
        "?GetThumbButtons@CTaskItem@@UEAAPEAUtagTHUMBBUTTON32@@PEAH@Z",
        "?ThumbBarGetImageList@CTaskItem@@UEAAPEAU_IMAGELIST@@XZ",
        "?GetWindow@CWindowTaskItem@@UEAAPEAUHWND__@@XZ"
    };
    const AutoHideImageView image(bytes);
    for (size_t index = 0; index < names.size(); ++index)
    {
        if (membershipOnly && !IsMembershipSymbol(index)) continue;
        const auto address = resolve(names[index]);
        if (!address) return;
        auto function = image.Function(*address);
        if (!function)
        {
            AutoHideFunction leaf{*address, *address + 16};
            if (image.Executable(leaf.begin, leaf.end) && image.Read(leaf.begin, leaf.entry)) function = leaf;
        }
        if (!function) return;
        thumbnail.functions[index] = *function;
    }
    if (!Validate(bytes, thumbnail, membershipOnly)) return;
    resolution.thumbnail = thumbnail;
    resolution.thumbnailError = ERROR_SUCCESS;
}

DWORD ReadSymbols(const std::filesystem::path& dll, const std::filesystem::path& directory,
    const AutoHideImageView& image, std::span<const BYTE> bytes, AutoHideResolution& resolution,
    SymbolExchange& exchange, bool cached, bool& matched)
{
    matched = false;
    auto& adapter = resolution.adapter;
    const HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_EXACT_SYMBOLS | SYMOPT_NO_PROMPTS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_IGNORE_NT_SYMPATH);
    exchange.step = SymbolStep::Initialize;
    if (!SymInitializeW(process, directory.c_str(), FALSE)) return GetLastError();
    struct Cleanup { HANDLE process; ~Cleanup() { SymCleanup(process); } } cleanup{process};
    constexpr DWORD64 kBase = 0x1000000;
    exchange.step = cached ? SymbolStep::LoadCached : SymbolStep::LoadDownloaded;
    if (!SymLoadModuleExW(process, nullptr, dll.c_str(), L"SnowTaskbar", kBase, adapter.image.imageSize, nullptr, 0))
        return GetLastError();
    exchange.step = cached ? SymbolStep::VerifyCached : SymbolStep::VerifyDownloaded;
    IMAGEHLP_MODULEW64 info{};
    info.SizeOfStruct = sizeof(info);
    if (!SymGetModuleInfoW64(process, kBase, &info) || info.SymType != SymPdb || info.PdbUnmatched ||
        info.PdbAge != adapter.image.age || std::memcmp(&info.PdbSig70, &adapter.image.pdb, sizeof(GUID)))
        return ERROR_REVISION_MISMATCH;
    exchange.step = SymbolStep::LookupFunction;
    matched = true;
    // Resolve independently: a missing auto-hide method must not disable an
    // otherwise compatible tray snapshot, or vice versa.
    const auto resolve = [&](const char* decorated) -> std::optional<DWORD> {
        return ResolveImageSymbol(process, kBase, adapter.image.imageSize, "SnowTaskbar", decorated);
    };
    static constexpr const char* vectorPrefix =
        "@?$produce@U?$convertible_observable_vector@UNotificationAreaIcon@Shell@UI@WindowsUdk@winrt@@V?$vector@UNotificationAreaIcon@Shell@UI@WindowsUdk@winrt@@V?$allocator@UNotificationAreaIcon@Shell@UI@WindowsUdk@winrt@@@std@@@std@@Usingle_threaded_collection_base@impl@5@@impl@winrt@@U?$IVector@UNotificationAreaIcon@Shell@UI@WindowsUdk@winrt@@@Collections@Foundation@Windows@3@@impl@winrt@@";
    const std::array<std::string, static_cast<std::size_t>(ModernTraySymbol::Count)> modernNames{
        "?HandleCopyData@TrayUI@@UEAA_N_KPEAUtagCOPYDATASTRUCT@@PEA_J@Z",
        "?ShellNotifyIcon@NotificationAreaIconManager2@@QEAA_NQEAU_TRAYNOTIFYDATAW@@@Z",
        "?ShellNotifyIconGetRect@NotificationAreaIconManager2@@QEAA_JQEAU_TRAYNOTIFYINFO@@@Z",
        "?Identity@NotificationAreaIcon2@implementation@Shell@UI@WindowsUdk@winrt@@QEBA?AUNotificationAreaIconIdentity@@XZ",
        "?SendMessageToOwnerWindow@NotificationAreaIcon2@implementation@Shell@UI@WindowsUdk@winrt@@AEAAXIAEBUPoint@Foundation@Windows@6@@Z",
        "?SetIcon@NotificationAreaIcon2@implementation@Shell@UI@WindowsUdk@winrt@@QEAAXPEAUHICON__@@@Z",
        "?SetTooltip@NotificationAreaIcon2@implementation@Shell@UI@WindowsUdk@winrt@@QEAAXPEBG@Z",
        "?c_str@hstring@winrt@@QEBAPEBGXZ",
        "?VisiblePromotedIcons@NotificationAreaIconManager2@@QEAA?AU?$IObservableVector@UNotificationAreaIcon@Shell@UI@WindowsUdk@winrt@@@Collections@Foundation@Windows@winrt@@XZ",
        "?VisibleOverflowIcons@NotificationAreaIconManager2@@QEAA?AU?$IObservableVector@UNotificationAreaIcon@Shell@UI@WindowsUdk@winrt@@@Collections@Foundation@Windows@winrt@@XZ",
        std::string("?get_Size") + vectorPrefix + "UEAAHPEAI@Z",
        std::string("?GetAt") + vectorPrefix + "UEAAHIPEAPEAX@Z"
    };
    ReadThumbnailSymbols(bytes, adapter.image, resolution, resolve, false);
    if (resolution.thumbnailError != ERROR_SUCCESS)
        ReadThumbnailSymbols(bytes, adapter.image, resolution, resolve, true);
    auto& modern = resolution.modernTray; modern = {}; modern.image = adapter.image;
    const auto root = resolve("?g_trayUI@@3V?$ComPtr@UITrayUI@@@WRL@Microsoft@@A");
    const auto itemVtable = resolve("??_7NotificationAreaIcon2@implementation@Shell@UI@WindowsUdk@winrt@@6B@");
    const auto readModern = [&](bool softwareBitmap) -> std::optional<ModernTrayLayout> {
        if (!root || !itemVtable) return {};
        modern.root = *root; modern.itemVtable = *itemVtable;
        for (std::size_t i = 0; i < modernNames.size(); ++i)
        {
            const char* name = modernNames[i].c_str();
            if (softwareBitmap && i == static_cast<std::size_t>(ModernTraySymbol::Icon))
                name = "?Icon@NotificationAreaIcon2@implementation@Shell@UI@WindowsUdk@winrt@@QEAA?AUSoftwareBitmap@Imaging@Graphics@Windows@6@XZ";
            if (softwareBitmap && i == static_cast<std::size_t>(ModernTraySymbol::Tooltip))
                name = "?ToolTipText@NotificationAreaIcon2@implementation@Shell@UI@WindowsUdk@winrt@@QEAA?AUhstring@6@XZ";
            const auto address = resolve(name);
            if (!address) return {};
            auto function = image.Function(*address);
            if (i == static_cast<std::size_t>(ModernTraySymbol::StringBuffer) && !function)
            {
                AutoHideFunction leaf{*address, *address + 21};
                if (image.Executable(leaf.begin, leaf.end) && image.Read(leaf.begin, leaf.entry)) function = leaf;
            }
            if (!function) return {};
            modern.functions[i] = *function;
        }
        return DecodeModernTrayLayout(bytes, modern, softwareBitmap);
    };
    auto layout = readModern(false);
    if (!layout) layout = readModern(true);
    resolution.modernTrayError = layout ? ERROR_SUCCESS : ERROR_NOT_SUPPORTED;
    if (layout) modern.layout = *layout; else modern = {};
    for (std::size_t i = 0; i < std::size(kNames); ++i)
    {
        alignas(SYMBOL_INFO) std::array<BYTE, sizeof(SYMBOL_INFO) + MAX_SYM_NAME> storage{};
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(storage.data());
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = MAX_SYM_NAME;
        const std::string name = std::string("SnowTaskbar!") + kNames[i];
        if (!SymFromName(process, name.c_str(), symbol) || std::strcmp(symbol->Name, kNames[i]) ||
            symbol->ModBase != kBase || symbol->Address < kBase ||
            symbol->Address - kBase >= adapter.image.imageSize) return ERROR_PROC_NOT_FOUND;
        const auto function = image.Function(static_cast<DWORD>(symbol->Address - kBase));
        if (!function) return ERROR_INVALID_ADDRESS;
        adapter.functions[i] = *function;
    }
    return image.Validate(adapter) ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}
}

static DWORD ResolveShowDesktopSymbol(const std::filesystem::path& cacheRoot, SymbolExchange& exchange)
{
    WindowsSymbolImage systemImage;
    if (const auto error = systemImage.Open(SymbolFile::Explorer, exchange.step)) return error;
    const auto& executable = systemImage.path;
    const auto& identity = systemImage.identity;
    const AutoHideImageView image(systemImage.bytes);
    exchange.step = SymbolStep::CacheDirectory;
    const auto key = SymbolKey(*identity);
    const auto directory = cacheRoot / key;
    const auto pdb = directory / L"explorer.pdb";
    std::filesystem::create_directories(directory);
    exchange.step = SymbolStep::CacheLookup;
    const bool cached = std::filesystem::is_regular_file(pdb);
    if (!cached)
        if (const auto error = DownloadPdb(pdb, key, exchange)) return error;
    std::error_code touchError;
    std::filesystem::last_write_time(pdb, std::filesystem::file_time_type::clock::now(), touchError);

    const HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_EXACT_SYMBOLS | SYMOPT_NO_PROMPTS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_IGNORE_NT_SYMPATH);
    exchange.step = SymbolStep::Initialize;
    if (!SymInitializeW(process, directory.c_str(), FALSE)) return GetLastError();
    struct Cleanup { HANDLE process; ~Cleanup() { SymCleanup(process); } } cleanup{process};
    constexpr DWORD64 base = 0x1000000;
    exchange.step = cached ? SymbolStep::LoadCached : SymbolStep::LoadDownloaded;
    if (!SymLoadModuleExW(process, nullptr, executable.c_str(), L"SnowExplorer", base,
            identity->imageSize, nullptr, 0)) return GetLastError();
    exchange.step = cached ? SymbolStep::VerifyCached : SymbolStep::VerifyDownloaded;
    IMAGEHLP_MODULEW64 info{};
    info.SizeOfStruct = sizeof(info);
    if (!SymGetModuleInfoW64(process, base, &info) || info.SymType != SymPdb || info.PdbUnmatched ||
        info.PdbAge != identity->age || std::memcmp(&info.PdbSig70, &identity->pdb, sizeof(GUID)))
        return ERROR_REVISION_MISMATCH;
    exchange.step = SymbolStep::LookupFunction;
    const auto resolve = [&](const char* decorated) {
        return ResolveImageSymbol(process, base, identity->imageSize, "SnowExplorer", decorated);
    };
    ReadThumbnailSymbols(systemImage.bytes, *identity, exchange.result, resolve, true);
    // Exact Explorer ABI, as observed in Windhawk Windows Animations.
    const auto symbol = resolve("?_RaiseDesktop@CTray@@IEAAXW4RAISEDESKTOPFLAGS@@@Z");
    if (!symbol) return ERROR_PROC_NOT_FOUND;
    exchange.step = SymbolStep::ValidateFunction;
    const auto target = image.Function(*symbol);
    if (!target) return ERROR_BAD_EXE_FORMAT;
    exchange.result.showDesktop = {*identity, *target};
    SetPhase(exchange, SymbolPhase::Ready);
    return ERROR_SUCCESS;
}

static AutoHideResolution ResolveTaskbarSymbols(const std::filesystem::path& cacheRoot, SymbolExchange& exchange)
{
    AutoHideResolution result;
    try
    {
        WindowsSymbolImage systemImage;
        result.error = systemImage.Open(SymbolFile::Taskbar, exchange.step);
        if (result.error != ERROR_SUCCESS)
        {
            if (result.error == ERROR_FILE_NOT_FOUND || result.error == ERROR_PATH_NOT_FOUND)
                SetPhase(exchange, SymbolPhase::Unavailable);
            return result;
        }
        const auto& dll = systemImage.path;
        const auto& identity = systemImage.identity;
        const AutoHideImageView image(systemImage.bytes);
        result.adapter.image = *identity;
        exchange.step = SymbolStep::CacheDirectory;
        const auto key = SymbolKey(*identity);
        const auto directory = cacheRoot / key;
        const auto pdb = directory / L"Taskbar.pdb";
        std::filesystem::create_directories(directory);
        bool matched = false;
        exchange.step = SymbolStep::CacheLookup;
        const bool cached = std::filesystem::is_regular_file(pdb);
        if (cached)
        {
            std::error_code touchError;
            std::filesystem::last_write_time(pdb, std::filesystem::file_time_type::clock::now(), touchError);
            result.error = ReadSymbols(dll, directory, image, systemImage.bytes, result, exchange, true, matched);
            if (result.error != ERROR_REVISION_MISMATCH)
            {
                if (matched) SetPhase(exchange, SymbolPhase::Ready);
                return result; // ABI changes are not a network failure.
            }
        }
        result.error = DownloadPdb(pdb, key, exchange);
        if (result.error == ERROR_SUCCESS)
        {
            result.error = ReadSymbols(dll, directory, image, systemImage.bytes, result, exchange, false, matched);
            if (matched) SetPhase(exchange, SymbolPhase::Ready);
        }
    }
    catch (...) { result.error = ERROR_INVALID_DATA; }
    return result;
}

std::optional<std::wstring> CurrentSymbolCacheKey(SymbolFile file)
{
    WindowsSymbolImage systemImage;
    SymbolStep step{};
    if (systemImage.Open(file, step) != ERROR_SUCCESS) return std::nullopt;
    return SymbolKey(*systemImage.identity);
}

std::optional<int> TryRunTaskbarSymbolHelper()
{
    int count = 0;
    auto** args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!args) return {};
    struct FreeArgs { wchar_t** args; ~FreeArgs() { LocalFree(args); } } free{args};
    if (count < 2 || std::wcscmp(args[1], kSymbolHelperCommand)) return {};
    const bool showDesktop = count == 5 && std::wcscmp(args[4], L"show-desktop") == 0;
    if ((count != 4 && !showDesktop) || !args[2][0] || !args[3][0]) return ERROR_INVALID_PARAMETER;
    wchar_t* end = nullptr;
    const auto rawHandle = std::wcstoull(args[2], &end, 10);
    if (!rawHandle || !end || *end) return ERROR_INVALID_HANDLE;
    const HANDLE handle = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(rawHandle));
    View view{MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, sizeof(SymbolExchange))};
    if (!view.value) return static_cast<int>(GetLastError());
    auto& exchange = *static_cast<SymbolExchange*>(view.value);
    auto& output = exchange.result;
    if (output.magic != AutoHideResolution{}.magic || output.version != AutoHideResolution{}.version) return ERROR_INVALID_DATA;
    if (showDesktop)
    {
        try { output.error = ResolveShowDesktopSymbol(args[3], exchange); }
        catch (...) { output.error = ERROR_INVALID_DATA; }
    }
    else output = ResolveTaskbarSymbols(args[3], exchange);
    return static_cast<int>(output.error);
}

SymbolStatus InspectSymbolStatus(SymbolFile file)
{
    auto& transfer = Transfer(file);
    std::lock_guard lock(transfer.mutex);
    return transfer.status;
}

static AutoHideResolution RunSymbolProcess(const std::filesystem::path& hostImage,
    const std::filesystem::path& cacheRoot, HANDLE cancel, SymbolFile file,
    const std::function<bool()>& cancelled, SymbolTransfer& transfer, SymbolStep& step)
{
    const auto executable = snowdesktop::process_image::ForRole(hostImage, snowdesktop::process_image::Symbols);
    AutoHideResolution result;
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    Handle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE,
        0, sizeof(SymbolExchange), nullptr)};
    if (!mapping.value) { result.error = GetLastError(); return result; }
    View view{MapViewOfFile(mapping.value, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SymbolExchange))};
    if (!view.value) { result.error = GetLastError(); return result; }
    auto& exchange = *static_cast<SymbolExchange*>(view.value);
    exchange.result = result;
    exchange.step = SymbolStep::HelperStart;
    SetPhase(exchange, SymbolPhase::Checking);
    Handle job{CreateJobObjectW(nullptr, nullptr)};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
    { result.error = GetLastError(); return result; }
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<BYTE> attributes(size);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) { result.error = GetLastError(); return result; }
    struct DeleteList { LPPROC_THREAD_ATTRIBUTE_LIST list; ~DeleteList() { DeleteProcThreadAttributeList(list); } } deleteList{list};
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        &mapping.value, sizeof(mapping.value), nullptr, nullptr)) { result.error = GetLastError(); return result; }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    startup.lpAttributeList = list;
    // Windows filenames cannot contain a quote. Trailing separators are removed
    // before quoting so CommandLineToArgvW cannot consume the closing quote.
    const auto directory = cacheRoot.lexically_normal().wstring();
    if (directory.empty() || directory.find(L'"') != std::wstring::npos ||
        executable.wstring().find(L'"') != std::wstring::npos)
    { result.error = ERROR_INVALID_PARAMETER; return result; }
    std::wstring command = L"\"" + executable.wstring() + L"\" " + kSymbolHelperCommand + L" " +
        std::to_wstring(reinterpret_cast<std::uintptr_t>(mapping.value)) + L" \"" +
        (directory.ends_with(L'\\') ? directory.substr(0, directory.size() - 1) : directory) + L"\"";
    if (file == SymbolFile::Explorer) command += L" show-desktop";
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
        &startup.StartupInfo, &child)) { result.error = GetLastError(); return result; }
    Handle process{child.hProcess}, thread{child.hThread};
    if (!AssignProcessToJobObject(job.value, process.value))
    {
        result.error = GetLastError();
        TerminateProcess(process.value, result.error);
        WaitForSingleObject(process.value, 1000);
        return result;
    }
    if (ResumeThread(thread.value) == static_cast<DWORD>(-1)) { result.error = GetLastError(); return result; }
    HANDLE handles[] = {process.value, cancel};
    step = SymbolStep::HelperWait;
    auto status = ReadStatus(exchange);
    auto lastProgress = GetTickCount64();
    for (;;)
    {
        const DWORD wait = WaitForMultipleObjects(cancel ? 2 : 1, handles, FALSE, kStatusIntervalMs);
        if (wait == WAIT_OBJECT_0) break;
        if (wait == WAIT_FAILED)
            result.error = GetLastError();
        else if (wait == WAIT_OBJECT_0 + 1 || (cancelled && cancelled()))
            result.error = ERROR_CANCELLED;
        else if (wait == WAIT_TIMEOUT)
        {
            const auto next = ReadStatus(exchange);
            const auto now = GetTickCount64();
            if (next.phase != status.phase || next.received != status.received || next.total != status.total)
            {
                status = next;
                lastProgress = now;
                transfer.Publish(status);
            }
            if (now - lastProgress < kSymbolIdleTimeoutMs) continue;
            result.error = ERROR_TIMEOUT;
        }
        else result.error = ERROR_GEN_FAILURE;
        TerminateJobObject(job.value, result.error);
        if (WaitForSingleObject(process.value, 1000) == WAIT_OBJECT_0 && result.error == ERROR_TIMEOUT)
            step = exchange.step;
        return result;
    }
    step = SymbolStep::HelperResult;
    DWORD exitCode = ERROR_GEN_FAILURE;
    GetExitCodeProcess(process.value, &exitCode);
    result = exchange.result;
    if (result.magic != AutoHideResolution{}.magic || result.version != AutoHideResolution{}.version || exitCode != result.error)
        return AutoHideResolution{.error = ERROR_INVALID_DATA};
    step = exchange.step;
    transfer.Publish(ReadStatus(exchange));
    return result;
}

AutoHideResolution RunTaskbarSymbolHelper(const std::filesystem::path& executable,
    const std::filesystem::path& cacheRoot, HANDLE cancel, SymbolFile file, const std::function<bool()>& cancelled)
{
    auto& transfer = Transfer(file);
    if (!transfer.gate.value) return AutoHideResolution{.error = ERROR_NOT_ENOUGH_MEMORY};
    for (;;)
    {
        if ((cancel && WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0) || (cancelled && cancelled()))
            return AutoHideResolution{.error = ERROR_CANCELLED};
        const DWORD wait = WaitForSingleObject(transfer.gate.value, kStatusIntervalMs);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) break;
        if (wait != WAIT_TIMEOUT) return AutoHideResolution{.error = GetLastError()};
    }
    struct ReleaseGate { HANDLE value; ~ReleaseGate() { ReleaseMutex(value); } } release{transfer.gate.value};
    if ((cancel && WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0) || (cancelled && cancelled()))
        return AutoHideResolution{.error = ERROR_CANCELLED};

    transfer.Publish({SymbolPhase::Checking});
    AutoHideResolution result;
    SymbolStep step = SymbolStep::HelperStart;
    try { result = RunSymbolProcess(executable, cacheRoot, cancel, file, cancelled, transfer, step); }
    catch (...) { result.error = ERROR_NOT_ENOUGH_MEMORY; }
    auto status = InspectSymbolStatus(file);
    if (result.error == ERROR_CANCELLED) status = {};
    else if (status.phase != SymbolPhase::Ready && status.phase != SymbolPhase::Unavailable)
    {
        if (status.phase != SymbolPhase::Missing) status.phase = SymbolPhase::Failed;
        status.error = result.error;
        status.step = step;
    }
    transfer.Publish(status);
    return result;
}
}
