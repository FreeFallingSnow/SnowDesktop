#include "windows_desktop_layout.h"

#include "common/utils.h"

#include <exdisp.h>
#include <shlobj.h>
#include <shlguid.h>
#include <wrl/client.h>

#include <algorithm>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <tuple>
#include <unordered_map>

namespace snowdesktop::windows_desktop_layout
{
namespace
{
using Microsoft::WRL::ComPtr;

struct ChildPidlDeleter
{
    // Keep the SDK's pointer qualifiers when owning an enumerated PIDL.
    using pointer = PITEMID_CHILD;
    void operator()(pointer value) const noexcept { ILFree(value); }
};
using ChildPidl = std::unique_ptr<ITEMIDLIST, ChildPidlDeleter>;

struct DesktopDpiScope
{
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(
        DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DesktopDpiScope() { if (previous) SetThreadDpiAwarenessContext(previous); }
};

struct CaptureState
{
    std::mutex mutex;
    std::condition_variable completed;
    bool ready = false;
    Snapshot snapshot;
};

HRESULT OpenView(const wchar_t*& stage, ComPtr<IShellView>& shellView, ComPtr<IFolderView>& view)
{
    stage = L"ShellWindows";
    ComPtr<IShellWindows> windows;
    HRESULT status = CoCreateInstance(CLSID_ShellWindows, nullptr,
        CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&windows));
    if (FAILED(status)) return status;
    VARIANT location{}, unused{};
    location.vt = VT_I4;
    location.lVal = CSIDL_DESKTOP;
    long ignoredWindow = 0;
    ComPtr<IDispatch> dispatch;
    stage = L"FindWindowSW";
    status = windows->FindWindowSW(&location, &unused, SWC_DESKTOP,
        &ignoredWindow, SWFO_NEEDDISPATCH, &dispatch);
    if (FAILED(status) || !dispatch) return FAILED(status) ? status : S_FALSE;
    ComPtr<IServiceProvider> provider;
    stage = L"IServiceProvider";
    status = dispatch.As(&provider);
    if (FAILED(status)) return status;
    ComPtr<IShellBrowser> browser;
    stage = L"QueryService";
    status = provider->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser));
    if (FAILED(status) || !browser) return FAILED(status) ? status : S_FALSE;
    stage = L"QueryActiveShellView";
    status = browser->QueryActiveShellView(&shellView);
    if (FAILED(status) || !shellView) return FAILED(status) ? status : S_FALSE;
    stage = L"IFolderView";
    return shellView.As(&view);
}

std::wstring ParsingName(IShellFolder* folder, PCUITEMID_CHILD child)
{
    ComPtr<IShellItem> item;
    if (FAILED(SHCreateItemWithParent(nullptr, folder, child, IID_PPV_ARGS(&item)))) return {};
    PWSTR parsingName = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &parsingName))) return {};
    const auto freeString = [](wchar_t* value) { CoTaskMemFree(value); };
    const std::unique_ptr<wchar_t, decltype(freeString)> name(parsingName, freeString);
    return name ? std::wstring(name.get()) : std::wstring{};
}

Snapshot ReadView(std::chrono::steady_clock::time_point deadline)
{
    Snapshot result;
    ComPtr<IShellView> shellView;
    ComPtr<IFolderView> view;
    result.status = OpenView(result.stage, shellView, view);
    if (result.status != S_OK) return result;
    result.stage = L"GetSpacing";
    result.status = view->GetSpacing(&result.spacing);
    if (!result.Available()) return result;
    HWND window = nullptr;
    result.stage = L"GetWindow";
    result.status = shellView->GetWindow(&window);
    if (FAILED(result.status) || !IsWindow(window))
    {
        result.status = E_FAIL;
        return result;
    }
    ComPtr<IFolderView2> view2;
    result.spacingDpi = GetDpiForWindow(window);
    if (!result.spacingDpi) result.spacingDpi = 96;
    if (SUCCEEDED(view.As(&view2)))
    {
        FOLDERVIEWMODE mode{};
        view2->GetViewModeAndIconSize(&mode, &result.iconSize);
    }
    ComPtr<IShellFolder> folder;
    result.stage = L"GetFolder";
    result.status = view->GetFolder(IID_PPV_ARGS(&folder));
    if (FAILED(result.status)) return result;
    ComPtr<IEnumIDList> enumeration;
    result.stage = L"Items";
    result.status = view->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(&enumeration));
    if (FAILED(result.status) || !enumeration) return result;
    while (std::chrono::steady_clock::now() < deadline && result.items.size() < 10000)
    {
        PITEMID_CHILD child = nullptr;
        if (enumeration->Next(1, &child, nullptr) != S_OK) break;
        ChildPidl owner(child);
        POINT point{};
        if (FAILED(view->GetItemPosition(child, &point)) ||
            !ClientToScreen(window, &point)) continue;
        auto name = ParsingName(folder.Get(), child);
        if (!name.empty()) result.items.push_back({std::move(name), point});
    }
    return result;
}
}

HRESULT ArrangeIcons(const std::vector<std::wstring>& parsingNames)
{
    if (parsingNames.empty()) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    const DesktopDpiScope dpiScope;
    const wchar_t* stage = nullptr;
    ComPtr<IShellView> shellView;
    ComPtr<IFolderView> view;
    HRESULT status = OpenView(stage, shellView, view);
    if (status != S_OK) return FAILED(status) ? status : E_PENDING;
    HWND window = nullptr;
    status = shellView->GetWindow(&window);
    if (FAILED(status) || !IsWindowVisible(window)) return FAILED(status) ? status : E_PENDING;
    ComPtr<IShellFolder> folder;
    status = view->GetFolder(IID_PPV_ARGS(&folder));
    if (FAILED(status) || !folder) return FAILED(status) ? status : E_PENDING;
    ComPtr<IEnumIDList> enumeration;
    status = view->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(&enumeration));
    if (FAILED(status) || !enumeration) return FAILED(status) ? status : E_PENDING;

    std::unordered_map<std::wstring, size_t> ranks;
    ranks.reserve(parsingNames.size());
    for (size_t index = 0; index < parsingNames.size(); ++index)
        ranks.try_emplace(ToUpperInvariant(parsingNames[index]), index);

    struct Entry
    {
        ChildPidl pidl;
        POINT position;
        std::tuple<bool, LONG, LONG, LONG, LONG> slotOrder;
        size_t rank;
    };
    std::vector<Entry> entries;
    bool anyMatch = false;
    for (;;)
    {
        PITEMID_CHILD child = nullptr;
        status = enumeration->Next(1, &child, nullptr);
        if (FAILED(status)) return status;
        if (status != S_OK || !child) break;
        ChildPidl owner(child);
        POINT position{};
        if (FAILED(view->GetItemPosition(child, &position))) continue;
        POINT screenPosition = position;
        if (!ClientToScreen(window, &screenPosition)) return E_FAIL;
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (!GetMonitorInfoW(MonitorFromPoint(screenPosition, MONITOR_DEFAULTTONEAREST), &monitor))
            return E_FAIL;
        const auto found = ranks.find(ToUpperInvariant(ParsingName(folder.Get(), child)));
        anyMatch |= found != ranks.end();
        entries.push_back({std::move(owner), position,
            {!(monitor.dwFlags & MONITORINFOF_PRIMARY), monitor.rcMonitor.left,
                monitor.rcMonitor.top, screenPosition.x, screenPosition.y},
            found == ranks.end() ? parsingNames.size() : found->second});
    }
    if (!anyMatch) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

    std::stable_sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) {
        return left.slotOrder < right.slotOrder;
    });
    std::vector<POINT> slots;
    slots.reserve(entries.size());
    for (const auto& entry : entries) slots.push_back(entry.position);
    std::stable_sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) {
        return left.rank < right.rank;
    });
    std::vector<PCUITEMID_CHILD> pidls;
    std::vector<POINT> destinations;
    for (size_t index = 0; index < entries.size(); ++index)
    {
        const auto& entry = entries[index];
        const auto slot = slots[index];
        if (entry.position.x == slot.x && entry.position.y == slot.y) continue;
        pidls.push_back(entry.pidl.get());
        destinations.push_back(slot);
    }
    if (pidls.empty()) return S_OK;

    status = view->GetAutoArrange();
    if (status == S_OK) return S_FALSE;
    if (FAILED(status)) return status;
    status = view->SelectAndPositionItems(static_cast<UINT>(pidls.size()), pidls.data(),
        destinations.data(), SVSI_POSITIONITEM);
    return status == S_OK || FAILED(status) ? status : E_FAIL;
}

Snapshot Capture(std::chrono::milliseconds budget)
{
    static std::mutex captureMutex;
    static std::weak_ptr<CaptureState> activeCapture;
    std::shared_ptr<CaptureState> state;
    {
        std::lock_guard lock(captureMutex);
        if (!activeCapture.expired())
        {
            Snapshot busy;
            busy.status = HRESULT_FROM_WIN32(ERROR_BUSY);
            return busy;
        }
        state = std::make_shared<CaptureState>();
        activeCapture = state;
    }
    const auto deadline = std::chrono::steady_clock::now() + budget;
    try
    {
        std::thread([state, deadline] {
            Snapshot snapshot;
            const DesktopDpiScope dpiScope;
            const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            if (SUCCEEDED(initialized))
            {
                try
                {
                    snapshot = detail::ReadWhenReady(deadline, ReadView,
                        [] { return std::chrono::steady_clock::now(); },
                        [](auto until) { std::this_thread::sleep_until(until); });
                }
                catch (...) { snapshot.status = E_FAIL; }
                CoUninitialize();
            }
            else snapshot.status = initialized;
            {
                std::lock_guard lock(state->mutex);
                state->snapshot = std::move(snapshot);
                state->ready = true;
            }
            state->completed.notify_one();
        }).detach();
    }
    catch (...)
    {
        Snapshot failed;
        failed.status = E_OUTOFMEMORY;
        return failed;
    }
    std::unique_lock lock(state->mutex);
    if (!state->completed.wait_until(lock, deadline, [&] { return state->ready; }))
    {
        Snapshot timeout;
        timeout.status = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        return timeout;
    }
    return std::move(state->snapshot);
}
}
