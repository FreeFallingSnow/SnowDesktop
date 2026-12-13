#pragma once

#include "diagnostics/diagnostic_log.h"
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cwchar>
#include <utility>

namespace snowdesktop::startup_diagnostics
{
// Only explicit startup roots enable nested probes. Normal paints and reloads
// do not read clocks or write logs. Names are static operation names, not paths.
class Scope final
{
public:
    explicit Scope(const wchar_t* name, bool startupRoot = false,
        size_t items = 0) noexcept : name_(name), items_(items)
    {
        if (!snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Runtime)) return;
        if (!startupRoot && !current_) return;
        previous_ = current_;
        id_ = nextId_.fetch_add(1, std::memory_order_relaxed) + 1;
        parent_ = previous_ ? previous_->id_ : 0;
        pass_ = !startupRoot && previous_ ? previous_->pass_ : id_;
        if (!startupRoot && previous_) items_ = previous_->items_;
        current_ = this;
        Emit(L"begin", 0);
        started_ = GetTickCount64();
    }

    ~Scope() { Finish(); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

    // A frame may update many native panels. Attribute their CPU-side time
    // to the active startup phase without writing a log entry for each panel.
    class BackdropPanelUpdate final
    {
    public:
        BackdropPanelUpdate() noexcept : parent_(current_)
        {
            if (parent_) started_ = Clock::now();
        }

        ~BackdropPanelUpdate()
        {
            if (!parent_) return;
            ++parent_->panelUpdates_;
            parent_->panelTime_ += Clock::now() - started_;
        }

        BackdropPanelUpdate(const BackdropPanelUpdate&) = delete;
        BackdropPanelUpdate& operator=(const BackdropPanelUpdate&) = delete;

    private:
        using Clock = std::chrono::steady_clock;
        Scope* parent_;
        Clock::time_point started_{};
    };

    void SetItems(size_t items) noexcept { items_ = items; }

    void Finish() noexcept
    {
        if (!id_) return;
        const auto elapsed = GetTickCount64() - started_;
        current_ = previous_;
        Emit(L"end", elapsed);
        id_ = 0;
    }

private:
    void Emit(const wchar_t* event, ULONGLONG elapsed) const noexcept
    {
        const DWORD savedError = GetLastError();
        try
        {
            static const ULONGLONG run = GetTickCount64();
            wchar_t message[384]{};
            wchar_t panelStats[96]{};
            if (panelUpdates_)
                swprintf_s(panelStats, L" native_panel_updates=%zu native_panel_us=%lld",
                    panelUpdates_, static_cast<long long>(
                        std::chrono::duration_cast<std::chrono::microseconds>(panelTime_).count()));
            swprintf_s(message,
                L"Startup call %ls: run=%lu-%llu thread=%lu pass=%llu "
                L"call=%llu parent=%llu step=%ls items=%zu elapsed_ms=%llu%ls",
                event, GetCurrentProcessId(), run, GetCurrentThreadId(), pass_,
                id_, parent_, name_, items_, elapsed, panelStats);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, message);
        }
        catch (...) {} // Diagnostics must not change startup error handling.
        SetLastError(savedError);
    }

    inline static std::atomic<ULONGLONG> nextId_{0};
    inline static thread_local Scope* current_ = nullptr;
    Scope* previous_ = nullptr;
    const wchar_t* name_;
    size_t items_;
    std::size_t panelUpdates_ = 0;
    std::chrono::steady_clock::duration panelTime_{};
    ULONGLONG id_ = 0, parent_ = 0, pass_ = 0, started_ = 0;
};

template<class Callback>
decltype(auto) Call(const wchar_t* name, Callback&& callback)
{
    Scope scope(name);
    return std::forward<Callback>(callback)();
}
}
