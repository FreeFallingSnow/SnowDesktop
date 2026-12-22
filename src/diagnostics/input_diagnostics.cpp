#include "input_diagnostics.h"

#include <wct.h>
#include <cstdio>
#include <iterator>

namespace snowdesktop
{
// Sample only the first late probe in an episode, from the observer.
// No privilege changes, COM callbacks, window text or named objects.
void InputDiagnostics::ReportWaitChain() noexcept
{
    WAITCHAIN_NODE_INFO nodes[WCT_MAX_NODE_COUNT]{};
    DWORD count = WCT_MAX_NODE_COUNT;
    BOOL cycle = FALSE;
    const HWCT session = OpenThreadWaitChainSession(0, nullptr);
    const bool ok = session && GetThreadWaitChain(session, 0, WCT_OUT_OF_PROC_FLAG,
        uiThread_, &count, nodes, &cycle);
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    if (session) CloseThreadWaitChainSession(session);
    if (!ok) count = 0;

    wchar_t line[1536]{};
    int used = swprintf_s(line, L"InputWaitChain uiTid=%lu error=%lu cycle=%d nodes=%lu",
        uiThread_, error, cycle, count);
    for (DWORD i = 0; i < count && used > 0; ++i)
    {
        const auto& node = nodes[i];
        const auto left = std::size(line) - static_cast<size_t>(used);
        const int written = node.ObjectType == WctThreadType
            ? swprintf_s(line + used, left, L" thread=%lu/%lu(status=%d)",
                node.ThreadObject.ProcessId, node.ThreadObject.ThreadId, static_cast<int>(node.ObjectStatus))
            : swprintf_s(line + used, left, L" wait=%d(status=%d)",
                static_cast<int>(node.ObjectType), static_cast<int>(node.ObjectStatus));
        if (written <= 0) break;
        used += written;
    }
    Emit(line);
}
}
