#include "external_drop_content.h"
#include "drop_image_data.h"
#include "common/utf8.h"
#include "platform/clipboard_html.h"
#include "shell/shortcut_category_target.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shldisp.h>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <memory>
#include <string_view>
#include <type_traits>

namespace snowdesktop::external_drop_content
{
namespace
{
using ShellId = std::unique_ptr<std::remove_pointer_t<PIDLIST_ABSOLUTE>, decltype(&ILFree)>;
constexpr std::wstring_view kAppsFolderPrefix = L"shell:AppsFolder\\";

std::wstring_view WithoutAppsFolderPrefix(std::wstring_view parsingName)
{
    if (parsingName.size() >= kAppsFolderPrefix.size() &&
        _wcsnicmp(parsingName.data(), kAppsFolderPrefix.data(), kAppsFolderPrefix.size()) == 0)
        parsingName.remove_prefix(kAppsFolderPrefix.size());
    return parsingName;
}

std::wstring ReadShellItemString(IShellItem2* item, REFPROPERTYKEY key)
{
    PWSTR raw = nullptr;
    const HRESULT status = item ? item->GetString(key, &raw) : E_FAIL;
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> value(raw, CoTaskMemFree);
    return SUCCEEDED(status) && value ? std::wstring(value.get()) : std::wstring{};
}

std::wstring ReadShortcutAppId(IShellLinkW* link)
{
    Microsoft::WRL::ComPtr<IPropertyStore> properties;
    if (FAILED(link->QueryInterface(IID_PPV_ARGS(&properties)))) return {};
    PROPVARIANT value{};
    const bool found = SUCCEEDED(properties->GetValue(PKEY_AppUserModel_ID, &value)) &&
        value.vt == VT_LPWSTR && value.pwszVal;
    const auto id = found ? std::wstring(value.pwszVal) : std::wstring{};
    PropVariantClear(&value);
    return id;
}

CLIPFORMAT ClipboardHtmlFormat()
{
    static const auto format = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"HTML Format"));
    return format;
}

template<typename Visitor>
bool VisitSelectionIds(IDataObject* source, UINT maximum, const Visitor& visit)
{
    // Request only CIDA metadata. The Shell convenience array converter may
    // fall back to CF_HDROP, which can render a delayed provider before Drop.
    const auto id = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_SHELLIDLIST));
    FORMATETC format{id, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    if (!source || !id || source->QueryGetData(&format) != S_OK) return false;
    STGMEDIUM medium{};
    if (FAILED(source->GetData(&format, &medium))) return false;
    struct ReleaseMedium
    {
        STGMEDIUM& value;
        ~ReleaseMedium() { ReleaseStgMedium(&value); }
    } release{medium};
    if (medium.tymed != TYMED_HGLOBAL || !medium.hGlobal) return false;
    const SIZE_T size = GlobalSize(medium.hGlobal);
    const auto* bytes = static_cast<const std::byte*>(GlobalLock(medium.hGlobal));
    if (!bytes) return false;
    struct Unlock
    {
        HGLOBAL value;
        ~Unlock() { GlobalUnlock(value); }
    } unlock{medium.hGlobal};
    if (size < 2 * sizeof(UINT)) return false;
    UINT count = 0;
    std::memcpy(&count, bytes, sizeof(count));
    if (!count || count > maximum) return false;
    const SIZE_T tableBytes = (static_cast<SIZE_T>(count) + 2) * sizeof(UINT);
    if (tableBytes > size) return false;
    const auto pidl = [&](UINT index) -> PCUIDLIST_RELATIVE {
        UINT offset = 0;
        std::memcpy(&offset, bytes + (static_cast<SIZE_T>(index) + 1) * sizeof(UINT), sizeof(offset));
        if (offset < tableBytes || offset >= size) return nullptr;
        for (SIZE_T at = offset; at <= size && size - at >= sizeof(USHORT);)
        {
            USHORT length = 0;
            std::memcpy(&length, bytes + at, sizeof(length));
            if (!length) return reinterpret_cast<PCUIDLIST_RELATIVE>(bytes + offset);
            if (length < sizeof(USHORT) || length > size - at) return nullptr;
            at += length;
        }
        return nullptr;
    };
    const auto parent = reinterpret_cast<PCIDLIST_ABSOLUTE>(pidl(0));
    if (!parent) return false;
    for (UINT index = 1; index <= count; ++index)
    {
        const auto child = pidl(index);
        if (!child) return false;
        const ShellId absolute(ILCombine(parent, child), ILFree);
        if (!absolute || !visit(absolute.get())) return false;
    }
    return true;
}

Paths ReadSelectionPaths(IDataObject* source)
{
    Paths paths;
    if (!VisitSelectionIds(source, 128, [&](PCIDLIST_ABSOLUTE absolute) {
        wchar_t path[32768]{};
        const BOOL filesystem = SHGetPathFromIDListEx(absolute, path,
            static_cast<DWORD>(std::size(path)), GPFIDL_DEFAULT);
        if (!filesystem || !path[0]) return false;
        paths.emplace_back(path);
        return true;
    })) return {};
    return paths;
}

std::optional<ApplicationSource> DescribeApplication(PCIDLIST_ABSOLUTE target)
{
    PIDLIST_ABSOLUTE root = nullptr;
    const HRESULT rootStatus = SHGetKnownFolderIDList(FOLDERID_AppsFolder, 0, nullptr, &root);
    const ShellId appsFolder(root, ILFree);
    if (FAILED(rootStatus) || !appsFolder || !ILIsParent(appsFolder.get(), target, TRUE))
        return std::nullopt;

    Microsoft::WRL::ComPtr<IShellItem> item;
    if (FAILED(SHCreateItemFromIDList(target, IID_PPV_ARGS(&item)))) return std::nullopt;
    const auto displayName = [&](SIGDN format) {
        PWSTR raw = nullptr;
        const HRESULT status = item->GetDisplayName(format, &raw);
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> text(raw, CoTaskMemFree);
        return SUCCEEDED(status) && text ? std::wstring(text.get()) : std::wstring{};
    };
    ApplicationSource application;
    application.id = displayName(SIGDN_DESKTOPABSOLUTEPARSING);
    application.name = displayName(SIGDN_NORMALDISPLAY);
    if (application.id.empty() || application.name.empty()) return std::nullopt;
    const auto* bytes = reinterpret_cast<const BYTE*>(target);
    application.targetId.assign(bytes, bytes + ILGetSize(target));
    return application;
}
}

bool VisitDesktopSelection(IDataObject* source, const std::function<bool(PCIDLIST_ABSOLUTE)>& visit)
{
    return VisitSelectionIds(source, 128, visit);
}


std::optional<ApplicationSource> ReadApplicationSource(IDataObject* source)
{
    std::optional<ApplicationSource> result;
    VisitSelectionIds(source, 1, [&](PCIDLIST_ABSOLUTE target) {
        result = DescribeApplication(target);
        return result.has_value();
    });
    return result;
}

std::optional<ApplicationSource> ResolveApplicationSource(const Paths& paths)
{
    if (paths.size() != 1) return std::nullopt;
    const auto id = WithoutAppsFolderPrefix(paths.front());
    if (id.empty() || id.size() >= MAX_PATH || id == L"." || id == L".." ||
        id.find_first_of(L"/:*?\"<>|") != std::wstring::npos ||
        (id.find(L'\\') != std::wstring::npos &&
            (id.front() != L'{' || id.find(L"}\\") == std::wstring::npos)) ||
        GetFileAttributesW(paths.front().c_str()) != INVALID_FILE_ATTRIBUTES)
        return std::nullopt;

    PIDLIST_ABSOLUTE raw = nullptr;
    const auto parsingName = std::wstring(kAppsFolderPrefix) + std::wstring(id);
    const HRESULT status = SHParseDisplayName(parsingName.c_str(), nullptr, &raw, 0, nullptr);
    const ShellId target(raw, ILFree);
    if (FAILED(status) || !target) return std::nullopt;
    auto result = DescribeApplication(target.get());
    if (!result || _wcsicmp(result->id.c_str(), id.data()) != 0) return std::nullopt;
    return result;
}

std::wstring FindMatchingApplicationShortcut(const ApplicationSource& application, const Paths& paths)
{
    if (application.targetId.empty() || paths.empty()) return {};
    const auto targetId = reinterpret_cast<PCIDLIST_ABSOLUTE>(application.targetId.data());
    Microsoft::WRL::ComPtr<IShellItem2> applicationItem;
    SHCreateItemFromIDList(targetId, IID_PPV_ARGS(&applicationItem));
    const auto executable = ReadShellItemString(applicationItem.Get(), PKEY_Link_TargetParsingPath);
    const auto applicationArguments = ReadShellItemString(applicationItem.Get(), PKEY_Link_Arguments);
    const auto appId = ReadShellItemString(applicationItem.Get(), PKEY_AppUserModel_ID);
    const auto matchesAppId = [&](const wchar_t* value) {
        const auto candidate = WithoutAppsFolderPrefix(value);
        return !candidate.empty() && (_wcsicmp(candidate.data(), application.id.c_str()) == 0 ||
            (!appId.empty() && _wcsicmp(candidate.data(), appId.c_str()) == 0));
    };
    std::wstring sameAppIdShortcut;
    std::wstring sameExecutableShortcut;

    for (const auto& path : paths)
    {
        if (shortcut_application_rules::HasExtension(path, L".url"))
        {
            const auto url = category_collection_rules::ReadInternetShortcutUrl(path);
            if (!url.empty() && (url == application.id || url == executable)) return path;
            continue;
        }
        if (!shortcut_application_rules::HasExtension(path, L".lnk")) continue;
        const auto link = category_collection_rules::LoadFileShellLink(path);
        if (!link) continue;

        wchar_t arguments[32768]{};
        const bool argumentsKnown = SUCCEEDED(link->GetArguments(arguments, static_cast<int>(std::size(arguments))));
        if (argumentsKnown && !arguments[0])
        {
            PIDLIST_ABSOLUTE raw = nullptr;
            const HRESULT status = link->GetIDList(&raw);
            const ShellId linkedId(raw, ILFree);
            if (SUCCEEDED(status) && linkedId && ILIsEqual(targetId, linkedId.get())) return path;
        }

        const auto linkedAppId = ReadShortcutAppId(link.Get());
        wchar_t linkedPath[32768]{};
        const bool hasFileTarget = SUCCEEDED(link->GetPath(linkedPath, static_cast<int>(std::size(linkedPath)),
            nullptr, 0)) && linkedPath[0];
        std::wstring virtualTarget;
        if (!hasFileTarget && linkedAppId.empty())
        {
            // Some namespace links expose the AppsFolder ID only on the .lnk's Shell item.
            Microsoft::WRL::ComPtr<IShellItem2> shortcutItem;
            if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&shortcutItem))))
                virtualTarget = ReadShellItemString(shortcutItem.Get(), PKEY_Link_TargetParsingPath);
        }
        const bool sameId = matchesAppId(linkedAppId.c_str()) || matchesAppId(virtualTarget.c_str()) ||
            (hasFileTarget && matchesAppId(linkedPath));
        const bool sameArguments = argumentsKnown && applicationArguments == arguments;
        if (sameId)
        {
            if (sameArguments) return path;
            if (sameAppIdShortcut.empty()) sameAppIdShortcut = path;
            continue;
        }

        // Keep separately registered experiences of a shared executable distinct.
        if ((!linkedAppId.empty() && !appId.empty()) || !hasFileTarget || executable.empty() ||
            _wcsicmp(linkedPath, executable.c_str()) != 0)
            continue;
        if (sameArguments) return path;

        // An installer can add switches to the desktop shortcut of the default app.
        // Require the same executable and shortcut name when no AppUserModelID backs the match.
        const std::wstring_view fileName = PathFindFileNameW(path.c_str());
        const auto stem = fileName.substr(0, fileName.size() - std::wstring_view(L".lnk").size());
        if (sameExecutableShortcut.empty() && applicationArguments.empty() &&
            shortcut_application_rules::HasExtension(executable, L".exe") &&
            stem.size() == application.name.size() &&
            _wcsnicmp(stem.data(), application.name.c_str(), stem.size()) == 0)
            sameExecutableShortcut = path;
    }
    return sameAppIdShortcut.empty() ? sameExecutableShortcut : sameAppIdShortcut;
}

ClipboardFileSource ProbeClipboardFileSource(IDataObject* source)
{
    if (!source) return ClipboardFileSource::None;
    const auto offers = [source](CLIPFORMAT id) {
        FORMATETC format{id, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        return id != 0 && source->QueryGetData(&format) == S_OK;
    };
    if (offers(CF_HDROP)) return ClipboardFileSource::FilePaths;
    for (const auto* name : {L"Shell IDList Array", L"FileGroupDescriptorW",
                            L"FileGroupDescriptor"})
        if (offers(static_cast<CLIPFORMAT>(RegisterClipboardFormatW(name))))
            return ClipboardFileSource::ShellObjects;
    return ClipboardFileSource::None;
}

ClipboardContentFormats ProbeClipboardContentFormats(IDataObject* source)
{
    if (!source) return {};
    FORMATETC text{CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    FORMATETC html{ClipboardHtmlFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    return {drop_image_data::OffersImageData(source), source->QueryGetData(&text) == S_OK,
        html.cfFormat != 0 && source->QueryGetData(&html) == S_OK};
}

std::string ReadClipboardHtmlFragment(IDataObject* source)
{
    FORMATETC format{ClipboardHtmlFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    struct ClipboardMedium
    {
        STGMEDIUM value{};
        ~ClipboardMedium() { if (value.tymed != TYMED_NULL) ReleaseStgMedium(&value); }
    } medium;
    if (!source || !format.cfFormat || FAILED(source->GetData(&format, &medium.value)) ||
        medium.value.tymed != TYMED_HGLOBAL || !medium.value.hGlobal) return {};
    const auto size = GlobalSize(medium.value.hGlobal);
    constexpr SIZE_T maximumBytes = 16ull * 1024ull * 1024ull;
    if (size == 0 || size > maximumBytes) return {};
    const auto* bytes = static_cast<const char*>(GlobalLock(medium.value.hGlobal));
    if (!bytes) return {};
    struct UnlockOnExit
    {
        HGLOBAL handle;
        ~UnlockOnExit() { GlobalUnlock(handle); }
    } unlock{medium.value.hGlobal};
    std::string_view data(bytes, size);
    data = data.substr(0, data.find('\0'));
    const auto fragment = clipboard_html::ExtractFragment(data);
    return fragment && utf8::IsValid(*fragment) ? std::string(*fragment) : std::string{};
}

std::optional<ShellFileSource> ReadShellFileSource(IDataObject* source, bool allowIdListOnly)
{
    if (!source) return std::nullopt;
    const auto offers = [source](CLIPFORMAT id) {
        FORMATETC format{id, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        return id && source->QueryGetData(&format) == S_OK;
    };
    if (offers(CF_HDROP) ||
        !offers(static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_SHELLIDLIST))) ||
        (!allowIdListOnly && !offers(static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW))) &&
         !offers(static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"FileGroupDescriptor")))))
        return std::nullopt;
    Microsoft::WRL::ComPtr<IShellItemArray> array;
    if (FAILED(SHCreateShellItemArrayFromDataObject(source, IID_PPV_ARGS(&array))))
        return std::nullopt;
    DWORD count = 0;
    if (FAILED(array->GetCount(&count)) || !count || count > 4096)
        return std::nullopt;
    ShellFileSource result;
    const SFGAOF requested = SFGAO_CANCOPY | SFGAO_CANMOVE | SFGAO_STREAM | SFGAO_FOLDER | SFGAO_STORAGE |
        (allowIdListOnly ? SFGAO_FILESYSTEM : 0);
    for (DWORD index = 0; index < count; ++index)
    {
        Microsoft::WRL::ComPtr<IShellItem> item;
        SFGAOF attributes = 0;
        if (FAILED(array->GetItemAt(index, &item)) ||
            FAILED(item->GetAttributes(requested, &attributes)) ||
            !(attributes & SFGAO_CANCOPY) ||
            (!(attributes & SFGAO_STREAM) && !(allowIdListOnly && (attributes & SFGAO_FILESYSTEM)) &&
             (attributes & (SFGAO_FOLDER | SFGAO_STORAGE)) != (SFGAO_FOLDER | SFGAO_STORAGE)))
            return std::nullopt;
        PWSTR identity = nullptr, name = nullptr;
        const HRESULT identityStatus = item->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &identity);
        const HRESULT nameStatus = item->GetDisplayName(SIGDN_NORMALDISPLAY, &name);
        if (FAILED(identityStatus) || FAILED(nameStatus) || !identity || !name)
        {
            CoTaskMemFree(identity); CoTaskMemFree(name);
            return std::nullopt;
        }
        result.identities.emplace_back(identity);
        result.names.emplace_back(name);
        CoTaskMemFree(identity); CoTaskMemFree(name);
        result.canMove &= (attributes & SFGAO_CANMOVE) != 0;
        result.items.push_back(std::move(item));
    }
    return result;
}

FileSource ProbeFileSource(IDataObject* source)
{
    FileSource result;
    if (!source) return result;
    IDataObjectAsyncCapability* capability = nullptr;
    if (SUCCEEDED(source->QueryInterface(IID_PPV_ARGS(&capability))) && capability)
    {
        BOOL enabled = FALSE;
        result.asynchronous = capability->GetAsyncMode(&enabled) == S_OK && enabled;
        capability->Release();
    }
    if (result.asynchronous)
    {
        FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        result.available = source->QueryGetData(&format) == S_OK;
        if (result.available) result.previewPaths = ReadSelectionPaths(source);
    }
    else
    {
        result.paths = ReadFilePaths(source);
        result.available = !result.paths.empty() && result.paths.size() <= 128;
    }
    return result;
}

Paths ReadFilePaths(IDataObject* source)
{
    if (!source) return {};
    FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    Paths paths;
    if (FAILED(source->GetData(&format, &medium))) return paths;
    if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal)
    {
        const auto drop = static_cast<HDROP>(medium.hGlobal);
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT index = 0; index < count; ++index)
        {
            const UINT length = DragQueryFileW(drop, index, nullptr, 0);
            if (length == 0 || length > 32767) continue;
            std::wstring path(length + 1, L'\0');
            if (DragQueryFileW(drop, index, path.data(), length + 1) == length)
            {
                path.resize(length);
                paths.push_back(std::move(path));
            }
        }
    }
    ReleaseStgMedium(&medium);
    return paths;
}

Content Read(bool /*asynchronousSource*/, bool allowContent, const Readers& readers)
{
    // Async sources reach this function on the worker after StartOperation.
    // Capability affects scheduling/lifetime, never whether files are read.
    Content result;
    if (readers.files) result.paths = readers.files();
    if (!result.paths.empty() || !allowContent) return result;
    if (readers.localFileUrls) result.paths = readers.localFileUrls();
    if (!result.paths.empty())
    {
        result.copyOnly = true;
        return result;
    }
    result.owned = true;
    // A preview bitmap or URL must not replace a declared file batch. An
    // incomplete batch fails as a whole instead of silently dropping entries.
    if (readers.virtualFileCount != 0)
    {
        if (readers.virtualFiles) result.paths = readers.virtualFiles();
        return result;
    }
    if (readers.image) result.paths = readers.image();
    if (!result.paths.empty()) return result;
    if (readers.dataUrl) result.paths = readers.dataUrl();
    if (!result.paths.empty()) return result;
    if (readers.virtualFiles) result.paths = readers.virtualFiles();
    if (!result.paths.empty()) return result;
    const Paths urls = readers.urls ? readers.urls() : Paths{};
    if (!urls.empty())
    {
        if (!readers.download)
        {
            result.pendingUrls = urls;
            return result;
        }
        result.paths = readers.download(urls);
        if (!result.paths.empty()) return result;
    }
    if (readers.shortcut) result.paths = readers.shortcut();
    if (!result.paths.empty()) return result;
    if (readers.text) result.paths = readers.text();
    return result;
}
}
