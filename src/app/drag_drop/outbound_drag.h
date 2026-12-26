#pragma once

#include "diagnostics/diagnostic_log.h"
#include <Windows.h>
#include <cwchar>
#include <iterator>

namespace snowdesktop::outbound_drag
{
// The native pointer and OLE callbacks share one gesture on the UI thread.
// Keep the recursion guard outside the gesture: OLE can end it inside Drop.
inline thread_local bool entering = false;
struct EntryScope
{
    EntryScope() { entering = true; }
    ~EntryScope() { entering = false; }
    EntryScope(const EntryScope&) = delete;
    EntryScope& operator=(const EntryScope&) = delete;
};

struct Gesture
{
    ULONGLONG id = 0;
    bool recoverable = false;
    ULONGLONG lastMove = 0;
    bool attempted = false;
    bool dataFailed = false;
    unsigned calls = 0;
    DWORD feedback = MAXDWORD;
    HWND lastHit = nullptr;
    int lastExternal = -1;
    unsigned samples = 0;

    void Log(const wchar_t* event, DWORD value = 0, HRESULT hr = S_OK, HWND hit = nullptr) const
    {
        if (!id || !ShouldWriteDiagnosticLog(DiagnosticLogModule::Input)) return;
        wchar_t name[128]{}, line[512]{};
        if (hit) GetClassNameW(hit, name, static_cast<int>(std::size(name)));
        swprintf_s(line, L"OutboundDrag id=%llu event=%ls calls=%u value=%lu hr=0x%08lX hit=%p class=%ls capture=%p foreground=%p",
            id, event, calls, value, static_cast<unsigned long>(hr), static_cast<void*>(hit), name,
            static_cast<void*>(GetCapture()), static_cast<void*>(GetForegroundWindow()));
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input, line);
    }

    void Target(HWND hit, bool external)
    {
        if (!id || (hit == lastHit && lastExternal == static_cast<int>(external))) return;
        lastHit = hit;
        lastExternal = static_cast<int>(external);
        if (samples++ < 16) Log(external ? L"external" : L"internal", 0, S_OK, hit);
    }
};
inline thread_local Gesture gesture;
}
