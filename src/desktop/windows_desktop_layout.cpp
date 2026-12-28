#include "windows_desktop_layout.h"
#include "windows_desktop_layout_exit.h"
#include "windows_desktop_layout_registry.h"
#include "windows_desktop_layout_rules.h"

#include "common/json_value.h"
#include "common/types.h"
#include "common/utils.h"
#include "data/atomic_file.h"
#include "data/data_paths.h"

#include <exdisp.h>
#include <shlobj.h>
#include <shlguid.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <sstream>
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

std::uint64_t CountLayoutRecords(std::span<const std::byte> data) noexcept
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
    if (data.size() < sizeof(CacheHeader)) return 0;

    CacheHeader header{};
    std::memcpy(&header, data.data(), sizeof(header));
    data = data.subspan(sizeof(header));
    if (header.reserved[0] || header.reserved[1] || header.format != knownFormat ||
        header.iconCount > data.size() / minimumNameRecordSize)
        return 0;

    for (std::uint64_t index = 0; index < header.iconCount; ++index)
    {
        if (data.size() < sizeof(NameHeader)) return 0;
        NameHeader name{};
        std::memcpy(&name, data.data(), sizeof(name));
        data = data.subspan(sizeof(name));
        if (name.flags || name.codeUnits < 4 || name.codeUnits > data.size() / 2)
            return 0;

        const std::size_t nameSize = static_cast<std::size_t>(name.codeUnits) * 2;
        if (data[nameSize - 2] != std::byte{} || data[nameSize - 1] != std::byte{})
            return 0;
        data = data.subspan(nameSize);
    }

    std::uint64_t layoutCount = 0;
    std::uint32_t firstLayoutTag = 0;
    if (data.size() < sizeof(layoutCount) + sizeof(firstLayoutTag)) return 0;
    std::memcpy(&layoutCount, data.data(), sizeof(layoutCount));
    data = data.subspan(sizeof(layoutCount));
    std::memcpy(&firstLayoutTag, data.data(), sizeof(firstLayoutTag));
    if (firstLayoutTag != 0x00010002 || layoutCount > data.size() / minimumLayoutRecordSize)
        return 0;
    return layoutCount;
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

std::string LayoutGeometry(HWND window, POINT spacing)
{
    std::vector<GridPage> pages;
    MonitorEnumContext context{};
    context.pages = &pages;
    if (!EnumDisplayMonitors(nullptr, nullptr, EnumGridPageMonitorProc, reinterpret_cast<LPARAM>(&context)) ||
        pages.empty())
        return {};
    std::ranges::sort(pages, {}, [](const GridPage& page) {
        return std::tuple{page.bounds.left, page.bounds.top, page.bounds.right, page.bounds.bottom};
    });
    std::ostringstream output;
    output << spacing.x << ',' << spacing.y << ',' << GetDpiForWindow(window);
    for (const auto& page : pages)
    {
        const auto& bounds = page.bounds;
        const auto& work = page.workArea;
        output << ';' << bounds.left << ',' << bounds.top << ',' << bounds.right << ',' << bounds.bottom
            << ',' << work.left << ',' << work.top << ',' << work.right << ',' << work.bottom
            << ',' << page.dpiX << ',' << page.dpiY << ',' << page.isPrimary;
    }
    return output.str();
}

bool ReadIconPositions(IFolderView* view, HWND window, std::vector<ItemPosition>& items,
    std::chrono::steady_clock::time_point deadline)
{
    ComPtr<IShellFolder> folder;
    if (FAILED(view->GetFolder(IID_PPV_ARGS(&folder))) || !folder) return false;
    ComPtr<IEnumIDList> enumeration;
    if (FAILED(view->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(&enumeration))) || !enumeration) return false;
    bool complete = true;
    while (std::chrono::steady_clock::now() < deadline && items.size() <= 10000)
    {
        PITEMID_CHILD child = nullptr;
        const HRESULT status = enumeration->Next(1, &child, nullptr);
        if (status == S_FALSE) return complete;
        if (status != S_OK || !child) return false;
        ChildPidl owner(child);
        POINT point{};
        if (view->GetItemPosition(child, &point) != S_OK || !ClientToScreen(window, &point))
        {
            complete = false;
            continue;
        }
        auto name = ParsingName(folder.Get(), child);
        if (name.empty()) complete = false;
        else items.push_back({std::move(name), point});
    }
    return false;
}

void CaptureIconPositions(Snapshot& result, IFolderView* view, HWND window,
    std::chrono::steady_clock::time_point deadline)
{
    GetWindowThreadProcessId(window, &result.explorerProcessId);
    result.layoutGeometry = LayoutGeometry(window, result.spacing);
    const bool complete = ReadIconPositions(view, window, result.items, deadline);
    POINT spacing{};
    result.positionsComplete = complete && result.explorerProcessId && !result.layoutGeometry.empty() &&
        view->GetSpacing(&spacing) == S_OK && LayoutGeometry(window, spacing) == result.layoutGeometry;
}

std::filesystem::path SavedIconLayoutPath()
{
    return GetDataFilePath(L"SnowDesktop.native-desktop-layout.json");
}

bool SaveIconLayout(const Snapshot& snapshot)
{
    if (!snapshot.positionsComplete) return false;
    std::ostringstream json;
    json << "{\"version\":1,\"explorerProcessId\":" << snapshot.explorerProcessId
         << ",\"geometry\":\"" << snapshot.layoutGeometry << "\",\"items\":[";
    bool first = true;
    for (const auto& item : snapshot.items)
    {
        if (!first) json << ',';
        first = false;
        json << "{\"name\":\"" << JsonEscapeUtf8(item.parsingName) << "\",\"x\":" << item.screenPosition.x
             << ",\"y\":" << item.screenPosition.y << '}';
    }
    json << "]}\n";
    return snowdesktop::atomic_file::WriteAll(SavedIconLayoutPath(), json.str());
}

bool ReadCoordinate(const JsonValue* value, LONG& result) noexcept
{
    if (!value || !value->IsNumber() || !std::isfinite(value->number) ||
        value->number < (std::numeric_limits<LONG>::min)() ||
        value->number > (std::numeric_limits<LONG>::max)() ||
        value->number != std::trunc(value->number))
        return false;
    result = static_cast<LONG>(value->number);
    return true;
}

std::optional<Snapshot> LoadIconLayout()
{
    const auto path = SavedIconLayoutPath();
    std::error_code error;
    if (std::filesystem::file_size(path, error) > 8 * 1024 * 1024 || error) return std::nullopt;
    JsonValue root;
    std::string text;
    if (!snowdesktop::atomic_file::ReadAll(path, text) || !ParseJson(text, root)) return std::nullopt;
    const auto* version = root.Find("version");
    const auto* process = root.Find("explorerProcessId");
    const auto* geometry = root.Find("geometry");
    const auto* items = root.Find("items");
    if (!version || !version->IsNumber() || version->number != 1 ||
        !process || !process->IsNumber() || !std::isfinite(process->number) ||
        process->number < 1 || process->number > (std::numeric_limits<DWORD>::max)() ||
        process->number != std::trunc(process->number) ||
        !geometry || !geometry->IsString() || geometry->string.empty() ||
        !items || !items->IsArray() || items->array.size() > 10000)
        return std::nullopt;

    Snapshot snapshot;
    snapshot.explorerProcessId = static_cast<DWORD>(process->number);
    snapshot.layoutGeometry = geometry->string;
    snapshot.items.reserve(items->array.size());
    for (const auto& record : items->array)
    {
        const auto* name = record.Find("name");
        POINT position{};
        if (!name || !name->IsString() ||
            !ReadCoordinate(record.Find("x"), position.x) || !ReadCoordinate(record.Find("y"), position.y))
            return std::nullopt;
        auto parsingName = Utf8ToWide(name->string);
        if (parsingName.empty()) return std::nullopt;
        snapshot.items.push_back({std::move(parsingName), position});
    }
    snapshot.positionsComplete = true;
    return snapshot;
}

struct LayoutFrame
{
    struct Monitor
    {
        RECT bounds{};
        RECT work{};
        UINT dpiX = 96;
        UINT dpiY = 96;
        bool primary = false;
    };
    POINT spacing{};
    UINT viewDpi = 96;
    std::vector<Monitor> monitors;
};

std::optional<LayoutFrame> ParseLayoutFrame(std::string geometry)
{
    std::ranges::replace(geometry, ',', ' ');
    std::ranges::replace(geometry, ';', ' ');
    std::istringstream input(geometry);
    LayoutFrame frame;
    if (!(input >> frame.spacing.x >> frame.spacing.y >> frame.viewDpi) ||
        frame.spacing.x <= 0 || frame.spacing.y <= 0 || !frame.viewDpi)
        return std::nullopt;
    while (input >> std::ws && input.peek() != std::char_traits<char>::eof())
    {
        LayoutFrame::Monitor monitor;
        auto& bounds = monitor.bounds;
        auto& work = monitor.work;
        if (!(input >> bounds.left >> bounds.top >> bounds.right >> bounds.bottom
                >> work.left >> work.top >> work.right >> work.bottom
                >> monitor.dpiX >> monitor.dpiY >> monitor.primary) ||
            IsRectEmpty(&bounds) || IsRectEmpty(&work) ||
            monitor.dpiX < 48 || monitor.dpiX > 768 || monitor.dpiY < 48 || monitor.dpiY > 768 ||
            frame.monitors.size() >= 32)
            return std::nullopt;
        frame.monitors.push_back(monitor);
    }
    if (frame.monitors.empty()) return std::nullopt;
    return frame;
}

using IconPositions = std::unordered_map<std::wstring, POINT>;

std::optional<IconPositions> TargetPositions(const Snapshot& saved, const std::string& geometry)
{
    const auto from = ParseLayoutFrame(saved.layoutGeometry);
    const auto to = ParseLayoutFrame(geometry);
    if (!from || !to || from->monitors.size() != to->monitors.size()) return std::nullopt;
    for (size_t index = 0; index < from->monitors.size(); ++index)
        if (!EqualRect(&from->monitors[index].bounds, &to->monitors[index].bounds))
            return std::nullopt;

    IconPositions positions;
    for (const auto& item : saved.items)
    {
        const auto original = std::ranges::find_if(from->monitors, [&](const auto& monitor) {
            return PtInRect(&monitor.bounds, item.screenPosition);
        });
        if (original == from->monitors.end()) continue;
        const auto& target = to->monitors[original - from->monitors.begin()];
        POINT point{
            target.work.left + MulDiv(item.screenPosition.x - original->work.left,
                MonitorSpacing(to->spacing.x, to->viewDpi, target.dpiX),
                MonitorSpacing(from->spacing.x, from->viewDpi, original->dpiX)),
            target.work.top + MulDiv(item.screenPosition.y - original->work.top,
                MonitorSpacing(to->spacing.y, to->viewDpi, target.dpiY),
                MonitorSpacing(from->spacing.y, from->viewDpi, original->dpiY))};
        if (PtInRect(&target.work, point))
            positions.try_emplace(ToUpperInvariant(item.parsingName), point);
    }
    return positions;
}

HRESULT ApplyIconPositions(IFolderView* view, HWND window, const IconPositions& positions,
    std::chrono::steady_clock::time_point deadline, std::stop_token stop)
{
    const HRESULT autoArrange = view->GetAutoArrange();
    if (autoArrange == S_OK) return S_FALSE;
    if (FAILED(autoArrange)) return autoArrange;
    ComPtr<IShellFolder> folder;
    if (FAILED(view->GetFolder(IID_PPV_ARGS(&folder))) || !folder) return E_FAIL;
    ComPtr<IEnumIDList> enumeration;
    if (FAILED(view->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(&enumeration))) || !enumeration) return E_FAIL;

    struct Placement
    {
        ChildPidl item;
        POINT current;
        POINT target;
        bool move;
    };
    std::vector<Placement> placements;
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline)
    {
        PITEMID_CHILD child = nullptr;
        const HRESULT result = enumeration->Next(1, &child, nullptr);
        if (result == S_FALSE) break;
        if (result != S_OK || !child || placements.size() >= 10000) return E_FAIL;
        ChildPidl item(child);
        POINT current{};
        if (view->GetItemPosition(child, &current) != S_OK) return E_FAIL;
        const auto found = positions.find(ToUpperInvariant(ParsingName(folder.Get(), child)));
        POINT target = current;
        bool move = false;
        if (found != positions.end())
        {
            target = found->second;
            if (!ScreenToClient(window, &target)) return E_FAIL;
            move = current.x != target.x || current.y != target.y;
        }
        placements.push_back({std::move(item), current, target, move});
    }

    // Leave newly added icons in place. Skip any target that would overlap
    // an icon that stays where it is, including targets that become blocked.
    const auto pointKey = [](POINT point) {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(point.x)) << 32) |
            static_cast<std::uint32_t>(point.y);
    };
    std::unordered_map<std::uint64_t, size_t> movingTo;
    std::vector<std::uint64_t> occupied;
    for (size_t index = 0; index < placements.size(); ++index)
    {
        auto& placement = placements[index];
        if (placement.move && !movingTo.try_emplace(pointKey(placement.target), index).second)
            placement.move = false;
        if (!placement.move) occupied.push_back(pointKey(placement.current));
    }
    for (size_t index = 0; index < occupied.size(); ++index)
    {
        const auto found = movingTo.find(occupied[index]);
        if (found == movingTo.end()) continue;
        auto& blocked = placements[found->second];
        if (!blocked.move) continue;
        blocked.move = false;
        occupied.push_back(pointKey(blocked.current));
    }

    std::vector<PCUITEMID_CHILD> items;
    std::vector<POINT> targets;
    for (const auto& placement : placements)
        if (placement.move)
        {
            items.push_back(placement.item.get());
            targets.push_back(placement.target);
        }
    if (stop.stop_requested()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    if (std::chrono::steady_clock::now() >= deadline) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    if (items.empty()) return S_OK;
    return view->SelectAndPositionItems(static_cast<UINT>(items.size()), items.data(),
        targets.data(), SVSI_POSITIONITEM);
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

    CaptureIconPositions(result, view.Get(), window, deadline);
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

std::uint64_t CountSavedIconLayouts() noexcept
{
    DWORD size = 0;
    constexpr DWORD maxCacheBytes = 4 * 1024 * 1024;
    if (RegGetValueW(HKEY_CURRENT_USER, kDesktopLayoutRegistryKey, kDesktopLayoutRegistryValue,
            RRF_RT_REG_BINARY, nullptr, nullptr, &size) != ERROR_SUCCESS || !size || size > maxCacheBytes)
        return 0;

    const auto bytes = std::unique_ptr<std::byte[]>(new (std::nothrow) std::byte[size]);
    if (!bytes || RegGetValueW(HKEY_CURRENT_USER, kDesktopLayoutRegistryKey, kDesktopLayoutRegistryValue,
            RRF_RT_REG_BINARY, nullptr, bytes.get(), &size) != ERROR_SUCCESS)
        return 0;
    return CountLayoutRecords({bytes.get(), size});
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
    std::span<const std::wstring> mappedSources, ArrangeOptions options, std::stop_token stop)
{
    if (stop.stop_requested()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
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
    struct Section
    {
        const GridPage& page;
        int firstColumn;
        int columns;
        bool alignRight = false;
    };
    std::vector<Section> sections;
    for (auto& page : pages)
    {
        page.cellWidth = MonitorSpacing(spacing.x, viewDpi, page.dpiX);
        page.cellHeight = MonitorSpacing(spacing.y, viewDpi, page.dpiY);
        page.columns = AxisCount(page.workArea.right - page.workArea.left, page.cellWidth);
        page.rows = AxisCount(page.workArea.bottom - page.workArea.top, page.cellHeight);
        if (page.columns == 0 || page.rows == 0) continue;
        if (options.byRows && options.splitRows && page.columns >= 3)
        {
            const int leftColumns = (page.columns - 1) / 2;
            const int rightStart = leftColumns + 1;
            sections.push_back({page, 0, leftColumns});
            sections.push_back({page, rightStart, page.columns - rightStart, true});
        }
        else
            sections.push_back({page, 0, page.columns});
    }
    if (sections.empty()) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);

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
    // A mapped source still confirms a desktop match, but sorts with all remaining icons.
    const Rank remainder{groups.size(), 0};
    for (const auto& name : mappedSources)
        ranks.try_emplace(ToUpperInvariant(name), remainder);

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
            found == ranks.end() ? remainder : found->second,
            {static_cast<size_t>(page - pages.begin()),
                options.byRows ? screenPosition.y : screenPosition.x,
                options.byRows ? screenPosition.x : screenPosition.y}});
    }
    if (!anyMatch) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

    std::stable_sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) {
        return std::tie(left.rank, left.positionOrder) < std::tie(right.rank, right.positionOrder);
    });
    std::vector<PCUITEMID_CHILD> pidls;
    std::vector<POINT> destinations;
    pidls.reserve(entries.size());
    destinations.reserve(entries.size());
    size_t sectionIndex = 0;
    int nextSlot = 0;
    int leadingEmptyColumns = 0;
    for (size_t index = 0; index < entries.size(); ++index)
    {
        const auto& entry = entries[index];
        if (options.startGroupsOnNewLine && index > 0 && entry.rank.first != entries[index - 1].rank.first)
        {
            const auto& section = sections[sectionIndex];
            const int stride = options.byRows ? section.columns : section.page.rows;
            nextSlot = ((nextSlot + stride - 1) / stride) * stride;
        }
        while (sectionIndex < sections.size() &&
            nextSlot >= sections[sectionIndex].columns * sections[sectionIndex].page.rows)
        {
            ++sectionIndex;
            nextSlot = 0;
        }
        if (sectionIndex == sections.size()) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        const auto& section = sections[sectionIndex];
        const auto& page = section.page;
        const int stride = options.byRows ? section.columns : page.rows;
        const int major = nextSlot / stride;
        const int minor = nextSlot % stride;
        if (section.alignRight && minor == 0)
        {
            const auto first = entries.cbegin() + static_cast<std::ptrdiff_t>(index);
            const auto limit = first + static_cast<std::ptrdiff_t>(
                std::min(entries.size() - index, static_cast<size_t>(stride)));
            const auto rowEnd = options.startGroupsOnNewLine
                ? std::find_if(first + 1, limit, [group = entry.rank.first](const Entry& item) {
                    return item.rank.first != group;
                })
                : limit;
            leadingEmptyColumns = stride - static_cast<int>(rowEnd - first);
        }
        const int column = section.firstColumn + (options.byRows ? minor : major) +
            (section.alignRight ? leadingEmptyColumns : 0);
        ++nextSlot;
        POINT slot{page.workArea.left + column * page.cellWidth,
            page.workArea.top + (options.byRows ? major : minor) * page.cellHeight};
        if (!ScreenToClient(window, &slot)) return E_FAIL;
        if (entry.position.x == slot.x && entry.position.y == slot.y) continue;
        pidls.push_back(entry.pidl.get());
        destinations.push_back(slot);
    }
    status = view->GetAutoArrange();
    if (status == S_OK) return S_FALSE;
    if (FAILED(status)) return status;
    if (stop.stop_requested()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    if (!pidls.empty())
    {
        status = view->SelectAndPositionItems(static_cast<UINT>(pidls.size()), pidls.data(),
            destinations.data(), SVSI_POSITIONITEM);
        if (status != S_OK) return FAILED(status) ? status : E_FAIL;
    }
    if (stop.stop_requested()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    Snapshot arranged;
    arranged.spacing = spacing;
    CaptureIconPositions(arranged, view.Get(), window,
        std::chrono::steady_clock::now() + std::chrono::milliseconds(1500));
    if (stop.stop_requested()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    return SaveIconLayout(arranged) ? S_OK : HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
}

HRESULT RefreshDesktopIcons()
{
    const wchar_t* stage = nullptr;
    ComPtr<IShellView> shellView;
    ComPtr<IFolderView> view;
    const auto status = OpenView(stage, shellView, view);
    return status == S_OK && shellView ? shellView->Refresh() : status;
}

HRESULT PlaceDroppedIcons(std::span<const std::wstring> paths, POINT screenPoint, std::stop_token stop)
{
    if (paths.empty() || stop.stop_requested()) return S_FALSE;
    const DesktopDpiScope dpiScope;
    const wchar_t* stage = nullptr;
    ComPtr<IShellView> shellView;
    ComPtr<IFolderView> view;
    HRESULT status = OpenView(stage, shellView, view);
    if (status != S_OK) return status;
    status = view->GetAutoArrange();
    if (status != S_FALSE) return FAILED(status) ? status : S_FALSE;
    ComPtr<IShellFolder> folder;
    status = view->GetFolder(IID_PPV_ARGS(&folder));
    if (status != S_OK || !folder) return FAILED(status) ? status : E_PENDING;

    std::unordered_map<std::wstring, size_t> pending;
    for (size_t index = 0; index < paths.size(); ++index)
        pending.try_emplace(ToUpperInvariant(paths[index]), index);
    std::vector<ChildPidl> matched(paths.size());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(900);
    while (!pending.empty() && !stop.stop_requested() && std::chrono::steady_clock::now() < deadline)
    {
        ComPtr<IEnumIDList> enumeration;
        status = view->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(&enumeration));
        if (FAILED(status)) return status;
        if (enumeration)
        {
            while (!pending.empty() && std::chrono::steady_clock::now() < deadline && !stop.stop_requested())
            {
                PITEMID_CHILD child = nullptr;
                status = enumeration->Next(1, &child, nullptr);
                ChildPidl item(child);
                if (status != S_OK || !item) break;
                const auto found = pending.find(ToUpperInvariant(ParsingName(folder.Get(), item.get())));
                if (found == pending.end()) continue;
                matched[found->second] = std::move(item);
                pending.erase(found);
            }
        }
        if (!pending.empty() && !stop.stop_requested())
            std::this_thread::sleep_until(std::min(deadline,
                std::chrono::steady_clock::now() + std::chrono::milliseconds(75)));
    }

    std::vector<PCUITEMID_CHILD> items;
    for (const auto& item : matched)
        if (item) items.push_back(item.get());
    if (items.empty() || stop.stop_requested()) return S_FALSE;

    std::vector<POINT> positions{screenPoint};
    if (items.size() > 1)
    {
        const HMONITOR monitor = MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONULL);
        GridPage page;
        std::vector<GridPage> pages;
        MonitorEnumContext monitors{};
        monitors.pages = &pages;
        if (monitor) EnumGridPageMonitorProc(monitor, nullptr, nullptr, reinterpret_cast<LPARAM>(&monitors));
        POINT spacing{};
        HWND window = nullptr;
        if (pages.empty() || shellView->GetWindow(&window) != S_OK || view->GetSpacing(&spacing) != S_OK)
            return E_PENDING;
        const auto& target = pages.front();
        const auto dpi = GetDpiForWindow(window);
        const int width = MonitorSpacing(spacing.x, dpi, target.dpiX);
        const int height = MonitorSpacing(spacing.y, dpi, target.dpiY);
        const auto& work = target.workArea;
        const int columns = AxisCount(work.right - work.left, width);
        const int rows = AxisCount(work.bottom - work.top, height);
        const Cell drop{AxisIndex(screenPoint.x, work.left, width), AxisIndex(screenPoint.y, work.top, height)};
        std::vector<bool> used(static_cast<size_t>(columns * rows));
        positions.clear();
        for (size_t index = 0; index < items.size(); ++index)
        {
            const auto cell = ClaimNearestCell(drop, columns, rows, used);
            if (!cell) break;
            positions.push_back({work.left + cell->column * width, work.top + cell->row * height});
        }
    }
    if (positions.empty() || stop.stop_requested()) return S_FALSE;
    status = view->GetAutoArrange();
    if (status != S_FALSE) return FAILED(status) ? status : S_FALSE;
    return view->SelectAndPositionItems(static_cast<UINT>(positions.size()), items.data(), positions.data(),
        SVSI_POSITIONITEM | SVSI_TRANSLATEPT | SVSI_NOSTATECHANGE);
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

bool SaveCurrentIconLayout(DWORD explorerProcessId, std::chrono::milliseconds budget)
{
    return CaptureAndSaveCurrentIconLayout(explorerProcessId, budget).has_value();
}

std::optional<Snapshot> CaptureAndSaveCurrentIconLayout(DWORD explorerProcessId, std::chrono::milliseconds budget)
{
    auto current = Capture(budget);
    if (current.explorerProcessId != explorerProcessId || !SaveIconLayout(current))
        return std::nullopt;
    return current;
}

bool ShouldCaptureDesktopInput(HWND foreground, HWND previousForeground, HWND desktopView) noexcept
{
    static DWORD lastDesktopInput = 0;
    static HWND lastWindowAfterDesktop = nullptr;
    if (!foreground || !desktopView) return false;
    const HWND desktopRoot = GetAncestor(desktopView, GA_ROOT);
    const bool desktopFocused = GetAncestor(foreground, GA_ROOT) == desktopRoot;
    if (desktopFocused)
        lastWindowAfterDesktop = nullptr;
    else if (lastWindowAfterDesktop == foreground || !previousForeground ||
        GetAncestor(previousForeground, GA_ROOT) != desktopRoot)
        return false;
    LASTINPUTINFO input{sizeof(input)};
    if (!GetLastInputInfo(&input) || input.dwTime == lastDesktopInput ||
        GetTickCount() - input.dwTime < 300 || (GetAsyncKeyState(VK_LBUTTON) & 0x8000) ||
        (GetAsyncKeyState(VK_RBUTTON) & 0x8000))
        return false;
    lastDesktopInput = input.dwTime;
    if (!desktopFocused) lastWindowAfterDesktop = foreground;
    return true;
}

bool SaveManualIconLayout(DWORD explorerProcessId, std::stop_token stop)
{
    if (stop.stop_requested()) return false;
    const auto current = Capture(std::chrono::milliseconds(1000));
    if (!current.positionsComplete || current.explorerProcessId != explorerProcessId) return false;
    const auto saved = LoadIconLayout();
    if (saved && saved->explorerProcessId == explorerProcessId && saved->layoutGeometry == current.layoutGeometry &&
        std::ranges::equal(saved->items, current.items, [](const auto& previous, const auto& item) {
            return previous.parsingName == item.parsingName && previous.screenPosition.x == item.screenPosition.x &&
                previous.screenPosition.y == item.screenPosition.y;
        }))
        return true;
    return !stop.stop_requested() && SaveIconLayout(current);
}

namespace
{
enum class IconLayoutRestore { ExplorerRecovery, WorkAreaHandoff };

HRESULT RestoreIconLayout(const Snapshot& saved, DWORD explorerProcessId, IconLayoutRestore mode,
    std::chrono::steady_clock::time_point deadline, std::stop_token stop)
{
    using Clock = std::chrono::steady_clock;
    if (saved.items.empty()) return S_FALSE;
    const DesktopDpiScope dpiScope;
    std::string previousGeometry;
    std::this_thread::sleep_until(std::min(deadline, Clock::now() + std::chrono::milliseconds(240)));
    while (!stop.stop_requested() && Clock::now() < deadline)
    {
        const wchar_t* stage = nullptr;
        ComPtr<IShellView> shellView;
        ComPtr<IFolderView> view;
        HWND window = nullptr;
        DWORD currentProcess = 0;
        POINT spacing{};
        if (OpenView(stage, shellView, view) == S_OK && SUCCEEDED(shellView->GetWindow(&window)) &&
            IsWindowVisible(window) && GetWindowThreadProcessId(window, &currentProcess) &&
            currentProcess == explorerProcessId && view->GetSpacing(&spacing) == S_OK &&
            spacing.x > 0 && spacing.y > 0)
        {
            auto geometry = LayoutGeometry(window, spacing);
            if (!geometry.empty() && geometry == previousGeometry)
            {
                const bool handoff = mode == IconLayoutRestore::WorkAreaHandoff;
                if (handoff && geometry == saved.layoutGeometry) return S_FALSE;
                const auto positions = TargetPositions(saved, geometry);
                if (!positions || positions->empty()) return S_FALSE;
                const HRESULT applied = ApplyIconPositions(view.Get(), window, *positions, deadline, stop);
                if (applied != S_OK || handoff) return applied;

                if (stop.stop_requested()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
                Snapshot restored;
                restored.spacing = spacing;
                CaptureIconPositions(restored, view.Get(), window,
                    Clock::now() + std::chrono::milliseconds(1200));
                if (stop.stop_requested()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
                return SaveIconLayout(restored) ? S_OK : HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
            }
            previousGeometry = std::move(geometry);
        }
        else
            previousGeometry.clear();
        std::this_thread::sleep_until(std::min(deadline, Clock::now() + std::chrono::milliseconds(120)));
    }
    return stop.stop_requested() ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : HRESULT_FROM_WIN32(ERROR_TIMEOUT);
}
}

HRESULT RestoreSavedIconLayout(DWORD explorerProcessId, DWORD previousExplorerProcessId, std::stop_token stop)
{
    if (stop.stop_requested()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    if (!previousExplorerProcessId || previousExplorerProcessId == explorerProcessId) return S_FALSE;
    const auto saved = LoadIconLayout();
    if (!saved || saved->explorerProcessId != previousExplorerProcessId) return S_FALSE;
    return RestoreIconLayout(*saved, explorerProcessId, IconLayoutRestore::ExplorerRecovery,
        std::chrono::steady_clock::now() + std::chrono::milliseconds(1800), stop);
}

HRESULT HandOffIconLayoutOnExit(Snapshot captured, std::chrono::steady_clock::time_point deadline) noexcept
{
    if (!captured.positionsComplete || !captured.explorerProcessId || captured.items.empty()) return S_FALSE;
    if (std::chrono::steady_clock::now() >= deadline) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    try
    {
        std::promise<HRESULT> completion;
        auto finished = completion.get_future();
        std::jthread worker(
            [captured = std::move(captured), deadline, completion = std::move(completion)](std::stop_token stop) mutable {
                HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                if (SUCCEEDED(result))
                {
                    const bool cancelEnabled = SUCCEEDED(CoEnableCallCancellation(nullptr));
                    try
                    {
                        result = RestoreIconLayout(captured, captured.explorerProcessId,
                            IconLayoutRestore::WorkAreaHandoff, deadline, stop);
                    }
                    catch (...) { result = E_FAIL; }
                    if (cancelEnabled) CoDisableCallCancellation(nullptr);
                    CoUninitialize();
                }
                completion.set_value(result);
            });
        if (finished.wait_until(deadline) == std::future_status::ready)
            return finished.get();

        worker.request_stop();
        if (const DWORD thread = GetThreadId(worker.native_handle()))
            CoCancelCall(thread, 0);
        // A Shell RPC may ignore cancellation. The worker owns its capture
        // and checks the deadline before sending another position change.
        worker.detach();
        return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    }
    catch (...) { return E_FAIL; }
}

bool ClearSavedIconLayout()
{
    std::error_code error;
    std::filesystem::remove(SavedIconLayoutPath(), error);
    return !error;
}
}
