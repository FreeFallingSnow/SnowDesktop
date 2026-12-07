#include "windows_desktop_layout.h"
#include "windows_desktop_layout_rules.h"

#include "common/types.h"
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

HRESULT ArrangeIcons(const std::vector<std::vector<std::wstring>>& groups,
    bool byRows, bool startGroupsOnNewLine)
{
    const DesktopDpiScope dpiScope;
    const wchar_t* stage = nullptr;
    ComPtr<IShellView> shellView;
    ComPtr<IFolderView> view;
    HRESULT status = OpenView(stage, shellView, view);
    if (status != S_OK) return FAILED(status) ? status : E_PENDING;
    HWND window = nullptr;
    status = shellView->GetWindow(&window);
    if (FAILED(status) || !IsWindowVisible(window)) return FAILED(status) ? status : E_PENDING;
    status = view->GetAutoArrange();
    if (status == S_OK) return S_FALSE;
    if (FAILED(status)) return status;

    POINT spacing{};
    status = view->GetSpacing(&spacing);
    if (FAILED(status) || spacing.x <= 0 || spacing.y <= 0) return FAILED(status) ? status : E_FAIL;
    const UINT viewDpi = GetDpiForWindow(window);
    std::vector<GridPage> pages;
    MonitorEnumContext monitors{};
    monitors.pages = &pages; // Use physical screen coordinates for native icons.
    if (!EnumDisplayMonitors(nullptr, nullptr, EnumGridPageMonitorProc,
            reinterpret_cast<LPARAM>(&monitors)) || pages.empty()) return E_FAIL;
    std::stable_sort(pages.begin(), pages.end(), [](const auto& left, const auto& right) {
        return std::tuple{!left.isPrimary, left.bounds.left, left.bounds.top} <
            std::tuple{!right.isPrimary, right.bounds.left, right.bounds.top};
    });
    for (auto& page : pages)
    {
        page.cellWidth = MonitorSpacing(spacing.x, viewDpi, page.dpiX);
        page.cellHeight = MonitorSpacing(spacing.y, viewDpi, page.dpiY);
        page.columns = AxisCount(page.workArea.right - page.workArea.left, page.cellWidth);
        page.rows = AxisCount(page.workArea.bottom - page.workArea.top, page.cellHeight);
    }

    ComPtr<IShellFolder> folder;
    status = view->GetFolder(IID_PPV_ARGS(&folder));
    if (FAILED(status) || !folder) return FAILED(status) ? status : E_PENDING;
    ComPtr<IEnumIDList> enumeration;
    status = view->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(&enumeration));
    if (FAILED(status) || !enumeration) return FAILED(status) ? status : E_PENDING;

    using Rank = std::pair<size_t, size_t>;
    std::unordered_map<std::wstring, Rank> ranks;
    for (size_t group = 0; group < groups.size(); ++group)
        for (size_t index = 0; index < groups[group].size(); ++index)
            ranks.try_emplace(ToUpperInvariant(groups[group][index]), group, index);

    struct Entry
    {
        ChildPidl pidl;
        POINT position;
        Rank rank;
        std::tuple<size_t, LONG, LONG> positionOrder;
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
        status = view->GetItemPosition(child, &position);
        if (status != S_OK) return FAILED(status) ? status : E_FAIL;
        POINT screenPosition = position;
        if (!ClientToScreen(window, &screenPosition)) return E_FAIL;
        const auto page = std::ranges::find_if(pages, [&](const auto& candidate) {
            return PtInRect(&candidate.bounds, screenPosition);
        });
        const auto found = ranks.find(ToUpperInvariant(ParsingName(folder.Get(), child)));
        anyMatch |= found != ranks.end();
        entries.push_back({std::move(owner), position,
            found == ranks.end() ? Rank{groups.size(), 0} : found->second,
            {static_cast<size_t>(page - pages.begin()),
                byRows ? screenPosition.y : screenPosition.x,
                byRows ? screenPosition.x : screenPosition.y}});
    }
    if (!anyMatch) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

    std::stable_sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) {
        return std::tie(left.rank, left.positionOrder) < std::tie(right.rank, right.positionOrder);
    });
    std::vector<PCUITEMID_CHILD> pidls;
    std::vector<POINT> destinations;
    pidls.reserve(entries.size());
    destinations.reserve(entries.size());
    size_t pageIndex = 0;
    int nextSlot = 0;
    for (size_t index = 0; index < entries.size(); ++index)
    {
        const auto& entry = entries[index];
        if (startGroupsOnNewLine && index > 0 && entry.rank.first != entries[index - 1].rank.first)
        {
            const auto& page = pages[pageIndex];
            const int stride = byRows ? page.columns : page.rows;
            nextSlot = ((nextSlot + stride - 1) / stride) * stride;
        }
        while (pageIndex < pages.size() && nextSlot >= pages[pageIndex].columns * pages[pageIndex].rows)
        {
            ++pageIndex;
            nextSlot = 0;
        }
        if (pageIndex == pages.size()) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        const auto& page = pages[pageIndex];
        const int stride = byRows ? page.columns : page.rows;
        const int major = nextSlot / stride;
        const int minor = nextSlot % stride;
        ++nextSlot;
        POINT slot{page.workArea.left + (byRows ? minor : major) * page.cellWidth,
            page.workArea.top + (byRows ? major : minor) * page.cellHeight};
        if (!ScreenToClient(window, &slot)) return E_FAIL;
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
