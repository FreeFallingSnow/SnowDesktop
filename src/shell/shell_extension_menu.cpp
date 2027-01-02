#include "shell_extension_menu.h"
#include "shell_extension_state_commands.h"
#include "shell_menu_read_projection.h"
#include "shell_explorer_command_state.h"
#include "shell_extension_source.h"
#include "shell_extension_diagnostics.h"
#include "shell_menu_registry_watch.h"
#include "shell_extension_menu_items.h"
#include "shell_extension_menu_cache.h"
#include "shell_extension_nvidia_compat.h"
#include "ui/menu/menu_label.h"
#include "ui/menu/native_menu_theme.h"
#include "settings/settings_process.h"
#include "settings/settings_ipc_typed.h"
#include "platform/operation_feedback.h"
#include "common/l10n.h"
#include "shell_context_menu_invoke.h"
#include "shell_context_menu_site.h"
#include "shell_native_menu_projection.h"
#include "shell_start_pin.h"
#include "shortcut_category_target.h"
#include "layout/item_location.h"
#include <algorithm>
#include <atomic>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <propkey.h>
#include <set>
#include <shlwapi.h>
#include <shobjidl.h>
#include <thread>
#include <utility>
#include <wrl/client.h>
#include <wrl/implements.h>

namespace snowdesktop::shell_extensions
{
using Microsoft::WRL::ComPtr;
namespace
{
constexpr size_t kMaximumEntries = 2048;
constexpr std::uint64_t kMenuSignatureSeed = 14695981039346656037ull;
std::atomic<unsigned> sessions{0};
std::atomic<unsigned> startPinSessions{0};
std::atomic<unsigned> builtinFileSessions{0};
std::atomic<unsigned> builtinArchiveSessions{0};
std::atomic<unsigned> openWithSessions{0};
std::atomic<unsigned> metadataSessions{0};
constexpr unsigned kMaximumMetadataSessions = 3;
constexpr ULONGLONG kWorkerLifetimeMs = 300000;
constexpr unsigned kMaximumWarmQueries = 8;

// Each STA owns its own pool. Reuse loaded extensions during a burst of
// right-clicks, then release the idle jobs and their IPC channels on that
// same thread. Checked-out sessions and command monitors never enter idle.
template<class Worker>
struct IdleWorkerTimer
{
    static constexpr UINT RetentionMs = 20000;
    UINT_PTR timer = 0;
    ULONGLONG due = 0;

    static IdleWorkerTimer& Current()
    {
        thread_local IdleWorkerTimer state;
        return state;
    }
    ~IdleWorkerTimer()
    {
        if (timer) KillTimer(nullptr, timer);
    }
    static void Parked() noexcept
    {
        auto& state = Current();
        state.due = GetTickCount64() + RetentionMs;
        // If the timer cannot be created the child's lifetime still bounds it.
        if (!state.timer) state.timer = SetTimer(nullptr, 0, RetentionMs, Expire);
    }
    static void CALLBACK Expire(HWND, UINT, UINT_PTR id, DWORD) noexcept
    {
        auto& state = Current();
        if (id != state.timer) return;
        KillTimer(nullptr, id);
        state.timer = 0;
        const auto now = GetTickCount64();
        if (now < state.due)
        {
            state.timer = SetTimer(nullptr, 0, static_cast<UINT>(state.due - now), Expire);
            return;
        }
        // Detach before disconnecting. Closing a channel may pump messages.
        decltype(Worker::idle) retired;
        retired.swap(Worker::idle);
    }
};

// Management keeps lighter root metadata, while retained vendor callbacks are
// still bounded by both this query count and the same five-minute lifetime.
constexpr unsigned kMaximumMetadataQueries = 32;
constexpr auto CompressToRegistry = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\CommandStore\\shell\\Windows.CompressTo";
constexpr auto ExtractRegistry = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\CommandStore\\shell\\Windows.CompressedFile.extract";
constexpr std::array<std::wstring_view, 11> AdditionalArchiveExtensions{
    L".7z", L".rar", L".tar", L".gz", L".tgz", L".bz2", L".tbz2", L".xz", L".txz", L".zst", L".tzst"};
constexpr auto ZipExtractClass = L"{b8cdcb65-b1bf-4b42-9428-1dfdb7ee92af}";
constexpr auto ArchiveExtractClass = L"{ee07cef5-3441-4cfb-870a-4002c724783a}";
enum class ArchiveCompression { Zip, SevenZip, Tar, TarGzip, TarBzip2, TarXz, TarZstd, Options };

std::optional<ArchiveCompression> ArchiveCompressionForVerb(std::string_view verb)
{
    const auto key = StateCommandLower(verb);
    if (key == CompressZipCommand) return ArchiveCompression::Zip;
    if (key == Compress7zCommand) return ArchiveCompression::SevenZip;
    if (key == CompressTarCommand) return ArchiveCompression::Tar;
    if (key == CompressOptionsCommand) return ArchiveCompression::Options;
    return std::nullopt;
}

void CompressArchiveFromMenu(std::vector<std::wstring> paths, ArchiveCompression format, HWND owner);

unsigned MaximumWorkerQueries(const Request& request)
{
    return request.rootMetadataOnly ? kMaximumMetadataQueries : kMaximumWarmQueries;
}
Request ShellMenuRequest(const Request& source)
{
    auto request = source;
    // Win32 file APIs accept '/', but Shell parsing names require Windows
    // separators. Preserve the original objects and shortcut targets.
    for (auto& path : request.paths) std::replace(path.begin(), path.end(), L'/', L'\\');
    return request;
}
using RegistryWatch = detail::MenuRegistryMonitor;
struct RegistryNotifications
{
    std::mutex mutex;
    std::uint64_t revision = 1;
    std::vector<std::unique_ptr<RegistryWatch>> watches;
    std::vector<HANDLE> subscribers;
    RegistryNotifications()
    {
        // Explorer's browse state is per-user. The machine Classes tree
        // needs one recursive watch, including arbitrary ProgIDs.
        for (auto root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE})
            for (auto path : {L"Software\\Classes",
                              L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\nvcplui.exe",
                              L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions",
                              L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer"})
                watches.push_back(std::make_unique<RegistryWatch>(root, path, static_cast<unsigned>(watches.size()),
                    root == HKEY_CURRENT_USER && lstrcmpiW(path, L"Software\\Classes") == 0));
        watches.push_back(std::make_unique<RegistryWatch>(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 8));
        watches.push_back(std::make_unique<RegistryWatch>(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts", 9));
    }
    // Caller holds mutex. Keep existing consumers' edges while establishing
    // a current baseline for a new consumer; older events are not its changes.
    std::uint64_t Poll()
    {
        bool signalled = false;
        for (auto &watch : watches) signalled |= watch->Changed();
        if (signalled)
        {
            ++revision;
            for (auto subscriber : subscribers) SetEvent(subscriber);
        }
        return revision;
    }
};
std::shared_ptr<RegistryNotifications> SharedRegistryNotifications()
{
    // Subscribe once per process, rather than opening every class root for
    // each STA/service. TLS caches retain independent invalidation generations.
    static auto notifications = std::make_shared<RegistryNotifications>();
    return notifications;
}
struct CacheState
{
    std::uint64_t generation = 1, seen = 0;
    bool dirty = false;
    std::wstring epoch = SharedMenuCache().Epoch();
    std::shared_ptr<RegistryNotifications> notifications = SharedRegistryNotifications();
    HANDLE changed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CacheState()
    {
        std::lock_guard lock(notifications->mutex);
        seen = notifications->Poll();
        if (changed) notifications->subscribers.push_back(changed);
    }
    ~CacheState()
    {
        std::lock_guard lock(notifications->mutex);
        std::erase(notifications->subscribers, changed);
        if (changed) CloseHandle(changed);
    }
    std::uint64_t Poll()
    {
        std::lock_guard lock(notifications->mutex);
        // The per-subscriber event preserves changes consumed by a sibling
        // between this Poll and its following wait.
        dirty |= seen != notifications->Poll();
        seen = notifications->revision;
        if (changed) ResetEvent(changed);
        return generation;
    }
};
CacheState &Caches()
{
    thread_local CacheState state;
    return state;
}
std::string Utf8(const std::wstring &s)
{
    if (s.empty())
        return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string result(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), result.data(), n, nullptr, nullptr);
    return result;
}
std::wstring Wide(const std::string &s)
{
    if (s.empty())
        return {};
    const int size =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring result(size, 0);
    if (size)
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), result.data(), size);
    return result;
}
std::wstring Lower(std::wstring text)
{
    for (auto &c : text)
        c = towlower(c);
    return text;
}
bool OwnedVerb(std::wstring verb)
{
    verb = Lower(std::move(verb));
    return verb == L"open" || verb == L"explore" || verb == L"opennewwindow" || verb == L"cut" || verb == L"copy" ||
           verb == L"paste" || verb == L"pastelink" || verb == L"delete" || verb == L"rename" ||
           verb == L"properties" || verb == L"runas" || verb == L"copyaspath" || verb == L"opencontaining" ||
           verb == L"view" || verb == L"arrange" || verb == L"refresh" || verb == L"new" || verb == L"newfolder";
}
void PrepareSample(Request &request, std::filesystem::path &ownedDirectory)
{
    if (!request.catalogueOnly || !request.paths.empty())
        return;
    if (request.context == Context::Desktop)
    {
        PWSTR desktop = nullptr;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)))
            throw settings_ipc::ProtocolError("desktop unavailable");
        request.paths = {desktop};
        CoTaskMemFree(desktop);
        request.background = true;
        return;
    }
    GUID id{};
    if (FAILED(CoCreateGuid(&id)))
        throw settings_ipc::ProtocolError("sample identifier unavailable");
    wchar_t guid[40]{};
    StringFromGUID2(id, guid, 40);
    auto directory = std::filesystem::temp_directory_path() / (std::wstring(L"SnowDesktop-MenuPreview-") + guid);
    if (!std::filesystem::create_directory(directory))
        throw settings_ipc::ProtocolError("sample directory unavailable");
    ownedDirectory = directory; // Only this newly-created directory is owned.
    request.background = request.context == Context::FolderBackground;
    if (request.context == Context::File || request.context == Context::Automatic)
    {
        const auto file = directory / L"Sample.txt";
        HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            throw settings_ipc::ProtocolError("sample file unavailable");
        CloseHandle(handle);
        request.paths = {file.wstring()};
    }
    else
        request.paths = {directory.wstring()};
}
void IdentifyEntries(std::vector<Entry> &entries)
{
    std::map<std::string, unsigned> counts;
    for (const auto &entry : entries)
        if (!entry.key.empty())
            ++counts[Utf8(Lower(Wide(entry.key)))];
    for (auto &entry : entries)
    {
        if (entry.separator)
            continue;
        const auto verb = Utf8(Lower(Wide(entry.key)));
        if (!verb.empty() && counts[verb] == 1)
            entry.provider = "verb:" + verb;
        else if (entry.provider.empty())
        {
            // Prefer canonical verbs; unidentified commands use their visible
            // label and submenu verb signature, scoped to the selected context.
            std::set<std::string> verbs;
            std::function<void(const std::vector<Entry> &)> collect = [&](const auto &items) {
                for (const auto &item : items)
                {
                    if (!item.key.empty())
                        verbs.insert(Utf8(Lower(Wide(item.key))));
                    collect(item.children);
                }
            };
            collect(entry.children);
            std::uint64_t signature = kMenuSignatureSeed;
            for (const auto &key : verbs)
            {
                for (unsigned char c : key)
                {
                    signature ^= c;
                    signature *= 1099511628211ull;
                }
                signature *= 1099511628211ull;
            }
            entry.provider = "menu:" + Utf8(Lower(entry.label)) + ":" + std::to_string(signature);
        }
    }
}
struct Pidl
{
    PIDLIST_ABSOLUTE value = nullptr;
    ~Pidl()
    {
        CoTaskMemFree(value);
    }
};
constexpr auto HomeUnpinClass = L"{ee20eeba-df64-4a4e-b7bb-2d1c6b2dfcc1}";

struct PinnedHomeSelection
{
    ComPtr<IShellItemArray> items;
    bool folders = false;
};

PinnedHomeSelection FindPinnedHomeSelection(const std::vector<std::unique_ptr<Pidl>>& ids)
{
    if (ids.empty()) return {};
    PinnedHomeSelection result;
    std::vector<ComPtr<IShellItem>> remaining;
    remaining.reserve(ids.size());
    for (const auto& id : ids)
    {
        ComPtr<IShellItem> item;
        SFGAOF attributes = 0;
        if (FAILED(SHCreateItemFromIDList(id->value, IID_PPV_ARGS(&item))) ||
            FAILED(item->GetAttributes(SFGAO_FOLDER | SFGAO_LINK, &attributes))) return {};
        bool folder = (attributes & SFGAO_FOLDER) != 0;
        if (attributes & SFGAO_LINK)
        {
            // Quick Access pins a folder link's target, including virtual libraries.
            // Favorites retains the identity of a shortcut to a file.
            ComPtr<IShellItem> target;
            SFGAOF targetAttributes = 0;
            if (SUCCEEDED(item->BindToHandler(nullptr, BHID_LinkTargetItem, IID_PPV_ARGS(&target))) && target &&
                SUCCEEDED(target->GetAttributes(SFGAO_FOLDER, &targetAttributes)) && (targetAttributes & SFGAO_FOLDER))
            {
                item = std::move(target);
                folder = true;
            }
        }
        if (!remaining.empty() && result.folders != folder) return {};
        result.folders = folder;
        remaining.push_back(std::move(item));
    }

    Pidl home;
    ComPtr<IShellFolder> folder;
    ComPtr<IEnumIDList> items;
    if (FAILED(SHParseDisplayName(L"shell:::{679f85cb-0220-4080-b29b-5540cc05aab6}",
            nullptr, &home.value, 0, nullptr)) ||
        FAILED(SHBindToObject(nullptr, home.value, nullptr, IID_PPV_ARGS(&folder))) ||
        FAILED(folder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &items)) || !items)
        return {};

    std::vector<std::unique_ptr<Pidl>> pinned;
    std::vector<PCIDLIST_ABSOLUTE> pinnedIds;
    for (unsigned index = 0; index < kMaximumEntries; ++index)
    {
        Pidl relative;
        if (items->Next(1, &relative.value, nullptr) != S_OK) break;
        auto absolute = std::make_unique<Pidl>();
        absolute->value = ILCombine(home.value, relative.value);
        if (!absolute->value) continue;
        ComPtr<IShellItem2> item;
        BOOL isPinned = FALSE;
        if (FAILED(SHCreateItemFromIDList(absolute->value, IID_PPV_ARGS(&item))) ||
            FAILED(item->GetBool(PKEY_Home_IsPinned, &isPinned)) || !isPinned) continue;
        if (std::erase_if(remaining, [&](const auto& selected) {
                int order = 1;
                return SUCCEEDED(selected->Compare(item.Get(),
                    SICHINT_CANONICAL | SICHINT_TEST_FILESYSPATH_IF_NOT_EQUAL, &order)) && order == 0;
            }) != 0)
        {
            pinnedIds.push_back(absolute->value);
            pinned.push_back(std::move(absolute));
            if (remaining.empty())
            {
                if (FAILED(SHCreateShellItemArrayFromIDLists(static_cast<UINT>(pinnedIds.size()),
                        pinnedIds.data(), &result.items))) return {};
                return result;
            }
        }
    }
    return {};
}

std::wstring RegistryString(const std::wstring &key, const wchar_t *name = nullptr, HKEY root = HKEY_CLASSES_ROOT)
{
    wchar_t value[32768]{};
    DWORD bytes = sizeof(value);
    DWORD type = 0;
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND,
                     &type, value, &bytes) != ERROR_SUCCESS)
        return {};
    if (type == REG_EXPAND_SZ)
    {
        wchar_t expanded[32768]{};
        const auto count = ExpandEnvironmentStringsW(value, expanded, static_cast<DWORD>(std::size(expanded)));
        if (!count || count > std::size(expanded)) return {};
        return expanded;
    }
    return value;
}

std::wstring ArchiveTarExecutable()
{
    wchar_t directory[MAX_PATH]{};
    const UINT size = GetSystemDirectoryW(directory, static_cast<UINT>(std::size(directory)));
    if (!size || size >= std::size(directory)) return {};
    const auto executable = std::filesystem::path(directory) / L"tar.exe";
    const auto attributes = GetFileAttributesW(executable.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)
        ? executable.wstring() : std::wstring{};
}

std::wstring RegisteredCompressToHandler()
{
    auto handler = RegistryString(CompressToRegistry, L"ExplorerCommandHandler", HKEY_LOCAL_MACHINE);
    if (StateCommandLower(Utf8(handler)) != CompressToCommand || !HandlerEnabled(handler) ||
        ArchiveTarExecutable().empty()) return {};
    return handler;
}
bool HasArchiveExtractRegistration(std::wstring_view extension)
{
    if (extension == L".zip") return HandlerEnabled(ZipExtractClass);
    return std::ranges::find(AdditionalArchiveExtensions, extension) != AdditionalArchiveExtensions.end() &&
        HandlerEnabled(ArchiveExtractClass) &&
        !RegistryString(ExtractRegistry, L"ExplorerCommandHandler", HKEY_LOCAL_MACHINE).empty();
}
std::set<std::wstring> MenuProviderClasses(const Request& request)
{
    if (request.startPinOnly) return {};
    if (!request.sourceClsid.empty())
        return HandlerEnabled(request.sourceClsid) && (request.sourceKey.empty() || SourceRegistered(request.sourceClsid, request.sourceKey))
            ? std::set<std::wstring>{request.sourceClsid} : std::set<std::wstring>{};
    std::set<std::wstring> roots, classes;
    if (request.background || request.context == Context::Desktop)
    {
        roots.insert(L"Directory\\Background");
        if (request.context == Context::Desktop) roots.insert(L"DesktopBackground");
    }
    else for (const auto& path : request.paths)
    {
        roots.insert(L"*"); roots.insert(L"AllFilesystemObjects");
        const auto attributes = GetFileAttributesW(path.c_str());
        const std::wstring extension = Lower(PathFindExtensionW(path.c_str()));
        // Shell delegates folder shortcuts to their target's folder handlers.
        if ((attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) || extension == L".lnk")
        { roots.insert(L"Directory"); roots.insert(L"Folder"); }
        if (extension.empty()) continue;
        roots.insert(extension); roots.insert(L"SystemFileAssociations\\" + extension);
        const auto addType = [&](const std::wstring& type) {
            if (type.empty()) return;
            roots.insert(type);
            if (const auto current = RegistryString(type + L"\\CurVer"); !current.empty()) roots.insert(current);
        };
        addType(RegistryString(extension));
        addType(RegistryString(L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\" +
            extension + L"\\UserChoice", L"ProgId", HKEY_CURRENT_USER));
        if (const auto perceived = RegistryString(extension, L"PerceivedType"); !perceived.empty())
            roots.insert(L"SystemFileAssociations\\" + perceived);
    }
    for (const auto& root : roots)
    {
        const auto keyPath = root + L"\\shellex\\ContextMenuHandlers";
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CLASSES_ROOT, keyPath.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
        for (DWORD index = 0; index < 512; ++index)
        {
            wchar_t name[256]{}; DWORD length = static_cast<DWORD>(std::size(name));
            if (RegEnumKeyExW(key, index, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            auto clsid = RegistryString(keyPath + L"\\" + name);
            if (clsid.empty()) clsid = name;
            CLSID parsed{};
            if (SUCCEEDED(CLSIDFromString(clsid.c_str(), &parsed)) && HandlerEnabled(clsid)) classes.insert(Lower(clsid));
        }
        RegCloseKey(key);
    }
    return classes;
}
// Load class factories without the query STA's Shell window hooks. Some vendor
// DllMain implementations create windows; first loading them inside QCM can
// re-enter Shell under loader lock. This never queries a menu or a dummy item.
// Retain factories on their own apartment until the bounded helper exits.
class MenuProviderLoader
{
    HANDLE work_ = nullptr, finished_ = nullptr;
    std::thread thread_;
    std::mutex mutex_;
    std::set<std::wstring> requested_;
    bool stopping_ = false;
    void Run()
    {
        const HRESULT initialized = OleInitialize(nullptr);
        {
            std::map<std::wstring, ComPtr<IClassFactory>> factories;
            for (;;)
            {
                const auto ready = MsgWaitForMultipleObjectsEx(1, &work_, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if (ready == WAIT_OBJECT_0)
                {
                    std::set<std::wstring> requested;
                    { std::lock_guard lock(mutex_); if (stopping_) break; requested.swap(requested_); }
                    for (const auto& name : requested) if (!factories.contains(name))
                    {
                        ComPtr<IClassFactory> factory;
                        CLSID clsid{};
                        HRESULT result = FAILED(initialized) ? initialized : CLSIDFromString(name.c_str(), &clsid);
                        if (SUCCEEDED(result)) result = CoGetClassObject(clsid, CLSCTX_INPROC_SERVER, nullptr, IID_PPV_ARGS(&factory));
                        factories.emplace(name, std::move(factory));
                        MenuTrace("provider_load", SUCCEEDED(result) ? "loaded" : "unavailable");
                    }
                    SetEvent(finished_);
                }
                else if (ready == WAIT_OBJECT_0 + 1)
                {
                    MSG message{};
                    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                    { TranslateMessage(&message); DispatchMessageW(&message); }
                }
                else break;
            }
        }
        if (SUCCEEDED(initialized)) OleUninitialize();
    }
public:
    ~MenuProviderLoader()
    {
        { std::lock_guard lock(mutex_); stopping_ = true; }
        if (work_) SetEvent(work_);
        if (thread_.joinable()) thread_.join();
        if (work_) CloseHandle(work_);
        if (finished_) CloseHandle(finished_);
    }
    void Load(const Request& request, const std::vector<Registration>& packages = {})
    {
        auto classes = MenuProviderClasses(request);
        for (const auto& registration : packages)
            if (registration.systemEnabled && !registration.verbs.empty() && Applies(registration, request))
                classes.insert(Wide(registration.verbs.front()));
        if (classes.empty()) return;
        MenuTiming timing("provider_load.wait");
        if (!thread_.joinable())
        {
            work_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            finished_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!work_ || !finished_) throw settings_ipc::ProtocolError("provider loader unavailable");
            thread_ = std::thread([this] { Run(); });
        }
        ResetEvent(finished_);
        { std::lock_guard lock(mutex_); requested_ = std::move(classes); }
        SetEvent(work_);
        // All waits remain inside the supervised child query deadline.
        if (WaitForSingleObject(finished_, INFINITE) != WAIT_OBJECT_0)
            throw settings_ipc::ProtocolError("provider loader stopped");
        timing.Record("complete");
    }
};
struct Native
{
    std::vector<std::unique_ptr<Pidl>> selection;
    ComPtr<IContextMenu> context;
    ComPtr<IShellFolder> folder;
    ShellContextMenuSite site;
    HMENU menu = CreatePopupMenu();
    std::wstring directory;
    std::vector<std::wstring> paths;
    bool metadataOnly = false;
    bool shortcutObjects = false;
    ComPtr<IShellItem> nvidiaApplication;
    std::wstring nvidiaClass;
    NativeMenuProjection projection;
    ComPtr<IExplorerCommand> explorer;
    std::wstring explorerClass;
    ~Native()
    {
        if (menu)
            DestroyMenu(menu);
    }
};
struct Command
{
    Native *source = nullptr;
    UINT offset = 0;
    bool native = false;
    HMENU nativeMenu = nullptr;
    ComPtr<IExplorerCommand> explorer;
    ComPtr<IShellItemArray> selection;
    ComPtr<IExecuteCommand> homeUnpin;
};
struct Host
{
    HWND window = nullptr;
    MenuProviderLoader providers;
    std::vector<std::unique_ptr<Native>> menus;
    std::vector<std::unique_ptr<Native>> retiredMenus;
    unsigned ordinaryQueries = 0;
    std::map<UINT, Command> commands;
    UINT next = 1;
    Native *tracking = nullptr;
    Native *nativeRoot = nullptr;
    std::vector<Registration> nativePackages;
    std::vector<std::unique_ptr<RegistryWatch>> nativePackageWatches;
    ULONGLONG nativePackagesRead = 0;
    bool nativePopup = false;
    bool nativeLightTheme = true;
    bool invoked = false;
    size_t count = 0;
    StartPinExecutor startPin;
    struct RegisteredIcon { std::wstring name, friendlyName, module; };
    std::map<Context, std::vector<RegisteredIcon>> registeredIcons;
    struct ResourceIcon
    {
        WIN32_FILE_ATTRIBUTE_DATA stamp{};
        Entry image;
    };
    std::map<std::wstring, ResourceIcon> resourceIcons;
    std::function<void(const std::string &)> progress = [](const auto &) {};
    std::function<void(Reply)> rootPreview;
    static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        auto *self = reinterpret_cast<Host *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE)
        {
            self = static_cast<Host *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (self && self->tracking &&
            (msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM || msg == WM_MEASUREITEM || msg == WM_MENUCHAR))
        {
            ComPtr<IContextMenu3> c3;
            LRESULT result = 0;
            if (SUCCEEDED(self->tracking->context.As(&c3)) && SUCCEEDED(c3->HandleMenuMsg2(msg, wp, lp, &result)))
            {
                if (msg == WM_INITMENUPOPUP && !self->nativePopup)
                    self->DisableOwned(*self->tracking, reinterpret_cast<HMENU>(wp));
                return result;
            }
            ComPtr<IContextMenu2> c2;
            if (SUCCEEDED(self->tracking->context.As(&c2)) && SUCCEEDED(c2->HandleMenuMsg(msg, wp, lp)))
            {
                if (msg == WM_INITMENUPOPUP && !self->nativePopup)
                    self->DisableOwned(*self->tracking, reinterpret_cast<HMENU>(wp));
                return 0;
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    explicit Host(StartPinExecutor executor) : startPin(std::move(executor))
    {
        WNDCLASSW cls{};
        cls.lpfnWndProc = Proc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"SnowDesktopShellExtensionOwner";
        RegisterClassW(&cls);
        window = CreateWindowExW(WS_EX_TOOLWINDOW, cls.lpszClassName, L"SnowDesktop", WS_POPUP, 0, 0, 0, 0, nullptr,
                                 nullptr, cls.hInstance, this);
    }
    ~Host()
    {
        menus.clear();
        retiredMenus.clear();
        if (window)
            DestroyWindow(window);
    }
    std::wstring Verb(Native &source, UINT id)
    {
        if (id < 1 || id > 0x7fff)
            return {};
        wchar_t verb[1024]{};
        if (SUCCEEDED(source.context->GetCommandString(id - 1, GCS_VERBW, nullptr, reinterpret_cast<LPSTR>(verb),
                                                       std::size(verb))))
            return verb;
        char ansi[1024]{};
        if (FAILED(source.context->GetCommandString(id - 1, GCS_VERBA, nullptr, ansi, std::size(ansi))))
            return {};
        MultiByteToWideChar(CP_ACP, 0, ansi, -1, verb, std::size(verb));
        return verb;
    }
    void Bitmap(Entry &entry, HBITMAP bitmap)
    {
        // GDI handles can be sign-extended on 64-bit Windows. Only the
        // documented menu bitmap sentinels are special, not negative handles.
        if (!bitmap || bitmap == HBMMENU_CALLBACK || reinterpret_cast<UINT_PTR>(bitmap) <= 16)
            return;
        BITMAP info{};
        if (!GetObjectW(bitmap, sizeof(info), &info) || info.bmWidth <= 0 || info.bmHeight <= 0 || info.bmWidth > 128 ||
            info.bmHeight > 128)
            return;
        BITMAPINFO dib{};
        dib.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        dib.bmiHeader.biWidth = info.bmWidth;
        dib.bmiHeader.biHeight = -info.bmHeight;
        dib.bmiHeader.biPlanes = 1;
        dib.bmiHeader.biBitCount = 32;
        dib.bmiHeader.biCompression = BI_RGB;
        entry.pixels.resize(info.bmWidth * info.bmHeight * 4);
        HDC dc = GetDC(nullptr);
        const bool ok = GetDIBits(dc, bitmap, 0, info.bmHeight, entry.pixels.data(), &dib, DIB_RGB_COLORS) != 0;
        ReleaseDC(nullptr, dc);
        if (!ok)
        {
            entry.pixels.clear();
            return;
        }
        entry.width = info.bmWidth;
        entry.height = info.bmHeight;
        bool alpha = false;
        for (size_t i = 3; i < entry.pixels.size(); i += 4)
            alpha |= entry.pixels[i] != 0;
        if (!alpha)
            for (size_t i = 3; i < entry.pixels.size(); i += 4)
                entry.pixels[i] = 255;
    }
    bool MenuMessage(Native &source, UINT message, WPARAM wp, LPARAM lp)
    {
        ComPtr<IContextMenu3> c3;
        LRESULT result = 0;
        if (SUCCEEDED(source.context.As(&c3)))
            return SUCCEEDED(c3->HandleMenuMsg2(message, wp, lp, &result));
        ComPtr<IContextMenu2> c2;
        return SUCCEEDED(source.context.As(&c2)) && SUCCEEDED(c2->HandleMenuMsg(message, wp, lp));
    }
    void CallbackBitmap(Entry &entry, Native &source, HMENU menu, const MENUITEMINFOW &item)
    {
        if (item.hbmpItem != HBMMENU_CALLBACK && item.hbmpUnchecked != HBMMENU_CALLBACK &&
            item.hbmpChecked != HBMMENU_CALLBACK)
            return;
        MEASUREITEMSTRUCT measure{};
        measure.CtlType = ODT_MENU;
        measure.itemID = item.wID;
        measure.itemData = item.dwItemData;
        measure.itemWidth = GetSystemMetrics(SM_CXSMICON);
        measure.itemHeight = GetSystemMetrics(SM_CYSMICON);
        MenuMessage(source, WM_MEASUREITEM, 0, reinterpret_cast<LPARAM>(&measure));
        const int width = static_cast<int>(measure.itemWidth), height = static_cast<int>(measure.itemHeight);
        if (width <= 0 || height <= 0 || width > 128 || height > 128)
            return;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void *bits = nullptr;
        HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        HDC dc = CreateCompatibleDC(nullptr);
        if (!bitmap || !dc)
        {
            if (bitmap) DeleteObject(bitmap);
            if (dc) DeleteDC(dc);
            return;
        }
        const auto previous = SelectObject(dc, bitmap);
        const size_t size = static_cast<size_t>(width) * height * 4;
        std::vector<unsigned char> black(size);
        DRAWITEMSTRUCT draw{};
        draw.CtlType = ODT_MENU;
        draw.itemID = item.wID;
        draw.itemAction = ODA_DRAWENTIRE;
        draw.itemState = entry.enabled ? 0 : ODS_DISABLED;
        draw.hwndItem = reinterpret_cast<HWND>(menu);
        draw.hDC = dc;
        draw.rcItem = {0, 0, width, height};
        draw.itemData = item.dwItemData;
        // GDI callbacks may omit alpha. Rendering onto black and white recovers
        // premultiplied alpha without adding a black rectangle to light menus.
        memset(bits, 0, size);
        bool ok = MenuMessage(source, WM_DRAWITEM, 0, reinterpret_cast<LPARAM>(&draw));
        GdiFlush();
        memcpy(black.data(), bits, size);
        memset(bits, 255, size);
        ok &= MenuMessage(source, WM_DRAWITEM, 0, reinterpret_cast<LPARAM>(&draw));
        GdiFlush();
        bool visible = false;
        const auto white = static_cast<const unsigned char *>(bits);
        if (ok)
            for (size_t i = 0; i < size; i += 4)
            {
                int difference = 0;
                for (size_t c = 0; c < 3; ++c)
                    difference = std::max(difference, static_cast<int>(white[i + c]) - black[i + c]);
                black[i + 3] = static_cast<unsigned char>(255 - difference);
                visible |= black[i + 3] != 0;
            }
        SelectObject(dc, previous);
        DeleteDC(dc);
        DeleteObject(bitmap);
        if (ok && visible)
        {
            entry.width = width;
            entry.height = height;
            entry.pixels = std::move(black);
        }
    }
    const std::vector<RegisteredIcon> &RegisteredIcons(Context scope)
    {
        if (const auto found = registeredIcons.find(scope); found != registeredIcons.end()) return found->second;
        std::vector<RegisteredIcon> icons;
        std::vector<std::wstring> roots;
        if (scope == Context::File) roots = {L"*", L"AllFilesystemObjects"};
        else if (scope == Context::Folder) roots = {L"Directory", L"Folder", L"AllFilesystemObjects"};
        else if (scope == Context::FolderBackground) roots = {L"Directory\\Background"};
        else roots = {L"DesktopBackground", L"Directory\\Background"};
        for (const auto &root : roots)
        {
            const auto handlers = root + L"\\shellex\\ContextMenuHandlers";
            HKEY key = nullptr;
            if (RegOpenKeyExW(HKEY_CLASSES_ROOT, handlers.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
            for (DWORD index = 0; index < 512; ++index)
            {
                wchar_t name[256]{};
                DWORD length = static_cast<DWORD>(std::size(name));
                if (RegEnumKeyExW(key, index, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                auto clsid = RegistryString(handlers + L"\\" + name);
                if (clsid.empty()) clsid = name;
                const auto classKey = L"CLSID\\" + clsid;
                auto module = RegistryString(classKey + L"\\InprocServer32");
                if (module.size() >= 2 && module.front() == L'"' && module.back() == L'"')
                    module = module.substr(1, module.size() - 2);
                if (!module.empty()) icons.push_back({Lower(name), Lower(RegistryString(classKey)), std::move(module)});
            }
            RegCloseKey(key);
        }
        return registeredIcons.emplace(scope, std::move(icons)).first->second;
    }
    void RegisteredBitmap(Entry &entry, const Request &request)
    {
        if (!entry.pixels.empty() || entry.separator || entry.label.empty()) return;
        const auto label = Lower(entry.label);
        for (const auto &icon : RegisteredIcons(ResolveContext(request)))
        {
            // Metadata only, matched to an item the actual Shell already returned.
            if (label != icon.name && label != icon.friendlyName) continue;
            WIN32_FILE_ATTRIBUTE_DATA stamp{};
            if (!GetFileAttributesExW(icon.module.c_str(), GetFileExInfoStandard, &stamp)) continue;
            auto found = resourceIcons.find(icon.module);
            if (found == resourceIcons.end() ||
                CompareFileTime(&stamp.ftLastWriteTime, &found->second.stamp.ftLastWriteTime) != 0 ||
                stamp.nFileSizeHigh != found->second.stamp.nFileSizeHigh ||
                stamp.nFileSizeLow != found->second.stamp.nFileSizeLow)
            {
                ResourceIcon resource;
                resource.stamp = stamp;
                HMODULE module = LoadLibraryExW(icon.module.c_str(), nullptr,
                    LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
                if (!module) continue;
                struct Search { Host *host; Entry *entry; } search{this, &resource.image};
                EnumResourceNamesW(module, RT_BITMAP,
                    [](HMODULE source, LPCWSTR, LPWSTR name, LONG_PTR context) -> BOOL {
                        auto &search = *reinterpret_cast<Search *>(context);
                        HBITMAP bitmap = static_cast<HBITMAP>(LoadImageW(source, name, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION));
                        BITMAP info{};
                        if (bitmap && GetObjectW(bitmap, sizeof(info), &info) && info.bmWidth == info.bmHeight &&
                            info.bmWidth >= 8 && info.bmWidth <= 64)
                            search.host->Bitmap(*search.entry, bitmap);
                        if (bitmap) DeleteObject(bitmap);
                        return search.entry->pixels.empty();
                    }, reinterpret_cast<LONG_PTR>(&search));
                FreeLibrary(module);
                if (resourceIcons.size() >= 64) resourceIcons.clear();
                found = resourceIcons.insert_or_assign(icon.module, std::move(resource)).first;
            }
            entry.width = found->second.image.width;
            entry.height = found->second.image.height;
            entry.pixels = found->second.image.pixels;
            if (!entry.pixels.empty()) return;
        }
    }
    std::vector<Entry> ReadUnexpandedIdentity(Native &source, HMENU menu, int depth)
    {
        std::vector<Entry> entries;
        if (depth > 8 || InspectPopup(menu) == PopupContents::Deferred) return entries;
        for (int i = 0; i < GetMenuItemCount(menu) && count < kMaximumEntries; ++i)
        {
            MENUITEMINFOW item{sizeof(item)}; item.fMask = MIIM_ID | MIIM_SUBMENU;
            if (!GetMenuItemInfoW(menu, i, TRUE, &item)) continue;
            ++count;
            Entry entry; entry.key = Utf8(Verb(source, item.wID));
            if (item.hSubMenu) entry.children = ReadUnexpandedIdentity(source, item.hSubMenu, depth + 1);
            entries.push_back(std::move(entry));
        }
        return entries;
    }
    std::vector<Entry> Read(Native &source, HMENU menu, const std::string &provider, int depth = 0,
                            const std::wstring &title = L"root", const Request *request = nullptr,
                            const std::function<void(Entry&)>& prepareRootIcon = {}, bool openWithMenu = false)
    {
        std::vector<Entry> entries;
        std::vector<bool> omitted;
        struct Cascade { size_t entry; HMENU menu; UINT index; std::wstring verb; };
        std::vector<Cascade> cascades;
        const bool previewRoots = rootPreview && request && CanPreviewPopupRoots(*request, depth);
        const auto readCascade = [&](Entry &entry, HMENU child, UINT index, const std::wstring &verb) {
            // Without SYNCCASCADEMENU, even a readable popup may still need
            // its initialization message before it supplies the complete tree.
            // Send To retains the synchronous query path above this reader.
            if (request && (openWithMenu || !NeedsSynchronousCascades(*request)))
                MenuMessage(source, WM_INITMENUPOPUP, reinterpret_cast<WPARAM>(child), MAKELPARAM(index, FALSE));
            if (!openWithMenu && depth < 8 && InspectPopup(child) == PopupContents::Deferred)
            {
                progress("initialize deferred popup: " + Utf8(entry.label));
                auto *previous = tracking;
                tracking = &source;
                TryMaterializePopup(child, window, index, [&] {
                    if (source.shortcutObjects || source.site.HasView()) return false;
                    progress("prepare deferred popup view: " + Utf8(entry.label));
                    if (!source.site.Initialize(source.folder.Get(), window)) return false;
                    source.site.Attach(source.context.Get());
                    return true;
                }, PopupNeedsInitialView(verb));
                tracking = previous;
            }
            if (openWithMenu || !RequiresNativePopup(child))
                entry.children = Read(source, child, provider, depth + 1, entry.label, request, {}, openWithMenu);
            const bool placeholder = entry.children.empty() ||
                std::all_of(entry.children.begin(), entry.children.end(), [](const auto &e) {
                    return e.separator || (!e.token && e.children.empty());
                });
            if (placeholder)
            {
                entry.children.clear();
                if (openWithMenu) return;
                entry.native = true; entry.token = next++;
                commands[entry.token] = {&source, 0, true, child};
            }
        };
        if (depth > 8)
            return entries;
        if (depth == 0 && !(request && request->rootMetadataOnly))
        {
            progress("initialize root menu");
            MenuMessage(source, WM_INITMENUPOPUP, reinterpret_cast<WPARAM>(menu), 0);
        }
        // Already materialized cascades need no initialization. Placeholder
        // popups are prepared in this supervised helper's STA menu state;
        // unsupported owner-drawn popups retain their native menu session.
        progress("read popup: " + Utf8(title));
        for (int i = 0; i < GetMenuItemCount(menu) && count < kMaximumEntries; ++i)
        {
            ++count;
            wchar_t label[2048]{};
            MENUITEMINFOW item{sizeof(item)};
            item.fMask = MIIM_STRING | MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU | MIIM_BITMAP | MIIM_CHECKMARKS | MIIM_DATA;
            item.dwTypeData = label;
            item.cch = std::size(label);
            if (!GetMenuItemInfoW(menu, i, TRUE, &item))
                continue;
            Entry entry;
            entry.provider = provider;
            auto text = DecodeMenuLabel(label);
            entry.label = std::move(text.text);
            entry.accessKey = text.accessKey;
            entry.separator = (item.fType & MFT_SEPARATOR) != 0;
            entry.enabled = (item.fState & (MFS_DISABLED | MFS_GRAYED)) == 0;
            entry.checked = (item.fState & MFS_CHECKED) != 0;
            const auto verb = Verb(source, item.wID);
            entry.key = Utf8(verb);
            if (depth == 0 && request && openWithMenu != (lstrcmpiW(verb.c_str(), L"openas") == 0))
                continue;
            if (depth == 0 && request && !request->background && !request->startPinOnly && !openWithMenu)
            {
                const bool builtin = request->fileMenuScope != FileMenuScope::All;
                if (IsBuiltinFileVerb(entry.key) != builtin) continue;
                if (builtin)
                {
                    const auto key = StateCommandLower(entry.key);
                    if (key == CompressToCommand || key == "windows.compressto" ||
                        IsBuiltinFileExtractKey(key)) continue;
                }
            }
            if (depth == 0 && request && request->context == Context::Desktop &&
                IsBuiltinDesktopSettingVerb(entry.key))
                continue;
            if (OwnedVerb(verb) && IsRootMenuCommand(source.menu, item.wID))
                continue;
            const bool deferred = item.hSubMenu && InspectPopup(item.hSubMenu) == PopupContents::Deferred;
            if (depth == 0 && deferred)
                entry.provider = "menu:" + Utf8(Lower(entry.label)) + ":" + std::to_string(kMenuSignatureSeed);
            const bool skip = depth == 0 && request && !entry.separator &&
                !(item.fType & MFT_OWNERDRAW) && !entry.label.empty() &&
                !ReadMenuRootDetails(*request, entry.key.empty() ? "" : "verb:" + Utf8(Lower(Wide(entry.key))),
                                    "menu:" + Utf8(Lower(entry.label)) + ":");
            if (skip)
            {
                // Keep root/sibling identity and already-readable descendant
                // verbs for duplicate normalization, without invoking hidden
                // cascades, reading bitmap callbacks or loading icon resources.
                if (item.hSubMenu) entry.children = ReadUnexpandedIdentity(source, item.hSubMenu, depth + 1);
                omitted.push_back(true); entries.push_back(std::move(entry));
                MenuTrace("read_projection", "root_omitted");
                continue;
            }
            if (item.fType & MFT_OWNERDRAW || (!entry.separator && entry.label.empty()))
            {
                if (openWithMenu) continue;
                entry.native = true;
                entry.label = entry.label.empty() ? L"…" : entry.label;
                entry.token = next++;
                commands[entry.token] = {&source, 0, true, item.hSubMenu ? item.hSubMenu : menu};
            }
            else if (item.hSubMenu)
            {
                if (request && request->rootMetadataOnly && depth == 0)
                {
                    // Never initialize a cascade for a management switch.
                    // Already supplied verb IDs can preserve legacy identity;
                    // this passive walk never asks an extension to expand it.
                    entry.children = ReadUnexpandedIdentity(source, item.hSubMenu, depth + 1);
                    MenuTrace("management.metadata", "cascade_header");
                }
                else if (previewRoots) cascades.push_back({entries.size(), item.hSubMenu, static_cast<UINT>(i), verb});
                else readCascade(entry, item.hSubMenu, static_cast<UINT>(i), verb);
            }
            else if (item.wID >= 1 && item.wID <= 0x7fff)
            {
                entry.token = next++;
                commands[entry.token] = {&source, item.wID - 1, false};
            }
            const bool useBuiltinArtwork = depth == 0 && request && request->fileMenuScope == FileMenuScope::Builtin &&
                (StatePairForVerb(entry.key) || IsBuiltinFileExtractKey(StateCommandLower(entry.key)));
            if (!useBuiltinArtwork)
            {
                Bitmap(entry, item.hbmpItem);
                if (entry.pixels.empty())
                    Bitmap(entry, entry.checked && item.hbmpChecked ? item.hbmpChecked : item.hbmpUnchecked);
                if (entry.pixels.empty() && !(item.fType & MFT_OWNERDRAW))
                    CallbackBitmap(entry, source, menu, item);
            }
            // Fill resource-backed artwork before publishing root headers.
            // The same helper/cache serves previews and complete menus.
            if (depth == 0 && request && !request->startPinOnly && !openWithMenu &&
                request->fileMenuScope == FileMenuScope::All)
                RegisteredBitmap(entry, *request);
            if (depth == 0 && prepareRootIcon) prepareRootIcon(entry);
            omitted.push_back(false); entries.push_back(std::move(entry));
        }
        if (!cascades.empty())
        {
            auto roots = entries;
            for (auto &entry : roots) { entry.token = 0; if (!entry.separator) entry.enabled = false; }
            for (const auto &cascade : cascades)
            {
                auto &entry = roots[cascade.entry];
                entry.enabled = entries[cascade.entry].enabled;
                Entry loading; loading.label = L"…"; loading.enabled = false;
                entry.children = {std::move(loading)};
            }
            IdentifyEntries(roots);
            for (size_t i = roots.size(); i-- > 0;) if (omitted[i]) roots.erase(roots.begin() + static_cast<std::ptrdiff_t>(i));
            progress("root headers ready; prefetch all cascades");
            rootPreview(Reply{true, std::move(roots), {}});
            // Continue immediately on this same STA/session. Hovering never
            // starts Shell work and cannot be required for completion.
            for (const auto &cascade : cascades)
                readCascade(entries[cascade.entry], cascade.menu, cascade.index, cascade.verb);
        }
        // Duplicate or absent verbs cannot be persisted as individual commands.
        std::map<std::string, int> keys;
        std::function<void(const std::vector<Entry> &)> tally = [&](const auto &list) {
            for (const auto &e : list)
            {
                if (!e.key.empty())
                    ++keys[e.key];
                tally(e.children);
            }
        };
        tally(entries);
        std::function<void(std::vector<Entry> &)> clear = [&](auto &list) {
            for (auto &e : list)
            {
                if (keys[e.key] > 1)
                    e.key.clear();
                clear(e.children);
            }
        };
        clear(entries);
        if (depth == 0 && request && request->visibleMenuProviders)
        {
            // Normalize against all root headers before removing hidden rows;
            // filtering must not turn duplicate root verbs into unique IDs.
            IdentifyEntries(entries);
            for (size_t i = entries.size(); i-- > 0;)
                if (omitted[i]) entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(i));
        }
        return entries;
    }
    void ReleaseMenu()
    {
        progress("release previous menu");
        commands.clear();
        menus.clear();
        nativeRoot = nullptr;
        next = 1;
        count = 0;
        invoked = false;
    }
    void AppendHomeUnpin(Native& source, Reply& reply)
    {
        if (!HandlerEnabled(HomeUnpinClass)) return;
        auto pinned = FindPinnedHomeSelection(source.selection);
        if (!pinned.items) return;

        // Only items shown as pinned by Home can use the reverse command.
        CLSID clsid{};
        Command action;
        ComPtr<IObjectWithSelection> target;
        if (FAILED(CLSIDFromString(HomeUnpinClass, &clsid)) ||
            FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&action.homeUnpin))) ||
            FAILED(action.homeUnpin.As(&target)) || FAILED(target->SetSelection(pinned.items.Get()))) return;

        const auto* pair = StatePairForVerb(pinned.folders ? "pintohome" : "pintohomefile");
        std::erase_if(reply.entries, [pair](const Entry& entry) { return StatePairForVerb(entry.key) == pair; });
        Entry entry;
        entry.key = pair->reverse;
        entry.token = next++;
        action.source = &source;
        commands.emplace(entry.token, std::move(action));
        reply.entries.push_back(std::move(entry));
        ++count;
    }
    void AppendExplorerCommands(const Request& request, IShellFolder* folder,
        std::vector<PCIDLIST_ABSOLUTE>& ids, const std::vector<Registration>& packages, Reply& reply,
        const std::vector<PCUITEMID_CHILD>* originalChildren = nullptr)
    {
        if (request.startPinOnly || request.originalShortcutOnly || !request.sourceClsid.empty()) return;
        MenuTiming timing("packaged_commands");
        ComPtr<IShellItemArray> selection;
        if (!request.background && FAILED(SHCreateShellItemArrayFromIDLists(
                static_cast<UINT>(ids.size()), ids.data(), &selection))) return;
        std::vector<PCUITEMID_CHILD> children;
        const bool sameFolder = std::all_of(request.paths.begin(), request.paths.end(), [&](const auto& path) {
            return Lower(std::filesystem::path(path).parent_path().wstring()) ==
                Lower(std::filesystem::path(request.paths.front()).parent_path().wstring());
        });
        if (!request.background) for (const auto id : ids)
            children.push_back(sameFolder ? ILFindLastID(id) : reinterpret_cast<PCUITEMID_CHILD>(id));
        if (originalChildren && originalChildren->size() == ids.size()) children = *originalChildren;
        struct Candidate
        {
            std::string activationKey, registrationId;
            std::unique_ptr<Native> source;
        };
        std::vector<Candidate> candidates;
        for (const auto& registration : packages)
            if (registration.systemEnabled && !registration.verbs.empty() && Applies(registration, request))
                candidates.push_back({registration.verbs.front(), registration.id, {}});
        if (request.fileMenuScope == FileMenuScope::BuiltinArchive && !request.background)
        {
            const auto handler = RegisteredCompressToHandler();
            if (!handler.empty())
                candidates.push_back({Utf8(handler), {}, {}});
        }
        const auto append = [&](Candidate& candidate, bool allowSlow) {
            const auto provider = "verb:" + candidate.activationKey;
            const bool windowsCompress = request.fileMenuScope == FileMenuScope::BuiltinArchive &&
                StateCommandLower(candidate.activationKey) == CompressToCommand;
            if (request.visibleMenuProviders && std::none_of(request.visibleMenuProviders->begin(), request.visibleMenuProviders->end(),
                    [&](const auto& id) { return id == "*" || id == provider || id == candidate.registrationId; })) return true;
            if (!candidate.source)
            {
                CLSID clsid{};
                if (FAILED(CLSIDFromString(Wide(candidate.activationKey).c_str(), &clsid))) return true;
                ComPtr<IExplorerCommand> command;
                if (FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&command))))
                { MenuTrace("packaged_commands", "activation_failed"); return true; }
                candidate.source = std::make_unique<Native>();
                auto& source = candidate.source;
                source->explorer = command;
                source->explorerClass = Wide(candidate.activationKey);
                source->paths = request.paths; source->folder = folder;
                source->directory = request.background ? request.paths.front() :
                    std::filesystem::path(request.paths.front()).parent_path().wstring();
                if (!windowsCompress && FAILED(source->site.InitializeSelection(folder, window,
                        static_cast<UINT>(children.size()), children.data())))
                    return true;
            }
            auto& source = candidate.source;
            const auto countBefore = count;
            const auto tokenBefore = next;
            bool pending = false;
            // Keep the recursion statically typed for the MSVC 19.52 front end.
            const auto read = [&](const auto& self, IExplorerCommand* current, int depth) -> std::optional<Entry> {
                if (depth > 8 || count >= kMaximumEntries) return {};
                if (!windowsCompress) source->site.Attach(current);
                EXPCMDSTATE state = ECS_HIDDEN;
                MenuTiming stateTiming("packaged_commands.state");
                const HRESULT hr = ReadExplorerCommandState(current, selection.Get(), allowSlow, state);
                stateTiming.Record(hr == E_PENDING ? "pending" : allowSlow ? "deferred.complete" : "fast.complete");
                if (hr == E_PENDING && !allowSlow) { pending = true; return {}; }
                const bool compressionContainer = windowsCompress && depth == 0 && hr == E_NOTIMPL;
                if (!compressionContainer && (FAILED(hr) || (state & ECS_HIDDEN))) return {};
                EXPCMDFLAGS flags = ECF_DEFAULT; current->GetFlags(&flags);
                // Windows' compression group can report E_NOTIMPL for its own
                // state while its format commands correctly report availability.
                if (compressionContainer)
                {
                    if (!(flags & ECF_HASSUBCOMMANDS)) return {};
                    state = ECS_ENABLED;
                }
                ++count;
                Entry entry; entry.enabled = !(state & ECS_DISABLED); entry.checked = (state & ECS_CHECKED) != 0;
                if (flags & ECF_ISSEPARATOR) { entry.separator = true; return entry; }
                if (!windowsCompress)
                {
                    PWSTR title = nullptr;
                    if (FAILED(current->GetTitle(selection.Get(), &title)) || !title) return {};
                    const auto decoded = DecodeMenuLabel(title); CoTaskMemFree(title);
                    entry.label = decoded.text; entry.accessKey = decoded.accessKey;
                }
                GUID canonical{};
                if (SUCCEEDED(current->GetCanonicalName(&canonical)) && !IsEqualGUID(canonical, GUID_NULL))
                { wchar_t text[40]{}; StringFromGUID2(canonical, text, 40); entry.key = Utf8(text); }
                if (windowsCompress && depth != 0 && !ArchiveCompressionForVerb(entry.key)) return {};
                PWSTR icon = nullptr;
                if (!windowsCompress && SUCCEEDED(current->GetIcon(selection.Get(), &icon)) && icon)
                { LoadMenuCommandIcon(entry, icon); CoTaskMemFree(icon); }
                if ((flags & ECF_HASSUBCOMMANDS) && !request.rootMetadataOnly)
                {
                    ComPtr<IEnumExplorerCommand> enumeration;
                    if (SUCCEEDED(current->EnumSubCommands(&enumeration)) && enumeration)
                        for (unsigned index = 0; index < kMaximumEntries && count < kMaximumEntries; ++index)
                        {
                            ComPtr<IExplorerCommand> child; ULONG fetched = 0;
                            if (enumeration->Next(1, &child, &fetched) != S_OK || fetched != 1 || !child) break;
                            if (auto value = self(self, child.Get(), depth + 1))
                            {
                                entry.children.push_back(std::move(*value));
                            }
                            if (pending) break;
                        }
                    if (windowsCompress && depth == 0 && std::none_of(entry.children.begin(), entry.children.end(),
                        [](const auto& child) { return child.enabled && child.token && ArchiveCompressionForVerb(child.key); }))
                        return {};
                    if (entry.children.empty()) entry.enabled = false;
                }
                else if (!request.rootMetadataOnly)
                {
                    entry.token = next++;
                    Command action; action.source = source.get(); action.explorer = current; action.selection = selection;
                    commands.emplace(entry.token, std::move(action));
                }
                return entry;
            };
            auto entry = read(read, source->explorer.Get(), 0);
            if (pending)
            {
                // The fast pass may have visited siblings before a slow child.
                // Discard their unpublished authority before retrying the root.
                commands.erase(commands.lower_bound(tokenBefore), commands.end());
                next = tokenBefore; count = countBefore;
                MenuTrace("packaged_commands", "state.deferred");
                return false;
            }
            if (entry)
            {
                // A legacy aggregate may occasionally expose this modern verb.
                // Some roots return GUID_NULL as their canonical name while
                // the aggregate exposes their activation class. The manifest
                // class still identifies that root, without assigning the same
                // identity to its unnamed child commands.
                if (entry->key.empty()) entry->key = candidate.activationKey;
                // Use its direct current state once, independent of that race.
                const auto key = Lower(Wide(entry->key));
                std::erase_if(reply.entries, [&](const auto& item) { return !key.empty() && Lower(Wide(item.key)) == key; });
                entry->registration = candidate.registrationId;
                reply.entries.push_back(std::move(*entry));
                menus.push_back(std::move(source));
            }
            return true;
        };
        const auto publish = [&] {
            if (!rootPreview || !CanPreviewPopupRoots(request, 0)) return;
            auto roots = reply;
            roots.ok = true;
            for (auto& entry : roots.entries)
            {
                entry.token = 0;
                if (entry.children.empty()) entry.enabled = false;
                else
                {
                    Entry loading; loading.label = L"…"; loading.enabled = false;
                    entry.children = {std::move(loading)};
                }
            }
            IdentifyEntries(roots.entries);
            rootPreview(std::move(roots));
            MenuTrace("packaged_commands", "fast_roots.ready");
        };
        // Management retains its complete metadata contract; popup queries
        // stream fast roots while slow states finish in the same supervised STA.
        if (CanPreviewPopupRoots(request, 0)) ReadExplorerCommandBatch(candidates, append, publish);
        else for (auto& candidate : candidates) append(candidate, true);
        timing.Record("complete");
    }
    void AppendNvidiaApplication(ComPtr<IShellItem> item, const wchar_t* clsid, Reply& reply)
    {
        if (!item) return;
        auto source = std::make_unique<Native>();
        source->nvidiaApplication = item;
        source->nvidiaClass = clsid;
        std::wstring executableName;
        PWSTR filePath = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &filePath)) && filePath)
        {
            source->directory = std::filesystem::path(filePath).parent_path().wstring();
            if (_wcsicmp(clsid, NvidiaAppClsid) == 0) executableName = std::filesystem::path(filePath).stem().wstring();
            CoTaskMemFree(filePath);
        }
        // Display metadata does not need an application context-menu query.
        // A click resolves and validates its default open command separately.
        progress("read NVIDIA compatibility name");
        PWSTR name = nullptr;
        if (FAILED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) || !name) return;
        Entry entry;
        entry.label = name; CoTaskMemFree(name);
        if (!executableName.empty()) entry.label = std::move(executableName);
        if (entry.label.empty()) return;
        entry.key = Utf8(Lower(clsid));
        entry.registration = "clsid:" + entry.key;
        progress("read NVIDIA compatibility image");
        ComPtr<IShellItemImageFactory> image;
        HBITMAP bitmap = nullptr;
        if (SUCCEEDED(item.As(&image)) && SUCCEEDED(image->GetImage({20, 20}, SIIGBF_ICONONLY, &bitmap)))
        {
            Bitmap(entry, bitmap);
            DeleteObject(bitmap);
        }
        entry.token = next++;
        commands[entry.token] = {source.get(), 0, false};
        reply.entries.push_back(std::move(entry));
        ++count;
        menus.push_back(std::move(source));
        MenuTrace("nvidia_compatibility", "installed_application");
    }
    void NvidiaCompatibility(const Request &request, Reply &reply)
    {
        if (request.omitNvidiaCompatibility || !request.background || ResolveContext(request) != Context::Desktop ||
            !request.sourceClsid.empty()) return;
        if (NvidiaControlPanelRegistered() && HandlerEnabled(NvidiaControlPanelClsid))
        {
            CLSID clsid{}; CLSIDFromString(NvidiaControlPanelClsid, &clsid);
            ComPtr<IContextMenu> extension;
            const auto factory = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&extension));
            if (NvidiaCompatibilityRequired(request, true, true, factory))
                AppendNvidiaApplication(NvidiaControlPanelApplication(), NvidiaControlPanelClsid, reply);
        }
        if (nativePopup && NvidiaDesktopHandlerRegistered(NvidiaAppClsid) && HandlerEnabled(NvidiaAppClsid) && !request.paths.empty())
        {
            CLSID clsid{}; CLSIDFromString(NvidiaAppClsid, &clsid);
            ComPtr<IShellExtInit> initialize;
            Pidl directory;
            if (SUCCEEDED(SHParseDisplayName(request.paths.front().c_str(), nullptr, &directory.value, 0, nullptr)) &&
                SUCCEEDED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&initialize))) &&
                initialize->Initialize(directory.value, nullptr, nullptr) == E_FAIL)
                AppendNvidiaApplication(NvidiaAppApplication(), NvidiaAppClsid, reply);
        }
    }
    Reply QueryShortcutObjects(const Request &request, Native &delegated,
        IShellFolder *selectionFolder, PCIDLIST_ABSOLUTE folderId,
        std::vector<PCIDLIST_ABSOLUTE> raw)
    {
        // ShellLink contributes a target menu to the usual aggregate. Build
        // file operations from the original selection instead. Do not load
        // lnkfile's ShellLink context handler back into this aggregate.
        auto actual = std::make_unique<Native>();
        actual->directory = delegated.directory; actual->paths = request.paths;
        actual->shortcutObjects = true;
        actual->folder = selectionFolder;
        ComPtr<IShellFolder> desktop;
        Pidl desktopId;
        const bool sameFolder = std::all_of(request.paths.begin(), request.paths.end(), [&](const auto &path) {
            return Lower(std::filesystem::path(path).parent_path().wstring()) == Lower(delegated.directory);
        });
        if (!sameFolder)
        {
            if (FAILED(SHGetDesktopFolder(&desktop)) ||
                FAILED(SHGetSpecialFolderLocation(nullptr, CSIDL_DESKTOP, &desktopId.value))) return {};
            selectionFolder = desktop.Get(); folderId = desktopId.value;
            actual->folder = desktop;
        }
        std::vector<PCUITEMID_CHILD> children;
        for (auto id : raw) children.push_back(sameFolder ? ILFindLastID(id) : reinterpret_cast<PCUITEMID_CHILD>(id));
        ASSOCIATIONELEMENT classes[] = {
            {ASSOCCLASS_STAR, nullptr, nullptr},
            {ASSOCCLASS_PROGID_STR, nullptr, L"AllFilesystemObjects"},
        };
        ComPtr<IQueryAssociations> associations;
        if (FAILED(AssocCreateForClasses(classes, static_cast<ULONG>(std::size(classes)), IID_PPV_ARGS(&associations)))) return {};
        DEFCONTEXTMENU description{};
        description.hwnd = window; description.psf = selectionFolder; description.pidlFolder = folderId;
        description.cidl = static_cast<UINT>(children.size()); description.apidl = children.data();
        description.punkAssociationInfo = associations.Get();
        if (FAILED(SHCreateDefaultContextMenu(&description, IID_PPV_ARGS(&actual->context))) ||
            FAILED(actual->context->QueryContextMenu(actual->menu, 0, 1, 0x7fff,
                CMF_ITEMMENU | (request.extended ? CMF_EXTENDEDVERBS : 0)))) return {};
        Reply reply; reply.entries = Read(*actual, actual->menu, "", 0, L"root", &request);
        IdentifyEntries(reply.entries);
        menus.push_back(std::move(actual));

        if (count >= kMaximumEntries) return {};
        IdentifyEntries(reply.entries); reply.ok = true;
        return reply;
    }
    Reply QueryOpenWith(const Request &request)
    {
        const Reply unavailable{true, {}, {}};
        if (request.background || request.paths.size() != 1)
            return unavailable;
        const auto &path = request.paths.front();
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY))
            return unavailable;

        // Use the registered Windows handler so the Shell supplies its
        // eligibility rules, application list, icons and chooser command.
        constexpr auto handler = L"{09799AFB-AD67-11D1-ABCD-00C04FC30936}";
        const auto registered = RegistryString(L"*\\shellex\\ContextMenuHandlers\\Open With");
        if (lstrcmpiW(registered.c_str(), handler) != 0 || !HandlerEnabled(handler))
            return unavailable;

        auto native = std::make_unique<Native>();
        native->paths = request.paths;
        native->directory = std::filesystem::path(path).parent_path().wstring();
        Pidl id;
        PCUITEMID_CHILD child = nullptr;
        if (!native->menu || FAILED(SHParseDisplayName(path.c_str(), nullptr, &id.value, 0, nullptr)) ||
            FAILED(SHBindToParent(id.value, IID_PPV_ARGS(&native->folder), &child)))
            return unavailable;
        SFGAOF shellAttributes = SFGAO_LINK;
        if (FAILED(native->folder->GetAttributesOf(1, &child, &shellAttributes)))
            return unavailable;
        if (shellAttributes & SFGAO_LINK)
        {
            // ShellLink can expose the target document's Open With command.
            // Keep the original link selection so the aggregate owns its token.
            providers.Load(request);
            if (FAILED(native->folder->GetUIObjectOf(window, 1, &child, IID_IContextMenu, nullptr,
                    reinterpret_cast<void **>(native->context.GetAddressOf()))))
                return unavailable;
        }
        else
        {
            CLSID clsid{};
            ComPtr<IDataObject> data;
            ComPtr<IShellExtInit> initialize;
            if (FAILED(CLSIDFromString(handler, &clsid)) ||
                FAILED(native->folder->GetUIObjectOf(window, 1, &child, IID_IDataObject, nullptr,
                    reinterpret_cast<void **>(data.GetAddressOf()))) ||
                FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&native->context))) ||
                FAILED(native->context.As(&initialize)) || FAILED(initialize->Initialize(nullptr, data.Get(), nullptr)))
                return unavailable;
        }
        if (FAILED(native->context->QueryContextMenu(native->menu, 0, 1, 0x7fff, CMF_ITEMMENU)))
            return unavailable;

        // The handler uses the same ID for the cascade and its chooser.
        // Read initializes the cascade, then preserves each live child token.
        auto entries = Read(*native, native->menu, "", 0, L"Open With", &request, {}, true);
        if (entries.size() != 1) return unavailable;
        entries.front().key = "openas";
        menus.push_back(std::move(native));
        return {true, std::move(entries), {}};
    }
    Reply Query(const Request &request)
    {
        if (!request.startPinOnly)
        {
            if (++ordinaryQueries > MaximumWorkerQueries(request))
                return Reply{false, {}, "menu worker reached its query lifetime"};
            // Vendor timers/window hooks may still refer to earlier COM menus.
            // Keep their objects/HMENUs alive until this bounded worker exits;
            // ReleaseMenu below removes their executable command mappings.
            for (auto &menu : menus) retiredMenus.push_back(std::move(menu));
            menus.clear();
        }
        ReleaseMenu();
        progress("validate paths");
        const bool builtin = request.fileMenuScope != FileMenuScope::All;
        if (request.paths.empty() || request.paths.size() > 256)
            return {};
        for (const auto &path : request.paths)
            if (path.empty() || path.size() > 32767 || path.find(L'\0') != std::wstring::npos ||
                GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
                return {};
        if (request.background && request.paths.size() != 1)
            return {};
        if (request.startPinOnly && (request.background || request.catalogueOnly || request.paths.size() != 1 ||
            !request.sourceClsid.empty() || !request.sourceKey.empty())) return {};
        if (request.originalShortcutOnly && !CanQueryOriginalShortcutObjects(request)) return {};
        if (request.fileMenuScope == FileMenuScope::OpenWith)
        {
            MenuTiming timing("builtin_file.open_with");
            auto reply = QueryOpenWith(request);
            timing.Record("complete", static_cast<unsigned>(reply.entries.size()));
            return reply;
        }
        const bool archiveOnly = request.fileMenuScope == FileMenuScope::BuiltinArchive;
        progress("load registered menu providers");
        const auto packages = !builtin && !request.startPinOnly && !request.originalShortcutOnly && request.sourceClsid.empty()
            ? ReadPackagedMenuCommands() : std::vector<Registration>{};
        // The state query still uses the Shell aggregate for the exact pin
        // verb. Keep its provider initialization isolated from archive work.
        if (!archiveOnly) providers.Load(request, packages);
        std::vector<std::unique_ptr<Pidl>> pidls;
        std::vector<PCIDLIST_ABSOLUTE> raw;
        for (const auto &path : request.paths)
        {
            progress("parse selection");
            auto id = std::make_unique<Pidl>();
            if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &id->value, 0, nullptr)))
                return {};
            raw.push_back(id->value);
            pidls.push_back(std::move(id));
        }
        if (archiveOnly)
        {
            Reply reply{true, {}, {}};
            AppendExplorerCommands(request, nullptr, raw, {}, reply);
            if (raw.size() == 1)
            {
                const auto& path = request.paths.front();
                const auto extension = Lower(PathFindExtensionW(path.c_str()));
                if (!(GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_DIRECTORY) &&
                    HasArchiveExtractRegistration(extension))
                {
                    ComPtr<IShellItem> archive;
                    ComPtr<IEnumShellItems> members;
                    if (SUCCEEDED(SHCreateItemFromIDList(raw.front(), IID_PPV_ARGS(&archive))) &&
                        SUCCEEDED(archive->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&members))) && members)
                    {
                        Entry item;
                        item.key = "extract";
                        item.token = next++;
                        reply.entries.push_back(std::move(item));
                    }
                }
            }
            IdentifyEntries(reply.entries);
            return reply;
        }
        const std::wstring directory = request.background
                                           ? request.paths.front()
                                           : std::filesystem::path(request.paths.front()).parent_path().wstring();
        Pidl folderId;
        ComPtr<IShellItem> folderItem;
        ComPtr<IShellFolder> folder;
        progress("bind folder");
        if (FAILED(SHParseDisplayName(directory.c_str(), nullptr, &folderId.value, 0, nullptr)) ||
            FAILED(SHCreateItemFromIDList(folderId.value, IID_PPV_ARGS(&folderItem))) ||
            FAILED(folderItem->BindToHandler(nullptr, BHID_SFObject, IID_PPV_ARGS(&folder))))
            return {};
        // Desktop menus bind the virtual root below, but their view site must
        // retain the requested filesystem directory rather than enumerate the
        // desktop namespace and its network/application children.
        const auto viewFolder = folder;
        auto native = std::make_unique<Native>();
        native->directory = directory;
        native->paths = request.paths;
        const auto finishSource = [&](Reply reply) {
            if (request.sourceClsid.empty() || request.sourceKey.empty()) return reply;
            if (!HandlerEnabled(request.sourceClsid)) return Reply{true, {}, {}};
            const auto owner = SourceRegistrationId(request.sourceClsid, request.sourceKey);
            if (owner.empty()) return Reply{true, {}, {}};
            for (auto& entry : reply.entries) entry.registration = owner;
            return reply;
        };
        if (request.originalShortcutOnly)
        {
            progress("query original shortcut objects");
            return QueryShortcutObjects(request, *native, folder.Get(), folderId.value, raw);
        }
        // Source queries supply metadata without retaining executable authority.
        // Popup clicks are always re-resolved through a fresh real aggregate.
        if (request.startPinOnly || !request.sourceClsid.empty())
        {
            native->metadataOnly = !request.startPinOnly;
            constexpr auto startHandler = L"{470C0EBD-5D73-4D58-9CED-E91E22E23282}";
            if (request.startPinOnly && !HandlerEnabled(startHandler)) return Reply{true, {}, {}};
            if (!request.sourceClsid.empty() && !HandlerEnabled(request.sourceClsid)) return Reply{true, {}, {}};
            if (!request.sourceClsid.empty() && !request.sourceKey.empty() &&
                !SourceRegistered(request.sourceClsid, request.sourceKey)) return Reply{true, {}, {}};
            CLSID clsid{};
            if (FAILED(CLSIDFromString(request.startPinOnly ? startHandler : request.sourceClsid.c_str(), &clsid))) return {};
            progress("activate selected source");
            const auto factory = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&native->context));
            if (FAILED(factory))
            {
                if (request.startPinOnly) return {};
                CLSID nvidia{};
                if (factory == CLASS_E_CLASSNOTAVAILABLE && SUCCEEDED(CLSIDFromString(NvidiaControlPanelClsid, &nvidia)) &&
                    IsEqualGUID(clsid, nvidia))
                {
                    auto compatibility = request; compatibility.sourceClsid.clear(); compatibility.sourceKey.clear();
                    Reply reply{true, {}, {}}; NvidiaCompatibility(compatibility, reply);
                    IdentifyEntries(reply.entries);
                    for (auto& entry : reply.entries) entry.token = 0;
                    commands.clear();
                    return finishSource(std::move(reply));
                }
                ComPtr<IExplorerCommand> command;
                if (FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&command)))) return {};
                ComPtr<IShellItemArray> selection;
                if (FAILED(SHCreateShellItemArrayFromIDLists(static_cast<UINT>(raw.size()), raw.data(), &selection))) return {};
                GUID canonical{}; PWSTR title = nullptr;
                if (FAILED(command->GetCanonicalName(&canonical))) return {};
                if (FAILED(command->GetTitle(selection.Get(), &title)) || !title) return {};
                Entry entry; entry.label = DecodeMenuLabel(title).text; CoTaskMemFree(title);
                wchar_t guid[40]{}; StringFromGUID2(canonical, guid, 40); entry.key = Utf8(guid);
                if (!request.sourceKey.empty() &&
                    (!HandlerEnabled(request.sourceClsid) || !SourceRegistered(request.sourceClsid, request.sourceKey)))
                    return Reply{true, {}, {}};
                if (auto image = ReadMenuCommandRootIcon(command.Get(), selection.Get(), entry.key))
                {
                    entry.width = image->width; entry.height = image->height;
                    entry.pixels = std::move(image->pixels); entry.imageLogicalSize = image->imageLogicalSize;
                }
                Reply reply; reply.ok = true; reply.entries.push_back(std::move(entry)); return finishSource(std::move(reply));
            }
            ComPtr<IDataObject> data;
            if (!request.background)
            {
                ComPtr<IShellItemArray> selection;
                if (FAILED(SHCreateShellItemArrayFromIDLists(static_cast<UINT>(raw.size()), raw.data(), &selection)) ||
                    FAILED(selection->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)))) return {};
            }
            HKEY type = nullptr;
            if (!request.sourceKey.empty()) RegOpenKeyExW(HKEY_CLASSES_ROOT, request.sourceKey.c_str(), 0, KEY_READ, &type);
            ComPtr<IShellExtInit> initialize;
            const HRESULT initialized = SUCCEEDED(native->context.As(&initialize))
                ? initialize->Initialize(request.background || request.startPinOnly ? folderId.value : nullptr, data.Get(), type) : E_NOINTERFACE;
            if (type) RegCloseKey(type);
            if (FAILED(initialized)) return {};
        }
        else if (request.background)
        {
            progress("bind background menu");
            if (ResolveContext(request) == Context::Desktop)
            {
                PWSTR desktopPath = nullptr;
                if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktopPath)))
                {
                    if (Lower(directory) == Lower(desktopPath))
                        SHGetDesktopFolder(folder.ReleaseAndGetAddressOf());
                    CoTaskMemFree(desktopPath);
                }
            }
            if (!folder || FAILED(folder->CreateViewObject(window, IID_PPV_ARGS(&native->context))))
                return {};
        }
        else
        {
            progress("bind selection menu");
            const bool sameFolder = std::all_of(request.paths.begin(), request.paths.end(), [&](const auto &path) {
                return Lower(std::filesystem::path(path).parent_path().wstring()) == Lower(directory);
            });
            if (sameFolder)
            {
                std::vector<PCUITEMID_CHILD> children;
                for (auto id : raw)
                    children.push_back(ILFindLastID(id));
                if (FAILED(folder->GetUIObjectOf(window, static_cast<UINT>(children.size()), children.data(),
                        IID_IContextMenu, nullptr, reinterpret_cast<void**>(native->context.GetAddressOf()))))
                    return {};
            }
            else
            {
                // BHID_SFUIObject only supports a flat, same-folder array.
                // Desktop-relative PIDLs represent the original objects from
                // every selected directory without substituting link targets.
                ComPtr<IShellFolder> desktop;
                if (FAILED(SHGetDesktopFolder(&desktop))) return {};
                std::vector<PCUITEMID_CHILD> children;
                for (auto id : raw) children.push_back(reinterpret_cast<PCUITEMID_CHILD>(id));
                if (FAILED(desktop->GetUIObjectOf(window, static_cast<UINT>(children.size()), children.data(),
                    IID_IContextMenu, nullptr, reinterpret_cast<void **>(native->context.GetAddressOf()))))
                    return {};
                folder = std::move(desktop);
            }
        }
        native->folder = request.background ? viewFolder : folder;
        progress("query context menu");
        // Complete menus must finish populating cascades before we snapshot them.
        // A partly populated Send To popup can already contain a third-party
        // item, so placeholder detection alone cannot recognize its async work.
        // Automatic management metadata owns no executable/complete child tree.
        const UINT flags = CMF_NORMAL | (!builtin && !request.rootMetadataOnly && NeedsSynchronousCascades(request) ? CMF_SYNCCASCADEMENU : 0u) | (request.background ? 0 : CMF_ITEMMENU) |
            (request.extended ? CMF_EXTENDEDVERBS : 0);
        MenuTrace("query.cascades", flags & CMF_SYNCCASCADEMENU ? "synchronous" : "after_headers");
        if (!request.startPinOnly)
        {
            // Background ExplorerCommands have no selected items: Terminal
            // resolves its location from the site during GetState, and New+
            // retains that site for its first submenu enumeration. Item menus
            // use the same builder, which attaches their site after cold QCM.
            auto bound = std::move(native->context);
            const auto bind = [&](HWND, IContextMenu** context) { return bound.CopyTo(context); };
            HRESULT built;
            if (request.background)
                built = native->site.BuildMenu(native->folder.Get(), window, native->menu,
                    1, 0x7fff, flags, bind, native->context.GetAddressOf());
            else
            {
                const bool sameFolder = std::all_of(request.paths.begin(), request.paths.end(), [&](const auto& path) {
                    return Lower(std::filesystem::path(path).parent_path().wstring()) == Lower(directory);
                });
                ComPtr<IShellFolder> siteFolder = native->folder;
                if (!sameFolder && FAILED(SHGetDesktopFolder(&siteFolder))) return {};
                std::vector<PCUITEMID_CHILD> children;
                for (const auto id : raw) children.push_back(sameFolder ? ILFindLastID(id) : reinterpret_cast<PCUITEMID_CHILD>(id));
                built = native->site.BuildSelectionMenu(siteFolder.Get(), window, native->menu,
                    1, 0x7fff, flags, bind, static_cast<UINT>(children.size()), children.data(), native->context.GetAddressOf());
            }
            if (FAILED(built)) return {};
        }
        else if (FAILED(native->context->QueryContextMenu(native->menu, 0, 1, 0x7fff, flags))) return {};
        // A native preview may expose the same canonical root which the modern
        // command replaces later. Acquire its icon through that same command
        // now, so publication never switches between two different artworks.
        std::map<std::wstring, std::wstring> iconClasses;
        for (const auto& registration : packages)
            if (registration.systemEnabled && Applies(registration, request))
                for (const auto& clsid : registration.verbs)
                    iconClasses.emplace(Lower(Wide(clsid)), Wide(clsid));
        if (!request.sourceClsid.empty()) iconClasses.emplace(Lower(request.sourceClsid), request.sourceClsid);
        std::map<std::wstring, std::optional<Entry>> rootIcons;
        ComPtr<IShellItemArray> iconSelection;
        const auto prepareRootIcon = [&](Entry& entry) {
            if (entry.separator || entry.key.empty()) return;
            const auto found = iconClasses.find(Lower(Wide(entry.key)));
            if (found == iconClasses.end() || !HandlerEnabled(found->second)) return;
            try
            {
                const auto [cached, first] = rootIcons.try_emplace(found->first);
                if (first)
                {
                    if (!iconSelection && FAILED(SHCreateShellItemArrayFromIDLists(
                        static_cast<UINT>(raw.size()), raw.data(), &iconSelection))) return;
                    CLSID clsid{};
                    ComPtr<IExplorerCommand> command;
                    if (SUCCEEDED(CLSIDFromString(found->second.c_str(), &clsid)) &&
                        SUCCEEDED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER,
                            IID_PPV_ARGS(&command))))
                    {
                        if (native->site.HasView()) native->site.Attach(command.Get());
                        cached->second = ReadMenuCommandRootIcon(command.Get(), iconSelection.Get(), Utf8(found->second));
                    }
                }
                if (cached->second && Lower(Wide(cached->second->key)) == Lower(Wide(entry.key)))
                {
                    entry.width = cached->second->width; entry.height = cached->second->height;
                    entry.pixels = cached->second->pixels; entry.imageLogicalSize = cached->second->imageLogicalSize;
                }
            }
            catch (...) { /* Optional artwork cannot invalidate the native menu. */ }
        };
        Reply reply;
        reply.entries = Read(*native, native->menu, "", 0, L"root", &request, prepareRootIcon);
        if (builtin && !request.background)
        {
            native->selection = std::move(pidls);
            AppendHomeUnpin(*native, reply);
        }
        if (request.startPinOnly)
            std::erase_if(reply.entries, [](const auto &entry) {
                const auto *pair = StatePairForVerb(entry.key);
                return !pair || pair->id != "state:start-pin";
            });
        if (!builtin) NvidiaCompatibility(request, reply);
        AppendExplorerCommands(request, native->folder.Get(), raw, packages, reply);
        if (count >= kMaximumEntries)
            return {};
        IdentifyEntries(reply.entries);
        if (request.rootMetadataOnly)
        {
            for (auto& entry : reply.entries) { entry.token = 0; entry.children.clear(); }
            commands.clear();
            MenuTrace("management.metadata", "roots", 0, static_cast<unsigned>(reply.entries.size()));
        }
        if (!request.sourceClsid.empty() && !request.sourceKey.empty() &&
            (!HandlerEnabled(request.sourceClsid) || !SourceRegistered(request.sourceClsid, request.sourceKey)))
            return Reply{true, {}, {}};
        reply.ok = true;
        menus.push_back(std::move(native));
        return finishSource(std::move(reply));
    }
    bool PrepareNative(const Request& request, const NativeMenuSelection& snapshot, POINT point)
    {
        for (auto& old : menus) retiredMenus.push_back(std::move(old));
        menus.clear();
        ReleaseMenu();
        // Preserve the loader-lock workaround for classic in-process handlers.
        // Packaged commands are activated through their own interface below;
        // asking every one for an IClassFactory first only duplicates work.
        providers.Load(request);
        nativePopup = true;
        nativeLightTheme = snapshot.lightTheme;
        // Providers and Windows menu metrics obtain DPI from this HWND.
        // Move it before binding/querying, rather than scaling a primary-screen
        // menu bitmap or virtualizing coordinates after the menu was built.
        SetWindowPos(window, nullptr, point.x, point.y, 1, 1, SWP_NOZORDER | SWP_NOACTIVATE);
        MenuTrace("native_session.dpi", "owner_on_target_monitor", 0, GetDpiForWindow(window));
        auto source = std::make_unique<Native>();
        source->paths = request.paths;
        source->directory = request.paths.empty() ? std::wstring{} :
            ShellInvocationDirectoryForItem(request.paths.front());
        std::vector<PCUITEMID_CHILD> children;
        const auto decode = [](const std::vector<unsigned char>& bytes) -> std::unique_ptr<Pidl> {
            if (bytes.size() < sizeof(USHORT) || bytes.size() > 65536) return {};
            size_t position = 0;
            while (position + sizeof(USHORT) <= bytes.size())
            {
                USHORT length = 0; memcpy(&length, bytes.data() + position, sizeof(length));
                if (!length)
                {
                    if (position + sizeof(USHORT) != bytes.size()) return {};
                    auto id = std::make_unique<Pidl>();
                    id->value = static_cast<PIDLIST_ABSOLUTE>(CoTaskMemAlloc(bytes.size()));
                    if (!id->value) return {};
                    memcpy(id->value, bytes.data(), bytes.size()); return id;
                }
                if (length < sizeof(USHORT) || length > bytes.size() - position) return {};
                position += length;
            }
            return {};
        };
        if (!snapshot.children.empty())
        {
            if (request.background || snapshot.children.size() > 256) return false;
            size_t selectionSize = snapshot.parent.size();
            for (const auto& bytes : snapshot.children)
            {
                if (bytes.size() > 65536 || selectionSize > 2 * 1024 * 1024 - bytes.size()) return false;
                selectionSize += bytes.size();
            }
            auto parent = decode(snapshot.parent);
            if (!parent) return false;
            HRESULT bound = ILIsEmpty(parent->value) ? SHGetDesktopFolder(&source->folder) :
                SHBindToObject(nullptr, parent->value, nullptr, IID_PPV_ARGS(&source->folder));
            if (FAILED(bound)) return false;
            source->selection.push_back(std::move(parent));
            for (const auto& bytes : snapshot.children)
            {
                auto child = decode(bytes);
                if (!child || ILIsEmpty(child->value)) return false;
                children.push_back(child->value);
                source->selection.push_back(std::move(child));
            }
        }
        else
        {
            if (request.paths.empty() || request.paths.size() > 256 || (request.background && request.paths.size() != 1)) return false;
            std::unique_ptr<Pidl> firstParent;
            for (const auto& path : request.paths)
            {
                auto id = std::make_unique<Pidl>();
                if (path.empty() || FAILED(SHParseDisplayName(path.c_str(), nullptr, &id->value, 0, nullptr))) return false;
                if (request.background)
                {
                    if (request.context == Context::Desktop)
                    { if (FAILED(SHGetDesktopFolder(&source->folder))) return false; }
                    else if (FAILED(SHBindToObject(nullptr, id->value, nullptr, IID_PPV_ARGS(&source->folder)))) return false;
                }
                else
                {
                    auto parent = std::make_unique<Pidl>(); parent->value = ILCloneFull(id->value);
                    if (!parent->value || !ILRemoveLastID(parent->value)) return false;
                    if (!firstParent)
                    {
                        PCUITEMID_CHILD child = nullptr;
                        if (FAILED(SHBindToParent(id->value, IID_PPV_ARGS(&source->folder), &child))) return false;
                        firstParent = std::move(parent);
                    }
                    else if (!ILIsEqual(firstParent->value, parent->value)) return false;
                    children.push_back(ILFindLastID(id->value));
                }
                source->selection.push_back(std::move(id));
            }
        }
        auto* target = source.get();
        const auto bind = [&](HWND owner, IContextMenu** menu) {
            return request.background
                ? target->folder->CreateViewObject(owner, IID_IContextMenu, reinterpret_cast<void**>(menu))
                : target->folder->GetUIObjectOf(owner, static_cast<UINT>(children.size()), children.data(),
                    IID_IContextMenu, nullptr, reinterpret_cast<void**>(menu));
        };
        // This is a live native HMENU, not a serialized custom-menu snapshot.
        // Its IContextMenu2/3 loop initializes cascades before they are shown.
        const UINT flags = CMF_NORMAL | (request.background ? CMF_EXPLORE : (CMF_ITEMMENU | CMF_CANRENAME)) |
            (request.extended ? CMF_EXTENDEDVERBS : 0);
        // Every target uses this same supervised single-query builder.
        // A partial/failed first result never selects a primer or UI fallback.
        ComPtr<IShellFolder> viewFolder = source->folder;
        if (request.background && request.context == Context::Desktop &&
            FAILED(SHBindToObject(nullptr, source->selection.front()->value, nullptr, IID_PPV_ARGS(&viewFolder)))) return false;
        const HRESULT built = request.background
            ? source->site.BuildMenu(viewFolder.Get(), window, source->menu, 1, 0x7fff,
                flags, bind, source->context.GetAddressOf())
            : source->site.BuildSelectionMenu(source->folder.Get(), window, source->menu, 1, 0x7fff,
                flags, bind, static_cast<UINT>(children.size()), children.data(), source->context.GetAddressOf());
        if (FAILED(built)) return false;
        nativeRoot = source.get();
        menus.push_back(std::move(source));
        std::vector<PCIDLIST_ABSOLUTE> absolute;
        std::vector<std::unique_ptr<Pidl>> combined;
        if (!request.background)
        {
            if (!snapshot.children.empty())
                for (size_t index = 1; index < nativeRoot->selection.size(); ++index)
                {
                    auto id = std::make_unique<Pidl>();
                    id->value = ILCombine(nativeRoot->selection.front()->value, nativeRoot->selection[index]->value);
                    if (!id->value) return false;
                    absolute.push_back(id->value); combined.push_back(std::move(id));
                }
            else for (const auto& id : nativeRoot->selection) absolute.push_back(id->value);
        }
        auto complete = request;
        complete.visibleMenuProviders.reset(); complete.rootMetadataOnly = false;
        Reply additions;
        AppendExplorerCommands(complete, viewFolder.Get(), absolute, NativePackages(), additions, &children);
        NvidiaCompatibility(complete, additions);
        const bool filesystemItems = !request.background && !request.paths.empty() &&
            std::all_of(request.paths.begin(), request.paths.end(), [](const auto& path) {
                return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
            });
        const auto isPromoted = [&](const std::string& verb) {
            return filesystemItems ? IsBuiltinFileVerb(verb) :
                request.background && request.context == Context::Desktop && IsBuiltinDesktopSettingVerb(verb);
        };
        if (!request.background || request.context == Context::Desktop)
            for (int index = GetMenuItemCount(nativeRoot->menu); index-- > 0;)
            {
                MENUITEMINFOW item{sizeof(item)};
                item.fMask = MIIM_ID | MIIM_SUBMENU;
                if (GetMenuItemInfoW(nativeRoot->menu, index, TRUE, &item) &&
                    isPromoted(Utf8(Verb(*nativeRoot, item.wID))))
                    DeleteMenu(nativeRoot->menu, static_cast<UINT>(index), MF_BYPOSITION);
            }
        std::set<std::wstring> existing;
        for (int index = 0; index < GetMenuItemCount(nativeRoot->menu); ++index)
        {
            MENUITEMINFOW item{sizeof(item)}; item.fMask = MIIM_ID;
            if (GetMenuItemInfoW(nativeRoot->menu, index, TRUE, &item)) existing.insert(Lower(Verb(*nativeRoot, item.wID)));
        }
        UINT position = 0;
        for (const auto& entry : additions.entries)
        {
            if (!entry.key.empty() && (existing.contains(Lower(Wide(entry.key))) || isPromoted(entry.key))) continue;
            if (!nativeRoot->projection.Insert(nativeRoot->menu, position++, entry, GetDpiForWindow(window))) return false;
        }
        MenuTrace("native_session.complete", "supplemented", 0, position);
        return true;
    }
    const std::vector<Registration>& NativePackages()
    {
        if (nativePackageWatches.empty())
        {
            nativePackageWatches.push_back(std::make_unique<RegistryWatch>(HKEY_CLASSES_ROOT,
                L"Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages", 20));
            nativePackageWatches.push_back(std::make_unique<RegistryWatch>(HKEY_CLASSES_ROOT, L"PackagedCom", 21));
            for (const auto hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE})
                for (const auto* path : {L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions",
                                         L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer"})
                    nativePackageWatches.push_back(std::make_unique<RegistryWatch>(hive, path, 22));
        }
        bool changed = false;
        for (const auto& watch : nativePackageWatches) changed |= watch->Changed();
        // Registry deployment invalidates immediately. The age bound also
        // refreshes external manifests if an installer rewrites files in place.
        if (!nativePackagesRead || changed || GetTickCount64() - nativePackagesRead >= 30000)
        { nativePackages = ReadPackagedMenuCommands(); nativePackagesRead = GetTickCount64(); }
        else MenuTrace("packaged.registration", "native_reused", 0, static_cast<unsigned>(nativePackages.size()));
        return nativePackages;
    }
    NativeMenuResult ShowNative(POINT point, UINT& invokeToken)
    {
        if (!nativeRoot) return {false, false, {}, "native menu query failed"};
        auto& source = *nativeRoot;
        tracking = &source;
        native_menu_theme::ScopedTheme theme(nativeLightTheme);
        theme.ApplyToWindow(window);
        SetWindowLongPtrW(window, GWL_EXSTYLE, GetWindowLongPtrW(window, GWL_EXSTYLE) | WS_EX_LAYERED);
        SetLayeredWindowAttributes(window, 0, 0, LWA_ALPHA);
        SetWindowPos(window, HWND_TOPMOST, point.x, point.y, 1, 1, SWP_NOACTIVATE);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        SetForegroundWindow(window);
        const UINT chosen = TrackPopupMenuEx(source.menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
            point.x, point.y, window, nullptr);
        tracking = nullptr;
        if (!chosen) { ShowWindow(window, SW_HIDE); return {true, false, {}, {}}; }
        return SelectNativeCommand(source, chosen, invokeToken);
    }
    NativeMenuResult SelectNativeCommand(Native& source, UINT chosen, UINT& invokeToken)
    {
        if (!chosen) return {true, false, {}, {}};
        if (const auto token = source.projection.Token(chosen))
        { invokeToken = *token; return {true, true, {}, {}}; }
        auto verb = Lower(Verb(source, chosen));
        if (IsRootMenuCommand(source.menu, chosen))
        {
            if (verb == L"rename")
                return {true, false, "rename", {}};
            if (verb == L"delete")
                return {true, false, "delete", {}};
        }
        invokeToken = next++;
        commands[invokeToken] = {&source, chosen - 1, false, nullptr};
        return {true, true, Utf8(verb), {}};
    }
    void DisableOwned(Native &source, HMENU menu, int depth = 0)
    {
        if (depth > 16)
            return;
        for (int i = 0; i < GetMenuItemCount(menu); ++i)
        {
            MENUITEMINFOW item{sizeof(item)};
            item.fMask = MIIM_ID | MIIM_SUBMENU;
            if (!GetMenuItemInfoW(menu, i, TRUE, &item))
                continue;
            if (OwnedVerb(Verb(source, item.wID)) && IsRootMenuCommand(source.menu, item.wID))
                EnableMenuItem(menu, i, MF_BYPOSITION | MF_GRAYED);
            if (item.hSubMenu)
                DisableOwned(source, item.hSubMenu, depth + 1);
        }
    }
    bool Stateful(UINT token)
    {
        const auto found = commands.find(token);
        return found != commands.end() && !found->second.native &&
            !found->second.explorer &&
            StatePairForVerb(Utf8(Verb(*found->second.source, found->second.offset + 1)));
    }
    HRESULT Invoke(UINT token, POINT point, ShellInvocationOwner invocationOwner = {})
    {
        auto found = commands.find(token);
        if (found == commands.end() || invoked)
            return E_INVALIDARG;
        invoked = true;
        auto command = found->second;
        auto &source = *command.source;
        if (source.metadataOnly) return E_ACCESSDENIED;
        if (command.homeUnpin)
        {
            if (!HandlerEnabled(HomeUnpinClass)) return E_ACCESSDENIED;
            auto pinned = FindPinnedHomeSelection(source.selection);
            ComPtr<IObjectWithSelection> target;
            if (!pinned.items || FAILED(command.homeUnpin.As(&target)) ||
                FAILED(target->SetSelection(pinned.items.Get()))) return E_ACCESSDENIED;
            command.homeUnpin->SetPosition(point);
            return command.homeUnpin->Execute();
        }
        if (command.explorer)
        {
            if (!HandlerEnabled(source.explorerClass)) return E_ACCESSDENIED;
            EXPCMDSTATE state = ECS_HIDDEN;
            const HRESULT checked = command.explorer->GetState(command.selection.Get(), TRUE, &state);
            if (FAILED(checked) || (state & (ECS_HIDDEN | ECS_DISABLED))) return E_ACCESSDENIED;
            const HWND owner = invocationOwner.Resolve();
            source.site.SetInvocationOwner(owner ? owner : window);
            CoAllowSetForegroundWindow(command.explorer.Get(), nullptr);
            return InvokeExplorerCommandForContext(command.explorer.Get(),
                command.selection.Get(), source.directory);
        }
        if (source.nvidiaApplication)
        {
            // Recheck registration/security and the installed target at click.
            // A stale menu cannot launch an unregistered or blocked provider,
            // a replacement application, or a newly disabled default command.
            if (!NvidiaDesktopHandlerRegistered(source.nvidiaClass.c_str()) || !HandlerEnabled(source.nvidiaClass)) return E_ACCESSDENIED;
            auto current = _wcsicmp(source.nvidiaClass.c_str(), NvidiaControlPanelClsid) == 0
                ? NvidiaControlPanelApplication() : NvidiaAppApplication();
            int order = 1;
            if (!current || FAILED(source.nvidiaApplication->Compare(current.Get(), SICHINT_CANONICAL, &order)) || order) return E_INVALIDARG;
            source.context.Reset();
            DestroyMenu(source.menu); source.menu = CreatePopupMenu();
            if (!source.menu || FAILED(current->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&source.context))) ||
                FAILED(source.context->QueryContextMenu(source.menu, 0, 1, 0x7fff, CMF_DEFAULTONLY))) return E_FAIL;
            const auto refreshed = DefaultApplicationOpen(source.context.Get(), source.menu);
            if (!refreshed) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
            command.offset = *refreshed;
        }
        else if (!source.shortcutObjects && (command.native || !shell_start_pin::CommandAction(source.context.Get(), command.offset)))
        {
            // Deferred children already belong to this live view/menu session.
            // Do not detach their site and recreate it between read and click.
            if (!source.site.HasView())
            {
                source.site.Initialize(source.folder.Get(), window);
                source.site.Attach(source.context.Get());
            }
            else if (!nativePopup)
                source.site.Attach(source.context.Get());
        }
        if (command.native)
        {
            const auto popup = command.nativeMenu ? command.nativeMenu : source.menu;
            DisableOwned(source, popup);
            tracking = &source;
            SetForegroundWindow(window);
            const UINT chosen =
                TrackPopupMenuEx(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, window, nullptr);
            tracking = nullptr;
            if (!chosen)
                return HRESULT_FROM_WIN32(ERROR_CANCELLED);
            command.offset = chosen - 1;
        }
        // Keep application-owned file operations out of the native fallback.
        // Their desktop/Dock semantics are handled by the existing host menu.
        if (!nativePopup && !source.nvidiaApplication && OwnedVerb(Verb(source, command.offset + 1)) &&
            IsRootMenuCommand(source.menu, command.offset + 1))
            return E_ACCESSDENIED;
        std::function<bool(HMENU, int)> enabled = [&](HMENU menu, int depth) {
            if (depth > 16)
                return false;
            for (int i = 0; i < GetMenuItemCount(menu); ++i)
            {
                MENUITEMINFOW state{sizeof(state)};
                state.fMask = MIIM_ID | MIIM_STATE | MIIM_SUBMENU;
                if (!GetMenuItemInfoW(menu, i, TRUE, &state))
                    continue;
                if (!state.hSubMenu && state.wID == command.offset + 1)
                    return (state.fState & (MFS_DISABLED | MFS_GRAYED)) == 0;
                if (state.hSubMenu && enabled(state.hSubMenu, depth + 1))
                    return true;
            }
            return false;
        };
        if (!enabled(source.menu, 0))
            return E_ACCESSDENIED;
        // Exposed commands run in this supervised helper rather than in the
        // classic host menu. Start pinning still requires Explorer's thread,
        // and must use this live session's original shortcut, never its target.
        if (const auto result = shell_start_pin::Route(source.context.Get(), command.offset, source.paths,
                [&](shell_start_pin::Action action, const std::wstring &path) {
                    return startPin ? startPin(action, path, window, point) : E_NOTIMPL;
                }))
        {
            return *result; // A rejected/failed Start request must never invoke locally.
        }
        const HWND owner = invocationOwner.Resolve();
        const HWND commandOwner = owner ? owner : window;
        if (owner)
        {
            DWORD foregroundProcess = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcess);
            // A slow fresh query must not steal focus after the user switches
            // apps. With the originating app still active, hand off to the
            // persistent input owner and consent broker immediately at click.
            if (foregroundProcess == invocationOwner.process || foregroundProcess == GetCurrentProcessId())
            {
                SetForegroundWindow(owner);
                AllowSetForegroundWindow(ASFW_ANY);
            }
        }
        source.site.SetInvocationOwner(commandOwner);
        CMINVOKECOMMANDINFOEX invoke{};
        invoke.cbSize = sizeof(invoke);
        invoke.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE | CMIC_MASK_NOASYNC;
        invoke.hwnd = commandOwner;
        invoke.lpVerb = MAKEINTRESOURCEA(command.offset);
        invoke.lpVerbW = MAKEINTRESOURCEW(command.offset);
        invoke.nShow = SW_SHOWNORMAL;
        invoke.ptInvoke = point;
        std::string ansi;
        SetShellInvocationDirectory(invoke, source.directory, ansi);
        return source.context->InvokeCommand(reinterpret_cast<CMINVOKECOMMANDINFO *>(&invoke));
    }
};
} // namespace

std::vector<Entry> BuildBuiltinFilePlaceholders(const Request& request)
{
    if (request.background || request.paths.empty() || request.paths.size() > 256) return {};

    const bool single = request.paths.size() == 1;
    const auto& first = request.paths.front();
    const auto extension = single ? Lower(PathFindExtensionW(first.c_str())) : std::wstring{};
    const auto attributes = single ? GetFileAttributesW(first.c_str()) : INVALID_FILE_ATTRIBUTES;
    if (single && attributes == INVALID_FILE_ATTRIBUTES) return {};
    bool folder = single && ((attributes & FILE_ATTRIBUTE_DIRECTORY) || item_location::IsLibraryAddress(extension));
    bool showFileStatePlaceholders = single;
    bool showStartPinPlaceholder = false;
    auto startExtension = extension;
    if (extension == L".lnk" && !folder)
    {
        const auto link = category_collection_rules::LoadFileShellLink(first);
        ComPtr<IShellLinkDataList> data;
        DWORD flags = 0;
        const bool installerShortcut = link && SUCCEEDED(link.As(&data)) && data &&
            SUCCEEDED(data->GetFlags(&flags)) && (flags & SLDF_HAS_DARWINID);
        if (installerShortcut)
            showFileStatePlaceholders = false;
        else
        {
            wchar_t target[32768]{};
            WIN32_FIND_DATAW saved{};
            const bool filesystemTarget = link &&
                link->GetPath(target, static_cast<int>(std::size(target)), &saved, SLGP_RAWPATH) == S_OK &&
                std::filesystem::path(target).is_absolute();
            if (filesystemTarget)
                startExtension = Lower(PathFindExtensionW(target));
            folder = (filesystemTarget && (saved.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) ||
                item_location::IsStoredLibraryShortcut(first);
            showFileStatePlaceholders = filesystemTarget || folder;
            // Virtual app targets can pin to Start independently of Home.
            showStartPinPlaceholder = !showFileStatePlaceholders &&
                category_collection_rules::HasApplicationsShellLinkPidlTarget(link.Get());
        }
    }
    std::vector<Entry> rows;
    const auto add = [&](std::string_view key) {
        Entry row;
        row.key = key;
        row.enabled = false;
        rows.push_back(std::move(row));
    };
    if (showFileStatePlaceholders)
    {
        PERCEIVED type = PERCEIVED_TYPE_UNSPECIFIED;
        PERCEIVEDFLAG flags = 0;
        const bool archive = !startExtension.empty() &&
            SUCCEEDED(AssocGetPerceivedType(startExtension.c_str(), &type, &flags, nullptr)) &&
            type == PERCEIVED_TYPE_COMPRESSED;
        const auto fileClass = startExtension.empty() ? std::wstring{} : RegistryString(startExtension);
        const auto registeredStartPin = !fileClass.empty() &&
            StateCommandLower(Utf8(RegistryString(fileClass + L"\\shellex\\ContextMenuHandlers\\PintoStartScreen"))) == StartPinCommand;
        showStartPinPlaceholder = folder || archive || registeredStartPin ||
            startExtension == L".exe" || startExtension == L".appref-ms";
    }
    if (showStartPinPlaceholder) add("pintostartscreen");
    if (showFileStatePlaceholders)
    {
        if (folder && !RegistryString(L"Folder\\shell\\pintohome", L"MUIVerb").empty())
            add("pintohome");
        if (!folder && extension != L".url" && !RegistryString(L"*\\shell\\pintohomefile", L"MUIVerb").empty())
            add("pintohomefile");
    }

    if (!RegisteredCompressToHandler().empty()) add(CompressToCommand);
    if (single && !folder && HasArchiveExtractRegistration(extension))
        add("extract");
    return rows;
}

std::uint64_t MenuCacheGeneration() { return Caches().generation; }
bool TakeMenuRegistryChanges() { auto &state = Caches(); state.Poll(); return std::exchange(state.dirty, false); }
std::vector<HANDLE> MenuRegistryWaitHandles(bool &complete)
{
    std::vector<HANDLE> handles;
    auto &cache = Caches();
    std::lock_guard lock(cache.notifications->mutex);
    complete = cache.changed != nullptr;
    if (cache.changed) handles.push_back(cache.changed);
    for (const auto &watch : cache.notifications->watches)
        watch->AppendWaitHandles(handles, complete);
    return handles;
}
void InvalidateMenuCache()
{
    SharedMenuCache().Invalidate();
    auto &cache = Caches();
    cache.epoch = SharedMenuCache().Epoch();
    ++cache.generation;
}

struct Session::Impl
{
    // Bounded workers. System commands have their own query slots.
    static thread_local std::vector<std::unique_ptr<Impl>> idle;
    settings_ipc::Channel channel;
    std::shared_ptr<settings_ipc::SettingsProcess> process = std::make_shared<settings_ipc::SettingsProcess>();
    std::optional<Reply> reply;
    std::optional<Reply> roots;
    unsigned selectionContexts = 0;
    std::set<UINT> statefulTokens;
    std::map<UINT, ArchiveCompression> archiveTokens;
    std::vector<std::wstring> archivePaths;
    std::string stage;
    std::filesystem::path sampleDirectory;
    std::vector<std::filesystem::path> retiredSamples;
    ULONGLONG born = GetTickCount64(), started = 0;
    std::uint64_t generation = 0;
    DWORD timeout = 8000;
    bool delivered = false, detached = false, succeeded = false, startPinOnly = false;
    FileMenuScope fileMenuScope = FileMenuScope::All;
    bool reusableQuery = false, rootMetadataOnly = false;
    unsigned queryUses = 0;
    unsigned maximumQueryUses = kMaximumWarmQueries;
    bool ownsSessionSlot = false, preparationOnly = false, preparationReady = false, preparationFailed = false;
    void RemoveRetiredSamples()
    {
        for (const auto &directory : retiredSamples)
        {
            std::error_code ignored;
            std::filesystem::remove_all(directory, ignored);
        }
        retiredSamples.clear();
    }
    void RemoveSample()
    {
        if (!sampleDirectory.empty())
        {
            std::error_code ignored;
            std::filesystem::remove_all(sampleDirectory, ignored);
            sampleDirectory.clear();
        }
    }
    static std::atomic<unsigned>& SessionCounter(FileMenuScope scope, bool startPin, bool metadata)
    {
        if (scope == FileMenuScope::Builtin) return builtinFileSessions;
        if (scope == FileMenuScope::BuiltinArchive) return builtinArchiveSessions;
        if (scope == FileMenuScope::OpenWith) return openWithSessions;
        return startPin ? startPinSessions : metadata ? metadataSessions : sessions;
    }
    ~Impl()
    {
        channel.Close();
        if (!detached) process->Stop();
        RemoveSample();
        RemoveRetiredSamples();
        if (ownsSessionSlot)
            SessionCounter(fileMenuScope, startPinOnly, rootMetadataOnly).fetch_sub(1);
    }
};
thread_local std::vector<std::unique_ptr<Session::Impl>> Session::Impl::idle;
Session::PreparationState Session::PollPreparedMenuWorker()
{
    const auto generation = MenuCacheGeneration();
    const auto now = GetTickCount64();
    std::erase_if(Impl::idle, [&](const auto &worker) {
        return worker->preparationOnly && (worker->preparationFailed || worker->generation != generation ||
            !worker->process->Running() || now - worker->born >= kWorkerLifetimeMs ||
            (!worker->preparationReady && now - worker->started >= worker->timeout));
    });
    for (const auto &worker : Impl::idle) if (worker->preparationOnly)
        return worker->preparationReady ? PreparationState::Ready : PreparationState::Pending;
    return PreparationState::Absent;
}
bool Session::PrepareFirstMenuWorker(DWORD timeoutMs)
{
    if (PollPreparedMenuWorker() != PreparationState::Absent) return true;
    auto worker = std::make_unique<Impl>();
    if (sessions.fetch_add(1) >= 2) { sessions.fetch_sub(1); return false; }
    worker->ownsSessionSlot = worker->preparationOnly = true;
    worker->generation = MenuCacheGeneration();
    worker->started = GetTickCount64();
    worker->timeout = std::clamp<DWORD>(timeoutMs, 100, 8000);
    settings_ipc::TypedChannel{worker->channel}.Bind<void, std::string>("menu.progress", [p = worker.get()](std::string stage) {
        p->stage = std::move(stage);
    });
    settings_ipc::TypedChannel{worker->channel}.Bind<void, bool>("menu.prepared", [p = worker.get()](bool ready) {
        p->preparationReady = ready; p->preparationFailed = !ready;
        MenuTrace("preparation", ready ? "ready" : "failed", double(GetTickCount64() - p->started));
    });
    try
    {
        worker->process->Start(worker->channel, L"--shell-menu-helper");
        settings_ipc::TypedChannel{worker->channel}.Notify("menu.prepare");
        Impl::idle.push_back(std::move(worker));
        IdleWorkerTimer<Impl>::Parked();
        MenuTrace("preparation", "started");
        return true;
    }
    catch (...) { return false; }
}
void Session::ReleasePreparedMenuWorker()
{
    const auto count = std::count_if(Impl::idle.begin(), Impl::idle.end(), [](const auto &worker) { return worker->preparationOnly; });
    std::erase_if(Impl::idle, [](const auto &worker) { return worker->preparationOnly; });
    if (count) MenuTrace("preparation", "released", 0, static_cast<unsigned>(count));
}
Session::Session(const Request &request, DWORD queryTimeoutMs, bool usePreparedWorker)
{
    MenuTiming timing("helper_start");
    const bool builtin = request.fileMenuScope != FileMenuScope::All;
    auto &counter = Impl::SessionCounter(request.fileMenuScope, request.startPinOnly, request.rootMetadataOnly);
    const auto limit = builtin || request.startPinOnly ? 1u :
        request.rootMetadataOnly ? kMaximumMetadataSessions : 2u;
    bool acquiredSlot = false;
    try
    {
        PollPreparedMenuWorker();
        const auto generation = MenuCacheGeneration();
        auto &idle = Impl::idle;
        std::erase_if(idle, [=](const auto &worker) {
            return worker->generation != generation || !worker->process->Running() ||
                GetTickCount64() - worker->born >= kWorkerLifetimeMs ||
                (!worker->startPinOnly && worker->queryUses >= worker->maximumQueryUses) ||
                (!builtin && worker->fileMenuScope == FileMenuScope::All && !request.startPinOnly && !usePreparedWorker &&
                    !worker->startPinOnly && !worker->preparationOnly &&
                    worker->rootMetadataOnly == request.rootMetadataOnly);
        });
        const auto available = std::find_if(idle.begin(), idle.end(), [&](const auto &worker) {
            if (worker->fileMenuScope != request.fileMenuScope) return false;
            if (builtin) return true;
            if (request.startPinOnly) return worker->startPinOnly;
            if (!usePreparedWorker || worker->startPinOnly || worker->rootMetadataOnly != request.rootMetadataOnly) return false;
            if (!worker->preparationOnly) return worker->reusableQuery;
            return !request.background && request.context != Context::Desktop && !request.catalogueOnly &&
                request.sourceClsid.empty() && request.sourceKey.empty() && !request.originalShortcutOnly;
        });
        bool reused = available != idle.end();
        if (reused) { impl_ = std::move(*available); idle.erase(available); }
        if (!impl_ || !impl_->ownsSessionSlot)
        {
            if (counter.fetch_add(1) >= limit)
            {
                counter.fetch_sub(1);
                if (!usePreparedWorker) throw settings_ipc::ProtocolError("too many Shell menus");
                // Preparation is optional. Yield its reserved slot to real
                // source/background work before refusing an interactive query.
                if (!request.startPinOnly && !request.rootMetadataOnly) ReleasePreparedMenuWorker();
                if (request.startPinOnly || counter.fetch_add(1) >= limit)
                {
                    if (!request.startPinOnly) counter.fetch_sub(1);
                    throw settings_ipc::ProtocolError("too many Shell menus");
                }
            }
            acquiredSlot = true;
        }
        if (!impl_) impl_ = std::make_unique<Impl>();
        impl_->startPinOnly = request.startPinOnly;
        impl_->fileMenuScope = request.fileMenuScope;
        impl_->reusableQuery = builtin || (usePreparedWorker && !request.startPinOnly);
        impl_->rootMetadataOnly = request.rootMetadataOnly;
        impl_->maximumQueryUses = MaximumWorkerQueries(request);
        ++impl_->queryUses;
        impl_->ownsSessionSlot = true; acquiredSlot = false;
        if (impl_->preparationOnly)
        {
            // The immediate popup never waits for preparation. Backgrounds keep
            // their original host so the exact selection/scope stays unchanged.
            if (!impl_->preparationReady || impl_->preparationFailed || request.background ||
                request.context == Context::Desktop || request.catalogueOnly ||
                !request.sourceClsid.empty() || !request.sourceKey.empty())
            {
                impl_->process->Stop(); impl_->channel.Close(); reused = false;
                impl_->born = GetTickCount64();
            }
            impl_->preparationOnly = impl_->preparationReady = impl_->preparationFailed = false;
        }
        impl_->generation = generation;
        impl_->started = GetTickCount64();
        impl_->delivered = impl_->succeeded = false;
        impl_->statefulTokens.clear();
        impl_->archiveTokens.clear();
        impl_->archivePaths = request.fileMenuScope == FileMenuScope::BuiltinArchive ? request.paths : std::vector<std::wstring>{};
        impl_->reply.reset();
        impl_->roots.reset();
        impl_->selectionContexts = 0;
        impl_->stage = "start helper";
        impl_->timeout = std::clamp<DWORD>(queryTimeoutMs, 100, 8000);
        settings_ipc::TypedChannel{impl_->channel}.Bind<void, std::string>("menu.progress", [p = impl_.get()](std::string stage) {
            p->stage = std::move(stage);
        });
        settings_ipc::TypedChannel{impl_->channel}.Bind<void, unsigned>("menu.selection_contexts", [p = impl_.get()](unsigned contexts) {
            p->selectionContexts = contexts;
        });
        settings_ipc::TypedChannel{impl_->channel}.Bind<void, Reply>("menu.reply", [p = impl_.get()](Reply result) {
            if (!result.ok && result.error.empty()) result.error = "query failed at " + p->stage;
            p->reply = std::move(result);
        });
        settings_ipc::TypedChannel{impl_->channel}.Bind<void, Reply>("menu.roots", [p = impl_.get()](Reply result) { p->roots = std::move(result); });
        settings_ipc::TypedChannel{impl_->channel}.Bind<void>("menu.released", [p = impl_.get()] { p->RemoveRetiredSamples(); });
        auto query = ShellMenuRequest(request);
        PrepareSample(query, impl_->sampleDirectory);
        if (!impl_->process->Running()) impl_->process->Start(impl_->channel, L"--shell-menu-helper");
        settings_ipc::TypedChannel{impl_->channel}.Notify("menu.query", query);
        timing.Record(reused ? "reused" : "cold");
    }
    catch (...)
    {
        impl_.reset();
        if (acquiredSlot) counter.fetch_sub(1);
        throw;
    }
}
Session::~Session()
{
    const bool startPinOnly = impl_->startPinOnly;
    const bool metadataOnly = impl_->rootMetadataOnly;
    const auto fileMenuScope = impl_->fileMenuScope;
    // Reuse only a successful, non-invoked worker explicitly opted into by the
    // service. Its owning STA and loaded handlers stay warm, while each new
    // query gets a fresh menu/selection. Host retains old callback targets.
    if ((startPinOnly || (impl_->reusableQuery && impl_->queryUses < impl_->maximumQueryUses &&
            GetTickCount64() - impl_->born < kWorkerLifetimeMs)) &&
        impl_->delivered && impl_->succeeded && !impl_->detached && impl_->process->Running() &&
        impl_->generation == Caches().generation)
    {
        try
        {
            impl_->reply.reset();
            if (!impl_->sampleDirectory.empty())
            {
                impl_->retiredSamples.push_back(std::move(impl_->sampleDirectory));
                impl_->sampleDirectory.clear();
            }
            if (startPinOnly)
            {
                // Start's dedicated system handler has the existing explicit
                // release protocol. Ordinary vendor callbacks retain targets.
                settings_ipc::TypedChannel{impl_->channel}.Notify("menu.release");
                impl_->born = GetTickCount64();
            }
            const auto pooled = std::count_if(Impl::idle.begin(), Impl::idle.end(), [=](const auto &worker) {
                return worker->fileMenuScope == fileMenuScope && worker->startPinOnly == startPinOnly &&
                    worker->rootMetadataOnly == metadataOnly;
            });
            if (pooled < (fileMenuScope != FileMenuScope::All || startPinOnly ? 1 :
                    metadataOnly ? static_cast<int>(kMaximumMetadataSessions) : 2))
            {
                if (startPinOnly)
                {
                    impl_->ownsSessionSlot = false;
                    startPinSessions.fetch_sub(1);
                }
                Impl::idle.push_back(std::move(impl_));
                IdleWorkerTimer<Impl>::Parked();
            }
        }
        catch (...) { /* A disconnected worker is destroyed instead of pooled. */ }
    }
}
void Session::ReleaseIdleWorker() { Impl::idle.clear(); }
unsigned Session::SelectionContexts() const noexcept { return impl_->selectionContexts; }
DWORD Session::ProcessId() const noexcept { return impl_->process->ProcessId(); }
std::optional<Reply> Session::PollRoots() { return impl_->rootMetadataOnly ? std::optional<Reply>{} : std::exchange(impl_->roots, {}); }
std::optional<Reply> Session::Poll()
{
    if (impl_->delivered)
        return {};
    if (!impl_->reply && (!impl_->process->Running() || GetTickCount64() - impl_->started > impl_->timeout))
    {
        impl_->process->Stop();
        impl_->reply = Reply{false, {}, "helper stopped or timed out at " + impl_->stage};
    }
    if (!impl_->reply)
        return {};
    impl_->delivered = true;
    impl_->succeeded = impl_->reply->ok;
    // Enforce the metadata boundary for every helper path, including original
    // shortcut recovery and substituted diagnostic executors.
    if (impl_->rootMetadataOnly)
        for (auto &entry : impl_->reply->entries) { entry.token = 0; entry.children.clear(); }
    std::function<void(const std::vector<Entry> &)> identify = [&](const auto &entries) {
        for (const auto &entry : entries)
        {
            if (entry.token && !entry.native && StatePairForVerb(entry.key)) impl_->statefulTokens.insert(entry.token);
            if (impl_->fileMenuScope == FileMenuScope::BuiltinArchive && entry.enabled && entry.token && !entry.native)
                if (const auto format = ArchiveCompressionForVerb(entry.key))
                    impl_->archiveTokens.emplace(entry.token, *format);
            identify(entry.children);
        }
    };
    identify(impl_->reply->entries);
    MenuTrace("query", impl_->succeeded ? "success" : "failure", double(GetTickCount64() - impl_->started), static_cast<unsigned>(impl_->reply->entries.size()));
    return std::move(impl_->reply);
}
void Session::Invoke(UINT token, POINT position, HWND owner)
{
    if (impl_->rootMetadataOnly) throw settings_ipc::ProtocolError("metadata menu cannot execute commands");
    if (impl_->delivered && !impl_->archivePaths.empty())
    {
        if (const auto archive = impl_->archiveTokens.find(token); archive != impl_->archiveTokens.end())
        {
            impl_->succeeded = false;
            CompressArchiveFromMenu(std::move(impl_->archivePaths), archive->second, owner);
            return;
        }
    }
    if (!impl_->delivered || !impl_->process->Running())
        throw settings_ipc::ProtocolError("Shell command session is no longer available");
    MenuTiming timing("invoke_ack");
    AllowSetForegroundWindow(impl_->process->ProcessId());
    const auto invocationOwner = ShellInvocationOwner::Capture(owner);
    impl_->succeeded = false; // An invoked or failed session can never return to the query pool.
    if (impl_->fileMenuScope == FileMenuScope::All && impl_->statefulTokens.contains(token))
    {
        // This STA is the service worker, never the desktop UI thread. Observe
        // completion of these bounded state changes before retiring the cache.
        const auto result = settings_ipc::TypedChannel{impl_->channel}.CallWithTimeout<HRESULT>(12000, "menu.invoke-stateful",
            token, position.x, position.y, invocationOwner.window, invocationOwner.process, invocationOwner.thread);
        timing.Record("completed");
        if (FAILED(result)) throw settings_ipc::ProtocolError("Shell state command failed: " +
            std::to_string(static_cast<unsigned long>(result)));
    }
    // Request acknowledgement only queues arbitrary extension invocation;
    // code is dispatched afterwards, so this does not wait for a dialog.
    else
    {
        settings_ipc::TypedChannel{impl_->channel}.CallWithTimeout<void>(1000, "menu.invoke", token, position.x, position.y,
            invocationOwner.window, invocationOwner.process, invocationOwner.thread);
        timing.Record("acknowledged");
    }
    auto process = impl_->process;
    impl_->detached = true;
    std::thread([process] {
        for (unsigned i = 0; i < 1200 && process->Running(); ++i)
            Sleep(100);
        process->Stop();
    }).detach();
}
namespace
{
struct CompressionFormatInfo
{
    const wchar_t* extension;
    const wchar_t* tarFlags;
    const wchar_t* tarOptions;
    const wchar_t* levelOption;
};

constexpr CompressionFormatInfo CompressionFormats[] = {
    {L".zip", L"--format=zip", L"zip:hdrcharset=UTF-8", L"zip:compression-level="},
    {L".7z", L"--format=7zip", L"", L"7zip:compression-level="},
    {L".tar", L"--format=pax", L"hdrcharset=UTF-8", nullptr},
    {L".tar.gz", L"--format=pax -z", L"hdrcharset=UTF-8", L"gzip:compression-level="},
    {L".tar.bz2", L"--format=pax -j", L"hdrcharset=UTF-8", L"bzip2:compression-level="},
    {L".tar.xz", L"--format=pax -J", L"hdrcharset=UTF-8", L"xz:compression-level="},
    {L".tar.zst", L"--format=pax --zstd", L"hdrcharset=UTF-8", L"zstd:compression-level="},
};
static_assert(std::size(CompressionFormats) == static_cast<size_t>(ArchiveCompression::Options));

constexpr DWORD ArchiveLevelGroup = 1000;
constexpr DWORD ArchiveLevelCombo = 1001;

class ArchiveFormatSelection final :
    public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IFileDialogEvents>
{
public:
    IFACEMETHODIMP OnTypeChange(IFileDialog* dialog) override
    {
        UINT index = 0;
        const auto result = dialog->GetFileTypeIndex(&index);
        if (FAILED(result) || !index || index > std::size(CompressionFormats)) return E_INVALIDARG;
        const auto& format = CompressionFormats[index - 1];
        ComPtr<IFileDialogCustomize> controls;
        if (SUCCEEDED(dialog->QueryInterface(IID_PPV_ARGS(&controls))))
            controls->SetControlState(ArchiveLevelCombo, format.levelOption ? CDCS_ENABLEDVISIBLE : CDCS_VISIBLE);
        return dialog->SetDefaultExtension(format.extension + 1);
    }
    IFACEMETHODIMP OnFileOk(IFileDialog*) override { return S_OK; }
    IFACEMETHODIMP OnFolderChanging(IFileDialog*, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP OnFolderChange(IFileDialog*) override { return S_OK; }
    IFACEMETHODIMP OnSelectionChange(IFileDialog*) override { return S_OK; }
    IFACEMETHODIMP OnShareViolation(IFileDialog*, IShellItem*, FDE_SHAREVIOLATION_RESPONSE* response) override
    {
        *response = FDESVR_DEFAULT;
        return S_OK;
    }
    IFACEMETHODIMP OnOverwrite(IFileDialog*, IShellItem*, FDE_OVERWRITE_RESPONSE* response) override
    {
        *response = FDEOR_DEFAULT;
        return S_OK;
    }
};

HRESULT ChooseArchiveDestination(HWND owner, const std::wstring& name, std::filesystem::path& destination,
    ArchiveCompression& format, const std::wstring& dialogTitle, const std::wstring& levelLabel, DWORD& level)
{
    ComPtr<IFileSaveDialog> dialog;
    auto result = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(result)) return result;
    constexpr COMDLG_FILTERSPEC filters[] = {{L"ZIP (*.zip)", L"*.zip"},
        {L"7z (*.7z)", L"*.7z"}, {L"TAR (*.tar)", L"*.tar"},
        {L"TAR + gzip (*.tar.gz)", L"*.tar.gz"}, {L"TAR + bzip2 (*.tar.bz2)", L"*.tar.bz2"},
        {L"TAR + XZ (*.tar.xz)", L"*.tar.xz"}, {L"TAR + Zstandard (*.tar.zst)", L"*.tar.zst"}};
    static_assert(std::size(filters) == std::size(CompressionFormats));
    FILEOPENDIALOGOPTIONS flags{};
    if (FAILED(result = dialog->GetOptions(&flags)) ||
        FAILED(result = dialog->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT |
            FOS_NOCHANGEDIR | FOS_STRICTFILETYPES)) ||
        FAILED(result = dialog->SetFileTypes(static_cast<UINT>(std::size(filters)), filters)) ||
        FAILED(result = dialog->SetDefaultExtension(L"zip")) ||
        FAILED(result = dialog->SetFileName(name.c_str()))) return result;
    ComPtr<IShellItem> folder;
    if (SUCCEEDED(SHCreateItemFromParsingName(destination.c_str(), nullptr, IID_PPV_ARGS(&folder))))
        dialog->SetFolder(folder.Get());
    if (FAILED(result = dialog->SetTitle(dialogTitle.c_str()))) return result;
    ComPtr<IFileDialogCustomize> controls;
    if (FAILED(result = dialog.As(&controls)) ||
        FAILED(result = controls->StartVisualGroup(ArchiveLevelGroup, levelLabel.c_str())) ||
        FAILED(result = controls->AddComboBox(ArchiveLevelCombo))) return result;
    for (DWORD value = 1; value <= 9; ++value)
        if (FAILED(result = controls->AddControlItem(ArchiveLevelCombo, value, std::to_wstring(value).c_str()))) return result;
    if (FAILED(result = controls->SetSelectedControlItem(ArchiveLevelCombo, 5)) ||
        FAILED(result = controls->EndVisualGroup())) return result;
    auto events = Microsoft::WRL::Make<ArchiveFormatSelection>();
    if (!events) return E_OUTOFMEMORY;
    DWORD cookie = 0;
    if (FAILED(result = dialog->Advise(events.Get(), &cookie))) return result;
    result = dialog->Show(owner);
    dialog->Unadvise(cookie);
    if (FAILED(result)) return result;
    if (FAILED(result = controls->GetSelectedControlItem(ArchiveLevelCombo, &level))) return result;
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(result = dialog->GetResult(&item)) || FAILED(result = item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
        return result;
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> ownedPath(path, CoTaskMemFree);
    destination = std::filesystem::path(ownedPath.get()).lexically_normal();
    UINT selected = 0;
    if (FAILED(result = dialog->GetFileTypeIndex(&selected))) return result;
    if (!selected || selected > std::size(CompressionFormats)) return E_INVALIDARG;
    format = static_cast<ArchiveCompression>(selected - 1);
    const auto suffix = CompressionFormats[selected - 1].extension;
    if (!Lower(destination.filename().native()).ends_with(suffix)) return E_INVALIDARG;
    return S_OK;
}

std::wstring QuoteArchivePath(std::wstring_view path)
{
    // Win32 paths cannot contain quotes. A directory root can end in a
    // backslash, which needs escaping before the closing argv quote.
    auto afterText = path.size();
    while (afterText && path[afterText - 1] == L'\\') --afterText;
    return L"\"" + std::wstring(path) + std::wstring(path.size() - afterText, L'\\') + L"\"";
}

std::filesystem::path SharedArchiveParent(const std::vector<std::filesystem::path>& paths)
{
    auto parent = paths.front().parent_path();
    for (const auto& path : paths)
    {
        const auto name = Lower(path.native());
        while (!parent.empty())
        {
            auto prefix = Lower(parent.native());
            if (!prefix.ends_with(L'\\')) prefix += L'\\';
            if (name.starts_with(prefix)) break;
            if (parent == parent.root_path()) return {};
            parent = parent.parent_path();
        }
    }
    return parent;
}

HRESULT CompressWindowsArchive(const std::vector<std::wstring>& selection, ArchiveCompression format, HWND owner,
    const std::wstring& dialogTitle, const std::wstring& levelLabel)
{
    if (selection.empty()) return E_INVALIDARG;
    const auto executable = ArchiveTarExecutable();
    if (executable.empty()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    std::vector<std::filesystem::path> paths;
    paths.reserve(selection.size());
    for (const auto& source : selection)
    {
        auto path = std::filesystem::path(source).lexically_normal();
        if (!path.is_absolute() || path.filename().empty() || path.native().find(L'"') != std::wstring::npos)
            return E_INVALIDARG;
        paths.push_back(std::move(path));
    }

    const auto& first = paths.front();
    const auto flags = GetFileAttributesW(first.c_str());
    if (flags == INVALID_FILE_ATTRIBUTES) return HRESULT_FROM_WIN32(GetLastError());
    const auto name = (flags & FILE_ATTRIBUTE_DIRECTORY ? first.filename() : first.stem()).wstring();
    const bool chooseDestination = format == ArchiveCompression::Options;
    auto destination = first.parent_path();
    DWORD level = 0;
    if (chooseDestination)
    {
        const auto result = ChooseArchiveDestination(owner, name, destination, format, dialogTitle, levelLabel, level);
        if (FAILED(result)) return result;
    }
    const auto& info = CompressionFormats[static_cast<size_t>(format)];
    const auto outputDirectory = chooseDestination ? destination.parent_path() : destination;
    const bool replaceDestination = chooseDestination && GetFileAttributesW(destination.c_str()) != INVALID_FILE_ATTRIBUTES;
    auto outputPrefix = Lower(outputDirectory.native());
    if (!outputPrefix.ends_with(L'\\')) outputPrefix += L'\\';
    for (const auto& path : paths)
    {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) return HRESULT_FROM_WIN32(GetLastError());
        const auto key = Lower(path.native());
        if ((chooseDestination && key == Lower(destination.native())) ||
            ((attributes & FILE_ATTRIBUTE_DIRECTORY) && outputPrefix.starts_with(key + L'\\')))
            return E_INVALIDARG;
    }

    GUID id{};
    const auto generated = CoCreateGuid(&id);
    if (FAILED(generated)) return generated;
    wchar_t idText[40]{};
    if (!StringFromGUID2(id, idText, static_cast<int>(std::size(idText)))) return E_FAIL;
    const auto temporary = outputDirectory / (std::wstring(L".SnowDesktop-") + idText + L".tmp");
    const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
    CloseHandle(file);
    struct TemporaryFile
    {
        const std::filesystem::path& path;
        ~TemporaryFile() { DeleteFileW(path.c_str()); }
    } cleanup{temporary};

    auto command = QuoteArchivePath(executable) + L" " + info.tarFlags;
    std::wstring tarOptions = info.tarOptions;
    if (level && info.levelOption)
    {
        if (!tarOptions.empty()) tarOptions += L',';
        tarOptions += std::wstring(info.levelOption) + std::to_wstring(level);
    }
    if (!tarOptions.empty()) command += L" --options " + tarOptions;
    command += L" -cf " + QuoteArchivePath(temporary.native());
    std::set<std::wstring> names;
    const bool repeatedName = std::any_of(paths.begin(), paths.end(), [&](const auto& path) {
        return !names.insert(Lower(path.filename().native())).second;
    });
    const auto sharedParent = repeatedName ? SharedArchiveParent(paths) : std::filesystem::path{};
    if (repeatedName && sharedParent.empty()) return HRESULT_FROM_WIN32(ERROR_DUP_NAME);
    auto sharedPrefix = sharedParent.native();
    if (!sharedPrefix.empty() && !sharedPrefix.ends_with(L'\\')) sharedPrefix += L'\\';
    for (const auto& path : paths)
    {
        const auto parent = repeatedName ? sharedParent : path.parent_path();
        const auto relative = repeatedName ? std::filesystem::path(path.native().substr(sharedPrefix.size())) : path.filename();
        if (relative.empty()) return E_INVALIDARG;
        auto member = relative.generic_wstring();
        // Explorer skips archive members starting with "./". Use a plain
        // member name and protect leading option/archive markers with a drive-
        // relative prefix, which bsdtar removes from the stored name.
        if (member.starts_with(L'-') || member.starts_with(L'@'))
        {
            const auto drive = parent.root_name().native();
            if (drive.size() != 2 || drive.back() != L':') return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
            member.insert(0, drive);
        }
        command += L" -C " + QuoteArchivePath(parent.native()) + L" " + QuoteArchivePath(member);
    }
    if (command.size() >= 32767) return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, outputDirectory.c_str(), &startup, &process)) return HRESULT_FROM_WIN32(GetLastError());
    CloseHandle(process.hThread);
    const auto waited = WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exitCode = 1;
    const bool succeeded = waited == WAIT_OBJECT_0 && GetExitCodeProcess(process.hProcess, &exitCode) && !exitCode;
    CloseHandle(process.hProcess);
    if (!succeeded) return E_FAIL;

    if (chooseDestination)
        return MoveFileExW(temporary.c_str(), destination.c_str(),
            MOVEFILE_WRITE_THROUGH | (replaceDestination ? MOVEFILE_REPLACE_EXISTING : 0u))
            ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    for (unsigned suffix = 1; suffix < 1000; ++suffix)
    {
        auto outputName = name;
        if (suffix > 1) outputName += L" (" + std::to_wstring(suffix) + L")";
        destination = outputDirectory / (outputName + info.extension);
        if (MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) return S_OK;
        const auto error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS) return HRESULT_FROM_WIN32(error);
    }
    return HRESULT_FROM_WIN32(ERROR_FILE_EXISTS);
}

HRESULT ExtractWindowsArchive(const std::wstring& path, HWND owner, std::wstring dialogTitle, const std::wstring& extractLabel,
    const std::wstring& showExtractedLabel)
{
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return HRESULT_FROM_WIN32(GetLastError());
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) return E_INVALIDARG;

    ComPtr<IShellItem> archive;
    auto status = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&archive));
    if (FAILED(status)) return status;
    ComPtr<IEnumShellItems> contents;
    status = archive->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&contents));
    if (FAILED(status)) return status;

    ComPtr<IFileSaveDialog> dialog;
    status = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(status)) return status;
    FILEOPENDIALOGOPTIONS options{};
    status = dialog->GetOptions(&options);
    if (FAILED(status)) return status;
    status = dialog->SetOptions((options & ~FOS_OVERWRITEPROMPT) | FOS_FORCEFILESYSTEM |
        FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    if (FAILED(status)) return status;
    if (dialogTitle.ends_with(L'…')) dialogTitle.pop_back();
    if (FAILED(status = dialog->SetTitle(dialogTitle.c_str()))) return status;
    ComPtr<IShellItem> parent;
    if (SUCCEEDED(archive->GetParent(&parent))) dialog->SetFolder(parent.Get());
    const std::filesystem::path source(path);
    auto name = source.stem();
    const auto extension = Lower(source.extension().native());
    if (Lower(name.extension().native()) == L".tar" &&
        (extension == L".gz" || extension == L".bz2" || extension == L".xz" || extension == L".zst"))
        name = name.stem();
    ComPtr<IFileDialogCustomize> controls;
    constexpr DWORD showExtracted = 1000;
    if (FAILED(status = dialog->SetFileName(name.c_str())) ||
        FAILED(status = dialog->SetOkButtonLabel(extractLabel.c_str())) ||
        FAILED(status = dialog.As(&controls)) ||
        FAILED(status = controls->AddCheckButton(showExtracted, showExtractedLabel.c_str(), TRUE))) return status;
    status = dialog->Show(owner);
    if (FAILED(status)) return status;
    BOOL open = FALSE;
    if (FAILED(controls->GetCheckButtonState(showExtracted, &open))) open = FALSE;

    ComPtr<IShellItem> destination;
    status = dialog->GetResult(&destination);
    if (FAILED(status)) return status;
    PWSTR destinationName = nullptr;
    status = destination->GetDisplayName(SIGDN_FILESYSPATH, &destinationName);
    if (FAILED(status)) return status;
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> destinationPath(destinationName, CoTaskMemFree);
    if (!CreateDirectoryW(destinationPath.get(), nullptr))
    {
        const auto error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS) return HRESULT_FROM_WIN32(error);
        const auto destinationAttributes = GetFileAttributesW(destinationPath.get());
        if (destinationAttributes == INVALID_FILE_ATTRIBUTES || !(destinationAttributes & FILE_ATTRIBUTE_DIRECTORY))
            return HRESULT_FROM_WIN32(error);
    }
    status = SHCreateItemFromParsingName(destinationPath.get(), nullptr,
        IID_PPV_ARGS(destination.ReleaseAndGetAddressOf()));
    if (FAILED(status)) return status;
    ComPtr<IFileOperation> operation;
    status = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&operation));
    if (FAILED(status)) return status;
    if (owner) operation->SetOwnerWindow(owner);
    status = operation->CopyItems(contents.Get(), destination.Get());
    if (FAILED(status)) return status;
    status = operation->PerformOperations();
    if (FAILED(status)) return status;
    BOOL cancelled = FALSE;
    status = operation->GetAnyOperationsAborted(&cancelled);
    if (FAILED(status)) return status;
    if (cancelled) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    if (open)
        ShellExecuteW(owner, L"open", destinationPath.get(), nullptr, nullptr, SW_SHOWNORMAL);
    return S_OK;
}
void CompressArchiveFromMenu(std::vector<std::wstring> paths, ArchiveCompression format, HWND owner)
{
    const auto origin = ShellInvocationOwner::Capture(owner);
    const auto source = paths.front();
    try
    {
        std::thread([paths = std::move(paths), format, origin,
            dialogTitle = std::wstring(_LW("app.menu.archive.otherOptions")),
            levelLabel = std::wstring(_LW("app.menu.archive.compressionLevel"))] {
            HRESULT result = OleInitialize(nullptr);
            if (SUCCEEDED(result))
            {
                try { result = CompressWindowsArchive(paths, format, origin.Resolve(), dialogTitle, levelLabel); }
                catch (...) { result = E_FAIL; }
                OleUninitialize();
            }
            if (FAILED(result)) operation_feedback::Report({"app.operation.fileFailed", paths.front(), static_cast<DWORD>(result)});
        }).detach();
    }
    catch (...)
    {
        operation_feedback::Report({"app.operation.fileFailed", source, ERROR_NOT_ENOUGH_MEMORY});
    }
}
} // namespace

void ExtractArchiveFromMenu(std::wstring path, HWND owner, std::function<void(bool)> completed)
{
    const auto origin = ShellInvocationOwner::Capture(owner);
    try
    {
        std::thread([path = std::move(path), origin, completed,
            dialogTitle = std::wstring(_LW("app.menu.archive.extractAll")),
            extractLabel = std::wstring(_LW("app.menu.archive.extract")),
            showExtractedLabel = std::wstring(_LW("app.menu.archive.showExtracted"))] {
            HRESULT result = OleInitialize(nullptr);
            if (SUCCEEDED(result))
            {
                try { result = ExtractWindowsArchive(path, origin.Resolve(), dialogTitle, extractLabel, showExtractedLabel); }
                catch (...) { result = E_FAIL; }
                OleUninitialize();
            }
            if (completed) completed(SUCCEEDED(result) || result == HRESULT_FROM_WIN32(ERROR_CANCELLED));
        }).detach();
    }
    catch (...)
    {
        if (completed) completed(false);
    }
}

struct NativeMenuSession::Impl
{
    static thread_local std::unique_ptr<Impl> idle;
    settings_ipc::Channel channel;
    std::shared_ptr<settings_ipc::SettingsProcess> process = std::make_shared<settings_ipc::SettingsProcess>();
    std::optional<NativeMenuResult> result;
    ULONGLONG started = GetTickCount64();
    ULONGLONG born = started;
    std::uint64_t registryRevision = 0;
    unsigned uses = 0;
    DWORD timeout = 8000;
    bool showing = false, invoked = false, reusable = false, delivered = false;
    bool preparationOnly = false, preparationReady = false, preparationFailed = false;
    ~Impl()
    {
        channel.Close();
        if (!invoked) process->Stop();
        else std::thread([child = process] {
            for (unsigned i = 0; i < 1200 && child->Running(); ++i) Sleep(100);
            child->Stop();
        }).detach();
    }
};
thread_local std::unique_ptr<NativeMenuSession::Impl> NativeMenuSession::Impl::idle;
bool NativeMenuSession::PrepareWorker(const Request& request)
{
    try
    {
        const auto notifications = SharedRegistryNotifications();
        std::uint64_t revision = 0;
        { std::lock_guard lock(notifications->mutex); revision = notifications->Poll(); }
        if (Impl::idle && Impl::idle->process->Running() && Impl::idle->registryRevision == revision &&
            GetTickCount64() - Impl::idle->born < kWorkerLifetimeMs && !Impl::idle->preparationFailed &&
            (!Impl::idle->preparationOnly || Impl::idle->preparationReady ||
                GetTickCount64() - Impl::idle->started < Impl::idle->timeout))
            return !Impl::idle->preparationOnly || Impl::idle->preparationReady;
        Impl::idle.reset();
        auto worker = std::make_unique<Impl>();
        worker->registryRevision = revision;
        worker->preparationOnly = true;
        settings_ipc::TypedChannel{worker->channel}.Bind<void, bool>("menu.native-prepared", [p = worker.get()](bool ready) {
            p->preparationReady = ready; p->preparationFailed = !ready;
            MenuTrace("native_preparation", ready ? "ready" : "failed", double(GetTickCount64() - p->started));
        });
        worker->process->Start(worker->channel, L"--shell-menu-helper");
        settings_ipc::TypedChannel{worker->channel}.Notify("menu.native-prepare", ShellMenuRequest(request));
        Impl::idle = std::move(worker);
        IdleWorkerTimer<Impl>::Parked();
    }
    catch (...) { /* Optional preparation cannot prevent the custom menu. */ }
    return false;
}
NativeMenuSelection NativeMenuSelection::Capture(IShellFolder* folder, UINT count, PCUITEMID_CHILD_ARRAY children)
{
    if (!folder || !children || !count || count > 256) throw settings_ipc::ProtocolError("invalid native selection");
    Pidl parent;
    if (FAILED(SHGetIDListFromObject(folder, &parent.value)) || !parent.value)
        throw settings_ipc::ProtocolError("cannot retain native selection parent");
    size_t total = 0;
    const auto copy = [&](PCUIDLIST_RELATIVE id) {
        const auto length = id ? ILGetSize(id) : 0;
        if (length < sizeof(USHORT) || length > 65536 || (total += length) > 2 * 1024 * 1024)
            throw settings_ipc::ProtocolError("invalid native selection size");
        const auto* bytes = reinterpret_cast<const unsigned char*>(id);
        return std::vector<unsigned char>(bytes, bytes + length);
    };
    NativeMenuSelection snapshot;
    snapshot.parent = copy(parent.value);
    for (UINT i = 0; i < count; ++i) snapshot.children.push_back(copy(children[i]));
    return snapshot;
}
NativeMenuSession::NativeMenuSession(const Request& request, POINT point, HWND owner,
    NativeMenuSelection selection, DWORD timeoutMs)
{
    MenuTiming launch("native_session.launch");
    const auto notifications = SharedRegistryNotifications();
    std::uint64_t revision = 0;
    { std::lock_guard lock(notifications->mutex); revision = notifications->Poll(); }
    if (Impl::idle && Impl::idle->process->Running() && Impl::idle->registryRevision == revision &&
        GetTickCount64() - Impl::idle->born < kWorkerLifetimeMs && Impl::idle->uses < kMaximumWarmQueries &&
        !Impl::idle->preparationFailed && (!Impl::idle->preparationOnly || Impl::idle->preparationReady))
        impl_ = std::move(Impl::idle);
    else { Impl::idle.reset(); impl_ = std::make_unique<Impl>(); }
    impl_->started = GetTickCount64();
    impl_->registryRevision = revision;
    ++impl_->uses;
    impl_->showing = impl_->invoked = impl_->reusable = impl_->delivered = false;
    impl_->result.reset();
    impl_->preparationOnly = false;
    impl_->timeout = std::clamp<DWORD>(timeoutMs, 100, 8000);
    settings_ipc::TypedChannel{impl_->channel}.Bind<void>("menu.native-showing", [p = impl_.get()] {
        p->showing = true;
        MenuTrace("native_session.showing", "ready", double(GetTickCount64() - p->started));
    });
    settings_ipc::TypedChannel{impl_->channel}.Bind<void, NativeMenuResult>("menu.native-result", [p = impl_.get()](NativeMenuResult result) {
        p->reusable = result.ok && !result.invoked && (result.verb.empty() || result.verb.starts_with("prepared:"));
        p->invoked = result.invoked; p->result = std::move(result);
    });
    const bool reused = impl_->process->Running();
    if (!reused) impl_->process->Start(impl_->channel, L"--shell-menu-helper");
    AllowSetForegroundWindow(impl_->process->ProcessId());
    const auto origin = ShellInvocationOwner::Capture(owner);
    settings_ipc::TypedChannel{impl_->channel}.Notify("menu.native", ShellMenuRequest(request), selection, point.x, point.y, origin.window, origin.process, origin.thread,
        reinterpret_cast<std::uint64_t>(GetForegroundWindow()));
    launch.Record(reused ? "reused" : "scheduled");
}
NativeMenuSession::~NativeMenuSession()
{
    // A live popup, failed preparation or executed command never enters the
    // idle pool. Reuse only a completed cancellation; rebuild every target.
    if (impl_ && impl_->delivered && impl_->reusable && impl_->process->Running() &&
        impl_->uses < kMaximumWarmQueries && GetTickCount64() - impl_->born < kWorkerLifetimeMs)
    {
        Impl::idle = std::move(impl_);
        IdleWorkerTimer<Impl>::Parked();
    }
}
bool NativeMenuSession::Preparing() const { return !impl_->showing && !impl_->result; }
std::optional<NativeMenuResult> NativeMenuSession::Poll()
{
    if (impl_->delivered) return {};
    if (!impl_->result && (!impl_->process->Running() ||
        (!impl_->showing && GetTickCount64() - impl_->started >= impl_->timeout)))
        impl_->result = NativeMenuResult{false, false, {}, "native menu helper stopped or timed out"};
    if (impl_->result) impl_->delivered = true;
    return std::exchange(impl_->result, {});
}

std::optional<int> TryRunHelper(QueryExecutor query, InvokeExecutor invoke, StartPinExecutor startPin,
    NativePopupExecutor nativePopup)
{
    if (!settings_ipc::IsSettingsProcessCommand(L"--shell-menu-helper"))
        return {};
    // The host supplies physical screen coordinates. Helpers bypass the
    // desktop's later DPI initialization and must establish the same context
    // before creating any menu owner or Shell view window.
    struct DpiScope
    {
        DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        ~DpiScope() { if (previous) SetThreadDpiAwarenessContext(previous); }
    } dpiScope;
    if (FAILED(OleInitialize(nullptr)))
        return ERROR_DLL_INIT_FAILED;
    int result = 0;
    try
    {
        settings_ipc::Channel channel;
        settings_ipc::OpenInheritedSettingsChannel(channel, L"--shell-menu-helper");
        Host host(std::move(startPin));
        host.progress = [&](const auto &stage) { MenuTrace("helper.stage", stage); settings_ipc::TypedChannel{channel}.Notify("menu.progress", stage); };
        host.rootPreview = [&](Reply roots) { settings_ipc::TypedChannel{channel}.Notify("menu.roots", std::move(roots)); };
        bool preparationReceived = false;
        bool actualQueryReceived = false;
        bool invocationQueued = false;
        ULONGLONG lastQuery = GetTickCount64();
        ULONGLONG invokedAt = 0, dispatchedAt = 0;
        channel.SetDisconnected([&] {
            if (!invocationQueued)
                PostQuitMessage(0);
        });
        settings_ipc::TypedChannel{channel}.Bind<void, Request>("menu.native-prepare", [&](Request request) {
            if (actualQueryReceived || invocationQueued || preparationReceived) return;
            preparationReceived = true;
            channel.Post([&, request = std::move(request)] {
                bool ready = false;
                try { host.NativePackages(); host.providers.Load(request); ready = true; }
                catch (...) { /* The real request uses its supervised cold path. */ }
                lastQuery = GetTickCount64();
                settings_ipc::TypedChannel{channel}.Notify("menu.native-prepared", ready);
            });
        });
        settings_ipc::TypedChannel{channel}.Bind<void, Request, NativeMenuSelection, LONG, LONG, std::uint64_t, DWORD, DWORD, std::uint64_t>("menu.native",
            [&](Request request, NativeMenuSelection selection, LONG x, LONG y, std::uint64_t owner, DWORD ownerProcess, DWORD ownerThread, std::uint64_t foreground) {
            if (actualQueryReceived || invocationQueued) return;
            actualQueryReceived = invocationQueued = true;
            dispatchedAt = GetTickCount64();
            channel.Post([&, request = std::move(request), selection = std::move(selection), x, y, owner, ownerProcess, ownerThread, foreground] {
                UINT token = 0;
                NativeMenuResult result;
                const ShellInvocationOwner origin{owner, ownerProcess, ownerThread};
                if (const HWND sourceOwner = origin.Resolve())
                {
                    // Ownership survives the process boundary: source panels
                    // and their edit controls recognize this activation as an
                    // internal menu, while unrelated windows still deactivate.
                    SetWindowLongPtrW(host.window, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(sourceOwner));
                    if (GetWindow(host.window, GW_OWNER) != sourceOwner)
                    {
                        settings_ipc::TypedChannel{channel}.Notify("menu.native-result", NativeMenuResult{false, false, {}, "cannot attach native menu owner"});
                        invokedAt = GetTickCount64();
                        return;
                    }
                }
                if (nativePopup)
                    result = nativePopup(request, {x, y});
                else
                {
                    // Notify only after the expensive query, so preparation
                    // retains its deadline while a user's open menu does not.
                    host.progress = [&](const auto& stage) { MenuTrace("native_helper.stage", stage); };
                    host.rootPreview = {};
                    host.nativePopup = true;
                    if (!host.PrepareNative(request, selection, {x, y})) result = {false, false, {}, "native menu query failed"};
                    else if (request.catalogueOnly)
                    {
                        auto& source = *host.nativeRoot;
                        host.MenuMessage(source, WM_INITMENUPOPUP, reinterpret_cast<WPARAM>(source.menu), 0);
                        result = {true, false, "prepared:" + std::to_string(GetMenuItemCount(source.menu)), {}};
                    }
                    else
                    {
                        const HWND active = GetForegroundWindow();
                        DWORD activeProcess = 0; GetWindowThreadProcessId(active, &activeProcess);
                        if (active && reinterpret_cast<std::uint64_t>(active) != foreground &&
                            reinterpret_cast<std::uint64_t>(active) != owner && activeProcess != GetCurrentProcessId())
                            result = {true, false, {}, {}};
                        else
                        {
                            settings_ipc::TypedChannel{channel}.Notify("menu.native-showing");
                            result = host.ShowNative({x, y}, token);
                        }
                    }
                }
                if (result.ok && (result.verb == "rename" || result.verb == "delete"))
                {
                    if (const HWND target = origin.Resolve())
                    {
                        AllowSetForegroundWindow(ownerProcess);
                        SetForegroundWindow(target);
                    }
                }
                ShowWindow(host.window, SW_HIDE);
                if (!token && result.ok && !result.invoked && (result.verb.empty() || result.verb.starts_with("prepared:")))
                {
                    // Reuse the apartment/factories only. PrepareNative retires
                    // old menus and clears all executable mappings next time.
                    actualQueryReceived = invocationQueued = false;
                    dispatchedAt = invokedAt = 0;
                    lastQuery = GetTickCount64();
                }
                else invokedAt = GetTickCount64();
                settings_ipc::TypedChannel{channel}.Notify("menu.native-result", result);
                if (token) host.Invoke(token, {x, y}, {owner, ownerProcess, ownerThread});
            });
        });
        settings_ipc::TypedChannel{channel}.Bind<void>("menu.prepare", [&] {
            if (actualQueryReceived || invocationQueued || preparationReceived) return;
            preparationReceived = true;
            // Prepare only the supervised STA, channel and owner HWND. No
            // temporary TXT or target menu is queried before a real request.
            settings_ipc::TypedChannel{channel}.Notify("menu.prepared", true);
        });
        settings_ipc::TypedChannel{channel}.Bind<void, Request>("menu.query", [&](const Request& request) {
            if (invocationQueued) return;
            actualQueryReceived = true;
            lastQuery = GetTickCount64();
            auto reply = query ? query(request) : host.Query(request);
            if (reply.ok && request.fileMenuScope == FileMenuScope::All)
            {
                unsigned contexts = 0;
                if (request.background || request.context == Context::Desktop)
                    contexts = ContextBit(ResolveContext(request));
                else for (const auto &path : request.paths)
                {
                    const auto attributes = GetFileAttributesW(path.c_str());
                    if (attributes == INVALID_FILE_ATTRIBUTES) { contexts = 0; break; }
                    contexts |= ContextBit(attributes & FILE_ATTRIBUTE_DIRECTORY ? Context::Folder : Context::File);
                }
                // This separate notification leaves persisted Reply data intact.
                // Network/reconnect waits stay within the helper's query deadline.
                settings_ipc::TypedChannel{channel}.Notify("menu.selection_contexts", contexts);
            }
            settings_ipc::TypedChannel{channel}.Notify("menu.reply", std::move(reply));
        });
        settings_ipc::TypedChannel{channel}.Bind<void>("menu.release", [&] {
            if (invocationQueued) return;
            host.ReleaseMenu();
            settings_ipc::TypedChannel{channel}.Notify("menu.released");
        });
        settings_ipc::TypedChannel{channel}.Bind<void, UINT, LONG, LONG, std::uint64_t, DWORD, DWORD>("menu.invoke",
            [&](UINT token, LONG x, LONG y, std::uint64_t ownerWindow, DWORD ownerProcess, DWORD ownerThread) {
            if (invocationQueued)
                return;
            invocationQueued = true;
            dispatchedAt = GetTickCount64();
            channel.Post([&, token, x, y, ownerWindow, ownerProcess, ownerThread] {
                if (invoke) invoke(token, {x, y});
                else host.Invoke(token, {x, y}, {ownerWindow, ownerProcess, ownerThread});
                invokedAt = GetTickCount64();
            });
        });
        settings_ipc::TypedChannel{channel}.Bind<HRESULT, UINT, LONG, LONG, std::uint64_t, DWORD, DWORD>("menu.invoke-stateful",
            [&](UINT token, LONG x, LONG y, std::uint64_t ownerWindow, DWORD ownerProcess, DWORD ownerThread) {
            if (invocationQueued || (!invoke && !host.Stateful(token))) return E_INVALIDARG;
            invocationQueued = true;
            dispatchedAt = GetTickCount64();
            HRESULT execution = S_OK;
            if (invoke) invoke(token, {x, y});
            else execution = host.Invoke(token, {x, y}, {ownerWindow, ownerProcess, ownerThread});
            invokedAt = GetTickCount64();
            return execution;
        });
        MSG msg{};
        bool running = true;
        while (running)
        {
            const auto now = GetTickCount64();
            const auto deadline = dispatchedAt ? dispatchedAt + 120000 : lastQuery + kWorkerLifetimeMs;
            if (now >= deadline) break;
            // IPC arrives via messages. Only a dispatched command needs to
            // check for modeless windows while waiting for its handoff.
            auto wait = static_cast<DWORD>(deadline - now);
            if (dispatchedAt) wait = std::min<DWORD>(wait, 100);
            MsgWaitForMultipleObjectsEx(0, nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                if (msg.message == WM_QUIT)
                {
                    running = false;
                    break;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            // Keep modeless extension dialogs alive; only exit after all visible
            // process windows close, with a short asynchronous handoff grace.
            if (invokedAt && GetTickCount64() - invokedAt > 3000)
            {
                bool visible = false;
                EnumWindows(
                    [](HWND w, LPARAM p) -> BOOL {
                        DWORD process = 0;
                        GetWindowThreadProcessId(w, &process);
                        if (process == GetCurrentProcessId() && IsWindowVisible(w))
                            *reinterpret_cast<bool *>(p) = true;
                        return TRUE;
                    },
                    reinterpret_cast<LPARAM>(&visible));
                if (!visible)
                    break;
            }
        }
        if (host.nativePopup)
        {
            // A native copy/cut provider can publish a delayed OLE IDataObject.
            // Materialize our own clipboard data before retiring its STA; never
            // flush a clipboard subsequently owned by another application.
            DWORD clipboardProcess = 0;
            const HWND clipboardOwner = GetClipboardOwner();
            if (clipboardOwner && GetWindowThreadProcessId(clipboardOwner, &clipboardProcess) &&
                clipboardProcess == GetCurrentProcessId())
            {
                const HRESULT flushed = OleFlushClipboard();
                MenuTrace("native_session.clipboard", SUCCEEDED(flushed) ? "retained" : "flush_failed");
            }
        }
    }
    catch (...)
    {
        result = ERROR_INVALID_DATA;
    }
    OleUninitialize();
    return result;
}
bool CanQueryOriginalShortcutObjects(const Request &request)
{
    return !request.background && !request.catalogueOnly && !request.startPinOnly &&
        request.context != Context::Desktop && request.sourceClsid.empty() && request.sourceKey.empty() &&
        std::any_of(request.paths.begin(), request.paths.end(), [](const auto &path) {
            return lstrcmpiW(PathFindExtensionW(path.c_str()), L".lnk") == 0;
        });
}
Context ResolveContext(const Request &request)
{
    if (request.context >= Context::File && request.context <= Context::Desktop)
        return request.context;
    if (request.background)
        return Context::FolderBackground;
    bool allFolders = !request.paths.empty();
    for (const auto &path : request.paths)
    {
        const auto attributes = GetFileAttributesW(path.c_str());
        allFolders &= attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    return allFolders ? Context::Folder : Context::File;
}
std::vector<Entry> VisibleEntries(const Preferences &prefs, const std::vector<Entry> &entries, const Request &request)
{
    const auto context = ResolveContext(request);
    bool mixed = false;
    if (context == Context::File && request.context == Context::Automatic)
        for (const auto &path : request.paths)
        {
            const auto attributes = GetFileAttributesW(path.c_str());
            mixed |= attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        }
    std::vector<Entry> result;
    for (const auto &entry : entries)
    {
        if (entry.separator)
        {
            if (!result.empty() && !result.back().separator)
                result.push_back(entry);
        }
        else if (!IsHidden(prefs, MenuEntryVisibilityId(prefs, entry, context), context) &&
                 !(mixed && IsHidden(prefs, MenuEntryVisibilityId(prefs, entry, Context::Folder), Context::Folder)))
            result.push_back(entry);
    }
    while (!result.empty() && result.back().separator)
        result.pop_back();
    return result;
}
} // namespace snowdesktop::shell_extensions
