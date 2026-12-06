#include "large_icon_assets.h"
#include "icon_image_codec.h"
#include "icon_library.h"
#include "icon_bitmap_pixels.h"
#include "icon_render_rules.h"
#include "shell/shortcut_application_rules.h"
#include "shell/shortcut_category_target.h"
#include "shortcut_icon_resource.h"
#include "large_icon_config.h"
#include "common/json_value.h"
#include "large_icon_steam.h"
#include "large_icon_epic.h"
#include "large_icon_steamgriddb.h"
#include "platform/http_runtime.h"
#include "ui/preview/preview_png_writer.h"
#include "icon_beautify.h"
#include "data/atomic_file.h"

#include <shobjidl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <cwctype>
#include <cwchar>
#include <cstring>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace snowdesktop
{
using Microsoft::WRL::ComPtr;
namespace
{
constexpr std::uint64_t maxFile = 16ull * 1024 * 1024;
constexpr std::uint64_t maxPixels = 16000000;
constexpr std::uint64_t maxMemory = 128ull * 1024 * 1024;

bool IsSteamGridDbArtwork(const LargeIconAssetRequest& request)
{
    return request.widgetArtworkTask != 0 && steamgriddb::IsArtworkPath(request.reference);
}

bool IsGameArtworkItemLookup(const LargeIconAssetRequest& request)
{
    return request.widgetArtworkTask != 0 && request.content == 0 && !request.parsingName.empty();
}

bool UseGameLaunchUrl(LargeIconAssetRequest& request, std::wstring_view url)
{
    if (const auto appId = large_icon_steam::AppId(url))
    {
        request.appId = *appId;
        request.content = kLargeIconSteamCover;
        return true;
    }
    auto epic = shortcut_application_rules::EpicGameKey(url);
    if (epic.empty()) return false;
    request.epicGameKey = std::move(epic);
    request.content = kLargeIconEpicCover;
    return true;
}

bool IsLocalShortcutPath(const std::wstring& path)
{
    if (path.size() < 4 || path[1] != L':' || (path[2] != L'\\' && path[2] != L'/'))
        return false;
    const auto drive = GetDriveTypeW((path.substr(0, 2) + L"\\").c_str());
    return drive == DRIVE_FIXED || drive == DRIVE_REMOVABLE || drive == DRIVE_RAMDISK || drive == DRIVE_CDROM;
}

bool ResolveGameArtworkItem(LargeIconAssetRequest& request)
{
    const auto& path = request.parsingName;
    if (UseGameLaunchUrl(request, path)) return true;
    if (!IsLocalShortcutPath(path)) return false;
    if (shortcut_application_rules::HasExtension(path, L".url"))
        return UseGameLaunchUrl(request, category_collection_rules::ReadInternetShortcutUrl(path));
    if (!shortcut_application_rules::HasExtension(path, L".lnk")) return false;

    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
        FAILED(link.As(&file)) || FAILED(file->Load(path.c_str(), STGM_READ)))
        return false;

    // Read the saved link fields on the asset worker. Never resolve or launch the shortcut.
    std::array<wchar_t, 32768> buffer{};
    if (FAILED(link->GetPath(buffer.data(), static_cast<int>(buffer.size()), nullptr, SLGP_RAWPATH)))
        return false;
    const std::wstring target(buffer.data());
    if (UseGameLaunchUrl(request, target)) return true;
    if (shortcut_application_rules::HasExtension(target, L".url") && IsLocalShortcutPath(target))
        return UseGameLaunchUrl(request, category_collection_rules::ReadInternetShortcutUrl(target));
    if (FAILED(link->GetArguments(buffer.data(), static_cast<int>(buffer.size())))) return false;

    const auto executable = std::filesystem::path(target).filename().wstring();
    int count = 0;
    const auto line = std::wstring(L"shortcut ") + buffer.data();
    const std::unique_ptr<LPWSTR, decltype(&LocalFree)> args(CommandLineToArgvW(line.c_str(), &count), LocalFree);
    if (!args || count < 2) return false;
    if (_wcsicmp(executable.c_str(), L"EpicGamesLauncher.exe") == 0)
        return UseGameLaunchUrl(request, args.get()[1]);
    if (_wcsicmp(executable.c_str(), L"steam.exe") != 0 || count < 3 ||
        _wcsicmp(args.get()[1], L"-applaunch") != 0) return false;
    const std::wstring_view appId(args.get()[2]);
    if (appId.empty() || !std::all_of(appId.begin(), appId.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; }))
        return false;
    return UseGameLaunchUrl(request, std::wstring(L"steam://run/") + args.get()[2]);
}

std::wstring Wide(std::string_view value) { return {value.begin(), value.end()}; }
std::string Hash(std::wstring_view value)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (const wchar_t ch : value) { hash ^= static_cast<std::uint16_t>(ch); hash *= 1099511628211ull; }
    std::ostringstream out; out << std::hex << hash; return out.str();
}
std::int64_t Now()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
std::string EpicSourcePrefix(std::string_view key)
{
    return shortcut_application_rules::ValidEpicGameKey(key) ? "epic-" + std::string(key) + "-" : std::string{};
}

bool AutomaticImageName(std::wstring_view name)
{
    if (name.size() > 160 || !name.ends_with(L".png") ||
        std::any_of(name.begin(), name.end(), [](wchar_t c) { return c > 0x7f; })) return false;
    name.remove_suffix(4);
    const auto decimal = [](std::wstring_view token) {
        return !token.empty() && std::all_of(token.begin(), token.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
    };
    if (name.starts_with(L"steam-"))
    {
        name.remove_prefix(6);
        const auto separator = name.find(L'-');
        if (separator == name.npos || !decimal(name.substr(0, separator))) return false;
        name.remove_prefix(separator + 1);
        if (name.starts_with(L"portrait-")) name.remove_prefix(9);
        else if (name.starts_with(L"landscape-")) name.remove_prefix(10);
        else return false;
        return !name.empty() && std::all_of(name.begin(), name.end(), [](wchar_t c) { return c >= L'a' && c <= L'z'; });
    }
    if (name.starts_with(L"epic-"))
    {
        name.remove_prefix(5);
        if (name.ends_with(L"-local")) name.remove_suffix(6);
        if (name.ends_with(L"-portrait")) name.remove_suffix(9);
        else if (name.ends_with(L"-landscape")) name.remove_suffix(10);
        else return false;
        std::string key;
        key.reserve(name.size());
        for (wchar_t ch : name) key.push_back(static_cast<char>(ch)); // The name is validated ASCII above.
        return shortcut_application_rules::ValidEpicGameKey(key);
    }
    if (name.starts_with(L"steamgriddb-"))
    {
        name.remove_prefix(12);
        std::string path;
        path.reserve(name.size());
        for (const wchar_t ch : name) path.push_back(static_cast<char>(ch)); // The name is validated ASCII above.
        const auto separator = path.find('-');
        if (separator == path.npos) return false;
        path[separator] = '/';
        return steamgriddb::IsArtworkPath(path);
    }
    if (name.starts_with(L"raw-")) name.remove_prefix(4);
    else if (name.starts_with(L"preview-")) name.remove_prefix(8);
    else return false;
    const auto separator = name.find(L'-');
    if (separator == name.npos || separator == 0 || separator > 16) return false;
    const auto hash = name.substr(0, separator);
    return std::all_of(hash.begin(), hash.end(), [](wchar_t c) {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f');
    }) && decimal(name.substr(separator + 1));
}
bool ImportedImageName(std::wstring_view name)
{
    if (!name.starts_with(L"import-") || !name.ends_with(L".png")) return false;
    name.remove_prefix(7); name.remove_suffix(4);
    return !name.empty() && name.size() <= 16 && std::all_of(name.begin(), name.end(), [](wchar_t c) {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f');
    });
}
std::string RawSourcePrefix(const LargeIconAssetRequest& r)
{
    return "raw-" + Hash(r.parsingName + L":" + std::to_wstring(r.sourceStamp) + L":" +
        std::to_wstring(r.sourceIconIndex) + L":thumbnail5-alpha2") + "-";
}
std::filesystem::path SteamDirectory()
{
    wchar_t buffer[32768]{};
    DWORD bytes = sizeof(buffer);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, buffer, &bytes) == ERROR_SUCCESS)
        return buffer;
    bytes = sizeof(buffer);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Valve\\Steam", L"InstallPath", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, nullptr, buffer, &bytes) == ERROR_SUCCESS)
        return buffer;
    return {};
}
std::vector<std::filesystem::path> LocalCovers(const std::filesystem::path& configuredSteamDirectory,
    std::uint32_t appId, bool portrait, std::stop_token stop)
{
    std::vector<std::filesystem::path> result;
    const auto steam = configuredSteamDirectory.empty() ? SteamDirectory() : configuredSteamDirectory;
    if (steam.empty()) return result;
    const auto root = steam / L"appcache" / L"librarycache";
    const std::wstring id = std::to_wstring(appId);
    std::error_code ec;
    const auto match = [&](const std::filesystem::path& path) {
        auto filename = path.filename().wstring();
        std::transform(filename.begin(), filename.end(), filename.begin(), towlower);
        return portrait ? (filename.find(L"library_600x900") != filename.npos || filename.find(L"library_capsule") != filename.npos) :
            (filename.find(L"library_header") != filename.npos || filename.find(L"header") != filename.npos || filename.find(L"capsule_616x353") != filename.npos);
    };
    // Legacy flat names and current AppID/hash subdirectories. Do not walk
    // other games or userdata/account-specific custom artwork directories.
    for (std::filesystem::directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec), end;
         it != end && !ec && !stop.stop_requested(); it.increment(ec))
        if (it->is_regular_file(ec) && it->path().filename().wstring().starts_with(id + L"_") && match(it->path()))
            result.push_back(it->path());
    ec.clear();
    size_t visited = 0;
    for (std::filesystem::recursive_directory_iterator it(root / id, std::filesystem::directory_options::skip_permission_denied, ec), end;
         it != end && !ec && !stop.stop_requested() && visited++ < 2048; it.increment(ec))
    {
        if (it.depth() > 3 || it->is_symlink(ec)) { it.disable_recursion_pending(); continue; }
        if (it->is_regular_file(ec) && match(it->path())) result.push_back(it->path());
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        const bool largerA = a.filename().wstring().find(L"_2x") != std::wstring::npos;
        const bool largerB = b.filename().wstring().find(L"_2x") != std::wstring::npos;
        if (largerA != largerB) return largerA;
        std::error_code ea, eb;
        return std::filesystem::last_write_time(a, ea) > std::filesystem::last_write_time(b, eb);
    });
    return result;
}

std::uint32_t Accent(const std::vector<std::uint32_t>& pixels)
{
    std::array<std::uint64_t, 512> weights{};
    std::array<std::array<std::uint64_t, 3>, 512> sums{};
    for (const auto pixel : pixels)
    {
        const auto a = pixel >> 24;
        if (a < 32) continue;
        const unsigned r = std::min(255u, ((pixel >> 16) & 255) * 255 / a);
        const unsigned g = std::min(255u, ((pixel >> 8) & 255) * 255 / a);
        const unsigned b = std::min(255u, (pixel & 255) * 255 / a);
        const auto index = ((r >> 5) << 6) | ((g >> 5) << 3) | (b >> 5);
        weights[index] += a; sums[index][0] += r * a; sums[index][1] += g * a; sums[index][2] += b * a;
    }
    const size_t i = std::max_element(weights.begin(), weights.end()) - weights.begin();
    if (weights[i] == 0) return 0;
    // Mixing each channel toward neutral bounds saturation as well as luma.
    auto channel = [&](int n) { return std::clamp<int>(static_cast<int>(sums[i][n] / weights[i]) * 3 / 4 + 32, 40, 215); };
    return (channel(0) << 16) | (channel(1) << 8) | channel(2);
}

std::shared_ptr<LargeIconAsset> MakeAsset(const icon_image::Image& decoded,
    std::string reference, std::string source, std::string preview = {})
{
    auto asset = std::make_shared<LargeIconAsset>();
    asset->bitmap = icon_image::CreateBitmap(decoded);
    if (!asset->bitmap) return {};
    asset->width = decoded.width;
    asset->height = decoded.height;
    asset->reference = std::move(reference);
    asset->source = std::move(source);
    asset->previewReference = std::move(preview);
    asset->accent = Accent(decoded.pixels);
    auto edge = icon_beautify::DetectPlateFill(decoded.pixels, decoded.width, decoded.height);
    if (!edge)
        edge = icon_beautify::DetectEdgeFill(decoded.pixels, decoded.width, decoded.height);
    if (edge)
    {
        asset->hasEdgeColor = true;
        asset->edgeColor = (edge->r << 16) | (edge->g << 8) | edge->b;
    }
    return asset;
}

std::shared_ptr<LargeIconAsset> Decode(const std::filesystem::path& path, int target, const std::filesystem::path& output,
    std::string reference, std::string source, std::filesystem::path previewDirectory = {})
{
    std::error_code ec;
    icon_image::Image decoded;
    std::string decodeError;
    if (!icon_image::Decode(path, std::clamp(target, 64, 2048), decoded, decodeError, reference.starts_with("epic-"))) return {};
    const UINT width = static_cast<UINT>(decoded.width), height = static_cast<UINT>(decoded.height);
    const auto& pixels = decoded.pixels;
    if (!output.empty() && path != output)
    {
        // Keep the validated source bytes. A later, larger display must decode
        // from this original rather than repeatedly enlarge a thumbnail.
        std::ifstream input(path, std::ios::binary);
        std::string original(static_cast<size_t>(maxFile) + 1, '\0');
        input.read(original.data(), static_cast<std::streamsize>(original.size()));
        original.resize(static_cast<size_t>(input.gcount()));
        if (input.bad() || original.empty() || original.size() > maxFile ||
            !atomic_file::WriteAll(output, original)) return {};
    }
    const auto managedPath = output.empty() ? path : output;
    const auto stamp = std::filesystem::last_write_time(managedPath, ec).time_since_epoch().count();
    std::string preview = "preview-" + Hash(L"alpha2:" + Wide(reference) + std::to_wstring(stamp)) + "-" + std::to_string(target) + ".png";
    std::string previewError;
    if (!preview_png::Save((previewDirectory.empty() ? managedPath.parent_path() : previewDirectory) / Wide(preview), width, height, pixels, previewError)) return {};
    return MakeAsset(decoded, std::move(reference), std::move(source), std::move(preview));
}

std::shared_ptr<LargeIconAsset> RawIcon(const LargeIconAssetRequest& request, const std::filesystem::path& output, const std::string& reference)
{
    const int target = std::clamp(request.pixels, 64, 256);
    auto extension = std::filesystem::path(request.parsingName).extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(), towlower);
    if (extension == L".png" || extension == L".webp" || extension == L".svg" || extension == L".jpg" ||
        extension == L".jpeg" || extension == L".bmp" || extension == L".ico")
        if (auto asset = Decode(request.parsingName, std::clamp(request.pixels, 64, 2048), output, reference, "original")) return asset;
    if (extension == L".url" || extension == L".lnk")
        for (const auto& location : shortcut_icon_resource::ReadShortcutIconResources(request.parsingName))
        {
            const auto* resource = &location;
            // Shortcut ImageFactory may return a generic white document even
            // when a declared icon or the associated browser is available.
            if (resource->index == 0)
                if (auto asset = Decode(resource->path, target, output, reference, "original")) return asset;
            HICON icon = nullptr;
            if (SUCCEEDED(SHDefExtractIconW(resource->path.c_str(), resource->index, 0, &icon, nullptr, target)) && icon)
            {
                ComPtr<IWICImagingFactory> imaging;
                ComPtr<IWICBitmap> bitmap;
                ComPtr<IWICFormatConverter> converter;
                UINT width = 0, height = 0;
                if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&imaging))) &&
                    SUCCEEDED(imaging->CreateBitmapFromHICON(icon, &bitmap)) && SUCCEEDED(bitmap->GetSize(&width, &height)) &&
                    width && height && std::uint64_t(width) * height <= maxPixels &&
                    SUCCEEDED(imaging->CreateFormatConverter(&converter)) &&
                    SUCCEEDED(converter->Initialize(bitmap.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                        nullptr, 0, WICBitmapPaletteTypeCustom)))
                {
                    std::vector<std::uint32_t> pixels(static_cast<size_t>(width) * height);
                    std::string error;
                    if (SUCCEEDED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size() * 4),
                            reinterpret_cast<BYTE*>(pixels.data()))) && preview_png::Save(output, width, height, pixels, error))
                    {
                        DestroyIcon(icon);
                        return Decode(output, target, {}, reference, "original");
                    }
                }
                DestroyIcon(icon);
            }
        }
    ComPtr<IShellItemImageFactory> factory;
    if (FAILED(SHCreateItemFromParsingName(request.parsingName.c_str(), nullptr, IID_PPV_ARGS(&factory)))) return {};
    HBITMAP bitmap = nullptr;
    ComPtr<IShellItem> item;
    SFGAOF attributes = 0;
    const bool shellFolder = SUCCEEDED(factory.As(&item)) &&
        SUCCEEDED(item->GetAttributes(SFGAO_FOLDER, &attributes)) && (attributes & SFGAO_FOLDER) != 0;
    if (icon_render_rules::ShouldRequestShellThumbnail(true,
            shortcut_application_rules::ShouldUseShellIconOnly(request.parsingName), shellFolder))
    {
        // Match ordinary desktop icons: prefer content previews, then fall back
        // to the file icon when no thumbnail provider can supply an image.
        if (FAILED(factory->GetImage({target, target}, SIIGBF_THUMBNAILONLY, &bitmap)))
        {
            if (bitmap) DeleteObject(bitmap);
            bitmap = nullptr;
        }
    }
    if (!bitmap && (FAILED(factory->GetImage({target, target}, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &bitmap)) || !bitmap)) return {};
    BITMAP object{}; GetObjectW(bitmap, sizeof(object), &object);
    const int width = object.bmWidth, height = std::abs(object.bmHeight);
    if (width <= 0 || height <= 0 || std::uint64_t(width) * height > maxPixels) { DeleteObject(bitmap); return {}; }
    BITMAPINFO info{}; info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width; info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32;
    std::vector<std::uint32_t> pixels(static_cast<size_t>(width) * height);
    HDC dc = GetDC(nullptr);
    const bool read = dc && GetDIBits(dc, bitmap, 0, height, pixels.data(), &info, DIB_RGB_COLORS);
    if (dc) ReleaseDC(nullptr, dc);
    DeleteObject(bitmap);
    if (!read) return {};
    icon_bitmap_pixels::NormalizeShellPixels(pixels);
    std::string error;
    if (!preview_png::Save(output, width, height, pixels, error)) return {};
    return Decode(output, target, {}, reference, "original");
}

int Download(std::string_view url, std::stop_token stop, std::vector<std::byte>& bytes, std::uint64_t limit,
    bool epic = false)
{
    http_stream::Options options; options.url = Wide(url); options.maximumResponseBytes = limit;
    options.totalTimeoutMs = 20000; options.timeoutMs = 8000;
    if (epic)
    {
        if (!large_icon_epic::IsCoverUrl(url)) return 0;
        options.publicHttpsOnly = true;
        options.maxRedirects = 0;
    }
    const auto result = http_stream::StreamHttpGet(options, stop,
        [epic](const auto& head) {
            if (head.status != 200 || !head.finalUrl.starts_with(L"https://")) return false;
            return epic ? http_security::IsAllowedUrlForDomains(head.finalUrl, {"cdn1.epicgames.com", "cdn2.epicgames.com", "cdn.epicgames.com"}) :
                http_security::IsAllowedUrlForDomains(head.finalUrl, {"api.steampowered.com", "shared.akamai.steamstatic.com", "shared.steamstatic.com"});
        },
        [&](auto chunk) { bytes.insert(bytes.end(), chunk.begin(), chunk.end()); return true; });
    return result.responseAccepted && result.error.empty() && !result.cancelled ? 200 : (result.head.status == 200 ? 0 : result.head.status);
}
}

struct LargeIconAssets::Impl
{
    struct Work { LargeIconAssetRequest request; std::vector<LargeIconAssetRequest> listeners; std::stop_source cancellation; };
    struct Cached { std::shared_ptr<LargeIconAsset> asset; std::uint64_t touched = 0; };
    std::filesystem::path directory;
    std::filesystem::path steamDirectory;
    std::function<void()> ready;
    std::mutex mutex;
    std::mutex diskCollectionMutex;
    LargeIconAssetLimits limits;
    std::condition_variable_any condition;
    std::deque<std::string> queue;
    std::unordered_map<std::string, Work> pending;
    std::unordered_map<std::wstring, std::uint64_t> currentRequests;
    std::unordered_map<std::string, Cached> cache;
    std::vector<std::weak_ptr<LargeIconAsset>> allocations;
    std::unordered_set<std::string> retained;
    std::vector<std::string> sourcePrefixes;
    bool sourcesKnown = false, collectionRequested = false;
    std::uint64_t referencesRevision = 0;
    std::unordered_map<std::string, std::filesystem::file_time_type> lastUse;
    std::vector<LargeIconAssetResult> completed;
    std::array<std::stop_source, 2> cancellation;
    std::recursive_mutex callbackMutex;
    void Notify()
    {
        std::lock_guard lock(callbackMutex);
        if (ready) ready();
    }
    std::array<std::mutex, 64> sourceMutexes;
    std::uint64_t clock = 0;
    bool stopped = false;
    static std::wstring ListenerKey(const LargeIconAssetRequest& r)
    { return r.itemKey + L"\n" + std::to_wstring(r.variant); }

    std::unordered_set<std::string> PinnedReferencesLocked() const
    {
        auto pinned = retained;
        std::unordered_set<const LargeIconAsset*> cacheOnly;
        for (const auto& [_, c] : cache)
            if (c.asset.use_count() == 1) cacheOnly.insert(c.asset.get());
        // Include refreshed/replaced allocations still held by a desktop item,
        // even when the cache map no longer contains that bitmap.
        for (const auto& allocation : allocations)
            if (const auto asset = allocation.lock(); asset && !cacheOnly.contains(asset.get()))
            { pinned.insert(asset->reference); pinned.insert(asset->previewReference); }
        for (const auto& [_, work] : pending)
        {
            pinned.insert(Reference(work.request));
            for (const auto& listener : work.listeners) pinned.insert(listener.lastGood);
        }
        return pinned;
    }

    void CollectDisk()
    {
        std::unique_lock collector(diskCollectionMutex);
        const DWORD directoryAttributes = GetFileAttributesW(directory.c_str());
        if (directoryAttributes == INVALID_FILE_ATTRIBUTES || (directoryAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return;
        std::unordered_set<std::string> pinned;
        std::vector<std::string> prefixes;
        bool collectOrphans = false;
        std::uint64_t revision = 0;
        decltype(lastUse) touched;
        {
            std::lock_guard lock(mutex);
            if (stopped) return;
            pinned = PinnedReferencesLocked(); touched = lastUse;
            prefixes = sourcePrefixes; collectOrphans = sourcesKnown; revision = referencesRevision;
        }
        // Scan and sort on the worker without blocking the desktop's request,
        // cancellation or completion mutex on a large cache directory.
        struct File { std::filesystem::path path; std::uint64_t bytes; std::filesystem::file_time_type touched; bool automatic; std::string source; };
        std::vector<File> candidates;
        std::uint64_t total = 0;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(directory, ec), end; it != end && !ec; it.increment(ec))
        {
            if (!it->is_regular_file(ec)) continue;
            const auto wideName = it->path().filename().wstring();
            const bool automatic = AutomaticImageName(wideName);
            std::wstring auxiliary;
            if (wideName.ends_with(L".failure")) auxiliary = wideName.substr(0, wideName.size() - 8);
            else if (wideName.ends_with(L".download"))
            {
                const auto suffix = wideName.rfind(L".png-");
                if (suffix != wideName.npos)
                {
                    const auto generation = std::wstring_view(wideName).substr(suffix + 5, wideName.size() - suffix - 14);
                    if (!generation.empty() && std::all_of(generation.begin(), generation.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
                        auxiliary = wideName.substr(0, suffix + 4);
                }
            }
            if (!AutomaticImageName(auxiliary)) auxiliary.clear();
            if (!automatic && !ImportedImageName(wideName) && auxiliary.empty()) continue;
            std::string name;
            name.reserve(wideName.size());
            for (wchar_t c : wideName) name.push_back(static_cast<char>(c));
            const auto bytes = it->file_size(ec);
            if (ec) break;
            if (automatic) total += bytes;
            std::string source;
            for (wchar_t c : auxiliary) source.push_back(static_cast<char>(c)); // Validated ASCII cache name.
            candidates.push_back({it->path(), bytes,
                touched.contains(name) ? touched.at(name) : it->last_write_time(ec), automatic,
                std::move(source)});
        }
        if (ec) return; // An incomplete directory read is not deletion evidence.
        std::unordered_set<std::string> owned = pinned;
        for (const auto& file : candidates)
        {
            const auto name = file.path.filename().string();
            if (std::any_of(prefixes.begin(), prefixes.end(), [&](const auto& prefix) { return name.starts_with(prefix); }))
                owned.insert(name);
        }
        // Preview names encode the source name and its write stamp. Preserve all
        // sizes of a live source, and discard previews of retired generations.
        std::vector<std::string> previewPrefixes;
        for (const auto& name : owned)
        {
            if (name.starts_with("preview-") || name.empty()) continue;
            const auto stamp = std::filesystem::last_write_time(directory / Wide(name), ec);
            if (!ec) previewPrefixes.push_back("preview-" + Hash(Wide(name) + std::to_wstring(stamp.time_since_epoch().count())) + "-");
            ec.clear();
        }
        std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) { return a.touched < b.touched; });
        for (const auto& file : candidates)
        {
            const auto name = file.path.filename().string();
            const bool live = owned.contains(name) || (!file.source.empty() &&
                (owned.contains(file.source) || std::any_of(prefixes.begin(), prefixes.end(), [&](const auto& prefix) { return file.source.starts_with(prefix); }))) ||
                std::any_of(previewPrefixes.begin(), previewPrefixes.end(),
                [&](const auto& prefix) { return name.starts_with(prefix); });
            // Lua widgets and desktop icons share these covers. The desktop
            // ownership snapshot cannot tell whether a widget still uses one.
            const bool sharedCover = file.automatic &&
                (name.starts_with("steamgriddb-grid-") || name.starts_with("steam-") || name.starts_with("epic-"));
            const bool orphan = collectOrphans && !sharedCover;
            const bool overBudget = file.automatic && total > limits.automaticDiskBytes;
            if (live || (!orphan && !overBudget)) continue;
            // Recheck immediately before deletion: an instance may have begun
            // using this source while the unlocked directory scan was running.
            std::lock_guard lock(mutex);
            if (stopped || revision != referencesRevision) return;
            const auto currentPinned = PinnedReferencesLocked();
            if (currentPinned.contains(name) || (!file.source.empty() && currentPinned.contains(file.source))) continue;
            const auto attributes = GetFileAttributesW(file.path.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) continue;
            if (std::filesystem::remove(file.path, ec)) { if (file.automatic) total -= file.bytes; lastUse.erase(name); }
            ec.clear();
        }
    }

    bool StoreLocked(std::shared_ptr<LargeIconAsset>& asset, const std::string& key, bool reusable)
    {
        if (!asset) return false;
        const bool known = std::any_of(allocations.begin(), allocations.end(), [&](const auto& weak) { return weak.lock() == asset; });
        const auto bytes = [&] {
            std::erase_if(allocations, [](const auto& allocation) { return allocation.expired(); });
            std::uint64_t size = 0;
            for (const auto& allocation : allocations) if (const auto live = allocation.lock())
                size += std::uint64_t(live->width) * live->height * 4;
            return size;
        };
        const auto incoming = known ? 0 : std::uint64_t(asset->width) * asset->height * 4;
        while (bytes() + incoming > limits.decodedBytes)
        {
            auto oldest = cache.end();
            for (auto it = cache.begin(); it != cache.end(); ++it)
                if (it->second.asset.use_count() == 1 && (oldest == cache.end() || it->second.touched < oldest->second.touched)) oldest = it;
            if (oldest == cache.end()) break;
            cache.erase(oldest);
        }
        if (bytes() + incoming > limits.decodedBytes) { asset.reset(); return false; }
        if (!known) allocations.push_back(asset);
        const auto now = std::filesystem::file_time_type::clock::now();
        if (!asset->reference.starts_with("steamgriddb-thumb-")) lastUse[asset->reference] = now;
        if (!asset->previewReference.empty()) lastUse[asset->previewReference] = now;
        if (reusable) cache[key] = {asset, ++clock};
        return true;
    }

    std::string Reference(const LargeIconAssetRequest& r) const
    {
        if (!r.importPath.empty()) return r.reference;
        if (IsSteamGridDbArtwork(r))
        {
            auto name = r.reference;
            name[name.find('/')] = '-';
            return "steamgriddb-" + name + ".png";
        }
        if (r.content == 1 && IsManagedLargeIconImage(r.reference) && !r.reference.empty()) return r.reference;
        if (r.content == kLargeIconSteamCover && r.appId) return "steam-" + std::to_string(r.appId) + (r.portrait ? "-portrait-" : "-landscape-") + r.language + ".png";
        if (r.content == kLargeIconEpicCover)
        {
            const auto prefix = EpicSourcePrefix(r.epicGameKey);
            if (!prefix.empty()) return prefix + (r.portrait ? "portrait.png" : "landscape.png");
        }
        // Request is called by the desktop paint path. Only inspect the Shell
        // model here; disk access belongs to the workers. The icon index also
        // changes when a Shell association changes without touching the file.
        return RawSourcePrefix(r) + std::to_string(r.pixels) + ".png";
    }
    std::string CacheKey(const LargeIconAssetRequest& request) const
    {
        return Reference(request) + ":" + std::to_string(request.pixels) + (request.localOnly ? ":local" : ":online");
    }
    std::shared_ptr<LargeIconAsset> DecodeDownloadedCover(const LargeIconAssetRequest& r, std::string_view bytes,
        const std::string& reference, const char* source, std::string& error)
    {
        const auto temporary = directory / Wide(reference + "-" + std::to_string(r.generation) + ".download");
        if (!atomic_file::WriteAll(temporary, bytes))
        {
            error = "largeIcon.saveFailed";
            return {};
        }
        auto asset = Decode(temporary, r.pixels, directory / Wide(reference), reference, source);
        std::error_code ec;
        std::filesystem::remove(temporary, ec);
        return asset;
    }

    std::shared_ptr<LargeIconAsset> LoadSteamGridDb(const LargeIconAssetRequest& r,
        std::stop_token stop, const std::string& reference, std::string& error)
    {
        const bool thumbnail = r.reference.starts_with("thumb/");
        const auto output = directory / Wide(reference);
        const int edge = std::clamp(r.pixels, 64, 2048);
        icon_image::Image decoded;
        std::string decodeError;
        if (!thumbnail && !r.refresh && icon_image::Decode(output, edge, decoded, decodeError))
            if (auto cached = MakeAsset(decoded, reference, "cache")) return cached;

        http_stream::Options options;
        options.url = std::wstring(steamgriddb::ArtworkOrigin) + Wide(r.reference);
        options.maximumResponseBytes = maxFile;
        options.totalTimeoutMs = 15000;
        options.publicHttpsOnly = true;
        options.maxRedirects = 0;
        std::string bytes;
        const auto response = http_stream::StreamHttpGet(options, stop,
            [](const auto& head) { return head.status == 200; },
            [&](auto chunk) {
                bytes.append(reinterpret_cast<const char*>(chunk.data()), chunk.size());
                return true;
            });
        if (response.responseAccepted && response.error.empty() && !stop.stop_requested() &&
            icon_image::DecodeBytes(bytes, edge, decoded, decodeError))
        {
            if (auto asset = MakeAsset(decoded, reference, "steamgriddb"); asset && !stop.stop_requested())
            {
                if (thumbnail || atomic_file::WriteAll(output, bytes)) return asset;
                error = "largeIcon.saveFailed";
                return {};
            }
        }
        error = "largeIcon.unavailable";
        return {};
    }

    std::shared_ptr<LargeIconAsset> LoadEpic(const LargeIconAssetRequest& r, std::stop_token stop,
        const std::string& reference, std::string& error)
    {
        if (!shortcut_application_rules::ValidEpicGameKey(r.epicGameKey)) { error = "largeIcon.unavailable"; return {}; }
        const auto localReference = reference.substr(0, reference.size() - 4) + "-local.png";
        const auto localPath = directory / Wide(localReference);
        if (r.localOnly && !r.refresh)
            if (auto cached = Decode(localPath, r.pixels, {}, localReference, "epic-local")) return cached;

        const auto url = large_icon_epic::CoverUrl(r.epicGameKey, r.portrait, stop);
        if (stop.stop_requested()) return {};
        const auto failure = directory / Wide(reference + ".failure");
        std::int64_t retryAt = 0;
        if (!r.localOnly && !url.empty())
        {
            if (std::ifstream record(failure); record) record >> retryAt;
            if (r.refresh || Now() >= retryAt)
            {
                std::vector<std::byte> bytes;
                const auto status = Download(url, stop, bytes, maxFile, true);
                if (stop.stop_requested()) return {};
                if (status == 200 && !bytes.empty())
                {
                    const std::string_view image(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                    if (auto asset = DecodeDownloadedCover(r, image, reference, "epic-online", error))
                    {
                        std::error_code ec;
                        std::filesystem::remove(failure, ec);
                        return asset;
                    }
                }
                std::ofstream record(failure, std::ios::trunc);
                record << Now() + (status == 404 ? 86400 : 120);
            }
        }
        if (r.refresh)
            if (auto old = Decode(directory / Wide(reference), r.pixels, {}, reference, "cache")) return old;
        if (!r.refresh)
            if (auto local = Decode(localPath, r.pixels, {}, localReference, "epic-local")) return local;
        for (const auto& image : large_icon_epic::CachedCovers(url, stop))
        {
            if (stop.stop_requested()) return {};
            if (auto asset = DecodeDownloadedCover(r, image, localReference, "epic-local", error)) return asset;
        }
        if (r.refresh)
            if (auto local = Decode(localPath, r.pixels, {}, localReference, "epic-local")) return local;

        if (error.empty()) error = "largeIcon.unavailable";
        return {};
    }

    std::shared_ptr<LargeIconAsset> Load(const LargeIconAssetRequest& r, std::stop_token stop, std::string& error)
    {
        const bool steamGridDbArtwork = IsSteamGridDbArtwork(r);
        if (!steamGridDbArtwork || !r.reference.starts_with("thumb/"))
        {
            std::error_code ec;
            std::filesystem::create_directories(directory, ec);
            if (ec) { error = "largeIcon.saveFailed"; return {}; }
        }
        const auto reference = Reference(r);
        std::lock_guard sourceLock(sourceMutexes[std::hash<std::string>{}(reference) % sourceMutexes.size()]);
        if (stop.stop_requested()) return {};
        if (steamGridDbArtwork) return LoadSteamGridDb(r, stop, reference, error);
        const auto output = directory / Wide(reference);
        if (r.content == 1 && IsIconAssetId(reference))
        {
            auto result = Decode(IconAssetPath(directory.parent_path() / L"icon-library", reference), r.pixels, {}, reference, "library", directory);
            if (!result) error = "largeIcon.unavailable";
            return result;
        }
        if (!r.refresh)
            if (auto cached = Decode(output, r.pixels, {}, reference,
                r.content == 0 ? "original" : "cache")) return cached;
        if (!r.importPath.empty())
        {
            auto result = Decode(r.importPath, r.pixels, output, reference, "local");
            if (!result) error = "largeIcon.invalid";
            return result;
        }
        if (r.content == 0)
        {
            auto original = RawIcon(r, output, reference);
            if (!original) error = "largeIcon.unavailable";
            return original;
        }
        if (r.content == 1) { error = "largeIcon.unavailable"; return {}; }
        if (r.content == kLargeIconEpicCover) return LoadEpic(r, stop, reference, error);
        if (r.appId)
        {
            for (const auto& local : LocalCovers(steamDirectory, r.appId, r.portrait, stop))
                if (auto asset = Decode(local, r.pixels, output, reference, "steam-local")) return asset;
            const auto failure = directory / Wide(reference + ".failure");
            std::int64_t retryAt = 0;
            std::ifstream record(failure); record >> retryAt; record.close();
            if (!r.localOnly && !stop.stop_requested() && (r.refresh || Now() >= retryAt))
            {
                int status = 0;
                for (const auto& language : {r.language, std::string("english")})
                {
                    std::vector<std::byte> bytes;
                    status = Download(large_icon_steam::MetadataUrl(r.appId, language), stop, bytes, 1024 * 1024);
                    JsonValue metadata;
                    std::string url;
                    if (status == 200 && ParseJson(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), metadata))
                        url = large_icon_steam::AssetUrl(metadata, r.appId, r.portrait);
                    if (!url.empty())
                    {
                        bytes.clear(); status = Download(url, stop, bytes, maxFile);
                        if (status == 200)
                        {
                            const auto temporary = directory / Wide(reference + "-" + std::to_string(r.generation) + ".download");
                            if (!atomic_file::WriteAll(temporary, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())))
                            { error = "largeIcon.saveFailed"; return {}; }
                            auto asset = Decode(temporary, r.pixels, output, reference, "steam-online");
                            std::error_code ec;
                            std::filesystem::remove(temporary, ec);
                            if (asset) { std::filesystem::remove(failure, ec); return asset; }
                        }
                    }
                    if (stop.stop_requested() || r.language == "english") break;
                }
                std::ofstream failed(failure, std::ios::trunc); failed << Now() + (status == 404 ? 86400 : 120);
            }
        }
        // This result is shared by AppID/artwork/language. Instance-specific
        // last-good images and original icons are resolved after fan-out.
        error = "largeIcon.unavailable";
        if (auto old = Decode(output, r.pixels, {}, reference, "cache")) return old;
        return {};
    }

    std::shared_ptr<LargeIconAsset> LoadFallback(LargeIconAssetRequest request, std::stop_token stop)
    {
        if (!IsLargeIconGameCover(request.content) || request.variant != 0 || !request.importPath.empty()) return {};
        if (request.content == kLargeIconEpicCover)
        {
            const auto prefix = EpicSourcePrefix(request.epicGameKey);
            const std::string_view saved(request.lastGood);
            const auto variant = !prefix.empty() && saved.starts_with(prefix) ? saved.substr(prefix.size()) : std::string_view{};
            if (variant != "portrait.png" && variant != "landscape.png" &&
                variant != "portrait-local.png" && variant != "landscape-local.png") request.lastGood.clear();
        }
        request.refresh = false;
        for (int content : {1, 0})
        {
            if (stop.stop_requested()) break;
            if (content == 1 && (!IsManagedLargeIconImage(request.lastGood) || request.lastGood.empty())) continue;
            if (content == 0 && request.parsingName.empty()) continue;
            request.content = content; request.reference = request.lastGood;
            if (content == 0) request.pixels = std::min(request.pixels, 256);
            const auto key = Reference(request) + ":" + std::to_string(request.pixels) + (request.localOnly ? ":local" : ":online");
            {
                std::lock_guard lock(mutex);
                if (stopped) break;
                if (auto found = cache.find(key); found != cache.end())
                { found->second.touched = ++clock; return found->second.asset; }
            }
            std::string error;
            if (auto asset = Load(request, stop, error))
            {
                std::lock_guard lock(mutex);
                if (!stopped && StoreLocked(asset, key, true)) return asset;
            }
        }
        return {};
    }
    void Run(std::stop_token stop)
    {
        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (!stop.stop_requested())
        {
            std::string key; LargeIconAssetRequest request; std::stop_token requestStop;
            {
                std::unique_lock lock(mutex);
                if (!condition.wait(lock, stop, [&] { return stopped || !queue.empty() || collectionRequested; }) || stopped) break;
                if (queue.empty())
                {
                    collectionRequested = false;
                    lock.unlock();
                    try { CollectDisk(); } catch (...) { /* Retry on the next ownership update. */ }
                    Notify();
                    continue;
                }
                key = std::move(queue.front()); queue.pop_front(); request = pending.at(key).request;
                requestStop = pending.at(key).cancellation.get_token();
            }
            std::string error;
            std::shared_ptr<LargeIconAsset> asset;
            std::vector<LargeIconAssetRequest> listeners;
            auto cacheKey = key;
            try
            {
                if (!requestStop.stop_requested())
                {
                    if (!IsGameArtworkItemLookup(request))
                        asset = Load(request, requestStop, error);
                    else if (ResolveGameArtworkItem(request))
                    {
                        cacheKey = CacheKey(request);
                        {
                            std::lock_guard lock(mutex);
                            if (const auto cached = cache.find(cacheKey); cached != cache.end())
                                asset = cached->second.asset;
                        }
                        if (!asset) asset = Load(request, requestStop, error);
                    }
                }
            }
            catch (...) { error = "largeIcon.unavailable"; }
            {
                std::lock_guard lock(mutex);
                if (stopped) break;
                // A user can switch back to a source while its previous job is
                // being cancelled. Restart that key for current listeners;
                // never attach them permanently to an already-stopped token.
                if (requestStop.stop_requested())
                {
                    auto& work = pending.at(key);
                    std::erase_if(work.listeners, [&](const auto& listener) {
                        const auto current = currentRequests.find(ListenerKey(listener));
                        return current == currentRequests.end() || current->second != listener.generation;
                    });
                    if (!work.listeners.empty())
                    {
                        work.request = work.listeners.back();
                        work.cancellation = std::stop_source{};
                        queue.push_back(key); condition.notify_one();
                        continue;
                    }
                }
                if (asset && !StoreLocked(asset, cacheKey, error.empty())) error = "largeIcon.unavailable";
                listeners = std::move(pending.at(key).listeners);
                pending.erase(key);
            }
            // Shared acquisition is complete. Resolve each instance's own
            // fallback outside the request mutex, then recheck its generation.
            for (auto& listener : listeners)
            {
                {
                    std::lock_guard lock(mutex);
                    const auto current = currentRequests.find(ListenerKey(listener));
                    if (stopped || current == currentRequests.end() || current->second != listener.generation) continue;
                }
                auto selected = asset;
                if (!selected && !stop.stop_requested())
                    try { selected = LoadFallback(listener, stop); }
                    catch (...) { /* Preserve the primary acquisition error. */ }
                {
                    std::lock_guard lock(mutex);
                    const auto current = currentRequests.find(ListenerKey(listener));
                    if (!stopped && current != currentRequests.end() && current->second == listener.generation)
                        completed.push_back({std::move(listener), std::move(selected), error});
                }
            }
            try { CollectDisk(); }
            catch (...) { /* Cache cleanup must not discard decoded content. */ }
            Notify();
        }
        if (SUCCEEDED(initialized)) CoUninitialize();
    }
};

LargeIconAssets::LargeIconAssets(std::filesystem::path directory, std::function<void()> ready,
    std::filesystem::path steamDirectory, LargeIconAssetLimits limits) : impl_(std::make_shared<Impl>())
{
    impl_->directory = std::move(directory); impl_->ready = std::move(ready);
    impl_->steamDirectory = std::move(steamDirectory);
    impl_->limits.decodedBytes = std::clamp<std::uint64_t>(limits.decodedBytes, 1, maxMemory);
    impl_->limits.automaticDiskBytes = std::clamp<std::uint64_t>(limits.automaticDiskBytes, 1, 512ull * 1024 * 1024);
    try
    {
        for (auto& cancellation : impl_->cancellation)
            std::thread([state = impl_, token = cancellation.get_token()] { state->Run(token); }).detach();
    }
    catch (...) { Stop(); throw; }
}
LargeIconAssets::~LargeIconAssets() { Stop(); }
void LargeIconAssets::Stop()
{
    {
        std::lock_guard lock(impl_->mutex); impl_->stopped = true;
        for (auto& [_, work] : impl_->pending) work.cancellation.request_stop();
        impl_->queue.clear();
        impl_->pending.clear();
        impl_->completed.clear();
        impl_->cache.clear();
    }
    for (auto& cancellation : impl_->cancellation) cancellation.request_stop();
    impl_->condition.notify_all();
    std::lock_guard lock(impl_->callbackMutex);
    impl_->ready = {};
}
void LargeIconAssets::Request(LargeIconAssetRequest request)
{
    if (!request.importPath.empty()) request.reference = "import-" + Hash(request.importPath.wstring() +
        std::to_wstring(Now()) + std::to_wstring(request.generation)) + ".png";
    bool notify = false;
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->stopped) return;
        impl_->currentRequests[Impl::ListenerKey(request)] = request.generation;
        // Resolve a mutable shortcut on the worker before using its platform cache key.
        const std::string key = IsGameArtworkItemLookup(request)
            ? "game-item:" + std::to_string(request.widgetArtworkTask) : impl_->CacheKey(request);
        auto cached = impl_->cache.find(key);
        if (!request.refresh && cached != impl_->cache.end())
        {
            cached->second.touched = ++impl_->clock;
            impl_->lastUse[cached->second.asset->reference] = impl_->lastUse[cached->second.asset->previewReference] = std::filesystem::file_time_type::clock::now();
            impl_->completed.push_back({std::move(request), cached->second.asset, {}}); notify = true;
        }
        else
        {
            const auto [it, inserted] = impl_->pending.try_emplace(key, Impl::Work{request, {}, {}});
            it->second.listeners.push_back(std::move(request));
            if (inserted) { impl_->queue.push_back(key); impl_->condition.notify_one(); }
        }
        for (auto& [_, work] : impl_->pending)
            if (std::none_of(work.listeners.begin(), work.listeners.end(), [&](const auto& listener) {
                const auto current = impl_->currentRequests.find(Impl::ListenerKey(listener));
                return current != impl_->currentRequests.end() && current->second == listener.generation;
            })) work.cancellation.request_stop();
    }
    if (notify) impl_->Notify();
}
std::vector<LargeIconAssetResult> LargeIconAssets::TakeCompleted()
{
    std::lock_guard lock(impl_->mutex);
    std::erase_if(impl_->completed, [&](const auto& result) {
        const auto current = impl_->currentRequests.find(Impl::ListenerKey(result.request));
        return current == impl_->currentRequests.end() || current->second != result.request.generation;
    });
    return std::exchange(impl_->completed, {});
}
void LargeIconAssets::Cancel(const std::wstring& itemKey)
{
    std::lock_guard lock(impl_->mutex);
    for (int variant = 0; variant <= 2; ++variant) impl_->currentRequests.erase(itemKey + L"\n" + std::to_wstring(variant));
    for (auto& [_, work] : impl_->pending)
        if (std::none_of(work.listeners.begin(), work.listeners.end(), [&](const auto& listener) {
            const auto it = impl_->currentRequests.find(Impl::ListenerKey(listener));
            return it != impl_->currentRequests.end() && it->second == listener.generation;
        })) work.cancellation.request_stop();
}
void LargeIconAssets::RetainReferences(std::vector<std::string> references)
{
    std::lock_guard lock(impl_->mutex);
    impl_->retained = {references.begin(), references.end()};
    ++impl_->referencesRevision;
}
void LargeIconAssets::RetainSources(std::vector<LargeIconAssetRequest> sources)
{
    std::lock_guard lock(impl_->mutex);
    if (impl_->stopped) return;
    impl_->sourcePrefixes.clear();
    for (const auto& source : sources)
    {
        if (!source.parsingName.empty()) impl_->sourcePrefixes.push_back(RawSourcePrefix(source));
        if (source.appId) impl_->sourcePrefixes.push_back("steam-" + std::to_string(source.appId) + "-");
        if (auto prefix = EpicSourcePrefix(source.epicGameKey); !prefix.empty())
            impl_->sourcePrefixes.push_back(std::move(prefix));
    }
    impl_->sourcesKnown = true;
    ++impl_->referencesRevision;
    impl_->collectionRequested = true;
    impl_->condition.notify_one();
}
}
