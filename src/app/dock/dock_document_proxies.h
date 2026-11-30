#pragma once

#include "dock_platform_helpers.h"
#include "dock/dock_window_preview_types.h"
#include "dock/dock_window_rules.h"

#include <algorithm>
#include <cwchar>
#include <iterator>
#include <span>
#include <string>
#include <vector>

namespace snowdesktop::dock_document_proxies
{

inline std::wstring ReadCaption(HWND window)
{
    const int length = std::clamp(GetWindowTextLengthW(window), 0, 4096);
    if (length == 0) return {};
    std::wstring caption(static_cast<std::size_t>(length) + 1, L'\0');
    caption.resize(static_cast<std::size_t>(GetWindowTextW(window, caption.data(), length + 1)));
    return caption;
}

inline bool IsUncloakedProxy(HWND window)
{
    if (!IsDockTaskbarDocumentProxyCandidate(window)) return false;
    DWORD cloak = 0;
    return FAILED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloak, sizeof(cloak))) || cloak == 0;
}

class Cohorts
{
public:
    void Add(HWND window, DWORD processId, std::wstring title)
    {
        if (title.empty()) return;
        wchar_t className[256]{};
        if (!GetClassNameW(window, className, static_cast<int>(std::size(className)))) return;
        const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
        const LONG_PTR exStyle = GetWindowLongPtrW(window, GWL_EXSTYLE);
        auto cohort = std::ranges::find_if(cohorts_, [&](const auto& entry) {
            return entry.processId == processId && entry.style == style &&
                entry.exStyle == exStyle && _wcsicmp(entry.className.c_str(), className) == 0;
        });
        if (cohort == cohorts_.end())
        {
            cohorts_.push_back({processId, className, style, exStyle, {}, {}});
            cohort = std::prev(cohorts_.end());
        }
        if (std::ranges::none_of(cohort->distinctTitles, [&](const auto& existing) {
                return _wcsicmp(existing.c_str(), title.c_str()) == 0;
            }))
            cohort->distinctTitles.push_back(title);
        cohort->items.push_back({window, std::move(title)});
    }

    std::span<const DockWindowPreviewItem> Preferred(std::span<const HWND> hostWindows = {}) const
    {
        const Cohort* preferred = nullptr;
        std::size_t count = 0;
        for (const auto& cohort : cohorts_)
        {
            if (!dock_window_rules::IsTaskbarDocumentProxyCohortEligible(
                    cohort.items.size(), cohort.distinctTitles.size())) continue;
            if (!hostWindows.empty() && std::ranges::none_of(hostWindows, [&](HWND window) {
                    DWORD pid = 0;
                    GetWindowThreadProcessId(window, &pid);
                    return pid == cohort.processId;
                })) continue;
            ++count;
            preferred = &cohort;
        }
        if (!preferred || !dock_window_rules::ShouldPreferTaskbarDocumentProxyCohort(count)) return {};
        return preferred->items;
    }

private:
    struct Cohort
    {
        DWORD processId;
        std::wstring className;
        LONG_PTR style;
        LONG_PTR exStyle;
        std::vector<DockWindowPreviewItem> items;
        std::vector<std::wstring> distinctTitles;
    };
    std::vector<Cohort> cohorts_;
};

inline bool SharesProcess(HWND first, HWND second)
{
    DWORD firstPid = 0, secondPid = 0;
    GetWindowThreadProcessId(first, &firstPid);
    GetWindowThreadProcessId(second, &secondPid);
    return firstPid && firstPid == secondPid;
}

inline bool MatchesDocumentCaption(const std::wstring& caption, std::wstring document)
{
    const auto last = document.find_last_not_of(L" \t*");
    if (last == std::wstring::npos) return false;
    document.resize(last + 1);
    const auto contains = [&] {
        const auto* start = caption.c_str();
        for (auto* match = StrStrIW(start, document.c_str()); match;
            match = StrStrIW(match + 1, document.c_str()))
        {
            const wchar_t after = match[document.size()];
            if ((match == start || std::wcschr(L" \t[({\"\\/:", match[-1])) &&
                (after == L'\0' || std::wcschr(L" \t])}\"*", after))) return true;
        }
        return false;
    };
    if (contains()) return true;
    const auto dot = document.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return false;
    const auto* extension = document.c_str() + dot;
    if (_wcsicmp(extension, L".sldprt") != 0 && _wcsicmp(extension, L".sldasm") != 0 &&
        _wcsicmp(extension, L".slddrw") != 0) return false;
    // SolidWorks can omit the document's extension from the frame caption.
    document.resize(dot);
    return contains();
}

inline HWND ResolveFrame(HWND proxy, std::span<const HWND> trackedFrames)
{
    DWORD process = 0;
    const DWORD thread = GetWindowThreadProcessId(proxy, &process);
    if (!thread || !process || !IsDockTaskbarDocumentProxyCandidate(proxy)) return nullptr;
    struct Search
    {
        DWORD process;
        std::vector<HWND> frames;

        void Add(HWND window)
        {
            DWORD candidate = 0;
            if (GetWindowThreadProcessId(window, &candidate) && candidate == process &&
                IsDockTaskWindow(window) && std::ranges::find(frames, window) == frames.end())
                frames.push_back(window);
        }
    } search{process, {}};
    for (const HWND frame : trackedFrames) search.Add(frame);
    if (search.frames.empty())
        EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
            reinterpret_cast<Search*>(parameter)->Add(window);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&search));
    if (search.frames.empty()) return nullptr;
    if (search.frames.size() == 1) return search.frames.front();

    const auto unique = [&](auto predicate) -> HWND {
        HWND match = nullptr;
        for (const HWND frame : search.frames)
        {
            if (!predicate(frame)) continue;
            if (match) return nullptr;
            match = frame;
        }
        return match;
    };
    const auto document = ReadCaption(proxy);
    if (const HWND titled = unique([&](HWND frame) { return MatchesDocumentCaption(ReadCaption(frame), document); }))
        return titled;
    if (const HWND sameThread = unique([&](HWND frame) { return GetWindowThreadProcessId(frame, nullptr) == thread; }))
        return sameThread;
    return unique([](HWND frame) { return (GetWindowLongPtrW(frame, GWL_STYLE) & WS_MINIMIZEBOX) != 0; });
}

inline bool IsActiveDocument(HWND frame, HWND proxy)
{
    return MatchesDocumentCaption(ReadCaption(frame), ReadCaption(proxy));
}

inline void SelectDocument(HWND proxy, HWND frame)
{
    if (!IsDockTaskbarDocumentProxyCandidate(proxy) || !SharesProcess(proxy, frame)) return;
    if (!SetForegroundWindow(proxy))
        // A hidden tab proxy can route activation to its own frame.
        PostMessageW(proxy, WM_ACTIVATE, WA_ACTIVE, reinterpret_cast<LPARAM>(frame));
}

} // namespace snowdesktop::dock_document_proxies
