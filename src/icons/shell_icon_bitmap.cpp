#include "shell_icon_bitmap.h"

#include "icon_render_rules.h"
#include "icon_resource_frame.h"
#include "shortcut_icon_resource.h"
#include "common/utils.h"
#include "shell/shell_call_diagnostics.h"
#include "shell/shortcut_application_rules.h"

#include <commoncontrols.h>
#include <array>
#include <knownfolders.h>
#include <memory>
#include <propkey.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <string>
#include <vector>
#include <wincodec.h>

namespace shellCalls = snowdesktop::shell_call_diagnostics;

namespace
{
namespace frames = snowdesktop::icon_resource_frame;

struct IconGroup
{
    int index;
    HRSRC resource = nullptr;

    static BOOL CALLBACK Find(HMODULE module, LPCWSTR type, LPWSTR name, LONG_PTR context)
    {
        auto& group = *reinterpret_cast<IconGroup*>(context);
        if (group.index-- != 0) return TRUE;
        group.resource = FindResourceW(module, name, type);
        return FALSE;
    }
};

int NativeIconEdge(const std::wstring& path, int index, int target)
{
    namespace rules = snowdesktop::shortcut_application_rules;
    const bool ico = rules::HasExtension(path, L".ico");
    if (!ico && !rules::HasExtension(path, L".exe") &&
        !rules::HasExtension(path, L".dll") && !rules::HasExtension(path, L".icl")) return target;
    // Keep provider paths, remote shares and relative DLL names on their
    // existing Shell route. Do not load executable code or its dependencies.
    if (path.size() < 3 || path[1] != L':' || path[2] != L'\\') return target;
    const wchar_t drive[]{path[0], L':', L'\\', L'\0'};
    if (GetDriveTypeW(drive) != DRIVE_FIXED) return target;

    int edge = 0;
    if (ico)
    {
        if (index != 0) return target;
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE |
            FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return target;
        std::array<std::uint8_t, frames::kHeaderBytes + frames::kFileEntryBytes * frames::kMaxEntries> buffer;
        DWORD bytes = 0;
        if (ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &bytes, nullptr))
            edge = frames::SelectEdge(std::span{buffer}.first(bytes), frames::kFileEntryBytes, target);
        CloseHandle(file);
    }
    else
    {
        if (index < -65535 || index > 65535) return target;
        HMODULE module = LoadLibraryExW(path.c_str(), nullptr,
            LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        if (!module) return target;
        IconGroup group{index};
        if (index < 0)
            group.resource = FindResourceW(module, MAKEINTRESOURCEW(-index), RT_GROUP_ICON);
        else
            EnumResourceNamesW(module, RT_GROUP_ICON, IconGroup::Find, reinterpret_cast<LONG_PTR>(&group));
        if (group.resource)
        {
            const auto* data = static_cast<const std::uint8_t*>(LockResource(LoadResource(module, group.resource)));
            if (data)
                edge = frames::SelectEdge({data, SizeofResource(module, group.resource)}, frames::kGroupEntryBytes, target);
        }
        FreeLibrary(module);
    }
    return edge ? edge : target;
}

// Only the chosen native frame is decoded. Downsample in premultiplied
// space before handing pixels to the caches; small originals stay native.
HBITMAP IconPixels(HICON icon, int edge, int target, SIZE& size)
{
    if (edge == 0)
    {
        // SHGetFileInfo supplies a system-sized icon without reporting its
        // dimensions. Only this last-resort path needs the extra GDI copies.
        ICONINFO info{};
        BITMAP bitmap{};
        if (GetIconInfo(icon, &info))
        {
            if (info.hbmColor && GetObjectW(info.hbmColor, sizeof(bitmap), &bitmap) &&
                bitmap.bmWidth == bitmap.bmHeight && bitmap.bmWidth > 0 &&
                bitmap.bmWidth <= snowdesktop::icon_render_rules::kMaximumSourcePixels)
                edge = bitmap.bmWidth;
            if (info.hbmColor) DeleteObject(info.hbmColor);
            if (info.hbmMask) DeleteObject(info.hbmMask);
        }
        if (!edge) edge = target;
    }
    if (edge > target)
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmap> source;
        ComPtr<IWICBitmapSource> pixels;
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateBitmapFromHICON(icon, &source)) &&
            SUCCEEDED(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, source.Get(), &pixels)) &&
            SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(pixels.Get(), target, target, WICBitmapInterpolationModeFant)))
        {
            void* bits = nullptr;
            HBITMAP result = CreateTopDown32BppDib(nullptr, target, target, &bits);
            if (result && bits && SUCCEEDED(scaler->CopyPixels(nullptr, target * 4, target * target * 4,
                    static_cast<BYTE*>(bits))))
            {
                size = {target, target};
                return result;
            }
            if (result) DeleteObject(result);
        }
    }
    const int output = std::min(edge, target);
    return CreateAlphaBitmapFromIcon(icon, output, output, size);
}

std::wstring ExpandIconResourcePath(std::wstring_view path)
{
    if (path.empty())
        return {};

    std::wstring value(path);
    if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
        value = value.substr(1, value.size() - 2);

    const DWORD required = ExpandEnvironmentStringsW(
        value.c_str(), nullptr, 0);
    if (required == 0)
        return value;

    std::vector<wchar_t> expanded(required);
    if (ExpandEnvironmentStringsW(value.c_str(), expanded.data(),
            required) == 0)
        return value;
    return expanded.data();
}

std::wstring ResolveRelativeIconResourcePath(
    const std::wstring& shortcutPath, std::wstring iconPath)
{
    if (iconPath.empty() || !PathIsRelativeW(iconPath.c_str()))
        return iconPath;

    const size_t separator = shortcutPath.find_last_of(L"\\/");
    if (separator == std::wstring::npos)
        return iconPath;
    return shortcutPath.substr(0, separator + 1) + iconPath;
}

HBITMAP ExtractIconResourceBitmap(const std::wstring& resourcePath,
    int iconIndex, int sourceSize, SIZE& bitmapSize)
{
    if (resourcePath.empty() || shellCalls::Call(
                                    L"Resource.GetFileAttributes",
                                    [&] {
                                        return GetFileAttributesW(resourcePath.c_str());
                                    },
                                    resourcePath) == INVALID_FILE_ATTRIBUTES)
        return nullptr;

    const int edge = NativeIconEdge(resourcePath, iconIndex, sourceSize);
    HICON icon = nullptr;
    const HRESULT result = shellCalls::Call(
        L"Resource.SHDefExtractIcon",
        [&] {
            return SHDefExtractIconW(resourcePath.c_str(), iconIndex, 0, &icon, nullptr,
                                     MAKELONG(edge, 0));
        },
        resourcePath);
    if (FAILED(result) || !icon)
    {
        if (icon)
            DestroyIcon(icon);
        return nullptr;
    }

    HBITMAP bitmap = shellCalls::Call(
        L"Resource.CreateAlphaBitmap",
        [&] {
            return IconPixels(icon, edge, sourceSize, bitmapSize);
        },
        resourcePath);
    DestroyIcon(icon);
    return bitmap;
}

struct FreePidl
{
    using pointer = PIDLIST_ABSOLUTE;
    void operator()(pointer value) const { ILFree(value); }
};

HBITMAP ExtractAppsFolderIcon(IShellLinkW* link, int sourceSize,
    SIZE& bitmapSize)
{
    PIDLIST_ABSOLUTE rawTarget = nullptr;
    const HRESULT targetResult = link->GetIDList(&rawTarget);
    const std::unique_ptr<ITEMIDLIST, FreePidl> target(rawTarget);
    if (FAILED(targetResult) || !target)
        return nullptr;

    PIDLIST_ABSOLUTE rawAppsFolder = nullptr;
    const HRESULT folderResult = SHGetKnownFolderIDList(FOLDERID_AppsFolder,
        0, nullptr, &rawAppsFolder);
    const std::unique_ptr<ITEMIDLIST, FreePidl> appsFolder(rawAppsFolder);
    if (FAILED(folderResult) || !appsFolder ||
        !ILIsParent(appsFolder.get(), target.get(), TRUE))
        return nullptr;

    ComPtr<IShellItem2> application;
    if (FAILED(SHCreateItemFromIDList(target.get(), IID_PPV_ARGS(&application))))
        return nullptr;

    // Start menu drags can save only an AppsFolder ID list. The parsing path
    // on that target item can identify the executable even when GetPath cannot.
    PWSTR rawExecutable = nullptr;
    const HRESULT pathResult = application->GetString(PKEY_Link_TargetParsingPath,
        &rawExecutable);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)>
        executable(rawExecutable, CoTaskMemFree);
    if (SUCCEEDED(pathResult) && executable &&
        snowdesktop::shortcut_application_rules::HasExtension(executable.get(), L".exe"))
    {
        if (auto bitmap = GetLocalIconResourceBitmap(executable.get(), bitmapSize, sourceSize))
            return bitmap;
    }

    // Packaged shortcuts often contain only the AppsFolder PIDL and have
    // neither a filesystem target nor an explicit icon. Query the application
    // itself before the link's generic document icon can enter the cache.
    ComPtr<IShellItemImageFactory> images;
    if (FAILED(application.As(&images))) return nullptr;
    HBITMAP image = nullptr;
    const auto hr = images->GetImage({sourceSize, sourceSize}, SIIGBF_ICONONLY, &image);
    if (!image) return nullptr;
    auto bitmap = SUCCEEDED(hr) ? CopyBitmapToAlphaDib(image, bitmapSize) : nullptr;
    DeleteObject(image);
    return bitmap;
}

HBITMAP ExtractShellLinkSourceIcon(std::wstring_view sourcePath,
    int sourceSize, SIZE& bitmapSize)
{
    if (sourcePath.empty())
        return nullptr;

    const std::wstring shortcutPath(sourcePath);
    ComPtr<IShellLinkW> shellLink;
    if (FAILED(shellCalls::Call(L"Link.CoCreateInstance",
                                [&] {
                                    return CoCreateInstance(CLSID_ShellLink, nullptr,
                                                            CLSCTX_INPROC_SERVER,
                                                            IID_PPV_ARGS(&shellLink));
                                })) ||
        !shellLink)
        return nullptr;

    ComPtr<IPersistFile> persistFile;
    if (FAILED(shellCalls::Call(L"Link.QueryPersistFile",
                                [&] {
                                    return shellLink.As(&persistFile);
                                })) ||
        FAILED(shellCalls::Call(
            L"Link.Load",
            [&] {
                return persistFile->Load(shortcutPath.c_str(), STGM_READ);
            },
            shortcutPath)))
        return nullptr;

    std::vector<wchar_t> iconLocation(32768, L'\0');
    int iconIndex = 0;
    if (SUCCEEDED(shellCalls::Call(L"Link.GetIconLocation",
                                   [&] {
                                       return shellLink->GetIconLocation(
                                           iconLocation.data(),
                                           static_cast<int>(iconLocation.size()), &iconIndex);
                                   })) &&
        iconLocation[0] != L'\0')
    {
        std::wstring iconPath = ResolveRelativeIconResourcePath(
            shortcutPath, ExpandIconResourcePath(iconLocation.data()));
        if (HBITMAP bitmap = ExtractIconResourceBitmap(
                iconPath, iconIndex, sourceSize, bitmapSize))
            return bitmap;
    }

    std::vector<wchar_t> targetPath(32768, L'\0');
    if (SUCCEEDED(shellCalls::Call(L"Link.GetPath.Raw",
                                   [&] {
                                       return shellLink->GetPath(
                                           targetPath.data(), static_cast<int>(targetPath.size()),
                                           nullptr, SLGP_RAWPATH);
                                   })) &&
        targetPath[0] != L'\0')
    {
        std::wstring expandedTarget =
            ExpandIconResourcePath(targetPath.data());
        if (HBITMAP bitmap = ExtractIconResourceBitmap(
                expandedTarget, 0, sourceSize, bitmapSize))
            return bitmap;
    }

    return shellCalls::Call(L"Link.AppsFolderIcon", [&] {
        return ExtractAppsFolderIcon(shellLink.Get(), sourceSize, bitmapSize);
    });
}

HBITMAP ExtractInternetShortcutSourceIcon(std::wstring_view sourcePath,
    int sourceSize, SIZE& bitmapSize)
{
    const auto resource = shellCalls::Call(
        L"Url.ReadIconResource",
        [&] {
            return snowdesktop::shortcut_icon_resource::ReadInternetShortcutIconResource(
                sourcePath);
        },
        sourcePath);
    if (!resource)
        return nullptr;
    return ExtractIconResourceBitmap(
        resource->path, resource->index, sourceSize, bitmapSize);
}
} // namespace

HBITMAP GetLocalIconResourceBitmap(std::wstring_view path, SIZE& bitmapSize, int requestedSize)
{
    bitmapSize = {};
    const auto resources = shellCalls::Call(L"Local.ReadIconResources", [&] {
        return snowdesktop::shortcut_icon_resource::ReadLocalIconResources(path);
    });
    const int sourceSize = snowdesktop::icon_render_rules::SourcePixelsForTarget(requestedSize);
    for (const auto& resource : resources)
        if (auto bitmap = ExtractIconResourceBitmap(resource.path, resource.index, sourceSize, bitmapSize))
            return bitmap;
    return nullptr;
}

HBITMAP GetDirectIconResourceBitmap(std::wstring_view resourcePath,
    int iconIndex, SIZE& bitmapSize, int requestedSize)
{
    bitmapSize = {};
    if (resourcePath.empty())
        return nullptr;

    const int sourceSize =
        snowdesktop::icon_render_rules::SourcePixelsForTarget(requestedSize);
    return ExtractIconResourceBitmap(
        std::wstring(resourcePath), iconIndex, sourceSize, bitmapSize);
}

/**
 * @brief 获取 Shell 项的高分辨率图标位图。
 *
 * 优先通过 IShellItemImageFactory 获取高分辨率缩略图或图标，
 * 失败时依次尝试 JUMBO/EXTRALARGE/LARGE 图像列表，
 * 最后回退到 SHGetFileInfo 获取图标。
 *
 * @param pidl Shell 项的绝对 PIDL。
 * @param fallbackIndex 图像列表中的回退索引。
 * @param bitmapSize [out] 输出位图的尺寸。
 * @param allowThumbnail 是否允许 Shell 返回缩略图表示。
 * @param requestedSize 目标源位图长边。
 * @param preferDirectIconExtraction 是否优先绕过 ImageFactory 直接提取 HICON。
 * @param forShortcut 是否按快捷方式语义请求未叠加箭头的源图标。
 * @param sourcePath Shell 项的文件系统路径。
 * @param returnedThumbnail [out] 实际返回缩略图时写入 true，普通图标或失败时写入 false。
 * @return 成功时返回带有 Alpha 通道的 HBITMAP，失败时返回 nullptr。
 */
HBITMAP GetHighResolutionShellIconBitmap(PCIDLIST_ABSOLUTE pidl,
    int fallbackIndex, SIZE& bitmapSize, bool allowThumbnail,
    int requestedSize, bool preferDirectIconExtraction,
    bool forShortcut, std::wstring_view sourcePath,
    bool* returnedThumbnail)
{
    bitmapSize = {};
    if (returnedThumbnail)
        *returnedThumbnail = false;
    const int sourceSize =
        snowdesktop::icon_render_rules::SourcePixelsForTarget(requestedSize);
    if (forShortcut)
    {
        namespace shortcutRules =
            snowdesktop::shortcut_application_rules;
        if (shortcutRules::HasExtension(sourcePath, L".url"))
        {
            if (HBITMAP bitmap = shellCalls::Call(
                    L"Url.SourceIcon",
                    [&] {
                        return ExtractInternetShortcutSourceIcon(sourcePath, sourceSize,
                                                                 bitmapSize);
                    },
                    sourcePath))
                return bitmap;
        }
        else if (shortcutRules::HasExtension(sourcePath, L".lnk"))
        {
            if (HBITMAP bitmap = shellCalls::Call(
                    L"Link.SourceIcon",
                    [&] {
                        return ExtractShellLinkSourceIcon(sourcePath, sourceSize, bitmapSize);
                    },
                    sourcePath))
                return bitmap;
        }
    }
    if (preferDirectIconExtraction)
    {
        ComPtr<IShellFolder> parentFolder;
        PCUITEMID_CHILD child = nullptr;
        if (SUCCEEDED(shellCalls::Call(L"Extract.SHBindToParent",
                                       [&] {
                                           return SHBindToParent(pidl, IID_PPV_ARGS(&parentFolder),
                                                                 &child);
                                       })) &&
            parentFolder && child)
        {
            PCUITEMID_CHILD children[]{ child };
            ComPtr<IExtractIconW> extractor;
            if (SUCCEEDED(shellCalls::Call(L"Extract.GetUIObjectOf",
                                           [&] {
                                               return parentFolder->GetUIObjectOf(
                                                   nullptr, 1, children, IID_IExtractIconW, nullptr,
                                                   reinterpret_cast<void**>(
                                                       extractor.GetAddressOf()));
                                           })) &&
                extractor)
            {
                std::vector<wchar_t> iconFile(32768, L'\0');
                int iconIndex = 0;
                UINT iconFlags = 0;
                const UINT locationFlags = GIL_FORSHELL |
                    (forShortcut ? GIL_FORSHORTCUT : 0u);
                const HRESULT locationResult = shellCalls::Call(L"Extract.GetIconLocation", [&] {
                    return extractor->GetIconLocation(locationFlags, iconFile.data(),
                                                      static_cast<UINT>(iconFile.size()),
                                                      &iconIndex, &iconFlags);
                });
                if (locationResult == S_OK)
                {
                    const int edge = (iconFlags & (GIL_NOTFILENAME | GIL_SIMULATEDOC)) || !iconFile[0]
                        ? sourceSize : NativeIconEdge(iconFile.data(), iconIndex, sourceSize);
                    HICON icon = nullptr;
                    HRESULT extractResult = shellCalls::Call(
                        L"Extract.Extract",
                        [&] {
                            return extractor->Extract(iconFile.data(), static_cast<UINT>(iconIndex),
                                                      &icon, nullptr, MAKELONG(edge, 0));
                        },
                        iconFile.data());
                    if (extractResult == S_FALSE && iconFile[0] != L'\0')
                    {
                        if (icon)
                        {
                            DestroyIcon(icon);
                            icon = nullptr;
                        }
                        extractResult = shellCalls::Call(
                            L"Extract.SHDefExtractIcon",
                            [&] {
                                return SHDefExtractIconW(iconFile.data(), iconIndex,
                                                         iconFlags & GIL_SIMULATEDOC, &icon,
                                                         nullptr, MAKELONG(edge, 0));
                            },
                            iconFile.data());
                    }
                    if (SUCCEEDED(extractResult) && icon)
                    {
                        HBITMAP bitmap = shellCalls::Call(L"Bitmap.CreateAlphaBitmap", [&] {
                            return IconPixels(icon, edge, sourceSize, bitmapSize);
                        });
                        DestroyIcon(icon);
                        if (bitmap)
                            return bitmap;
                    }
                    else if (icon)
                    {
                        DestroyIcon(icon);
                    }
                }
            }
        }
    }
    ComPtr<IShellItemImageFactory> imageFactory;
    if (SUCCEEDED(shellCalls::Call(L"ImageFactory.SHCreateItemFromIDList",
                                   [&] {
                                       return SHCreateItemFromIDList(pidl,
                                                                     IID_PPV_ARGS(&imageFactory));
                                   })) &&
        imageFactory)
    {
        const auto tryImageFactory = [&](UINT flags, bool thumbnail) -> HBITMAP
        {
            SIZE size{ sourceSize, sourceSize };
            HBITMAP bitmap = nullptr;
            if (FAILED(shellCalls::Call(thumbnail ? L"ImageFactory.GetImage.Thumbnail"
                                                  : L"ImageFactory.GetImage.Icon",
                                        [&] {
                                            return imageFactory->GetImage(size, flags, &bitmap);
                                        })) ||
                bitmap == nullptr)
                return nullptr;

            HBITMAP alphaBitmap = shellCalls::Call(L"ImageFactory.CopyAlphaBitmap", [&] {
                return CopyBitmapToAlphaDib(bitmap, bitmapSize);
            });
            DeleteObject(bitmap);
            if (alphaBitmap && returnedThumbnail)
                *returnedThumbnail = thumbnail;
            return alphaBitmap;
        };

        if (allowThumbnail)
        {
            if (HBITMAP thumbnail = tryImageFactory(
                    SIIGBF_THUMBNAILONLY, true))
                return thumbnail;
        }
        if (HBITMAP icon = tryImageFactory(SIIGBF_ICONONLY, false))
            return icon;
    }

    ComPtr<IImageList> imageList;
    HRESULT hr = shellCalls::Call(L"ImageList.SHGetImageList.Jumbo", [&] {
        return SHGetImageList(SHIL_JUMBO, __uuidof(IImageList),
                              reinterpret_cast<void**>(imageList.GetAddressOf()));
    });
    if (FAILED(hr) || !imageList)
    {
        imageList.Reset();
        hr = shellCalls::Call(L"ImageList.SHGetImageList.ExtraLarge", [&] {
            return SHGetImageList(SHIL_EXTRALARGE, __uuidof(IImageList),
                                  reinterpret_cast<void**>(imageList.GetAddressOf()));
        });
    }
    if (FAILED(hr) || !imageList)
    {
        imageList.Reset();
        hr = shellCalls::Call(L"ImageList.SHGetImageList.Large", [&] {
            return SHGetImageList(SHIL_LARGE, __uuidof(IImageList),
                                  reinterpret_cast<void**>(imageList.GetAddressOf()));
        });
    }

    HICON icon = nullptr;
    if (SUCCEEDED(hr) && imageList && fallbackIndex >= 0)
    {
        shellCalls::Call(L"ImageList.GetIcon", [&] {
            return imageList->GetIcon(fallbackIndex, ILD_TRANSPARENT | ILD_PRESERVEALPHA, &icon);
        });
        if (icon != nullptr)
        {
            HBITMAP bitmap = shellCalls::Call(L"Bitmap.CreateAlphaBitmap", [&] {
                int width = 0, height = 0;
                const int edge = SUCCEEDED(imageList->GetIconSize(&width, &height)) && width == height &&
                    width > 0 && width <= snowdesktop::icon_render_rules::kMaximumSourcePixels
                    ? width : sourceSize;
                return IconPixels(icon, edge, sourceSize, bitmapSize);
            });
            DestroyIcon(icon);
            if (bitmap != nullptr)
            {
                return bitmap;
            }
        }
    }

    SHFILEINFOW iconInfo{};
    shellCalls::Call(L"Fallback.SHGetFileInfo.Icon", [&] {
        return SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pidl), 0, &iconInfo, sizeof(iconInfo),
                              SHGFI_PIDL | SHGFI_ICON | SHGFI_LARGEICON | SHGFI_ADDOVERLAYS);
    });
    icon = iconInfo.hIcon;
    if (icon != nullptr)
    {
        HBITMAP bitmap = shellCalls::Call(L"Bitmap.CreateAlphaBitmap", [&] {
            return IconPixels(icon, 0, sourceSize, bitmapSize);
        });
        DestroyIcon(icon);
        return bitmap;
    }

    return nullptr;
}
