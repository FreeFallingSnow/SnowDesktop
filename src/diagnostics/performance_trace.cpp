#include "performance_trace.h"
#include "performance_trace_control.h"
#include "performance_metrics.h"
#include "perfetto_categories.h"
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace snowdesktop::performance
{
namespace detail
{
struct DrawOrigins { std::uint64_t flow = 0, count = 0; };
struct TraceContext
{
    struct TaskOrigin { std::uint64_t flow = 0, operation = 0, owner = 0; std::wstring instance; };
    std::uint64_t generation = 0, salt = 0;
    std::vector<std::uint64_t> selected;
    std::atomic<std::uint64_t> nextOperation{ 1 };
    std::atomic<std::uint64_t> droppedOwners{ 0 }, droppedCounters{ 0 }, droppedLinks{ 0 }, probeErrors{ 0 };
    std::atomic<std::uint64_t> animationTracks{0}, droppedTracks{0};
    unsigned inputSampleEvery = 1;
    bool scopeCpu = false;
    std::atomic<std::uint64_t> filteredProbeCalls{0}, inputOperationsObserved{0}, inputOperationsSelected{0}, ownerFilteredProbeCalls{0};
    std::mutex identityMutex, counterMutex, drawMutex, taskMutex;
    std::unordered_map<std::uint64_t, std::wstring> owners;
    // Bounded identity and correlation registries, not event/timing storage.
    std::unordered_set<std::uint64_t> counters;
    std::unordered_map<std::uint64_t, DrawOrigins> origins;
    std::uint64_t drawRequests = 0, drawCoalesced = 0, drawConsumed = 0;
    std::unordered_map<std::uint64_t, TaskOrigin> tasks;
};
}
namespace
{
std::atomic<bool> active{ false };
std::atomic<std::uint64_t> activeGeneration{0};
auto& TraceContextSlot()
{
    // The capture worker's shutdown may run during CRT teardown in another
    // translation unit. The slot must outlive that worker and all probes.
    // Each recording still releases its context when it deactivates.
    using ContextSlot = std::atomic<std::shared_ptr<detail::TraceContext>>;
    alignas(ContextSlot) static std::byte storage[sizeof(ContextSlot)];
    static auto* const slot = ::new (storage) ContextSlot{};
    return *slot;
}
thread_local std::uint64_t currentOwner = 0, currentOperation = 0, currentGeneration = 0;
thread_local std::uint64_t inputGeneration = 0, inputSalt = 0, inputOperation = 0;
thread_local bool inputSelected = true;
enum class Category : std::uint8_t { Resource, Lua, LuaDetail, Task, TaskDetail,
    Frame, Input, Dock, Popup, Layout, Render, Icon, Cache, Profiler };

std::uint64_t Hash(std::wstring_view text, std::uint64_t salt) noexcept
{
    std::uint64_t hash = 1469598103934665603ULL ^ salt;
    for (const auto character : text) { hash ^= static_cast<std::uint16_t>(character); hash *= 1099511628211ULL; }
    return hash ? hash : 1;
}
std::uint64_t Hash(std::string_view text, std::uint64_t salt) noexcept
{
    std::uint64_t hash = 1469598103934665603ULL ^ salt;
    for (const unsigned char character : text) { hash ^= character; hash *= 1099511628211ULL; }
    return hash ? hash : 1;
}
Category CategoryFor(std::string_view module) noexcept
{
    if (module == "profiler") return Category::Profiler;
    if (module.starts_with("animation.") || module == "timer.callback") return Category::Frame;
    if (module == "lua" || module == "widget" || module.starts_with("widget.event")) return Category::Lua;
    if (module.starts_with("task.") || module.starts_with("shared.")) return Category::Task;
    if (module.find("memory") != module.npos || module == "process" || module == "widget.gpu" ||
        module.ends_with(".state") || module == "widget.package") return Category::Resource;
    if (module.find("cache") != module.npos) return Category::Cache;
    if (module.find("layout") != module.npos) return Category::Layout;
    if (module.find("input") != module.npos) return Category::Input;
    if (module.starts_with("dock")) return Category::Dock;
    if (module.starts_with("popup")) return Category::Popup;
    if (module.starts_with("icon")) return Category::Icon;
    if (module.starts_with("desktop") || module.starts_with("composition")) return Category::Frame;
    return Category::Render;
}
bool Selected(detail::TraceContext& state, std::uint64_t owner) noexcept
{
    if (!owner || state.selected.empty() || std::find(state.selected.begin(), state.selected.end(), owner) != state.selected.end()) return true;
    ++state.ownerFilteredProbeCalls;
    return false;
}
std::uint64_t RegisterOwner(detail::TraceContext& state, std::wstring_view owner)
{
    if (owner.empty()) return 0;
    if (owner.size() > 256) { ++state.droppedOwners; return 0; }
    auto id = Hash(owner, state.salt);
    std::lock_guard lock(state.identityMutex);
    while (true)
    {
        const auto found = state.owners.find(id);
        if (found == state.owners.end()) break;
        if (found->second == owner) return id;
        ++id;
        if (!id) ++id;
    }
    if (state.owners.size() >= 4096) { ++state.droppedOwners; return 0; }
    state.owners.emplace(id, owner);
    return id;
}

#define SNOW_TRACE_CATEGORIES(ACTION) \
    ACTION(Resource, "snow.resource") ACTION(Lua, "snow.lua.callback") \
    ACTION(LuaDetail, "snow.lua.detail") ACTION(Task, "snow.task") \
    ACTION(TaskDetail, "snow.task.detail") ACTION(Frame, "snow.frame") \
    ACTION(Input, "snow.input") ACTION(Dock, "snow.dock") ACTION(Popup, "snow.popup") \
    ACTION(Layout, "snow.layout") ACTION(Render, "snow.render") ACTION(Icon, "snow.icon") \
    ACTION(Cache, "snow.cache.detail") ACTION(Profiler, "snow.profiler")

bool CategoryEnabled(Category category) noexcept
{
#define SNOW_ENABLED_CASE(kind, label) case Category::kind: return TRACE_EVENT_CATEGORY_ENABLED(label);
    switch (category) { SNOW_TRACE_CATEGORIES(SNOW_ENABLED_CASE) }
#undef SNOW_ENABLED_CASE
    return false;
}
bool RecordCategory(detail::TraceContext& state, Category category) noexcept
{
    if (CategoryEnabled(category)) return true;
    ++state.filteredProbeCalls;
    return false;
}
bool RecordInputOperation(detail::TraceContext& state, std::uint64_t operation) noexcept
{
    if (inputGeneration != state.generation || inputSalt != state.salt || inputOperation != operation)
    {
        inputGeneration = state.generation; inputSalt = state.salt; inputOperation = operation;
        ++state.inputOperationsObserved;
        // Hash sampling avoids aliasing a repeated sequence of nested probe
        // phases. Every scope/metric in one synchronous operation agrees.
        auto hash = operation ^ state.salt;
        hash ^= hash >> 30; hash *= 0xbf58476d1ce4e5b9ULL;
        hash ^= hash >> 27; hash *= 0x94d049bb133111ebULL;
        hash ^= hash >> 31;
        inputSelected = hash % state.inputSampleEvery == 0;
        if (inputSelected) ++state.inputOperationsSelected;
    }
    return inputSelected;
}

bool Begin(Category category, std::string_view module, std::string_view phase,
    std::uint64_t owner, std::uint64_t operation)
{
#define SNOW_BEGIN_CASE(kind, label) case Category::kind: \
    if (!TRACE_EVENT_CATEGORY_ENABLED(label)) return false; \
    TRACE_EVENT_BEGIN(label, perfetto::DynamicString(phase.data(), phase.size()), \
        "module", perfetto::DynamicString(module.data(), module.size()), "owner", owner, "operation", operation, "scope", true); \
    return true;
    switch (category) { SNOW_TRACE_CATEGORIES(SNOW_BEGIN_CASE) }
#undef SNOW_BEGIN_CASE
    return false;
}
bool NativeCpu(std::uint64_t& ticks) noexcept
{
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return false;
    ticks = ((std::uint64_t(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime) +
        ((std::uint64_t(user.dwHighDateTime) << 32) | user.dwLowDateTime);
    return true;
}
void End(Category category, bool cpuSampled, std::uint64_t cpuNs,
    bool cyclesSampled, std::uint64_t cycles)
{
#define SNOW_END_CASE(kind, label) case Category::kind: \
    TRACE_EVENT_END(label, [=](perfetto::EventContext event) { \
        if (cpuSampled) { auto* value = event.event()->add_debug_annotations(); value->set_name("cpu_ns"); value->set_uint_value(cpuNs); } \
        if (cyclesSampled) { auto* value = event.event()->add_debug_annotations(); value->set_name("cpu_cycles"); value->set_uint_value(cycles); } \
    }); break;
    switch (category) { SNOW_TRACE_CATEGORIES(SNOW_END_CASE) }
#undef SNOW_END_CASE
}
void Counter(Category category, const std::string& name, double value)
{
    const auto track = perfetto::CounterTrack(perfetto::DynamicString(name.data(), name.size()));
#define SNOW_COUNTER_CASE(kind, label) case Category::kind: TRACE_COUNTER(label, track, value); break;
    switch (category) { SNOW_TRACE_CATEGORIES(SNOW_COUNTER_CASE) }
#undef SNOW_COUNTER_CASE
}
#undef SNOW_TRACE_CATEGORIES
}

bool Enabled() noexcept { return active.load(std::memory_order_relaxed); }
std::uint64_t OwnerId(std::wstring_view owner) noexcept
{
    if (!Enabled()) return 0;
    const auto state = TraceContextSlot().load();
    if (!state) return 0;
    try { return RegisterOwner(*state, owner); }
    catch (...) { ++state->probeErrors; return 0; }
}
Scope::Scope(std::string_view module, std::string_view phase,
    std::wstring_view owner, std::uint64_t correlation) noexcept
{
    if (!Enabled()) return;
    context_ = TraceContextSlot().load();
    if (!context_) return;
    previousOwner_ = currentOwner;
    previousOperation_ = currentOperation;
    previousGeneration_ = currentGeneration;
    try
    {
        const bool shared = module.starts_with("shared.") || module == "composition.shared";
        currentOwner = owner.empty() ? (!shared && currentGeneration == context_->generation ? currentOwner : 0)
            : RegisterOwner(*context_, owner);
        currentOperation = correlation ? OperationId(correlation) :
            (!shared && currentGeneration == context_->generation && currentOperation ? currentOperation : context_->nextOperation.fetch_add(1));
        currentGeneration = context_->generation;
        if (!owner.empty() && !currentOwner) return;
        const auto category = CategoryFor(module);
        category_ = static_cast<std::uint8_t>(category);
        std::string safePhase;
        if ((module == "widget.render" || module == "widget.invalidate") && phase != "desktop" && phase != "panel" && phase != "backgroundLayer")
        { safePhase = "surface-" + std::to_string(Hash(phase, context_->salt)); phase = safePhase; }
        if (phase.size() > 256 || module.size() > 64) { ++context_->probeErrors; return; }
        if (Selected(*context_, currentOwner) && RecordCategory(*context_, category) &&
            (category != Category::Input || RecordInputOperation(*context_, currentOperation)))
        {
            if (context_->scopeCpu)
            {
                nativeThread_ = GetCurrentThreadId();
                nativeCpuSampled_ = NativeCpu(nativeCpuStart_);
                ULONG64 cycles = 0;
                nativeCyclesSampled_ = QueryThreadCycleTime(GetCurrentThread(), &cycles) != FALSE;
                nativeCyclesStart_ = cycles;
                if (!nativeCpuSampled_ || !nativeCyclesSampled_) ++context_->probeErrors;
            }
            open_ = Begin(category, module, phase, currentOwner, currentOperation);
        }
    }
    catch (...) { ++context_->probeErrors; }
}
Scope::~Scope()
{
    if (!context_) return;
    try
    {
        if (open_ && Enabled() && TraceContextSlot().load() == context_)
        {
            std::uint64_t cpu = 0;
            ULONG64 cycles = 0;
            const bool sameThread = nativeThread_ == GetCurrentThreadId();
            const bool cpuSampled = nativeCpuSampled_ && sameThread && NativeCpu(cpu) && cpu >= nativeCpuStart_;
            const bool cyclesSampled = nativeCyclesSampled_ && sameThread &&
                QueryThreadCycleTime(GetCurrentThread(), &cycles) && cycles >= nativeCyclesStart_;
            if ((nativeCpuSampled_ && !cpuSampled) || (nativeCyclesSampled_ && !cyclesSampled)) ++context_->probeErrors;
            End(static_cast<Category>(category_), cpuSampled,
                cpuSampled ? (cpu - nativeCpuStart_) * 100 : 0,
                cyclesSampled, cyclesSampled ? cycles - nativeCyclesStart_ : 0);
        }
    }
    catch (...) { ++context_->probeErrors; }
    currentOwner = previousOwner_;
    currentOperation = previousOperation_;
    currentGeneration = previousGeneration_;
}
void Value(std::string_view module, std::string_view name, std::wstring_view owner,
    double value, std::uint64_t correlation) noexcept
{
    if (!Enabled()) return;
    const auto state = TraceContextSlot().load();
    if (!state) return;
    try
    {
        if (!std::isfinite(value) || module.size() > 64 || name.size() > 128 ||
            module.find('|') != module.npos || name.find('|') != name.npos)
        { ++state->probeErrors; return; }
        const auto category = (module == "widget.composition" && (name == "surface_visible" || name == "surface_resident")) || name == "retained_bytes_estimate"
            ? Category::Resource : CategoryFor(module);
        if (!RecordCategory(*state, category)) return;
        const auto ownerId = RegisterOwner(*state, owner);
        if (!owner.empty() && !ownerId) return;
        if (module != "process" && !Selected(*state, ownerId)) return;
        if (category == Category::Input)
        {
            const auto operation = correlation ? OperationId(correlation) :
                (currentGeneration == state->generation && currentOperation ? currentOperation : state->nextOperation.fetch_add(1));
            if (!RecordInputOperation(*state, operation)) return;
        }
        if (IsEventMetric(module, name))
        {
#define SNOW_METRIC_CASE(kind, label) case Category::kind: \
            TRACE_EVENT_INSTANT(label, "metric.event", "module", perfetto::DynamicString(module.data(), module.size()), \
                "metric", perfetto::DynamicString(name.data(), name.size()), "owner", ownerId, "value", value, "operation", OperationId(correlation)); break;
            switch (category)
            {
                SNOW_METRIC_CASE(Resource, "snow.resource") SNOW_METRIC_CASE(Lua, "snow.lua.callback")
                SNOW_METRIC_CASE(Task, "snow.task") SNOW_METRIC_CASE(Frame, "snow.frame") SNOW_METRIC_CASE(Input, "snow.input")
                SNOW_METRIC_CASE(Dock, "snow.dock") SNOW_METRIC_CASE(Popup, "snow.popup") SNOW_METRIC_CASE(Layout, "snow.layout")
                SNOW_METRIC_CASE(Icon, "snow.icon") SNOW_METRIC_CASE(Cache, "snow.cache.detail") SNOW_METRIC_CASE(Profiler, "snow.profiler")
                default: TRACE_EVENT_INSTANT("snow.render", "metric.event", "module", perfetto::DynamicString(module.data(), module.size()),
                    "metric", perfetto::DynamicString(name.data(), name.size()), "owner", ownerId, "value", value, "operation", OperationId(correlation)); break;
            }
#undef SNOW_METRIC_CASE
            if (correlation) TRACE_EVENT_INSTANT("snow.task", "numeric.operation", "operation", OperationId(correlation), "owner", ownerId);
            return;
        }
        char identity[17]{};
        std::snprintf(identity, sizeof(identity), "%016llx", static_cast<unsigned long long>(ownerId));
        std::string metric(name);
        if (module == "widget.package")
        {
            char package[17]{};
            std::snprintf(package, sizeof(package), "%016llx", static_cast<unsigned long long>(Hash(name, state->salt)));
            metric = "package-" + std::string(package);
        }
        const std::string label = std::string(module) + "|" + metric + "|" + identity;
        {
            std::lock_guard lock(state->counterMutex);
            const auto key = Hash(label, state->salt);
            if (!state->counters.contains(key) && state->counters.size() >= 4096)
            { ++state->droppedCounters; return; }
            state->counters.insert(key);
        }
        Counter(category, label, value);
        if (correlation)
            TRACE_EVENT_INSTANT("snow.task", "numeric.operation", "module", perfetto::DynamicString(module.data(), module.size()),
                "operation", OperationId(correlation), "owner", ownerId);
    }
    catch (...) { ++state->probeErrors; }
}
void DrawLink(std::string_view surface, std::wstring_view owner, bool consume) noexcept
{
    if (!Enabled()) return;
    const auto state = TraceContextSlot().load();
    if (!state) return;
    if (!RecordCategory(*state, Category::Frame)) return;
    try
    {
        if (surface.size() > 1024) { ++state->probeErrors; return; }
        const auto ownerId = RegisterOwner(*state, owner);
        if (!owner.empty() && !ownerId) return;
        if (!Selected(*state, ownerId)) return;
        const auto key = Hash(surface, ownerId);
        std::string safeSurface;
        if (surface != "desktop" && surface != "panel") { safeSurface = "surface-" + std::to_string(Hash(surface, state->salt)); surface = safeSurface; }
        detail::DrawOrigins origins;
        bool first = false;
        {
            std::lock_guard lock(state->drawMutex);
            if (!Enabled() || TraceContextSlot().load() != state) return;
            const auto found = state->origins.find(key);
            if (consume)
            {
                if (found != state->origins.end())
                {
                    origins = found->second;
                    state->drawConsumed += origins.count;
                    state->origins.erase(found);
                }
            }
            else
            {
                if (found == state->origins.end() && state->origins.size() >= 1024)
                { ++state->droppedLinks; return; }
                auto& entry = state->origins[key];
                first = entry.count == 0;
                if (first) entry.flow = state->nextOperation.fetch_add(1);
                else ++state->drawCoalesced;
                ++entry.count;
                ++state->drawRequests;
                origins = entry;
            }
        }
        if (!consume && first)
            TRACE_EVENT_INSTANT("snow.frame", "draw.invalidate", perfetto::Flow::ProcessScoped(origins.flow),
                "surface", perfetto::DynamicString(surface.data(), surface.size()), "owner", ownerId);
        else if (consume && origins.count)
            TRACE_EVENT_INSTANT("snow.frame", "draw.consume", perfetto::TerminatingFlow::ProcessScoped(origins.flow),
                "surface", perfetto::DynamicString(surface.data(), surface.size()), "owner", ownerId,
                "coalesced_count", origins.count);
    }
    catch (...) { ++state->probeErrors; }
}
void TaskQueued(std::uint64_t id, std::string_view instanceUtf8) noexcept
{
    if (!Enabled() || !id) return;
    const auto state = TraceContextSlot().load(); if (!state) return;
    if (!RecordCategory(*state, Category::Task)) return;
    try
    {
        if (instanceUtf8.empty() || instanceUtf8.size() > 1024) { ++state->probeErrors; return; }
        std::wstring instance(256, L'\0');
        const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, instanceUtf8.data(), static_cast<int>(instanceUtf8.size()), instance.data(), 256);
        if (count <= 0) { ++state->probeErrors; return; }
        instance.resize(count);
        const auto owner = RegisterOwner(*state, instance);
        if (!owner || !Selected(*state, owner)) return;
        const auto flow = state->nextOperation.fetch_add(1), operation = OperationId(id);
        {
            std::lock_guard lock(state->taskMutex);
            if (state->tasks.size() >= 512 || state->tasks.contains(id)) { ++state->droppedLinks; return; }
            state->tasks.emplace(id, detail::TraceContext::TaskOrigin{flow, operation, owner, std::move(instance)});
        }
        TRACE_EVENT_INSTANT("snow.task", "task.queued", perfetto::Flow::ProcessScoped(flow), "operation", operation, "owner", owner);
    }
    catch (...) { ++state->probeErrors; }
}
void TaskCompleted(std::uint64_t id, bool success) noexcept
{
    if (!Enabled()) return;
    const auto state = TraceContextSlot().load(); if (!state) return;
    try
    {
        detail::TraceContext::TaskOrigin origin;
        {
            std::lock_guard lock(state->taskMutex);
            const auto found = state->tasks.find(id); if (found == state->tasks.end()) return;
            origin = std::move(found->second); state->tasks.erase(found);
        }
        TRACE_EVENT_INSTANT("snow.task", "task.completed", perfetto::TerminatingFlow::ProcessScoped(origin.flow),
            "operation", origin.operation, "owner", origin.owner, "success", success);
    }
    catch (...) { ++state->probeErrors; }
}
TaskExecution::TaskExecution(std::uint64_t id, std::string_view worker) noexcept
{
    if (!Enabled()) return;
    context_ = TraceContextSlot().load(); if (!context_) return;
    if (!RecordCategory(*context_, Category::Task)) return;
    try
    {
        detail::TraceContext::TaskOrigin origin;
        {
            std::lock_guard lock(context_->taskMutex);
            const auto found = context_->tasks.find(id);
            if (found != context_->tasks.end()) origin = found->second;
        }
        flow_ = origin.flow; operation_ = origin.operation; owner_ = origin.owner;
        scope_ = std::make_unique<Scope>(flow_ ? "task.worker" : "shared.task", worker, origin.instance, flow_ ? id : 0);
        if (flow_) TRACE_EVENT_INSTANT("snow.task", "task.execute.begin", perfetto::Flow::ProcessScoped(flow_), "operation", operation_, "owner", owner_);
    }
    catch (...) { ++context_->probeErrors; }
}
TaskExecution::~TaskExecution()
{
    if (flow_ && Enabled() && TraceContextSlot().load() == context_)
        TRACE_EVENT_INSTANT("snow.task", "task.execute.end", perfetto::Flow::ProcessScoped(flow_), "operation", operation_, "owner", owner_);
}
void ActivateTrace(std::uint64_t generation, std::uint64_t salt, const std::vector<std::wstring>& selected,
    unsigned inputSampleEvery, bool scopeCpu)
{
    auto state = std::make_shared<detail::TraceContext>();
    state->generation = generation;
    state->salt = salt;
    state->inputSampleEvery = (std::max)(1U, inputSampleEvery);
    state->scopeCpu = scopeCpu;
    for (const auto& owner : selected) state->selected.push_back(RegisterOwner(*state, owner));
    TraceContextSlot().store(std::move(state));
    active.store(true, std::memory_order_release);
    activeGeneration.store(generation, std::memory_order_release);
}
TraceQuality DeactivateTrace() noexcept
{
    active.store(false, std::memory_order_release);
    activeGeneration.store(0, std::memory_order_release);
    const auto state = TraceContextSlot().exchange(nullptr);
    if (!state) return {};
    std::lock_guard lock(state->drawMutex);
    TraceQuality quality{ state->droppedOwners.load(), state->droppedCounters.load(), state->droppedLinks.load(), state->probeErrors.load(), state->droppedTracks.load(),
        state->filteredProbeCalls.load(), state->inputOperationsObserved.load(), state->inputOperationsSelected.load(), state->ownerFilteredProbeCalls.load() };
    quality.drawRequests = state->drawRequests;
    quality.drawCoalesced = state->drawCoalesced;
    quality.drawConsumed = state->drawConsumed;
    for (const auto& [key, origin] : state->origins) { (void)key; quality.drawPending += origin.count; }
    return quality;
}
std::vector<TraceOwnerDescription> DescribeTraceOwners()
{
    std::vector<TraceOwnerDescription> result;
    const auto state = TraceContextSlot().load();
    if (!state) return result;
    std::lock_guard lock(state->identityMutex);
    result.reserve(state->owners.size());
    for (const auto& [id, instance] : state->owners) result.push_back({ id, instance });
    return result;
}
std::uint64_t OperationId(std::uint64_t correlation) noexcept
{
    const auto state = TraceContextSlot().load();
    if (!state || !correlation) return 0;
    auto value = correlation ^ state->salt;
    value ^= value >> 30; value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27; value *= 0x94d049bb133111ebULL;
    value ^= value >> 31;
    return value ? value : 1;
}
std::uint64_t CaptureGeneration() noexcept { return activeGeneration.load(std::memory_order_relaxed); }
std::uint64_t ReserveAnimationTrack() noexcept
{
    if (!Enabled()) return 0;
    const auto state = TraceContextSlot().load(); if (!state) return 0;
    if (!RecordCategory(*state, Category::Frame)) return 0;
    if (state->animationTracks.fetch_add(1) >= 1024) { ++state->droppedTracks; return 0; }
    return OperationId(state->nextOperation.fetch_add(1));
}
}
