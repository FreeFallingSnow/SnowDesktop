#pragma once

#include "diagnostics/window_order_log.h"
#include <windows.h>
#include <dwmapi.h>

namespace snowdesktop::popup_window_pair_z_order
{
inline bool SetExcludedFromPeek(HWND contentWindow, HWND backdropWindow, bool excluded)
{
    const BOOL value = excluded ? TRUE : FALSE;
    const bool contentReady = contentWindow && SUCCEEDED(DwmSetWindowAttribute(
        contentWindow, DWMWA_EXCLUDED_FROM_PEEK, &value, sizeof(value)));
    const bool backdropReady = !backdropWindow || SUCCEEDED(DwmSetWindowAttribute(
        backdropWindow, DWMWA_EXCLUDED_FROM_PEEK, &value, sizeof(value)));
    return contentReady && backdropReady;
}

inline bool IsTopmost(HWND window)
{
    return window && IsWindow(window) &&
        (GetWindowLongPtrW(window, GWL_EXSTYLE) &
            WS_EX_TOPMOST) != 0;
}

inline bool IsPaired(HWND contentWindow, HWND backdropWindow)
{
    return contentWindow && backdropWindow &&
        GetWindow(backdropWindow, GW_HWNDPREV) == contentWindow;
}

inline bool IsAbove(HWND upperWindow, HWND lowerWindow)
{
    if (!upperWindow || !lowerWindow)
        return false;
    HWND current = upperWindow;
    for (unsigned visited = 0; current && visited < 4096;
         ++visited, current = GetWindow(current, GW_HWNDNEXT))
    {
        if (current == lowerWindow)
            return true;
    }
    return false;
}

// Called from the host's WM_WINDOWPOSCHANGING handler, so geometry updates,
// compositor fallbacks and direct SetWindowPos calls share the same guard.
// The caller supplies the current modern menu, not an arbitrary owned window.
inline bool PreserveOwnedMenuZOrder(
    HWND contentWindow, HWND menuWindow, WINDOWPOS& position)
{
    if ((position.flags & (SWP_NOZORDER | SWP_HIDEWINDOW)) != 0 ||
        !menuWindow || !IsWindowVisible(menuWindow) ||
        GetWindow(menuWindow, GW_OWNER) != contentWindow ||
        !IsAbove(menuWindow, contentWindow))
    {
        return false;
    }
    position.flags |= SWP_NOZORDER;
    return true;
}

/**
 * @brief 将 popup 内容窗及其 backdrop 安全地放入同一 Z 序带并保持相邻。
 *
 * DeferWindowPos 不能在一次事务中可靠地把一个窗口跨 TOPMOST 边界，
 * 同时再用另一个正在跨边界的窗口作为 hWndInsertAfter。跨带时按视觉
 * 安全顺序归一化：降级先移动 backdrop；提升在同一事务内分别指定
 * TOPMOST（backdrop 在先、内容窗在后），不从边界窗口推断所属带。
 * 同线程、同带的自有锚点也使用延迟事务。同带外部锚点及向普通
 * 锚点降级使用同步定位，按移动方向保持背景位于内容下方。
 */
inline bool Apply(
    HWND contentWindow,
    HWND backdropWindow,
    HWND contentInsertAfter,
    bool topmost,
    POINT backdropOrigin,
    SIZE backdropSize,
    HWND preserveAboveWindow = nullptr,
    bool raiseToBandFront = false)
{
    if (!contentWindow || !IsWindow(contentWindow))
        return false;

    constexpr UINT contentFlags =
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE |
        SWP_NOOWNERZORDER;
    constexpr UINT backdropFlags =
        SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    const bool usesBandSentinel =
        contentInsertAfter == HWND_TOPMOST ||
        contentInsertAfter == HWND_NOTOPMOST;
    const bool protectedWindowAlreadyAbove =
        usesBandSentinel &&
        preserveAboveWindow &&
        IsWindow(preserveAboveWindow) &&
        IsAbove(preserveAboveWindow, contentWindow);
    const bool backdropValid =
        backdropWindow && IsWindow(backdropWindow);
    const auto synchronizeBackdropGeometry = [&]() {
        RECT current{};
        const bool hasRect = GetWindowRect(backdropWindow, &current) != FALSE;
        const bool sameOrigin = hasRect && current.left == backdropOrigin.x &&
            current.top == backdropOrigin.y;
        const bool sameSize = hasRect && current.right - current.left == backdropSize.cx &&
            current.bottom - current.top == backdropSize.cy;
        // Even an identical SetWindowPos sends positioning messages and can
        // disturb the native backdrop during a focus/layer-policy refresh.
        if (sameOrigin && sameSize)
            return true;
        const UINT flags = backdropFlags | SWP_NOZORDER |
            (sameOrigin ? SWP_NOMOVE : 0) | (sameSize ? SWP_NOSIZE : 0);
        return SetWindowPos(backdropWindow, nullptr,
            backdropOrigin.x, backdropOrigin.y,
            backdropSize.cx, backdropSize.cy, flags) != FALSE;
    };
    if (protectedWindowAlreadyAbove)
    {
        // Preserve the actual order for either requested band while this
        // menu is visible. A topmost owned menu does not imply that its owner
        // is topmost, so do not infer the requested band from menu styles.
        if (!backdropValid)
            return true;
        return synchronizeBackdropGeometry();
    }

    // Explorer can reorder or destroy the concrete desktop anchor between
    // policy refreshes. Its band must never override the requested Dock band.
    const HWND bandInsertAfter = topmost ? HWND_TOPMOST : HWND_NOTOPMOST;
    if (contentInsertAfter == HWND_TOP ||
        contentInsertAfter == HWND_TOPMOST || contentInsertAfter == HWND_NOTOPMOST ||
        (contentInsertAfter != HWND_BOTTOM &&
            (!IsWindow(contentInsertAfter) || contentInsertAfter == contentWindow ||
                contentInsertAfter == backdropWindow || IsTopmost(contentInsertAfter) != topmost)))
    {
        contentInsertAfter = bandInsertAfter;
    }

    if (!backdropValid)
    {
        const diagnostics::window_order::LayerChange trace(
            topmost ? L"topmost" : L"ordinary", contentWindow, contentInsertAfter);
        if (contentInsertAfter != bandInsertAfter && IsTopmost(contentWindow) != topmost &&
            !SetWindowPos(contentWindow, bandInsertAfter, 0, 0, 0, 0, contentFlags))
            return false;
        return SetWindowPos(
            contentWindow, contentInsertAfter,
            0, 0, 0, 0, contentFlags) != FALSE && IsTopmost(contentWindow) == topmost;
    }

    const bool pairAlreadySynchronized =
        IsTopmost(contentWindow) == topmost &&
        IsTopmost(backdropWindow) == topmost &&
        IsPaired(contentWindow, backdropWindow);
    const bool concreteAnchorAlreadySynchronized =
        contentInsertAfter && IsWindow(contentInsertAfter) &&
        GetWindow(contentWindow, GW_HWNDPREV) == contentInsertAfter;
    const bool raiseTopmost = raiseToBandFront && topmost && contentInsertAfter == HWND_TOPMOST;
    if (!raiseTopmost && pairAlreadySynchronized &&
        (contentInsertAfter == bandInsertAfter || concreteAnchorAlreadySynchronized))
    {
        // A layer-policy refresh must not raise an already-correct popup
        // pair above a menu that Windows has since placed over its content.
        // The same applies to an already-correct concrete desktop anchor.
        // Only touch the helper if its geometry actually changed.
        return synchronizeBackdropGeometry();
    }

    const diagnostics::window_order::LayerChange trace(
        raiseTopmost ? L"raise" : topmost ? L"topmost" : L"ordinary",
        contentWindow, contentInsertAfter, backdropWindow);

    // If User32 cannot commit a pair transaction, keep the helper hidden
    // while falling back to separate calls. A visible helper above its content
    // can sample that content into its BackdropBrush even if the final order
    // is repaired immediately afterwards.
    const auto placeSeparately = [&]() {
        const bool restoreVisible = IsWindowVisible(backdropWindow) != FALSE;
        if (restoreVisible && !SetWindowPos(backdropWindow, nullptr, 0, 0, 0, 0,
                contentFlags | SWP_NOZORDER | SWP_HIDEWINDOW))
            return false;
        const bool positioned =
            SetWindowPos(backdropWindow, bandInsertAfter,
                backdropOrigin.x, backdropOrigin.y, backdropSize.cx, backdropSize.cy,
                backdropFlags) &&
            SetWindowPos(contentWindow, bandInsertAfter, 0, 0, 0, 0, contentFlags) &&
            (contentInsertAfter == bandInsertAfter ||
                SetWindowPos(contentWindow, contentInsertAfter, 0, 0, 0, 0, contentFlags));
        // A rejected/disappearing anchor must not strand a previously visible
        // helper hidden. Repair the pair independently, then restore visibility
        // only after the helper is safely below its live content. Keep failure
        // in the return value so the caller can resolve a fresh desktop anchor.
        const bool paired = IsWindow(contentWindow) && IsWindow(backdropWindow) &&
            SetWindowPos(backdropWindow, contentWindow,
                backdropOrigin.x, backdropOrigin.y, backdropSize.cx, backdropSize.cy,
                backdropFlags) &&
            IsTopmost(contentWindow) == topmost &&
            IsTopmost(backdropWindow) == topmost && IsPaired(contentWindow, backdropWindow);
        if (!paired) return false;
        const bool visibilityRestored = !restoreVisible || SetWindowPos(backdropWindow, nullptr, 0, 0, 0, 0,
            contentFlags | SWP_NOZORDER | SWP_SHOWWINDOW) != FALSE;
        return positioned && visibilityRestored;
    };

    // IsWindow cannot retain an external anchor's lifetime. User32 can leave
    // the original HDWP alive when DeferWindowPos rejects an expired HWND;
    // its failure contract also forbids ending that rejected transaction.
    // A concrete anchor owned by this UI thread stays alive while the batch
    // is collected: positioning callbacks run at EndDeferWindowPos. Fused
    // bars use their Dock HWND as that anchor. Hiding their glass for an
    // ordinary same-band repair exposes a missing background during popup
    // and window animations, even though its retained pixels are complete.
    const bool contentTopmost = IsTopmost(contentWindow);
    const bool changesZOrderBand =
        contentTopmost != topmost ||
        IsTopmost(backdropWindow) != topmost;
    const DWORD thread = GetCurrentThreadId();
    const bool sameThreadPair = GetWindowThreadProcessId(contentWindow, nullptr) == thread &&
        GetWindowThreadProcessId(backdropWindow, nullptr) == thread;
    const bool concreteAnchor = contentInsertAfter != bandInsertAfter &&
        contentInsertAfter != HWND_BOTTOM;
    const bool localAnchor = concreteAnchor && !changesZOrderBand &&
        GetWindowThreadProcessId(contentInsertAfter, nullptr) == thread;
    const bool lowersTopmostContent = contentTopmost && !topmost;
    if (concreteAnchor && !localAnchor && sameThreadPair &&
        (!changesZOrderBand || lowersTopmostContent) &&
        IsAbove(contentWindow, backdropWindow))
    {
        // When lowering the pair past the anchor, lower the helper first so
        // it cannot sample the content. Inserting after an ordinary anchor
        // also demotes a topmost helper before its content follows it down.
        // When raising a same-band pair, move content first.
        // Synchronous calls tolerate an external HWND disappearing without
        // abandoning an HDWP or hiding the helper on each desktop-layer retry.
        const bool ready = IsAbove(contentInsertAfter, backdropWindow) ||
            SetWindowPos(backdropWindow, contentInsertAfter, 0, 0, 0, 0, contentFlags);
        const bool positioned = ready && IsWindow(contentInsertAfter) &&
            IsTopmost(contentInsertAfter) == topmost &&
            IsAbove(contentInsertAfter, backdropWindow) &&
            SetWindowPos(contentWindow, contentInsertAfter, 0, 0, 0, 0, contentFlags);
        // Rejoin the live content even when the anchor disappeared between
        // calls, keeping the failed placement visible to the caller.
        const bool paired = IsPaired(contentWindow, backdropWindow)
            ? synchronizeBackdropGeometry()
            : SetWindowPos(backdropWindow, contentWindow,
                backdropOrigin.x, backdropOrigin.y, backdropSize.cx, backdropSize.cy,
                backdropFlags) != FALSE;
        return positioned && paired && IsTopmost(contentWindow) == topmost &&
            IsTopmost(backdropWindow) == topmost && IsPaired(contentWindow, backdropWindow);
    }
    if ((concreteAnchor && !localAnchor) || !sameThreadPair)
        return placeSeparately();

    if ((changesZOrderBand && topmost) || raiseTopmost)
    {
        // Place both windows at the front in one transaction. The content is
        // placed last so it remains above its helper, even if both were
        // already in the topmost band.
        HDWP normalization = BeginDeferWindowPos(2);
        if (normalization)
            normalization = DeferWindowPos(normalization, backdropWindow, bandInsertAfter,
                backdropOrigin.x, backdropOrigin.y, backdropSize.cx, backdropSize.cy,
                backdropFlags);
        if (normalization)
            normalization = DeferWindowPos(normalization, contentWindow, bandInsertAfter,
                0, 0, 0, 0, contentFlags);
        if (!normalization || !EndDeferWindowPos(normalization))
            return placeSeparately();
        if (contentInsertAfter == bandInsertAfter)
            return IsTopmost(contentWindow) == topmost && IsTopmost(backdropWindow) == topmost &&
                IsPaired(contentWindow, backdropWindow);
        // Both bands are now explicit; concrete-anchor placement can use the
        // ordinary same-band transaction below.
    }
    else if (changesZOrderBand)
    {
        // Lower the helper first while content remains above it. Normalize
        // content only to the top of the ordinary band; the concrete anchor
        // placement below must move the complete pair together. Moving only
        // content behind that anchor exposes the still-higher helper.
        if (!SetWindowPos(backdropWindow, HWND_NOTOPMOST,
                0, 0, 0, 0, contentFlags) ||
            (IsTopmost(contentWindow) && !SetWindowPos(contentWindow, HWND_NOTOPMOST,
                0, 0, 0, 0, contentFlags)))
            return placeSeparately();
    }

    // The preceding SetWindowPos/EndDeferWindowPos calls dispatch synchronous
    // callbacks. Revalidate owned targets before allocating another batch.
    if (!IsWindow(contentWindow) || !IsWindow(backdropWindow))
        return placeSeparately();
    HDWP deferred = BeginDeferWindowPos(2);
    if (deferred)
    {
        deferred = DeferWindowPos(
            deferred, contentWindow, contentInsertAfter,
            0, 0, 0, 0, contentFlags);
    }
    if (deferred)
    {
        deferred = DeferWindowPos(
            deferred, backdropWindow, contentWindow,
            backdropOrigin.x, backdropOrigin.y,
            backdropSize.cx, backdropSize.cy,
            backdropFlags);
    }
    if (deferred && EndDeferWindowPos(deferred) != FALSE)
        return IsTopmost(contentWindow) == topmost &&
            IsTopmost(backdropWindow) == topmost && IsPaired(contentWindow, backdropWindow);

    return placeSeparately();
}

// DWM's live-preview insertion anchor must be below both layers. Keep the
// content at its current place (including below menus), repair its helper,
// then use that helper as the anchor rather than splitting the visual pair.
inline HWND PreparePeekInsertBefore(HWND contentWindow, HWND backdropWindow,
    POINT backdropOrigin, SIZE backdropSize)
{
    if (!contentWindow || !IsWindow(contentWindow)) return nullptr;
    if (!backdropWindow) return contentWindow;
    if (backdropWindow == contentWindow || !IsWindow(backdropWindow)) return nullptr;
    HWND previous = GetWindow(contentWindow, GW_HWNDPREV);
    if (previous == backdropWindow) previous = GetWindow(backdropWindow, GW_HWNDPREV);
    const bool topmost = IsTopmost(contentWindow);
    const HWND anchor = previous ? previous : (topmost ? HWND_TOPMOST : HWND_TOP);
    return Apply(contentWindow, backdropWindow, anchor, topmost, backdropOrigin, backdropSize)
        ? backdropWindow : nullptr;
}

// A transparent popup has no backdrop to establish pair adjacency. Refreshing
// its band must be idempotent too, so it does not overtake drag HUD windows.
inline bool MaintainContentBand(HWND contentWindow, bool topmost,
    HWND preserveAboveWindow = nullptr)
{
    if (!contentWindow || !IsWindow(contentWindow)) return false;
    if (IsTopmost(contentWindow) == topmost) return true;
    return Apply(contentWindow, nullptr,
        topmost ? HWND_TOPMOST : HWND_NOTOPMOST, topmost,
        POINT{}, SIZE{}, preserveAboveWindow);
}

} // namespace snowdesktop::popup_window_pair_z_order
