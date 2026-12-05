#pragma once

#include "common/l10n.h"
#include "common/types.h"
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
    {
        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.GetAddressOf()))))
        {
            dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
            dialog->SetTitle(_LW("app.interact.select_folder"));
            Microsoft::WRL::ComPtr<IShellItem> item;
            if (SUCCEEDED(operation_feedback::ShowModalWindow(dialog.Get(), owner)) &&
                SUCCEEDED(dialog->GetResult(item.GetAddressOf())))
            {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
                {
                    folderPath = path;
                    CoTaskMemFree(path);
                }
            }
        }
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    if (folderPath.empty()) return false;

    std::wstring title = folderPath;
    if (title.back() == L'\\') title.pop_back();
    const auto separator = title.find_last_of(L"\\/");
    if (separator != std::wstring::npos) title.erase(0, separator + 1);
    widget.type = DesktopWidgetType::FolderMapping;
    widget.title = std::move(title);
    widget.showTitle = true;
    widget.sourceFolderPath = std::move(folderPath);
    return true;
}
}
