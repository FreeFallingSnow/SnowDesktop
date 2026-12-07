#include "windows_desktop_layout.h"
#include "windows_desktop_layout_registry.h"
#include "windows_desktop_layout_rules.h"

#include "common/types.h"
#include "common/utils.h"

#include <exdisp.h>
#include <shlobj.h>
#include <shlguid.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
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
    Snapshot gridMetrics;
    Snapshot snapshot;
};

std::atomic<int> lastKnownIconSize{0};

bool ContainsMultipleLayoutRecords(std::span<const std::byte> data) noexcept
{
    // The observed version 3 cache stores the icon names once before the layout records.
    // Leave unknown formats alone since this is only a notification.
    struct CacheHeader
    {
        std::array<std::uint64_t, 2> reserved;
        std::array<std::uint16_t, 4> format;
        std::uint64_t iconCount;
    };
    struct NameHeader
    {
        std::uint32_t codeUnits;
        std::uint32_t flags;
    };
    static_assert(sizeof(CacheHeader) == 32 && sizeof(NameHeader) == 8);
    constexpr std::array<std::uint16_t, 4> knownFormat{3, 1, 1, 1};
    constexpr std::size_t minimumNameRecordSize = sizeof(NameHeader) + 8;
    constexpr std::size_t minimumLayoutRecordSize = 16;
    if (data.size() < sizeof(CacheHeader)) return false;

    CacheHeader header{};
    std::memcpy(&header, data.data(), sizeof(header));
    data = data.subspan(sizeof(header));
    if (header.reserved[0] || header.reserved[1] || header.format != knownFormat ||
        header.iconCount > data.size() / minimumNameRecordSize)
        return false;

    for (std::uint64_t index = 0; index < header.iconCount; ++index)
    {
        if (data.size() < sizeof(NameHeader)) return false;
        NameHeader name{};
        std::memcpy(&name, data.data(), sizeof(name));
        data = data.subspan(sizeof(name));
        if (name.flags || name.codeUnits < 4 || name.codeUnits > data.size() / 2)
            return false;

        const std::size_t nameSize = static_cast<std::size_t>(name.codeUnits) * 2;
        if (data[nameSize - 2] != std::byte{} || data[nameSize - 1] != std::byte{})
            return false;
        data = data.subspan(nameSize);
    }

    std::uint64_t layoutCount = 0;
    std::uint32_t firstLayoutTag = 0;
    if (data.size() < sizeof(layoutCount) + sizeof(firstLayoutTag)) return false;
    std::memcpy(&layoutCount, data.data(), sizeof(layoutCount));
    data = data.subspan(sizeof(layoutCount));
    std::memcpy(&firstLayoutTag, data.data(), sizeof(firstLayoutTag));
    return firstLayoutTag == 0x00010002 && layoutCount > 1 &&
        layoutCount <= data.size() / minimumLayoutRecordSize;
}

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

Snapshot ReadView(std::chrono::steady_clock::time_point deadline, CaptureState* positionsCapture)
{
    Snapshot result;
    ComPtr<IShellView> shellView;
    ComPtr<IFolderView> view;
    result.status = OpenView(result.stage, shellView, view);
    if (result.status != S_OK) return result;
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
        if (SUCCEEDED(view2->GetViewModeAndIconSize(&mode, &result.iconSize)) && result.iconSize > 0)
            lastKnownIconSize.store(result.iconSize, std::memory_order_relaxed);
    }
    result.stage = L"GetSpacing";
    result.status = view->GetSpacing(&result.spacing);
    if (!result.Available() || !positionsCapture) return result;
    {
        std::lock_guard lock(positionsCapture->mutex);
        positionsCapture->gridMetrics = result;
    }

    ComPtr<IShellFolder> folder;
    if (FAILED(view->GetFolder(IID_PPV_ARGS(&folder))) || !folder) return result;
    ComPtr<IEnumIDList> enumeration;
    if (FAILED(view->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(&enumeration))) || !enumeration) return result;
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

const RECT& GridWorkArea(const GridPage& page) noexcept
{
    return IsRectEmpty(&page.systemWorkArea) ? page.workArea : page.systemWorkArea;
}

Pitch ReadMinimumPitch(int iconSize, UINT largestDpi)
{
    constexpr int defaultWidth = 75;
    constexpr int defaultTitleAllowance = 43;
    const UINT dpi = std::max(96u, GetDpiForSystem());
    const int systemWidth = GetSystemMetricsForDpi(SM_CXICONSPACING, dpi);
    const int systemHeight = GetSystemMetricsForDpi(SM_CYICONSPACING, dpi);
    const int iconHeight = GetSystemMetricsForDpi(SM_CYICON, dpi);
    int labelHeight = 0;
    LOGFONTW font{};
    if (SystemParametersInfoForDpi(SPI_GETICONTITLELOGFONT, sizeof(font), &font, 0, dpi))
    {
        if (const HFONT handle = CreateFontIndirectW(&font))
        {
            if (const HDC dc = CreateCompatibleDC(nullptr))
            {
                const auto previous = SelectObject(dc, handle);
                SIZE extent{};
                if (previous)
                {
                    if (GetTextExtentPoint32W(dc, L"0", 1, &extent))
                        labelHeight = extent.cy;
                    SelectObject(dc, previous);
                }
                DeleteDC(dc);
            }
            DeleteObject(handle);
        }
    }
    const int titleAllowance = std::max(2 * labelHeight, systemHeight - iconHeight);
    return MinimumGridPitch(iconSize,
        systemWidth > 0 ? MulDiv(systemWidth, 96, dpi) : defaultWidth,
        titleAllowance > 0 ? MulDiv(titleAllowance, 96, dpi) : defaultTitleAllowance,
        largestDpi);
}
}

bool HasMultipleSavedIconLayouts() noexcept
{
    DWORD size = 0;
    constexpr DWORD maxCacheBytes = 4 * 1024 * 1024;
    if (RegGetValueW(HKEY_CURRENT_USER, kDesktopLayoutRegistryKey, kDesktopLayoutRegistryValue,
            RRF_RT_REG_BINARY, nullptr, nullptr, &size) != ERROR_SUCCESS || !size || size > maxCacheBytes)
        return false;

    const auto bytes = std::unique_ptr<std::byte[]>(new (std::nothrow) std::byte[size]);
    if (!bytes || RegGetValueW(HKEY_CURRENT_USER, kDesktopLayoutRegistryKey, kDesktopLayoutRegistryValue,
            RRF_RT_REG_BINARY, nullptr, bytes.get(), &size) != ERROR_SUCCESS)
        return false;
    return ContainsMultipleLayoutRecords({bytes.get(), size});
}

std::vector<POINT> GridSpacingForMonitors(std::span<const GridPage> pages, const Snapshot& snapshot)
{
    std::vector<POINT> result;
    result.reserve(pages.size());
    if (snapshot.Available())
    {
        for (const auto& page : pages)
            result.push_back({MonitorSpacing(snapshot.spacing.x, snapshot.spacingDpi, page.dpiX),
                MonitorSpacing(snapshot.spacing.y, snapshot.spacingDpi, page.dpiY)});
        return result;
    }

    UINT largestDpi = 96;
    std::vector<Pitch> areas;
    areas.reserve(pages.size());
    for (const auto& page : pages)
    {
        const auto& work = GridWorkArea(page);
        const UINT dpiX = page.dpiX ? page.dpiX : 96;
        const UINT dpiY = page.dpiY ? page.dpiY : 96;
        largestDpi = std::max({largestDpi, dpiX, dpiY});
        const Pitch extent{
            static_cast<int>(static_cast<std::int64_t>(work.right - work.left) * 96 / dpiX),
            static_cast<int>(static_cast<std::int64_t>(work.bottom - work.top) * 96 / dpiY)};
        if (page.isPrimary) areas.insert(areas.begin(), extent);
        else areas.push_back(extent);
    }
    const int iconSize = snapshot.iconSize > 0 ? snapshot.iconSize : lastKnownIconSize.load(std::memory_order_relaxed);
    const Pitch logical = FitGridPitch(ReadMinimumPitch(iconSize, largestDpi), areas);
    for (const auto& page : pages)
        result.push_back({MonitorSpacing(logical.width, 96, page.dpiX),
            MonitorSpacing(logical.height, 96, page.dpiY)});
    return result;
}

GridSpan GridDimensions(const GridPage& page, POINT spacing) noexcept
{
    const auto& work = GridWorkArea(page);
    return {std::max(1, AxisCount(work.right - work.left, spacing.x)),
        std::max(1, AxisCount(work.bottom - work.top, spacing.y))};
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

namespace
{
Snapshot CaptureSnapshot(std::chrono::milliseconds budget, bool includePositions)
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
        std::thread([state, deadline, includePositions] {
            Snapshot snapshot;
            const DesktopDpiScope dpiScope;
            const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            if (SUCCEEDED(initialized))
            {
                try
                {
                    snapshot = detail::ReadWhenReady(deadline,
                        [&](auto until) { return ReadView(until, includePositions ? state.get() : nullptr); },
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
        if (state->gridMetrics.Available()) return std::move(state->gridMetrics);
        Snapshot timeout;
        timeout.status = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        return timeout;
    }
    return std::move(state->snapshot);
}
}

Snapshot Capture(std::chrono::milliseconds budget)
{
    return CaptureSnapshot(budget, true);
}

Snapshot CaptureGridMetrics()
{
    return CaptureSnapshot(std::chrono::milliseconds(60), false);
}
}
