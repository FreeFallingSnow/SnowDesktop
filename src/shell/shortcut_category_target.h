#pragma once

#include "layout/category_collection_rules.h"
#include "shortcut_application_rules.h"
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <propkey.h>
#include <wrl/client.h>

namespace snowdesktop::category_collection_rules
{
// AppsFolder links can expose only a Win32 AppID as their parsing name. The
// identity belongs to the target Shell item, not necessarily the .lnk itself.
inline bool HasApplicationsShellLinkPidlTarget(IShellLinkW* link)
{
    if (!link) return false;
    PIDLIST_ABSOLUTE targetPidl = nullptr;
    if (FAILED(link->GetIDList(&targetPidl)) || !targetPidl) return false;
    Microsoft::WRL::ComPtr<IShellItem2> item;
    const HRESULT created = SHCreateItemFromIDList(targetPidl, IID_PPV_ARGS(&item));
    CoTaskMemFree(targetPidl);
    if (FAILED(created) || !item) return false;
    const auto property = [&](const PROPERTYKEY& key) {
        std::wstring result;
        PWSTR value = nullptr;
        if (SUCCEEDED(item->GetString(key, &value)) && value) result = value;
        CoTaskMemFree(value);
        return result;
    };
    return snowdesktop::shortcut_application_rules::IsApplicationsShellLinkTarget(
        {}, {}, property(PKEY_AppUserModel_ID), property(PKEY_Link_TargetParsingPath), false);
}

// Load only the shortcut's saved target; never Resolve it, launch it, or ask
// Shell to search for a missing target. Normal UI filtering uses cached results.
inline ShortcutTarget ReadShellLinkTarget(IShellLinkW* link)
{
    namespace rules = snowdesktop::shortcut_application_rules;
    ShortcutTarget result;
    result.classified = true;
    if (!link) return result;
    wchar_t target[32768]{};
    WIN32_FIND_DATAW saved{};
    if (SUCCEEDED(link->GetPath(target, static_cast<int>(std::size(target)), &saved, 0)) && target[0])
    {
        const DWORD attributes = GetFileAttributesW(target);
        result.directory = ((attributes == INVALID_FILE_ATTRIBUTES ? saved.dwFileAttributes :
            attributes) & FILE_ATTRIBUTE_DIRECTORY) != 0;
        result.extension = PathFindExtensionW(target);
        for (auto& ch : result.extension) ch = static_cast<wchar_t>(std::towupper(ch));
    }
    auto property = [&](const PROPERTYKEY& key) {
        std::wstring value;
        Microsoft::WRL::ComPtr<IPropertyStore> store;
        PROPVARIANT variant{};
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&store))) && SUCCEEDED(store->GetValue(key, &variant)) &&
            variant.vt == VT_LPWSTR && variant.pwszVal) value = variant.pwszVal;
        PropVariantClear(&variant);
        return value;
    };
    wchar_t arguments[32768]{};
    link->GetArguments(arguments, static_cast<int>(std::size(arguments)));
    result.application = rules::IsApplicationsShellLinkTarget(target, arguments,
        property(PKEY_AppUserModel_ID), property(PKEY_Link_TargetParsingPath), false);
    result.application = IsProgramItem(L".LNK", result.application, {}, result);
    // Existing filesystem targets retain their file/folder classification.
    // Query the virtual target only when the ordinary path provides no answer.
    if (!result.application && !result.directory && !target[0])
        result.application = HasApplicationsShellLinkPidlTarget(link);
    return result;
}

inline std::wstring ReadInternetShortcutUrl(const std::wstring& path)
{
    if (!shortcut_application_rules::HasExtension(path, L".url")) return {};
    wchar_t url[32768]{};
    const DWORD length = GetPrivateProfileStringW(L"InternetShortcut", L"URL", L"", url,
        static_cast<DWORD>(std::size(url)), path.c_str());
    return length < std::size(url) - 1 ? std::wstring(url, length) : std::wstring{};
}

inline ShortcutTarget ClassifyInternetShortcut(std::wstring_view url)
{
    namespace rules = shortcut_application_rules;
    ShortcutTarget result;
    result.classified = true;
    if (rules::IsSteamApplicationUrl(url)) result.urlKind = UrlShortcutKind::Steam;
    else if (!rules::EpicGameKey(url).empty()) result.urlKind = UrlShortcutKind::Epic;
    result.application = result.urlKind != UrlShortcutKind::None;
    return result;
}

inline Microsoft::WRL::ComPtr<IShellLinkW> LoadFileShellLink(const std::wstring& path)
{
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    Microsoft::WRL::ComPtr<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&link))) || FAILED(link.As(&file)) ||
        FAILED(file->Load(path.c_str(), STGM_READ)))
        return {};
    return link;
}

inline ShortcutTarget ReadShortcutTarget(const std::wstring& path)
{
    namespace rules = snowdesktop::shortcut_application_rules;
    if (rules::HasExtension(path, L".url")) return ClassifyInternetShortcut(ReadInternetShortcutUrl(path));
    if (!rules::HasExtension(path, L".lnk")) return {};
    const auto link = LoadFileShellLink(path);
    return ReadShellLinkTarget(link.Get());
}
}
