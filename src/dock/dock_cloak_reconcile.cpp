#include "dock_window_source_cloak.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace snowdesktop::dock_source_cloak
{
namespace
{
// A cloak write can recursively change owned windows. An owned window can
// then leave the tree without losing its APP bit. Keep the baseline for the
// whole process, including invisible windows and unrelated UI threads.
struct Window
{
    DWORD thread = 0;
    HWND owner = nullptr;
    DWORD flags = MAXDWORD;
};

using Snapshot = std::map<HWND, Window>;

Window ReadWindow(HWND hwnd) noexcept
{
    Window result;
    DWORD process = 0;
    result.thread = GetWindowThreadProcessId(hwnd, &process);
    if (!result.thread || process != GetCurrentProcessId()) return {};
    result.owner = GetWindow(hwnd, GW_OWNER);
    DWORD flags = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &flags, sizeof(flags))))
        result.flags = flags;
    return result;
}

struct Collection
{
    Snapshot& windows;
    HWND propagating;
};

BOOL CALLBACK Collect(HWND hwnd, LPARAM context) noexcept
{
    const auto& collection = *reinterpret_cast<Collection*>(context);
    const auto window = ReadWindow(hwnd);
    if (window.thread)
    {
        try { collection.windows.emplace(hwnd, window); }
        catch (...) { return FALSE; }
    }
    else if (const HWND root = collection.propagating;
        root && GetPropW(hwnd, dock_minimize::kObservedSource) == root && dock_minimize::OwnedBy(hwnd, root))
    {
        // Publish evidence while the native minimize is still held. The
        // dependent can leave this tree before the next message is handled.
        DWORD flags = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &flags, sizeof(flags))) &&
            flags == DWM_CLOAKED_APP && GetPropW(hwnd, dock_minimize::kObservedSource) == root &&
            dock_minimize::OwnedBy(hwnd, root))
            SetPropW(hwnd, dock_minimize::kPropagatedSource, root);
    }
    return TRUE;
}

bool Capture(Snapshot& windows, HWND propagating = nullptr) noexcept
{
    Collection collection{windows, propagating};
    return EnumWindows(Collect, reinterpret_cast<LPARAM>(&collection)) != FALSE;
}

struct Record
{
    DWORD thread = 0;
    DWORD baseline = 0;
    bool fromAnimation = false;
    bool updatedByApp = false;
};

LRESULT CALLBACK ObserveDestruction(int code, WPARAM wp, LPARAM lp) noexcept;

// The dispatch hook is removed as soon as each command returns. Keep one
// local watch per source thread until its last lease goes away.
struct SourceThread
{
    const DWORD id = GetCurrentThreadId();
    HHOOK hook = nullptr;

    void Watch() noexcept
    {
        if (!hook) hook = SetWindowsHookExW(WH_CALLWNDPROC, ObserveDestruction, nullptr, id);
    }

    ~SourceThread()
    {
        if (hook) UnhookWindowsHookEx(hook);
    }
};

struct Lease
{
    HWND source;
    Owner owner;
    std::shared_ptr<SourceThread> thread;
    bool cloaked = false;
};

// LocalLeaseMutex serializes animation commands. Application setters may run
// on other threads while a restore is sending messages; never wait on that
// mutex in an observer, or hold this one across a call into the application.
struct Observation
{
    std::mutex mutex;
    std::map<HWND, Record> records;
    std::atomic<unsigned long long> active{0};
    unsigned long long serial = 0;
    unsigned long long changes = 0;
    unsigned pending = 0;
    bool incomplete = false;
};

Observation observation;
std::vector<Lease> leases;

// Only the process owning the dependent can observe same-value writes and
// undo a cloak on its own HWND. Never give that window a source lease.
struct Dependent
{
    HWND window;
    DWORD thread;
    HWND parent;
    HWND source;
    Owner owner;
};
std::vector<Dependent> dependents;

Record& Track(HWND hwnd, DWORD thread)
{
    auto& record = observation.records[hwnd];
    if (!record.thread) record.thread = thread;
    if (record.thread != thread) observation.incomplete = true;
    return record;
}

bool Carrier(HWND hwnd)
{
    const auto it = observation.records.find(hwnd);
    return it != observation.records.end() && it->second.fromAnimation;
}

// A new window may already be cloaked when it is first observable. Check
// both ends of an owner change, including the owner it is about to leave.
void ObserveOwner(HWND hwnd, const Window& before, const Window& after, unsigned long long epoch) noexcept
{
    const auto next = after.owner ? ReadWindow(after.owner) : Window{};
    const std::lock_guard lock(observation.mutex);
    if (epoch != observation.active) return;
    --observation.pending;
    if (!before.thread || before.thread != after.thread || before.owner == after.owner) return;
    ++observation.changes;
    try
    {
        auto& record = Track(hwnd, after.thread);
        if (record.baseline) return;
        if (after.flags != DWM_CLOAKED_APP ||
            (after.owner && (!next.thread || ((next.flags & DWM_CLOAKED_APP) && !Carrier(after.owner)))))
            record.fromAnimation = false;
        else if ((!before.flags && Carrier(after.owner)) ||
            (before.flags == DWM_CLOAKED_APP && Carrier(before.owner)))
            record.fromAnimation = true;
    }
    catch (...) { observation.incomplete = true; }
}

using SetOwner = LONG_PTR(WINAPI*)(HWND, int, LONG_PTR);
SetOwner originalOwnerW = nullptr;
SetOwner originalOwnerA = nullptr;

template<SetOwner& original>
LONG_PTR WINAPI ObserveLong(HWND hwnd, int index, LONG_PTR value) noexcept
{
    const auto epoch = observation.active.load();
    if (!epoch || index != GWLP_HWNDPARENT) return original(hwnd, index, value);
    const auto previousError = GetLastError();
    {
        const std::lock_guard lock(observation.mutex);
        if (observation.active == epoch) ++observation.pending;
    }
    const auto before = ReadWindow(hwnd);
    SetLastError(previousError);
    const auto result = original(hwnd, index, value);
    const auto error = GetLastError();
    ObserveOwner(hwnd, before, ReadWindow(hwnd), epoch);
    SetLastError(error);
    return result;
}

// The same TRUE written by the application after propagation causes no
// WinEvent. Observe the setters even if their output does not change.
struct AppWrite
{
    unsigned long long epoch = 0;
    HWND hwnd;
    std::optional<bool> requested;

    AppWrite(HWND window, const void* data, SIZE_T size) noexcept : hwnd(window)
    {
        {
            const std::lock_guard lock(observation.mutex);
            epoch = observation.active;
            if (epoch) ++observation.pending;
        }
        // Snapshot the caller's BOOL without assuming the pointer is valid.
        BOOL value = FALSE;
        if (epoch && size >= sizeof(value) &&
            ReadProcessMemory(GetCurrentProcess(), data, &value, sizeof(value), nullptr))
            requested = value != FALSE;
    }
    void Complete(bool succeeded) const noexcept
    {
        if (!epoch) return;
        const auto window = succeeded ? ReadWindow(hwnd) : Window{};
        const std::lock_guard lock(observation.mutex);
        if (epoch != observation.active) return;
        --observation.pending;
        if (!window.thread) return;
        ++observation.changes;
        // Explorer's Shell uncloak also goes through these setters. If the
        // APP bit still belongs to the animation, a FALSE request must not
        // turn it into an explicit hide or revoke an earlier real hide.
        if (requested.has_value() && window.flags != MAXDWORD &&
            *requested != ((window.flags & DWM_CLOAKED_APP) != 0)) return;
        try
        {
            auto& record = Track(hwnd, window.thread);
            // A successful show revokes even a pre-existing APP bit. Require
            // new evidence of propagation after it. A later hide wins again.
            record.baseline = window.flags;
            record.updatedByApp = true;
            record.fromAnimation = false;
            if (window.flags == MAXDWORD) observation.incomplete = true;
        }
        catch (...) { observation.incomplete = true; }
    }
};

struct CompositionData { int attribute; void* data; SIZE_T size; };
constexpr int kCompositionCloak = 17;
using SetComposition = BOOL(WINAPI*)(HWND, CompositionData*);
SetComposition originalComposition = nullptr;
decltype(&DwmSetWindowAttribute) originalDwm = nullptr;
thread_local HWND animationWrite = nullptr;

HRESULT WINAPI ObserveDwm(HWND hwnd, DWORD attribute, const void* data, DWORD size) noexcept
{
    if (attribute != DWMWA_CLOAK || !observation.active)
        return originalDwm(hwnd, attribute, data, size);
    const auto previousError = GetLastError();
    const AppWrite write(hwnd, data, size);
    SetLastError(previousError);
    const HRESULT result = originalDwm(hwnd, attribute, data, size);
    const auto error = GetLastError();
    write.Complete(SUCCEEDED(result));
    SetLastError(error);
    return result;
}

BOOL WINAPI ObserveComposition(HWND hwnd, CompositionData* data) noexcept
{
    // Some applications call WCA_CLOAK directly. Pass the original pointer
    // to USER32 even if we cannot inspect the caller's descriptor.
    if (!observation.active || !data || hwnd == animationWrite) return originalComposition(hwnd, data);
    const auto previousError = GetLastError();
    CompositionData descriptor{};
    const bool readable = ReadProcessMemory(GetCurrentProcess(), data, &descriptor, sizeof(descriptor), nullptr) != FALSE;
    SetLastError(previousError);
    if (!readable || descriptor.attribute != kCompositionCloak) return originalComposition(hwnd, data);
    const AppWrite write(hwnd, descriptor.data, descriptor.size);
    SetLastError(previousError);
    const BOOL result = originalComposition(hwnd, data);
    const auto error = GetLastError();
    write.Complete(result != FALSE);
    SetLastError(error);
    return result;
}

void* targets[] = {
    reinterpret_cast<void*>(&DwmSetWindowAttribute),
    nullptr,
    reinterpret_cast<void*>(&SetWindowLongPtrW),
    reinterpret_cast<void*>(&SetWindowLongPtrA)
};

bool PrepareObservers() noexcept
{
    // StartRecoveryTimer has pinned this payload. Keep trampolines valid for
    // calls in flight, but enable observation only across live animation leases.
    const auto status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) return false;
    targets[1] = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"),
        "SetWindowCompositionAttribute"));
    return targets[1] &&
        MH_CreateHook(targets[0], reinterpret_cast<void*>(&ObserveDwm),
            reinterpret_cast<void**>(&originalDwm)) == MH_OK &&
        MH_CreateHook(targets[1], reinterpret_cast<void*>(&ObserveComposition),
            reinterpret_cast<void**>(&originalComposition)) == MH_OK &&
        MH_CreateHook(targets[2], reinterpret_cast<void*>(&ObserveLong<originalOwnerW>),
            reinterpret_cast<void**>(&originalOwnerW)) == MH_OK &&
        MH_CreateHook(targets[3], reinterpret_cast<void*>(&ObserveLong<originalOwnerA>),
            reinterpret_cast<void**>(&originalOwnerA)) == MH_OK;
}

bool SwitchObservers(bool enable) noexcept
{
    static const bool ready = PrepareObservers();
    if (!ready) return false;
    for (auto target : targets)
        if ((enable ? MH_QueueEnableHook(target) : MH_QueueDisableHook(target)) != MH_OK)
            return false;
    return MH_ApplyQueued() == MH_OK;
}

HRESULT Write(HWND hwnd, BOOL cloak) noexcept
{
    if (!observation.active) return DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
    const auto previous = animationWrite;
    animationWrite = hwnd;
    const auto result = originalDwm(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
    animationWrite = previous;
    return result;
}

PTP_TIMER expiry = nullptr;
// Protected by LocalLeaseMutex, like the lease list and the expiry timer.
ULONGLONG disableAfter = 0;

void ScheduleExpiry(DWORD milliseconds) noexcept
{
    LARGE_INTEGER delay{};
    delay.QuadPart = -10000LL * milliseconds;
    FILETIME due{delay.LowPart, static_cast<DWORD>(delay.HighPart)};
    SetThreadpoolTimer(expiry, &due, milliseconds, 0);
}

void Stop(bool betweenDesktopActions = false) noexcept
{
    if (!observation.active.exchange(0)) return;
    SetThreadpoolTimer(expiry, nullptr, 0, 0);
    {
        const std::lock_guard lock(observation.mutex);
        observation.records.clear();
    }
    // Applying a changed MinHook queue suspends the process's threads. Avoid
    // doing that twice between Show Desktop and its inverse. The callbacks
    // already pass through with active == 0. Never retain a lease, a snapshot
    // or application intent across this interval.
    if (betweenDesktopActions)
    {
        constexpr DWORD idleMs = 2000;
        disableAfter = GetTickCount64() + idleMs;
        ScheduleExpiry(idleMs);
    }
    else SwitchObservers(false);
}

void CALLBACK RetireDestroyedSources(PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) noexcept;

void Start(Snapshot& baseline) noexcept
{
    if (!expiry) expiry = CreateThreadpoolTimer(RetireDestroyedSources, nullptr, nullptr);
    if (!expiry) return;
    disableAfter = 0;
    if (!SwitchObservers(true))
    {
        SwitchObservers(false);
        return;
    }
    {
        const std::lock_guard lock(observation.mutex);
        observation.incomplete = false;
        observation.pending = 0;
        observation.changes = 0;
        observation.active = ++observation.serial;
    }
    ScheduleExpiry(2000);
    if (!Capture(baseline))
    {
        Stop();
        return;
    }
    const std::lock_guard lock(observation.mutex);
    try
    {
        for (const auto& [hwnd, window] : baseline)
        {
            auto& record = Track(hwnd, window.thread);
            // Setters can finish while EnumWindows is still collecting.
            if (!record.updatedByApp) record.baseline = window.flags;
        }
    }
    catch (...) { observation.incomplete = true; }
}

bool Under(const Snapshot& snapshot, HWND hwnd, HWND root) noexcept
{
    for (size_t remaining = snapshot.size(); hwnd && remaining; --remaining)
    {
        if (hwnd == root) return true;
        const auto it = snapshot.find(hwnd);
        if (it == snapshot.end()) break;
        hwnd = it->second.owner;
    }
    return false;
}

void MarkPropagation(HWND source, const Snapshot& snapshot) noexcept
{
    const std::lock_guard lock(observation.mutex);
    try
    {
        for (const auto& [hwnd, window] : snapshot)
        {
            if (window.flags != DWM_CLOAKED_APP || !Under(snapshot, hwnd, source)) continue;
            auto& record = Track(hwnd, window.thread);
            if (!record.baseline) record.fromAnimation = true;
        }
    }
    catch (...) { observation.incomplete = true; }
}

bool AppHidden(HWND hwnd, DWORD thread) noexcept
{
    const std::lock_guard lock(observation.mutex);
    const auto it = observation.records.find(hwnd);
    return it != observation.records.end() && it->second.thread == thread &&
        it->second.baseline != MAXDWORD && (it->second.baseline & DWM_CLOAKED_APP);
}

bool ProtectedDescendant(HWND hwnd, DWORD thread) noexcept
{
    if (AppHidden(hwnd, thread)) return true;
    return std::any_of(leases.begin(), leases.end(), [&](const Lease& lease) {
        return lease.source == hwnd && lease.cloaked && lease.thread->id == thread &&
            SameOwner(hwnd, lease.owner) && IsLiveOwner(lease.owner) &&
            GetPropW(hwnd, RecoveryProperty) != lease.owner.token;
    });
}

// A recursive uncloak can reach another source in the middle of its own
// animation. Restore its APP bit only if it still holds that cloak.
HRESULT ReleaseRoot(HWND source, const Snapshot& before) noexcept
{
    const auto root = before.find(source);
    if (root != before.end() && AppHidden(source, root->second.thread)) return S_OK;
    const auto result = Write(source, FALSE);
    if (FAILED(result)) return result;
    for (const auto& [hwnd, window] : before)
    {
        if (hwnd == source || window.flags == MAXDWORD || !(window.flags & DWM_CLOAKED_APP) ||
            !Under(before, hwnd, source) || !ProtectedDescendant(hwnd, window.thread)) continue;
        const auto now = ReadWindow(hwnd);
        if (now.thread == window.thread && now.owner == window.owner && !(now.flags & DWM_CLOAKED_APP) &&
            ProtectedDescendant(hwnd, now.thread))
            Write(hwnd, TRUE);
    }
    return result;
}

bool Residue(HWND hwnd, const Window& window) noexcept
{
    const auto it = observation.records.find(hwnd);
    return window.flags == DWM_CLOAKED_APP && it != observation.records.end() &&
        it->second.thread == window.thread && !it->second.baseline && it->second.fromAnimation &&
        !ReadOwner(hwnd).window;
}

void Reconcile() noexcept
{
    // Compare every top-level window. Current ownership only matters for
    // predicting which other APP bits a recursive clear would affect.
    unsigned long long changes = 0;
    {
        const std::lock_guard lock(observation.mutex);
        if (observation.pending || observation.incomplete) return;
        changes = observation.changes;
    }
    Snapshot after;
    if (!Capture(after)) return;
    for (const auto& [hwnd, window] : after)
    {
        if (window.flags != DWM_CLOAKED_APP) continue;
        const auto now = ReadWindow(hwnd);
        if (now.thread != window.thread || now.flags != window.flags || now.owner != window.owner) continue;
        {
            const std::lock_guard lock(observation.mutex);
            if (observation.pending || observation.incomplete || changes != observation.changes) return;
            if (!Residue(hwnd, window)) continue;
            const bool affectsOther = std::any_of(after.begin(), after.end(), [&](const auto& entry) {
                const auto& [child, state] = entry;
                return child != hwnd && (state.flags & DWM_CLOAKED_APP) &&
                    Under(after, child, hwnd) && !Residue(child, state);
            });
            if (affectsOther) continue;
        }
        Write(hwnd, FALSE);
    }
}

bool Matches(const Lease& lease, HWND source, Owner owner) noexcept
{
    return lease.source == source && lease.owner.window == owner.window &&
        lease.owner.process == owner.process && lease.owner.token == owner.token;
}

// A detached task can disappear from the Dock's target list. Finish locally
// when the exact source lease is gone, independent of a second dispatch.
bool RetireDependent(const Dependent& item) noexcept
{
    const auto hwnd = item.window;
    if (GetPropW(hwnd, dock_minimize::kObservedSource) != item.source) return true;
    if (SameOwner(item.source, item.owner) && IsLiveOwner(item.owner)) return false;
    {
        const std::lock_guard lock(observation.mutex);
        if (observation.pending) return false;
    }
    RemovePropW(hwnd, dock_minimize::kObservedRequest);
    RemovePropW(hwnd, dock_minimize::kObservedSource);
    if (RemovePropW(hwnd, dock_minimize::kPropagatedSource) != item.source) return true;
    const auto now = ReadWindow(hwnd);
    if (now.thread != item.thread) return true;
    if (!now.flags && dock_minimize::OwnedBy(hwnd, item.source) && ProtectedDescendant(hwnd, item.thread))
    {
        // A recursive release may have cleared an explicit application hide.
        Write(hwnd, TRUE);
    }
    else if (now.flags == DWM_CLOAKED_APP && !dock_minimize::OwnedBy(hwnd, item.source))
    {
        // A new, already-cloaked owner could have propagated its own hide.
        DWORD flags = 0;
        if (now.owner && now.owner != item.parent &&
            (FAILED(DwmGetWindowAttribute(now.owner, DWMWA_CLOAKED, &flags, sizeof(flags))) ||
            flags != 0)) return true;
        const std::lock_guard lock(observation.mutex);
        const auto record = observation.records.find(hwnd);
        if (record != observation.records.end() && record->second.thread == item.thread &&
            !record->second.baseline)
            record->second.fromAnimation = true;
    }
    return true;
}

void CALLBACK RetireDestroyedSources(PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) noexcept
{
    const std::lock_guard lock(LocalLeaseMutex());
    if (disableAfter)
    {
        // A callback from an earlier timer schedule may already be queued.
        if (GetTickCount64() >= disableAfter)
        {
            disableAfter = 0;
            SetThreadpoolTimer(expiry, nullptr, 0, 0);
            SwitchObservers(false);
        }
        return;
    }
    std::erase_if(leases, [](const Lease& lease) { return !SameOwner(lease.source, lease.owner); });
    const auto retired = std::erase_if(dependents, RetireDependent);
    if (!dependents.empty()) return;
    if (leases.empty())
    {
        if (retired && observation.active) Reconcile();
        Stop();
    }
    else if (retired) ScheduleExpiry(2000);
}

void FinishLease(HWND source, Owner owner, bool reconcile) noexcept
{
    const auto removed = std::erase_if(leases, [&](const Lease& lease) {
        return Matches(lease, source, owner);
    });
    if (!removed || !leases.empty() || !dependents.empty() || !observation.active) return;
    if (reconcile && SameOwner(source, owner)) Reconcile();
    const HWND receiver = reinterpret_cast<HWND>(GetPropW(source, dock_minimize::kTargetProperty));
    const HWND host = dock_minimize::ShowDesktopStateWindow(receiver);
    Stop(reconcile && dock_minimize::HasLiveOwner(receiver) &&
        dock_minimize::CurrentShowDesktopMode(host) == dock_minimize::ShowDesktopMode::ScreenEdge &&
        dock_minimize::CurrentShowDesktopAction(host));
}

LRESULT CALLBACK ObserveDestruction(int code, WPARAM wp, LPARAM lp) noexcept
{
    const auto* message = reinterpret_cast<const CWPSTRUCT*>(lp);
    if (code == HC_ACTION && message && message->message == WM_NCDESTROY && observation.active)
    {
        // DestroyWindow also removes the source's recovery timer. Finish on
        // its UI thread while we can still verify the lease. Never block a
        // foreign UI thread behind a restore that may be sending it messages.
        const auto error = GetLastError();
        const auto source = message->hwnd;
        const auto owner = ReadOwner(source);
        if (owner.window && IsLiveOwner(owner))
        {
            const std::unique_lock lock(LocalLeaseMutex(), std::try_to_lock);
            if (lock && SameOwner(source, owner)) FinishLease(source, owner, true);
        }
        SetLastError(error);
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}
}

void ObserveForeignSource(HWND window, HWND source, Owner owner, DWORD request) noexcept
{
    DWORD sourceProcess = 0;
    if (!GetWindowThreadProcessId(source, &sourceProcess) || sourceProcess == GetCurrentProcessId() ||
        !SameOwner(source, owner) || !IsLiveOwner(owner) || !dock_minimize::OwnedBy(window, source)) return;
    const auto before = ReadWindow(window);
    if (!before.thread || before.thread != GetCurrentThreadId() || before.flags == MAXDWORD) return;
    const std::unique_lock lock(LocalLeaseMutex(), std::try_to_lock);
    if (!lock) return;
    if (GetPropW(window, dock_minimize::kObservedSource))
    {
        // Reversing the same animation must not overwrite its clean baseline.
        for (const auto& item : dependents)
            if (item.window == window && item.thread == before.thread && item.source == source &&
                SameOwner(source, item.owner))
                SetPropW(window, dock_minimize::kObservedRequest, ULongToHandle(request));
        return;
    }

    // The dispatch hook is short lived. Keep the callback code resident for
    // exactly the same reason as StartRecoveryTimer on a local source.
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&RetireDestroyedSources), &module)) return;
    Snapshot baseline;
    if (!observation.active) Start(baseline);
    else if (!Capture(baseline)) return;
    if (!observation.active) return;
    try
    {
        const std::lock_guard guard(observation.mutex);
        const auto root = baseline.find(window);
        if (root != baseline.end() && root->second.thread == before.thread &&
            !observation.incomplete && !observation.pending && SameOwner(source, owner) &&
            dock_minimize::OwnedBy(window, source))
        {
            // The dependent may leave with its entire subtree. Enlist even
            // invisible owned windows before the write, so Collect can verify
            // propagation on each one. Late attachments get no retroactive
            // attribution. Reconcile still protects unproven descendants.
            const auto enlist = [&](HWND hwnd, const Window& state) {
                if (state.flags == MAXDWORD || GetPropW(hwnd, dock_minimize::kObservedSource)) return;
                auto& record = Track(hwnd, state.thread);
                if (observation.incomplete) return;
                if (!record.updatedByApp && !record.fromAnimation) record.baseline = state.flags;
                dependents.push_back({hwnd, state.thread, state.owner, source, owner});
                RemovePropW(hwnd, dock_minimize::kPropagatedSource);
                if (SetPropW(hwnd, dock_minimize::kObservedSource, source))
                {
                    if (dependents.size() == 1) ScheduleExpiry(32);
                    return;
                }
                dependents.pop_back();
            };
            for (const auto& [hwnd, state] : baseline)
                if (hwnd != window && Under(baseline, hwnd, window)) enlist(hwnd, state);
            enlist(window, root->second);
            if (GetPropW(window, dock_minimize::kObservedSource) == source)
                SetPropW(window, dock_minimize::kObservedRequest, ULongToHandle(request));
        }
    }
    catch (...) { /* No published watch, so the dispatcher will fall back. */ }
    if (leases.empty() && dependents.empty()) Stop();
}

HRESULT SetAnimationCloak(HWND source, Owner owner, BOOL cloak, bool preparing) noexcept
{
    // An overlapping Win+D or a direction reversal must not rebase the
    // process on a state that already includes our own temporary cloaks.
    std::erase_if(leases, [](const Lease& lease) { return !SameOwner(lease.source, lease.owner); });
    if (leases.empty() && dependents.empty()) Stop();
    const auto matches = [&](const Lease& lease) { return Matches(lease, source, owner); };
    const bool known = std::any_of(leases.begin(), leases.end(), matches);
    if (!known)
    {
        if (!cloak && !preparing) return Write(source, FALSE);
        try
        {
            const auto sameThread = std::find_if(leases.begin(), leases.end(), [](const Lease& lease) {
                return lease.thread->id == GetCurrentThreadId();
            });
            leases.push_back({source, owner, sameThread != leases.end() ?
                sameThread->thread : std::make_shared<SourceThread>()});
        }
        catch (...)
        {
            if (dependents.empty()) Stop();
            return Write(source, cloak);
        }
        if (leases.size() == 1 && dependents.empty())
        {
            Snapshot baseline;
            Start(baseline);
        }
        if (observation.active) leases.back().thread->Watch();
    }

    Snapshot snapshot;
    HRESULT result;
    if (cloak)
    {
        result = Write(source, TRUE);
        if (SUCCEEDED(result) && observation.active && Capture(snapshot, source)) MarkPropagation(source, snapshot);
    }
    else
    {
        result = observation.active && Capture(snapshot) ? ReleaseRoot(source, snapshot) : Write(source, FALSE);
    }

    if ((!cloak && !preparing && SUCCEEDED(result)) || (!known && FAILED(result)))
    {
        FinishLease(source, owner, SUCCEEDED(result));
    }
    else if (SUCCEEDED(result))
    {
        // A restore lease also spans its temporary uncloak while iconic.
        const auto current = std::find_if(leases.begin(), leases.end(), matches);
        if (current != leases.end()) current->cloaked = cloak != FALSE;
    }
    return result;
}
}
