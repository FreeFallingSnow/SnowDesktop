#include "widget_shared_work_host.h"

#include "common/utf8.h"
#include "common/utils.h"
#include "lua_runtime.h"
#include "widget_engine.h"
#include "widget_lua_binding_context.h"
#include "widget_shared_work.h"
#include "widget/permissions/widget_permission_broker.h"
#include "widget/permissions/widget_trusted_gesture.h"
#include "widget/preview/widget_preview_context.h"

#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <optional>
#include <utility>
#include <vector>

extern "C" {
#include <lua.h>
}

using snowdesktop::widget_runtime::WidgetSharedWork;

namespace
{
constexpr char SharedModuleDigests[] = "__widget_shared_module_digests";

std::string SharedSourceHash(std::string_view bytes)
{
    std::array<unsigned char, 32> digest{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
            reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
            static_cast<ULONG>(bytes.size()), digest.data(),
            static_cast<ULONG>(digest.size())) < 0)
    {
        return {};
    }
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result;
    result.reserve(digest.size() * 2);
    for (const auto byte : digest)
    {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 15]);
    }
    return result;
}

std::string_view ReadString(lua_State* state, int index)
{
    std::size_t length = 0;
    const char* bytes = lua_type(state, index) == LUA_TSTRING
        ? lua_tolstring(state, index, &length) : nullptr;
    return bytes ? std::string_view(bytes, length) : std::string_view{};
}

int SharedError(lua_State* state, const char* error)
{
    lua_pushnil(state);
    lua_pushstring(state, error);
    return 2;
}

int SharedSuccess(lua_State* state)
{
    lua_pushboolean(state, 1);
    return 1;
}

WidgetSharedWork::Id ReadId(lua_State* state, int index)
{
    const auto value = lua_isinteger(state, index)
        ? lua_tointeger(state, index) : 0;
    return value > 0 ? static_cast<WidgetSharedWork::Id>(value) : 0;
}

bool TopicCharacter(unsigned char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
        (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '-';
}

const char* SharedEventName(WidgetSharedWork::EventKind kind)
{
    switch (kind)
    {
    case WidgetSharedWork::EventKind::Run: return "shared.run";
    case WidgetSharedWork::EventKind::Cancel: return "shared.cancel";
    case WidgetSharedWork::EventKind::Change: return "shared.change";
    }
    return "shared.change";
}
}

namespace snowdesktop::widget_runtime
{
bool DeclaresSharedWork(const LuaWidget& widget)
{
    const auto declares = [](const auto& features) {
        return std::find(features.begin(), features.end(), "shared.work") !=
            features.end();
    };
    return declares(widget.manifest.requiredFeatures) ||
        declares(widget.manifest.optionalFeatures);
}

void BindSharedWorkModuleTracking(lua_State* state)
{
    lua_newtable(state);
    lua_setfield(state, LUA_REGISTRYINDEX, SharedModuleDigests);
}

void RecordSharedWorkModule(lua_State* state, std::string_view path,
    std::string_view source)
{
    lua_getfield(state, LUA_REGISTRYINDEX, SharedModuleDigests);
    if (lua_istable(state, -1))
    {
        const auto digest = SharedSourceHash(source);
        struct ModuleDigest
        {
            std::string_view path;
            std::string_view digest;
        } module{ path, digest };
        std::string error;
        if (!snowdesktop::lua_runtime::ProtectedHostCall(state,
                +[](lua_State* inner) {
                    const auto& data = *static_cast<const ModuleDigest*>(
                        lua_touserdata(inner, 1));
                    lua_pushlstring(inner, data.path.data(), data.path.size());
                    lua_pushlstring(inner, data.digest.data(), data.digest.size());
                    lua_rawset(inner, 2);
                    return 0;
                }, &module, 0, error, -1))
        {
            lua_pushnil(state);
            lua_setfield(state, LUA_REGISTRYINDEX, SharedModuleDigests);
        }
    }
    lua_pop(state, 1);
}

std::string CaptureSharedWorkScope(lua_State* state, const LuaWidget& widget,
    std::string_view entry, std::string_view packageHash,
    std::span<const std::string> permissions,
    std::span<const std::string> networkDomains)
{
    std::vector<std::string> modules;
    lua_getfield(state, LUA_REGISTRYINDEX, SharedModuleDigests);
    if (!lua_istable(state, -1))
    {
        lua_pop(state, 1);
        return {};
    }
    lua_pushnil(state);
    while (lua_next(state, -2))
    {
        const auto digest = ReadString(state, -1);
        if (digest.empty())
        {
            lua_pop(state, 3);
            return {};
        }
        modules.push_back(std::string(ReadString(state, -2)) + "\n" +
            std::string(digest));
        lua_pop(state, 1);
    }
    lua_pop(state, 1);
    lua_pushnil(state);
    lua_setfield(state, LUA_REGISTRYINDEX, SharedModuleDigests);

    const auto entryHash = SharedSourceHash(entry);
    const auto grantHash = snowdesktop::widget::WidgetPermissionBroker::ScopeFingerprint(
        permissions, networkDomains);
    if (entryHash.empty() || grantHash.empty()) return {};

    std::sort(modules.begin(), modules.end());
    std::string identity = widget.packageId + "\n" +
        WideToUtf8(widget.packageRoot.lexically_normal().wstring()) + "\n" +
        widget.manifest.version + "\n" + std::string(packageHash) + "\n" +
        grantHash + "\n" + entryHash;
    for (const auto& module : modules)
    {
        identity.append("\n");
        identity.append(module);
    }
    return SharedSourceHash(identity);
}
}

WidgetEngine* WidgetEngine::SharedWorkContext(lua_State* state, bool write,
    LuaWidget*& owner, const char*& error)
{
    using namespace snowdesktop::widget_runtime;
    auto* engine = BoundWidgetEngine(state);
    if (!engine)
    {
        error = "unavailable";
        return nullptr;
    }
    if (engine->previewOnly_ || IsDryLoad() || HasStorageOverlay())
    {
        error = "previewUnavailable";
        return nullptr;
    }
    const auto token = BoundWidgetRuntimeToken(state);
    const auto found = std::find_if(engine->widgets_.begin(), engine->widgets_.end(),
        [token, state](const LuaWidget& widget) {
            return widget.runtimeToken == token && widget.state == state;
        });
    if (found == engine->widgets_.end() || !found->valid)
    {
        error = "unavailable";
        return nullptr;
    }
    if (found->preview)
    {
        error = "previewUnavailable";
        return nullptr;
    }
    if (found->sharedWorkScope.empty())
    {
        error = DeclaresSharedWork(*found) ? "unavailable" : "featureRequired";
        return nullptr;
    }
    if (write && (found->interactionRegions.FrameOpen() || found->panelFrameOpen))
    {
        error = "renderReadOnly";
        return nullptr;
    }
    owner = &*found;
    return engine;
}

int WidgetEngine::LuaSharedSubscribe(lua_State* state)
{
    LuaWidget* owner = nullptr;
    const char* error = nullptr;
    auto* engine = SharedWorkContext(state, true, owner, error);
    if (!engine) return SharedError(state, error);
    const auto topic = ReadString(state, 1);
    const auto key = ReadString(state, 2);
    if (lua_gettop(state) != 2 || topic.empty() || topic.size() > 64 ||
        !std::all_of(topic.begin(), topic.end(), TopicCharacter) ||
        key.empty() || key.size() > 512 || key.find('\0') != std::string_view::npos ||
        !snowdesktop::utf8::IsValid(key))
    {
        return SharedError(state, "invalidArguments");
    }

    if (!engine->sharedWork_)
        engine->sharedWork_ = std::make_unique<WidgetSharedWork>();
    const auto id = engine->sharedWork_->Subscribe(owner->runtimeToken,
        owner->sharedWorkScope, std::string(topic), std::string(key),
        owner->hostVisible);
    if (!id) return SharedError(state, "quotaExceeded");
    engine->WakeSharedWork();
    lua_pushinteger(state, static_cast<lua_Integer>(id));
    return 1;
}

int WidgetEngine::LuaSharedValue(lua_State* state)
{
    LuaWidget* owner = nullptr;
    const char* error = nullptr;
    auto* engine = SharedWorkContext(state, false, owner, error);
    if (!engine) return SharedError(state, error);
    const auto id = ReadId(state, 1);
    if (lua_gettop(state) != 1 || !id)
        return SharedError(state, "invalidArguments");
    {
        auto value = engine->sharedWork_
            ? engine->sharedWork_->Read(owner->runtimeToken, id) : std::nullopt;
        if (value)
        {
            std::string pushError;
            if (snowdesktop::lua_runtime::ProtectedHostCall(state,
                    +[](lua_State* inner) {
                        const auto& data = *static_cast<const WidgetSharedWork::Value*>(
                            lua_touserdata(inner, 1));
                        if (data.payload)
                            lua_pushlstring(inner, data.payload->data(), data.payload->size());
                        else
                            lua_pushnil(inner);
                        lua_pushinteger(inner, static_cast<lua_Integer>(data.revision));
                        lua_pushboolean(inner, data.running);
                        return 3;
                    }, &*value, 3, pushError))
                return 3;
            error = "quotaExceeded";
        }
        else error = "invalidSubscription";
    }
    return SharedError(state, error);
}

int WidgetEngine::LuaSharedRequest(lua_State* state)
{
    LuaWidget* owner = nullptr;
    const char* error = nullptr;
    auto* engine = SharedWorkContext(state, true, owner, error);
    if (!engine) return SharedError(state, error);
    const auto id = ReadId(state, 1);
    const auto age = lua_isnoneornil(state, 2) ? 0 :
        (lua_isinteger(state, 2) ? lua_tointeger(state, 2) : -1);
    if (lua_gettop(state) > 2 || !id || age < 0 ||
        age > WidgetSharedWork::MaxAgeMs)
    {
        return SharedError(state, "invalidArguments");
    }
    if (!engine->sharedWork_ ||
        !engine->sharedWork_->Request(owner->runtimeToken, id,
            static_cast<unsigned>(age)))
    {
        return SharedError(state, "invalidSubscription");
    }
    engine->WakeSharedWork();
    return SharedSuccess(state);
}

int WidgetEngine::LuaSharedPublish(lua_State* state)
{
    LuaWidget* owner = nullptr;
    const char* error = nullptr;
    auto* engine = SharedWorkContext(state, true, owner, error);
    if (!engine) return SharedError(state, error);
    const auto id = ReadId(state, 1);
    const auto run = ReadId(state, 2);
    const bool complete = lua_isnoneornil(state, 4) || lua_toboolean(state, 4);
    const bool noPayload = lua_isnil(state, 3);
    if (lua_gettop(state) < 3 || lua_gettop(state) > 4 || !id || !run ||
        (!lua_isnoneornil(state, 4) && !lua_isboolean(state, 4)) ||
        (noPayload ? !complete : lua_type(state, 3) != LUA_TSTRING))
    {
        return SharedError(state, "invalidArguments");
    }
    if (!engine->sharedWork_ ||
        !engine->sharedWork_->OwnsRun(owner->runtimeToken, id, run))
    {
        return SharedError(state, "staleRun");
    }
    const auto bytes = ReadString(state, 3);
    if (bytes.size() > WidgetSharedWork::MaxPayloadBytes)
        return SharedError(state, "quotaExceeded");
    if (!engine->sharedWork_->Publish(owner->runtimeToken, id, run,
            noPayload ? std::nullopt : std::optional<std::string>(bytes),
            complete))
    {
        return SharedError(state, "quotaExceeded");
    }
    engine->WakeSharedWork();
    return SharedSuccess(state);
}

int WidgetEngine::LuaSharedUnsubscribe(lua_State* state)
{
    LuaWidget* owner = nullptr;
    const char* error = nullptr;
    auto* engine = SharedWorkContext(state, true, owner, error);
    const auto id = ReadId(state, 1);
    const bool removed = engine && engine->sharedWork_ && id &&
        lua_gettop(state) == 1 &&
        engine->sharedWork_->Unsubscribe(owner->runtimeToken, id);
    if (removed) engine->WakeSharedWork();
    lua_pushboolean(state, removed);
    return 1;
}

void WidgetEngine::WakeSharedWork()
{
    if (sharedWork_ && sharedWork_->HasEvents() && !sharedWorkWakePending_ &&
        !dispatchingSharedWork_ && taskWakeCallback_)
    {
        sharedWorkWakePending_ = true;
        taskWakeCallback_();
    }
}

void WidgetEngine::DrainSharedWork()
{
    sharedWorkWakePending_ = false;
    if (!sharedWork_ || dispatchingSharedWork_ ||
        snowdesktop::widget_runtime::HasStorageOverlay())
        return;
    dispatchingSharedWork_ = true;
    const snowdesktop::widget_runtime::WidgetTrustedGestureScope gesture(
        trustedGestureState_, false);
    for (const auto& event : sharedWork_->TakeEvents())
    {
        if (!sharedWork_->IsCurrent(event)) continue;
        const auto owner = std::find_if(widgets_.begin(), widgets_.end(),
            [&event](const LuaWidget& widget) { return widget.runtimeToken == event.owner; });
        if (owner == widgets_.end() || !owner->valid)
        {
            sharedWork_->RemoveOwner(event.owner);
            continue;
        }
        const bool delivered = InvokeLifecycleEvent(*owner, SharedEventName(event.kind),
            [&event](lua_State* state) {
                lua_pushinteger(state, static_cast<lua_Integer>(event.subscription));
                lua_setfield(state, -2, "subscriptionId");
                if (event.kind != WidgetSharedWork::EventKind::Change)
                {
                    lua_pushinteger(state, static_cast<lua_Integer>(event.run));
                    lua_setfield(state, -2, "runId");
                }
            });
        if (!delivered && event.kind == WidgetSharedWork::EventKind::Run &&
            sharedWork_->OwnsRun(event.owner, event.subscription, event.run))
        {
            (void)sharedWork_->Unsubscribe(event.owner, event.subscription);
        }
    }
    dispatchingSharedWork_ = false;
    WakeSharedWork();
}

void WidgetEngine::ReleaseSharedWork(const LuaWidget& widget)
{
    if (!sharedWork_) return;
    sharedWork_->RemoveOwner(widget.runtimeToken);
    WakeSharedWork();
}
