#pragma once

#include "common/l10n.h"
#include "common/types.h"
#include "layout/item_location.h"
#include "platform/operation_feedback.h"

#include <objbase.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <utility>

namespace snowdesktop::storage_folder_picker
{
inline bool ConfigureMapping(DesktopWidget& widget, HWND owner)
{
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::wstring folderPath;
    std::wstring title;
    {
        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.GetAddressOf()))))
        {
            FILEOPENDIALOGOPTIONS options{};
            dialog->SetTitle(_LW("app.interact.select_folder_or_library"));
            Microsoft::WRL::ComPtr<IShellItem> libraries;
            if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_Libraries, KF_FLAG_DEFAULT, nullptr,
                    IID_PPV_ARGS(libraries.GetAddressOf()))) && libraries)
                dialog->AddPlace(libraries.Get(), FDAP_BOTTOM);
            Microsoft::WRL::ComPtr<IShellItem> item;
            if (SUCCEEDED(dialog->GetOptions(&options)) &&
                SUCCEEDED(dialog->SetOptions((options | FOS_PICKFOLDERS) & ~FOS_FORCEFILESYSTEM)) &&
                SUCCEEDED(operation_feedback::ShowModalWindow(dialog.Get(), owner)) &&
                SUCCEEDED(dialog->GetResult(item.GetAddressOf())))
            {
                if (auto library = item_location::IdentifyLibrary(*item.Get()))
                {
                    folderPath = std::move(library->address);
                    title = std::move(library->displayName);
                }
                else
                {
                    SFGAOF attributes = 0;
                    PWSTR path = nullptr;
                    constexpr SFGAOF directory = SFGAO_FOLDER | SFGAO_FILESYSTEM;
                    if (SUCCEEDED(item->GetAttributes(directory, &attributes)) &&
                        (attributes & directory) == directory &&
                        SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path)
                    {
                        folderPath = path;
                        CoTaskMemFree(path);
                    }
                }
            }
        }
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    if (folderPath.empty()) return false;

    if (title.empty())
    {
        title = folderPath;
        if (title.back() == L'\\') title.pop_back();
        const auto separator = title.find_last_of(L"\\/");
        if (separator != std::wstring::npos) title.erase(0, separator + 1);
    }
    widget.type = DesktopWidgetType::FolderMapping;
    widget.title = std::move(title);
    widget.showTitle = true;
    widget.sourceFolderPath = std::move(folderPath);
    return true;
}
}
