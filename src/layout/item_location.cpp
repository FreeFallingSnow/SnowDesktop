#include "item_location.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <filesystem>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace snowdesktop::item_location
{
namespace
{

using Microsoft::WRL::ComPtr;

std::wstring ShellDisplayName(IShellItem& item, SIGDN format)
{
    PWSTR value = nullptr;
    if (FAILED(item.GetDisplayName(format, &value)) || !value) return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> name(value, CoTaskMemFree);
    return name.get();
}

ComPtr<IShellItem> ParseShellAddress(const std::wstring& address)
{
    ComPtr<IShellItem> item;
    if (!address.empty())
        SHCreateItemFromParsingName(address.c_str(), nullptr, IID_PPV_ARGS(item.GetAddressOf()));
    return item;
}

ComPtr<IShellLibrary> LoadLibraryItem(IShellItem& item)
{
    ComPtr<IShellLibrary> library;
    if (FAILED(SHLoadLibraryFromItem(&item, STGM_READ, IID_PPV_ARGS(library.GetAddressOf()))))
        library.Reset();
    return library;
}

std::wstring LibraryDefinitionPath(IShellItem& item, const std::wstring& address)
{
    if (auto path = ShellDisplayName(item, SIGDN_FILESYSPATH); !path.empty()) return path;
    if (std::filesystem::path(address).is_absolute()) return address;

    ComPtr<IShellItem> parent;
    ComPtr<IShellItem> libraries;
    int comparison = 0;
    if (FAILED(item.GetParent(parent.GetAddressOf())) || !parent ||
        FAILED(SHGetKnownFolderItem(FOLDERID_Libraries, KF_FLAG_DEFAULT, nullptr,
            IID_PPV_ARGS(libraries.GetAddressOf()))) || !libraries ||
        FAILED(parent->Compare(libraries.Get(), SICHINT_CANONICAL, &comparison)) || comparison != 0)
        return {};

    // Built-in libraries can have a GUID as their parent-relative parsing name.
    // The desktop-absolute parsing address carries the actual definition filename.
    const auto fileName = std::filesystem::path(address).filename();
    if (fileName.empty() || !IsLibraryAddress(fileName.native())) return {};
    PWSTR directory = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Libraries, KF_FLAG_DEFAULT, nullptr, &directory)) || !directory)
        return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> location(directory, CoTaskMemFree);
    return (std::filesystem::path(location.get()) / fileName).wstring();
}

bool HasLinkExtension(const std::wstring& path)
{
    const wchar_t* extension = PathFindExtensionW(path.c_str());
    return extension && lstrcmpiW(extension, L".lnk") == 0;
}

std::wstring ExpandEnvironmentPath(const std::wstring& path)
{
    if (path.empty())
        return {};

    const DWORD required = ExpandEnvironmentStringsW(path.c_str(), nullptr, 0);
    if (required == 0)
        return path;

    std::vector<wchar_t> expanded(required);
    if (ExpandEnvironmentStringsW(path.c_str(), expanded.data(), required) == 0)
        return path;
    return expanded.data();
}

ComPtr<IShellLinkW> LoadShellLink(const std::wstring& linkPath)
{
    ComPtr<IShellLinkW> shellLink;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(shellLink.GetAddressOf()))) ||
        !shellLink)
        return {};

    ComPtr<IPersistFile> persistFile;
    if (FAILED(shellLink.As(&persistFile)) ||
        FAILED(persistFile->Load(linkPath.c_str(), STGM_READ)))
        return {};

    return shellLink;
}

std::wstring ReadRawShellLinkPath(IShellLinkW& shellLink)
{
    std::vector<wchar_t> target(32768);
    if (shellLink.GetPath(target.data(), static_cast<int>(target.size()),
            nullptr, SLGP_RAWPATH) != S_OK)
        return {};
    return ExpandEnvironmentPath(target.data());
}

std::wstring ResolveShellLinkTarget(const std::wstring& linkPath, bool includeLibrary = false)
{
    const auto shellLink = LoadShellLink(linkPath);
    if (!shellLink) return {};

    // Keep the stored path for stale links without letting the Shell search
    // local volumes for a missing target. SLR_NO_UI alone still uses the
    // default three-second resolution timeout.
    shellLink->Resolve(nullptr,
        SLR_NO_UI | SLR_NOUPDATE | SLR_NOSEARCH | SLR_NOTRACK);

    if (auto path = ReadRawShellLinkPath(*shellLink.Get()); !path.empty())
        return path;

    PIDLIST_ABSOLUTE targetPidl = nullptr;
    if (SUCCEEDED(shellLink->GetIDList(&targetPidl)) && targetPidl)
    {
        std::unique_ptr<std::remove_pointer_t<PIDLIST_ABSOLUTE>, decltype(&CoTaskMemFree)>
            id(targetPidl, CoTaskMemFree);
        if (includeLibrary)
        {
            ComPtr<IShellItem> item;
            if (SUCCEEDED(SHCreateItemFromIDList(id.get(), IID_PPV_ARGS(item.GetAddressOf()))) && item)
                if (auto library = IdentifyLibrary(*item.Get())) return std::move(library->address);
        }
        wchar_t fileSystemPath[MAX_PATH]{};
        const bool converted =
            SHGetPathFromIDListW(id.get(), fileSystemPath) != FALSE;
        if (converted && fileSystemPath[0] != L'\0')
            return fileSystemPath;
    }

    return {};
}

} // namespace

bool IsLibraryAddress(std::wstring_view address) noexcept
{
    constexpr std::wstring_view extension = L".library-ms";
    return address.size() >= extension.size() &&
        _wcsnicmp(address.data() + address.size() - extension.size(), extension.data(), extension.size()) == 0;
}

bool IsStoredLibraryShortcut(const std::wstring& path)
{
    if (!HasLinkExtension(path)) return false;
    const auto link = LoadShellLink(path);
    if (!link) return false;
    if (IsLibraryAddress(ReadRawShellLinkPath(*link.Get()))) return true;
    PIDLIST_ABSOLUTE target = nullptr;
    if (FAILED(link->GetIDList(&target)) || !target) return false;
    std::unique_ptr<std::remove_pointer_t<PIDLIST_ABSOLUTE>, decltype(&CoTaskMemFree)> id(target, CoTaskMemFree);
    ComPtr<IShellItem> item;
    return SUCCEEDED(SHCreateItemFromIDList(id.get(), IID_PPV_ARGS(item.GetAddressOf()))) && item &&
        IsLibraryAddress(ShellDisplayName(*item.Get(), SIGDN_DESKTOPABSOLUTEPARSING));
}

std::optional<LibraryIdentity> IdentifyLibrary(IShellItem& item)
{
    // The folder picker returns an IShellItem even when SIGDN_FILESYSPATH
    // cannot describe its selection. Keep the address that Shell can reopen.
    const auto address = ShellDisplayName(item, SIGDN_DESKTOPABSOLUTEPARSING);
    if (!IsLibraryAddress(address) || !LoadLibraryItem(item)) return std::nullopt;
    return LibraryIdentity{address, ShellDisplayName(item, SIGDN_NORMALDISPLAY)};
}

std::optional<LibraryLocations> ReadLibraryLocations(const std::wstring& address)
{
    const auto item = ParseShellAddress(address);
    if (!item) return std::nullopt;
    const auto library = LoadLibraryItem(*item.Get());
    if (!library) return std::nullopt;

    ComPtr<IShellItemArray> items;
    DWORD count = 0;
    if (FAILED(library->GetFolders(LFF_FORCEFILESYSTEM, IID_PPV_ARGS(items.GetAddressOf()))) ||
        !items || FAILED(items->GetCount(&count))) return std::nullopt;

    LibraryLocations result;
    result.members.reserve(count);
    result.displayName = ShellDisplayName(*item.Get(), SIGDN_NORMALDISPLAY);
    result.definitionPath = LibraryDefinitionPath(*item.Get(), address);
    for (DWORD index = 0; index < count; ++index)
    {
        ComPtr<IShellItem> member;
        if (FAILED(items->GetItemAt(index, member.GetAddressOf())) || !member) return std::nullopt;
        auto path = ShellDisplayName(*member.Get(), SIGDN_FILESYSPATH);
        if (path.empty()) return std::nullopt;
        auto name = ShellDisplayName(*member.Get(), SIGDN_NORMALDISPLAY);
        result.members.push_back({std::move(path), std::move(name)});
    }
    return result;
}

std::wstring ReadStoredShortcutPath(const std::wstring& path)
{
    const auto link = LoadShellLink(path);
    return link ? ReadRawShellLinkPath(*link.Get()) : std::wstring{};
}

std::wstring ResolveRevealPath(const std::wstring& path)
{
    if (path.empty())
        return {};

    if (HasLinkExtension(path))
    {
        std::wstring target = ResolveShellLinkTarget(path);
        if (!target.empty() &&
            GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES)
            return target;
    }

    return path;
}

FolderTarget ResolveFolderTarget(const std::wstring& path)
{
    if (path.empty())
        return {};

    if (HasLinkExtension(path))
        return ProbeFolderTarget(ResolveShellLinkTarget(path, true), FolderTargetKind::Shortcut);
    return ProbeFolderTarget(path, FolderTargetKind::Directory);
}

FolderTarget ProbeFolderTarget(const std::wstring& path, FolderTargetKind kind)
{
    if (path.empty())
        return {};

    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (IsLibraryAddress(path) &&
        (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)))
    {
        const auto item = ParseShellAddress(path);
        if (item)
            if (auto library = IdentifyLibrary(*item.Get()))
                return {std::move(library->address), FolderTargetKind::Library, true};
        return {};
    }
    if (attributes == INVALID_FILE_ATTRIBUTES &&
        kind != FolderTargetKind::Shortcut)
        return {};
    if (attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
        return {};

    return {path, kind, attributes != INVALID_FILE_ATTRIBUTES};
}

bool CanReveal(const std::wstring& path)
{
    // An existing shortcut can always be revealed even when its target is
    // unavailable. Avoid resolving it while a context menu is being built.
    return !path.empty() &&
        GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool Reveal(HWND owner, const std::wstring& path)
{
    const std::wstring resolved = ResolveRevealPath(path);
    if (resolved.empty() ||
        GetFileAttributesW(resolved.c_str()) == INVALID_FILE_ATTRIBUTES)
        return false;

    const std::wstring parameters = L"/select,\"" + resolved + L"\"";
    HINSTANCE result = ShellExecuteW(owner, L"open", L"explorer.exe",
        parameters.c_str(), nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32;
}

} // namespace snowdesktop::item_location
