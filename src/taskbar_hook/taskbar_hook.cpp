// SPDX-FileCopyrightText: TranslucentTB contributors
// SPDX-FileCopyrightText: 2026 SnowDesktop contributors
// SPDX-License-Identifier: GPL-3.0-only
//
// Contains modified portions derived from TranslucentTB's ExplorerTAP,
// effects, XamlBlurBrush, visual-tree watcher, and TAP initialization code at:
// https://github.com/TranslucentTB/TranslucentTB/tree/322e2b7395a51975150126276308b415970e080b
// Taskbar source matching also follows upstream fix b8716c1207037013515a289c365918cb4aea109e.
// Secondary taskbar background painting follows upstream workaround e8bbe7669d2d5358db49a5147cb78dea2fbf62fe.

#include "taskbar_hook_protocol.h"
#include "thumbnail_toolbar_protocol.h"
#include "taskbar_material_render.h"
#include "taskbar_autohide_observer.h"
#include "taskbar_native.h"
#include "taskbar_hook_lifecycle.h"
#include "taskbar_xaml_readiness.h"
#include "taskview_visibility.h"
#include "show_desktop_hook_protocol.h"
#include "../dock/dock_minimize_protocol.h"
#include "../platform/hook_entry_protocol.h"
#include "../shell/shell_start_pin_command.h"

#include <MinHook.h>
#include <windows.h>
#include <commctrl.h>
#include <d2d1_1.h>
#include <d2d1effects.h>
#include <d3d11.h>
#include <windows.ui.composition.interop.h>
#include <ocidl.h>
#include <servprov.h>
#include <windows.graphics.effects.interop.h>
#include <windows.ui.xaml.hosting.desktopwindowxamlsource.h>
#include <xamlOM.h>

#pragma push_macro("GetCurrentTime")
#undef GetCurrentTime
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.Graphics.Effects.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>
#include "ui/render/backdrop_srgb_effect.h"
#pragma pop_macro("GetCurrentTime")

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace wf = winrt::Windows::Foundation;
namespace wfn = winrt::Windows::Foundation::Numerics;
namespace wge = winrt::Windows::Graphics::Effects;
namespace wuc = winrt::Windows::UI::Composition;
namespace wux = winrt::Windows::UI::Xaml;
namespace wuxh = winrt::Windows::UI::Xaml::Hosting;
namespace awge = ABI::Windows::Graphics::Effects;

namespace
{
using namespace snowdesktop::taskbar_hook;

constexpr CLSID kTapSiteClsid = {
    0x91dbd39f, 0x32da, 0x40a1,
    { 0xb5, 0x47, 0x81, 0x6b, 0xf9, 0xcf, 0x78, 0xa4 }
};
constexpr UINT_PTR kTaskbarSubclassId = 0x53445442;
constexpr UINT_PTR kHookOwnerSubclassId = 0x5344484f;
LRESULT CALLBACK HookOwnerSubclass(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
void StartTaskbarTapIfNeeded();

HMODULE g_module = nullptr;
HANDLE g_mapping = nullptr;
SharedState* g_sharedState = nullptr;
std::atomic<UINT> g_applyMessage{0};
std::atomic<DWORD> g_watchedOwnerProcessId{0};
std::atomic_bool g_forceRestore{false};
std::mutex g_taskbarTapMutex;
bool g_taskbarTapStarted = false;
DWORD g_taskbarTapOwner = 0;
ULONGLONG g_taskbarTapFailureTick = 0;
std::mutex g_hookStatusMutex;
LONG g_hookStatus = kStatusIdle;
DWORD g_hookError = ERROR_SUCCESS;
std::atomic_bool g_taskViewMonitorStarted{false};
auto& g_retired = hookInstanceRetired;
std::atomic<HWND> g_primaryTaskbar{nullptr};
UINT g_taskViewStateMessage = 0;
UINT g_registryQueryMessage = 0;

bool IsCurrentHookInstance()
{
    const HWND primary = g_primaryTaskbar.load();
    return !g_retired.load() && primary &&
        GetPropW(primary, kHookOwnerProperty) == g_module;
}

DWORD AttachHookOwner(HWND window)
{
    // The temporary WH_CALLWNDPROC hook and TAP worker can both release their
    // references after initialization fails. Window subclasses outlive those
    // references, including callbacks already in flight during a handoff.
    // Pin before publishing any callback, as native/tray attachment already do.
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&HookOwnerSubclass), &pinned))
        return GetLastError();
    const HANDLE previous = GetPropW(window, kHookOwnerProperty);
    if (!SetPropW(window, kHookOwnerProperty, g_module)) return GetLastError();
    if (!SetWindowSubclass(window, HookOwnerSubclass, kHookOwnerSubclassId, 0))
    {
        const DWORD error = GetLastError();
        if (previous) SetPropW(window, kHookOwnerProperty, previous);
        else RemovePropW(window, kHookOwnerProperty);
        return error ? error : ERROR_INVALID_FUNCTION;
    }
    // Publish only after the owning thread has installed its persistent
    // callback. The host must not mistake a resident old DLL for this session.
    if (!SetPropW(window, kHookHostProcessProperty,
            reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(g_sharedState->ownerProcessId))))
    {
        const DWORD error = GetLastError();
        RemovePropW(window, kHookHostProcessProperty);
        return error ? error : ERROR_INVALID_FUNCTION;
    }
    if (!SetPropW(window, kHookResumeProtocolProperty,
            reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(kSharedStateVersion))))
        return GetLastError();
    return ERROR_SUCCESS;
}

DWORD ClaimHookInstance(HWND primary)
{
    if (!g_applyMessage) g_applyMessage = RegisterWindowMessageW(kApplyMessageName);
    if (!g_applyMessage) return GetLastError();
    // Serialize competing DLLs without holding a C++ lock while sending to
    // the old instance's window threads. Retire callbacks never take this lock.
    const std::wstring name = L"Local\\SnowDesktop.Taskbar.HookOwner." +
        std::to_wstring(GetCurrentProcessId());
    const HANDLE mutex = CreateMutexW(nullptr, FALSE, name.c_str());
    if (!mutex) return GetLastError();
    const DWORD waited = WaitForSingleObject(mutex, 2000);
    if (waited != WAIT_OBJECT_0 && waited != WAIT_ABANDONED)
    {
        const DWORD error = waited == WAIT_TIMEOUT ? ERROR_BUSY : GetLastError();
        CloseHandle(mutex);
        return error;
    }
    struct Release
    {
        HANDLE value;
        ~Release() { ReleaseMutex(value); CloseHandle(value); }
    } release{mutex};

    std::vector<HWND> taskbars{primary};
    const auto append = [&](HWND window) {
        if (!window || !IsWindow(window)) return;
        DWORD process = 0;
        GetWindowThreadProcessId(window, &process);
        if (process != GetCurrentProcessId()) return;
        wchar_t type[64]{};
        GetClassNameW(window, type, 64);
        if (wcscmp(type, L"Shell_TrayWnd") != 0 &&
            wcscmp(type, L"Shell_SecondaryTrayWnd") != 0) return;
        if (std::find(taskbars.begin(), taskbars.end(), window) == taskbars.end())
            taskbars.push_back(window);
    };
    Snapshot snapshot;
    if (ReadSharedSnapshot(g_sharedState, snapshot))
        for (LONG i = 0; i < snapshot.targetCount; ++i)
            append(reinterpret_cast<HWND>(snapshot.targets[i].taskbar));
    EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
        auto& windows = *reinterpret_cast<std::vector<HWND>*>(parameter);
        DWORD process = 0;
        GetWindowThreadProcessId(window, &process);
        wchar_t type[64]{};
        GetClassNameW(window, type, 64);
        if (process == GetCurrentProcessId() &&
            (wcscmp(type, L"Shell_TrayWnd") == 0 ||
             wcscmp(type, L"Shell_SecondaryTrayWnd") == 0) &&
            std::find(windows.begin(), windows.end(), window) == windows.end())
            windows.push_back(window);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&taskbars));

    const UINT retire = RegisterWindowMessageW(kRetireHookMessageName);
    if (!retire) return GetLastError();
    for (HWND window : taskbars)
    {
        const HANDLE previous = GetPropW(window, kHookOwnerProperty);
        if (!previous || previous == g_module) continue;
        DWORD_PTR stopped = 0;
        if (!SendMessageTimeoutW(window, retire,
                reinterpret_cast<WPARAM>(previous), 0,
                SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, &stopped) || stopped != 1)
            return ERROR_BUSY;
    }
    if (const DWORD error = AttachHookOwner(primary)) return error;
    g_primaryTaskbar.store(primary);
    return ERROR_SUCCESS;
}

std::wstring RegistryQueryMappingName(DWORD ownerProcessId)
{
    return std::wstring(kRegistryQueryMappingPrefix) + L"." +
        std::to_wstring(ownerProcessId);
}

void ProcessRegistryQuery(DWORD ownerProcessId)
{
    if (!ownerProcessId)
        return;
    const std::wstring mappingName =
        RegistryQueryMappingName(ownerProcessId);
    HANDLE mapping = OpenFileMappingW(
        FILE_MAP_ALL_ACCESS, FALSE, mappingName.c_str());
    if (!mapping)
        return;
    auto* state = static_cast<SharedRegistryQueryState*>(MapViewOfFile(
        mapping, FILE_MAP_ALL_ACCESS, 0, 0,
        sizeof(SharedRegistryQueryState)));
    if (!state)
    {
        CloseHandle(mapping);
        return;
    }
    if (state->magic != kRegistryQueryMagic ||
        state->version != kRegistryQueryVersion ||
        state->size != sizeof(SharedRegistryQueryState) ||
        state->ownerProcessId != ownerProcessId ||
        state->status != kRegistryQueryPending ||
        !state->subKey[0] || !state->valueName[0] ||
        state->valueSize > std::size(state->value))
    {
        UnmapViewOfFile(state);
        CloseHandle(mapping);
        return;
    }

    LONG result = ERROR_INVALID_PARAMETER;
    DWORD valueType = REG_NONE;
    DWORD valueSize = 0;
    HKEY key = nullptr;
    switch (state->operation)
    {
    case RegistryOperation::Query:
        result = RegOpenKeyExW(HKEY_CURRENT_USER, state->subKey, 0,
            KEY_QUERY_VALUE, &key);
        valueSize = static_cast<DWORD>(std::size(state->value));
        if (result == ERROR_SUCCESS)
        {
            result = RegQueryValueExW(key, state->valueName, nullptr,
                &valueType, state->value, &valueSize);
            RegCloseKey(key);
        }
        break;
    case RegistryOperation::DeleteValue:
        result = RegOpenKeyExW(HKEY_CURRENT_USER, state->subKey, 0,
            KEY_SET_VALUE, &key);
        if (result == ERROR_SUCCESS)
        {
            result = RegDeleteValueW(key, state->valueName);
            RegCloseKey(key);
        }
        break;
    case RegistryOperation::SetValue:
        result = RegCreateKeyExW(HKEY_CURRENT_USER, state->subKey, 0,
            nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
        if (result == ERROR_SUCCESS)
        {
            result = RegSetValueExW(key, state->valueName, 0,
                state->valueType, state->value, state->valueSize);
            RegCloseKey(key);
        }
        break;
    }
    state->operationResult = result;
    state->valueType = valueType;
    state->valueSize = valueSize;
    MemoryBarrier();
    InterlockedExchange(&state->status, kRegistryQueryCompleted);
    UnmapViewOfFile(state);
    CloseHandle(mapping);
}

bool PostTaskViewState(bool visible)
{
    if (g_retired.load()) return false;
    if (!g_taskViewStateMessage)
        g_taskViewStateMessage =
            RegisterWindowMessageW(kTaskViewStateMessageName);
    if (const HWND controller = FindWindowW(
        L"SnowDesktopControlWindow", L"SnowDesktopControl"))
    {
        PostMessageW(controller, g_taskViewStateMessage,
            visible ? TRUE : FALSE, 0);
        return true;
    }
    return false;
}

struct TaskViewVisibilitySink : winrt::implements<TaskViewVisibilitySink,
    IMultitaskingViewVisibilityNotification>
{
    HRESULT STDMETHODCALLTYPE MultitaskingViewShown(
        MultitaskingViewType flags) noexcept override
    {
        if ((flags & MultitaskingViewTaskView) != 0)
            PostTaskViewState(true);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE MultitaskingViewDismissed(
        MultitaskingViewType flags) noexcept override
    {
        if ((flags & MultitaskingViewTaskView) != 0)
            PostTaskViewState(false);
        return S_OK;
    }
};

DWORD WINAPI MonitorTaskView(void*)
{
    // Publish the ID only after creating its queue, so retirement cannot lose
    // WM_QUIT while this thread is still initializing its COM subscriptions.
    MSG message{};
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    taskViewMonitorThread.store(GetCurrentThreadId());
    struct ClearThread
    {
        ~ClearThread() { taskViewMonitorThread.store(0); }
    } clearThread;
    if (g_retired.load()) return ERROR_CANCELLED;
    // The immersive-shell visibility service is an STA service. Its change
    // notifications are delivered through the apartment's message pump.
    const HRESULT initialized = CoInitializeEx(nullptr,
        COINIT_APARTMENTTHREADED);
    winrt::com_ptr<IServiceProvider> provider;
    HRESULT result = E_FAIL;
    for (unsigned attempt = 0; attempt < 20 && !g_retired.load(); ++attempt)
    {
        result = CoCreateInstance(kImmersiveShellClsid, nullptr,
            CLSCTX_INPROC_SERVER, IID_PPV_ARGS(provider.put()));
        if (SUCCEEDED(result))
            break;
        Sleep(500);
    }
    if (FAILED(result) || g_retired.load())
    {
        if (SUCCEEDED(initialized)) CoUninitialize();
        return g_retired.load() ? ERROR_CANCELLED : static_cast<DWORD>(result);
    }

    winrt::com_ptr<IMultitaskingViewVisibilityService> service;
    for (unsigned attempt = 0; attempt < 20 && !g_retired.load(); ++attempt)
    {
        result = provider->QueryService(
            kMultitaskingViewVisibilityServiceSid, service.put());
        if (SUCCEEDED(result))
            break;
        Sleep(500);
    }
    if (FAILED(result) || g_retired.load())
    {
        if (SUCCEEDED(initialized)) CoUninitialize();
        return g_retired.load() ? ERROR_CANCELLED : static_cast<DWORD>(result);
    }

    auto sink = winrt::make_self<TaskViewVisibilitySink>();
    DWORD cookie = 0;
    result = service->Register(sink.get(), &cookie);
    if (FAILED(result))
    {
        if (SUCCEEDED(initialized)) CoUninitialize();
        return static_cast<DWORD>(result);
    }

    MultitaskingViewType visibleFlags = MultitaskingViewNone;
    if (SUCCEEDED(service->IsViewVisible(MultitaskingViewTaskView,
        &visibleFlags)))
    {
        const bool visible =
            (visibleFlags & MultitaskingViewTaskView) != 0;
        for (unsigned attempt = 0;
             attempt < 60 && !g_retired.load() && !PostTaskViewState(visible); ++attempt)
            Sleep(500);
    }

    while (!g_retired.load() && GetMessageW(&message, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    service->Unregister(cookie);
    if (SUCCEEDED(initialized)) CoUninitialize();
    return ERROR_SUCCESS;
}

void StartTaskViewMonitorIfNeeded()
{
    bool expected = false;
    if (g_retired.load() || !g_taskViewMonitorStarted.compare_exchange_strong(expected, true)) return;
    if (HANDLE thread = CreateThread(nullptr, 0, MonitorTaskView, nullptr, 0, nullptr))
        CloseHandle(thread);
    else g_taskViewMonitorStarted.store(false);
}

bool OpenSharedState()
{
    if (g_sharedState)
        return true;
    g_mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kSharedStateName);
    if (!g_mapping)
        return false;
    g_sharedState = static_cast<SharedState*>(MapViewOfFile(g_mapping,
        FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedState)));
    if (!g_sharedState)
    {
        CloseHandle(g_mapping);
        g_mapping = nullptr;
        return false;
    }
    return g_sharedState->magic == kSharedStateMagic &&
        g_sharedState->version == kSharedStateVersion &&
        g_sharedState->size == sizeof(SharedState);
}

void SetHookStatus(LONG status, DWORD error = ERROR_SUCCESS)
{
    std::lock_guard lock(g_hookStatusMutex);
    if (!g_sharedState || g_retired.load())
        return;
    if (status == kStatusConnected && g_hookStatus != kStatusInjecting)
        return; // A visual callback may have applied (or failed) before Advise returned.
    g_hookStatus = status;
    g_hookError = error;
    InterlockedExchange(&g_sharedState->lastError, static_cast<LONG>(error));
    InterlockedExchange(&g_sharedState->status, status);
}

bool ReplayHookStatus()
{
    std::lock_guard lock(g_hookStatusMutex);
    if (!g_sharedState || g_retired.load()) return false;
    // The new host resets IPC to Injecting. Preserve the resident TAP's
    // result even when unchanged visuals produce no new XAML callback.
    InterlockedExchange(&g_sharedState->lastError, static_cast<LONG>(g_hookError));
    InterlockedExchange(&g_sharedState->status, g_hookStatus);
    return g_hookStatus == kStatusApplied || g_hookStatus == kStatusFailed;
}

void SignalReady()
{
    if (g_retired.load()) return;
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, kReadyEventName);
    if (event)
    {
        SetEvent(event);
        CloseHandle(event);
    }
}

bool ReadSnapshot(Snapshot& snapshot)
{
    return OpenSharedState() && ReadSharedSnapshot(g_sharedState, snapshot);
}

BOOL CALLBACK PostApplyToTaskbar(HWND window, LPARAM)
{
    wchar_t className[64]{};
    GetClassNameW(window, className, static_cast<int>(std::size(className)));
    if (_wcsicmp(className, L"Shell_TrayWnd") != 0 &&
        _wcsicmp(className, L"Shell_SecondaryTrayWnd") != 0)
        return TRUE;
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId == GetCurrentProcessId())
        PostMessageW(window, g_applyMessage, 0, 0);
    return TRUE;
}

void BroadcastApply()
{
    if (!g_applyMessage)
        g_applyMessage = RegisterWindowMessageW(kApplyMessageName);
    EnumWindows(PostApplyToTaskbar, 0);
}

bool IsProcessAlive(DWORD processId)
{
    if (!processId)
        return false;
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, processId);
    if (!process)
        return false;
    const bool alive = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    CloseHandle(process);
    return alive;
}

void WatchOwnerProcess(DWORD processId)
{
    if (!processId)
        return;
    const DWORD previous = g_watchedOwnerProcessId.exchange(processId);
    g_forceRestore = false;
    if (previous == processId)
        return;
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, processId);
    if (!process)
    {
        g_forceRestore = true;
        autohide_observer::Disable();
        return;
    }
    std::thread([processId, process] {
        WaitForSingleObject(process, INFINITE);
        CloseHandle(process);
        if (g_watchedOwnerProcessId.load() == processId)
        {
            g_forceRestore = true;
            autohide_observer::Disable();
            BroadcastApply();
        }
    }).detach();
}

void ApplyTaskbarActivationProtection(HWND taskbar) noexcept
{
    if (!IsCurrentHookInstance()) return;
    try
    {
        Snapshot snapshot;
        // A writer can temporarily hold an odd generation. Keep the previous
        // state until the next Apply; the owner watcher handles process death.
        if (!ReadSnapshot(snapshot)) return;
        const bool ownerAlive = IsProcessAlive(snapshot.ownerProcessId);
        if (snapshot.enabled && ownerAlive) WatchOwnerProcess(snapshot.ownerProcessId);
        const bool enabled = snapshot.enabled && ownerAlive && !g_forceRestore.load();
        bool protect = false;
        for (LONG i = 0; i < snapshot.targetCount; ++i)
            if (reinterpret_cast<HWND>(snapshot.targets[i].taskbar) == taskbar)
                protect = snapshot.targets[i].protectAutoHideActivation != FALSE;
        // Temporary cloaking retains Task View's explicit-access exemption,
        // independently of XAML appearance and symbol availability.
        // Only a loaded native Win11 taskbar needs the immersive service
        // subscription. Message-only/private taskbar windows have no such
        // service, and must not leave its initialization worker retrying.
        if (enabled && protect && GetModuleHandleW(L"Taskbar.dll"))
            StartTaskViewMonitorIfNeeded();
        autohide_observer::Configure(&g_sharedState->autoHideTrace, taskbar, enabled,
            protect);
    }
    catch (...) { autohide_observer::Disable(); }
}

struct GaussianBlurEffect : winrt::implements<GaussianBlurEffect,
    wge::IGraphicsEffect, wge::IGraphicsEffectSource,
    awge::IGraphicsEffectD2D1Interop>
{
    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) noexcept override
    {
        if (!id) return E_INVALIDARG;
        *id = CLSID_D2D1GaussianBlur;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(LPCWSTR name, UINT* index,
        awge::GRAPHICS_EFFECT_PROPERTY_MAPPING* mapping) noexcept override
    {
        if (!name || !index || !mapping) return E_INVALIDARG;
        const std::wstring_view property(name);
        if (property == L"BlurAmount")
        {
            *index = D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION;
            *mapping = awge::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        if (property == L"Optimization")
        {
            *index = D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION;
            *mapping = awge::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        if (property == L"BorderMode")
        {
            *index = D2D1_GAUSSIANBLUR_PROP_BORDER_MODE;
            *mapping = awge::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) noexcept override
    {
        if (!count) return E_INVALIDARG;
        *count = 3;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(UINT index,
        ABI::Windows::Foundation::IPropertyValue** value) noexcept override try
    {
        if (!value) return E_INVALIDARG;
        switch (index)
        {
        case D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION:
            *value = wf::PropertyValue::CreateSingle(blurAmount)
                .as<ABI::Windows::Foundation::IPropertyValue>().detach();
            return S_OK;
        case D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION:
            *value = wf::PropertyValue::CreateUInt32(
                D2D1_GAUSSIANBLUR_OPTIMIZATION_BALANCED)
                .as<ABI::Windows::Foundation::IPropertyValue>().detach();
            return S_OK;
        case D2D1_GAUSSIANBLUR_PROP_BORDER_MODE:
            *value = wf::PropertyValue::CreateUInt32(D2D1_BORDER_MODE_SOFT)
                .as<ABI::Windows::Foundation::IPropertyValue>().detach();
            return S_OK;
        default:
            return E_BOUNDS;
        }
    }
    catch (...)
    {
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT index,
        awge::IGraphicsEffectSource** source) noexcept override
    {
        if (!source) return E_INVALIDARG;
        if (index != 0) return E_BOUNDS;
        winrt::copy_to_abi(effectSource, *reinterpret_cast<void**>(source));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) noexcept override
    {
        if (!count) return E_INVALIDARG;
        *count = 1;
        return S_OK;
    }

    winrt::hstring Name() const { return effectName; }
    void Name(const winrt::hstring& value) { effectName = value; }

    wge::IGraphicsEffectSource effectSource{nullptr};
    float blurAmount = 24.0f;
    winrt::hstring effectName = L"SnowDesktopGaussianBlur";
};

struct FloodEffect : winrt::implements<FloodEffect, wge::IGraphicsEffect,
    wge::IGraphicsEffectSource, awge::IGraphicsEffectD2D1Interop>
{
    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) noexcept override
    {
        if (!id) return E_INVALIDARG;
        *id = CLSID_D2D1Flood;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(LPCWSTR name, UINT* index,
        awge::GRAPHICS_EFFECT_PROPERTY_MAPPING* mapping) noexcept override
    {
        if (!name || !index || !mapping) return E_INVALIDARG;
        if (std::wstring_view(name) == L"Color")
        {
            *index = D2D1_FLOOD_PROP_COLOR;
            *mapping = awge::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) noexcept override
    {
        if (!count) return E_INVALIDARG;
        *count = 1;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(UINT index,
        ABI::Windows::Foundation::IPropertyValue** value) noexcept override try
    {
        if (!value) return E_INVALIDARG;
        if (index != D2D1_FLOOD_PROP_COLOR) return E_BOUNDS;
        *value = wf::PropertyValue::CreateSingleArray(
            { color.x, color.y, color.z, color.w })
            .as<ABI::Windows::Foundation::IPropertyValue>().detach();
        return S_OK;
    }
    catch (...)
    {
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT,
        awge::IGraphicsEffectSource** source) noexcept override
    {
        return source ? E_BOUNDS : E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) noexcept override
    {
        if (!count) return E_INVALIDARG;
        *count = 0;
        return S_OK;
    }

    winrt::hstring Name() const { return effectName; }
    void Name(const winrt::hstring& value) { effectName = value; }

    wfn::float4 color{0.0f, 0.0f, 0.0f, 1.0f};
    winrt::hstring effectName = L"SnowDesktopTint";
};

struct CompositeEffect : winrt::implements<CompositeEffect,
    wge::IGraphicsEffect, wge::IGraphicsEffectSource,
    awge::IGraphicsEffectD2D1Interop>
{
    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) noexcept override
    {
        if (!id) return E_INVALIDARG;
        *id = CLSID_D2D1Composite;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(LPCWSTR name, UINT* index,
        awge::GRAPHICS_EFFECT_PROPERTY_MAPPING* mapping) noexcept override
    {
        if (!name || !index || !mapping) return E_INVALIDARG;
        if (std::wstring_view(name) == L"Mode")
        {
            *index = D2D1_COMPOSITE_PROP_MODE;
            *mapping = awge::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) noexcept override
    {
        if (!count) return E_INVALIDARG;
        *count = 1;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(UINT index,
        ABI::Windows::Foundation::IPropertyValue** value) noexcept override try
    {
        if (!value) return E_INVALIDARG;
        if (index != D2D1_COMPOSITE_PROP_MODE) return E_BOUNDS;
        *value = wf::PropertyValue::CreateUInt32(D2D1_COMPOSITE_MODE_SOURCE_OVER)
            .as<ABI::Windows::Foundation::IPropertyValue>().detach();
        return S_OK;
    }
    catch (...)
    {
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT index,
        awge::IGraphicsEffectSource** source) noexcept override try
    {
        if (!source) return E_INVALIDARG;
        winrt::copy_to_abi(sources.at(index), *reinterpret_cast<void**>(source));
        return S_OK;
    }
    catch (...)
    {
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) noexcept override
    {
        if (!count) return E_INVALIDARG;
        *count = static_cast<UINT>(sources.size());
        return S_OK;
    }

    winrt::hstring Name() const { return effectName; }
    void Name(const winrt::hstring& value) { effectName = value; }

    std::vector<wge::IGraphicsEffectSource> sources;
    winrt::hstring effectName = L"SnowDesktopBlurAndTint";
};

class XamlBlurBrush : public wux::Media::XamlCompositionBrushBaseT<XamlBlurBrush>
{
public:
    XamlBlurBrush(wuc::Compositor compositor, float blurAmount, wfn::float4 tint)
        : compositor_(std::move(compositor)), blurAmount_(blurAmount), tint_(tint)
    {
    }

    void OnConnected()
    {
        if (CompositionBrush())
            return;
        auto backdropBrush = compositor_.CreateBackdropBrush();
        auto blur = winrt::make_self<GaussianBlurEffect>();
        blur->effectSource = wuc::CompositionEffectSourceParameter(L"backdrop");
        blur->blurAmount = blurAmount_;
        auto tint = winrt::make_self<FloodEffect>();
        tint->color = tint_;
        auto composite = winrt::make_self<CompositeEffect>();
        composite->sources.push_back(*blur);
        composite->sources.push_back(*tint);
        auto brush = compositor_.CreateEffectFactory(*composite).CreateBrush();
        brush.SetSourceParameter(L"backdrop", backdropBrush);
        CompositionBrush(brush);
    }

    void OnDisconnected()
    {
        if (auto brush = CompositionBrush())
        {
            brush.Close();
            CompositionBrush(nullptr);
        }
    }

private:
    wuc::Compositor compositor_{nullptr};
    float blurAmount_ = 24.0f;
    wfn::float4 tint_{};
};

class VisualTreeWatcher;
std::mutex g_watcherMutex;
winrt::com_ptr<VisualTreeWatcher> g_visualTreeWatcher;
winrt::com_ptr<VisualTreeWatcher> CurrentVisualTreeWatcher();

class VisualTreeWatcher : public winrt::implements<VisualTreeWatcher,
    IVisualTreeServiceCallback2, winrt::non_agile>
{
public:
    explicit VisualTreeWatcher(winrt::com_ptr<IUnknown> site)
        : diagnostics_(site.as<IXamlDiagnostics>())
    {
        if (g_sharedState)
            InterlockedExchange(&g_sharedState->diagnosticStage, 230);
        g_applyMessage = RegisterWindowMessageW(kApplyMessageName);
    }

    void Start()
    {
        std::thread([self = get_strong()] {
            HRESULT result = E_FAIL;
            try
            {
                result = self->diagnostics_.as<IVisualTreeService3>()
                    ->AdviseVisualTreeChange(self.get());
            }
            catch (...)
            {
                result = winrt::to_hresult();
            }
            if (g_retired.load() || CurrentVisualTreeWatcher() != self) return;
            if (g_sharedState)
                InterlockedExchange(&g_sharedState->diagnosticStage, 240);
            if (SUCCEEDED(result))
                SetHookStatus(kStatusConnected);
            else
                SetHookStatus(kStatusFailed, static_cast<DWORD>(result));
            SignalReady();
        }).detach();
    }

    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation relation,
        VisualElement element, VisualMutationType mutationType) override try
    {
        if (g_retired.load()) return S_OK;
        const auto watcher = CurrentVisualTreeWatcher();
        if (watcher.get() != this) return S_OK;
        if (mutationType == Add)
        {
            const std::wstring_view type = element.Type
                ? std::wstring_view(element.Type, SysStringLen(element.Type))
                : std::wstring_view{};
            if (type == winrt::name_of<wuxh::DesktopWindowXamlSource>())
            {
                std::lock_guard lock(treeMutex_);
                xamlSources_.insert_or_assign(element.Handle, GetCurrentThreadId());
            }
            else if (type == L"Taskbar.TaskbarFrame")
            {
                if (const auto frame = TryFromHandle<wux::FrameworkElement>(element.Handle))
                    RegisterTaskbarFrame(element.Handle, frame);
            }
            else if (type == winrt::name_of<wux::Shapes::Rectangle>())
            {
                const std::wstring_view name = element.Name
                    ? std::wstring_view(element.Name, SysStringLen(element.Name))
                    : std::wstring_view{};
                if (name == L"BackgroundFill")
                    RegisterTaskbarControl(relation.Parent, element.Handle, false);
                else if (name == L"BackgroundStroke")
                    RegisterTaskbarControl(relation.Parent, element.Handle, true);
            }
        }
        else if (mutationType == Remove)
        {
            UnregisterTaskbar(element.Handle);
        }
        return S_OK;
    }
    catch (...)
    {
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle,
        VisualElementState, LPCWSTR) noexcept override
    {
        return S_OK;
    }

    void ApplyTaskbar(HWND taskbar)
    {
        if (!IsCurrentHookInstance()) return;
        Snapshot snapshot;
        if (!ReadSnapshot(snapshot))
        {
            // Shared memory is gone (process exited/crashed). Restore the
            // values that Explorer owned before SnowDesktop changed them.
            for (const auto& frame : ThreadFrames())
            {
                if (frame->removed) continue;
                auto& info = *frame;
                if (RestoreTaskbarVisuals(info) && info.taskbar)
                    PostMessageW(info.taskbar, WM_DWMCOMPOSITIONCHANGED, 1, 0);
            }
            return;
        }
        const bool ownerAlive = IsProcessAlive(snapshot.ownerProcessId);
        const bool hookEnabled = snapshot.enabled && ownerAlive &&
            !g_forceRestore.load();
        const bool controllerEnabled = hookEnabled && snapshot.appearanceEnabled;

        bool applied = false;
        for (const auto& frame : ThreadFrames(taskbar))
        {
            if (frame->removed) continue;
            auto& info = *frame;

            Snapshot effective = snapshot;
            bool targetEnabled = snapshot.defaultEnabled;
            for (LONG index = 0; index < snapshot.targetCount; ++index)
            {
                const TargetAppearance& target =
                    snapshot.targets[static_cast<std::size_t>(index)];
                if (reinterpret_cast<HWND>(target.taskbar) != taskbar)
                    continue;
                targetEnabled = target.enabled != FALSE;
                effective.style = target.style;
                effective.contentTheme = target.contentTheme;
                effective.red = target.red;
                effective.green = target.green;
                effective.blue = target.blue;
                effective.alpha = target.alpha;
                effective.blurAmount = target.blurAmount;
                effective.borderRed = target.borderRed;
                effective.borderGreen = target.borderGreen;
                effective.borderBlue = target.borderBlue;
                effective.borderAlpha = target.borderAlpha;
                effective.gradient = target.gradient;
                effective.edge = target.edge;
                break;
            }
            const bool enabled = controllerEnabled && targetEnabled;

            // Apply content theme (light/dark text and icons) independently
            // of the backdrop. contentTheme: 0=深(白字)→Dark, 1=浅(黑字)→Light.
            // A native target still needs an explicit system-theme value while
            // the controller is active for other dynamic rules. Only remove our
            // local value when the controller itself is disabled or exits.
            bool restoredNativeVisuals = false;
            if (!controllerEnabled)
            {
                restoredNativeVisuals = RestoreContentTheme(info);
            }
            else if (info.rootElement && controllerEnabled)
            {
                const LONG desiredContentTheme = targetEnabled
                    ? effective.contentTheme
                    : snapshot.systemUsesLightTheme;
                if (info.appliedContentTheme != desiredContentTheme)
                {
                    try
                    {
                        info.rootElement.RequestedTheme(
                            desiredContentTheme != 0
                                ? wux::ElementTheme::Light
                                : wux::ElementTheme::Dark);
                        info.rootElement.InvalidateArrange();
                        info.appliedContentTheme = desiredContentTheme;
                    }
                    catch (...)
                    {
                    }
                }
            }

            if (info.removed || !info.background.control)
                continue;
            if (info.appliedGeneration == snapshot.generation &&
                info.appliedEnabled == enabled)
                continue;

            if (!enabled)
            {
                restoredNativeVisuals = RestoreControl(info.background) ||
                    restoredNativeVisuals;
                restoredNativeVisuals = RestoreControl(info.border) ||
                    restoredNativeVisuals;
            }
            else
            {
                auto material = effective;
                if (DecodeGradient(effective.gradient).enabled) material.alpha = 0;
                ApplyBackdrop(info.background, material);
                if (!info.removed) ApplyGradient(info.background, effective.gradient);
                if (!info.removed) ApplySolidFill(info.border, 0.f, 0.f, 0.f, 0.f);
                if (!info.removed) ApplyEdges(frame, effective);
            }
            if (info.removed) continue;
            info.appliedGeneration = snapshot.generation;
            SetAppearanceApplied(info, enabled);
            if (!controllerEnabled && restoredNativeVisuals && info.taskbar)
            {
                // Explorer owns the normal taskbar appearance. Replaying its
                // composition-change path makes it re-evaluate current theme
                // resources after our local XAML values have been removed.
                PostMessageW(info.taskbar, WM_DWMCOMPOSITIONCHANGED, 1, 0);
            }
            applied = true;
        }
        if (applied)
            SetHookStatus(kStatusApplied);
    }

private:
    friend LRESULT CALLBACK HookOwnerSubclass(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);

    struct ControlInfo
    {
        wux::Shapes::Shape control{nullptr};
        wux::Media::Brush originalFill{nullptr};
        wux::Media::Brush appliedFill{nullptr};
        LONG appliedStyle = -1;
        float appliedRed = -1.0f;
        float appliedGreen = -1.0f;
        float appliedBlue = -1.0f;
        float appliedAlpha = -1.0f;
        float appliedBlur = -1.0f;
        Gradient appliedGradient;
        wuc::Visual originalChildVisual{nullptr};
        wuc::SpriteVisual gradientVisual{nullptr};
        wuc::ContainerVisual materialVisual{nullptr};
        wuc::SpriteVisual edgeVisual{nullptr};
        wuc::CompositionGraphicsDevice edgeDevice{nullptr};
        wuc::CompositionEffectFactory edgeEffectFactory{nullptr};
        TargetAppearance edgeStyle;
        HWND edgeTaskbar = nullptr;
        winrt::event_token edgeSizeToken{};
        bool edgeSizeSubscribed = false;
        bool originalFillWasUnset = false;
    };

    struct TaskbarInfo
    {
        const DWORD thread = GetCurrentThreadId();
        bool removed = false;
        ControlInfo background;
        ControlInfo border;
        wux::FrameworkElement rootElement{nullptr};
        HWND xamlWindow = nullptr;
        HWND taskbar = nullptr;
        LONG appliedGeneration = -1;
        LONG appliedContentTheme = -1;
        wux::ElementTheme nativeRequestedTheme = wux::ElementTheme::Default;
        bool appliedEnabled = false;
        bool secondaryTaskbar = false;
    };

    // Explorer can deliver diagnostics on different XAML island threads.
    // Lock only the indexes. XAML calls can synchronously remove a frame or
    // add another source, so never carry an iterator across those calls.
    using Frame = std::shared_ptr<TaskbarInfo>;
    std::vector<Frame> ThreadFrames(HWND window = nullptr)
    {
        std::vector<Frame> frames;
        const DWORD thread = GetCurrentThreadId();
        std::lock_guard lock(treeMutex_);
        for (const auto& [handle, frame] : taskbars_)
        {
            (void)handle;
            if (frame->thread == thread && (!window || frame->taskbar == window))
                frames.push_back(frame);
        }
        return frames;
    }

    Frame FindFrame(InstanceHandle handle)
    {
        std::lock_guard lock(treeMutex_);
        const auto it = taskbars_.find(handle);
        return it != taskbars_.end() && it->second->thread == GetCurrentThreadId()
            ? it->second : nullptr;
    }

    static void SetAppearanceApplied(TaskbarInfo& info, bool enabled)
    {
        if (info.appliedEnabled == enabled)
            return;
        info.appliedEnabled = enabled;
        if (info.secondaryTaskbar)
            InvalidateRect(info.taskbar, nullptr, !enabled);
    }

    static bool RestoreContentTheme(TaskbarInfo& info)
    {
        if (!info.rootElement || info.appliedContentTheme < 0)
            return false;
        try
        {
            // ClearValue would discard an explicit RequestedTheme that was
            // already owned by Explorer. Restore the value observed before our
            // first override so native light/dark detection remains intact.
            info.rootElement.RequestedTheme(info.nativeRequestedTheme);
            info.rootElement.InvalidateArrange();
            info.appliedContentTheme = -1;
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    static bool RestoreTaskbarVisuals(TaskbarInfo& info)
    {
        bool restored = RestoreContentTheme(info);
        restored = RestoreControl(info.background) || restored;
        restored = RestoreControl(info.border) || restored;
        info.appliedGeneration = -1;
        SetAppearanceApplied(info, false);
        return restored;
    }

    static void RememberNativeFill(ControlInfo& control, const wux::Media::Brush& currentFill)
    {
        if (control.appliedFill && currentFill == control.appliedFill)
            return;
        // Explorer may supply no brush, or replace it after a system theme change.
        // Preserve an unset empty fill so the template can supply a later value.
        control.originalFill = currentFill;
        control.originalFillWasUnset = !currentFill &&
            control.control.ReadLocalValue(wux::Shapes::Shape::FillProperty()) ==
                wux::DependencyProperty::UnsetValue();
    }

    static void ApplyBackdrop(ControlInfo& control, const Snapshot& snapshot)
    {
        if (!control.control)
            return;
        const auto currentFill = control.control.Fill();
        RememberNativeFill(control, currentFill);
        const LONG backdropStyle = snapshot.style &
            (kStyleGlassBackdrop | kStyleAcrylicBackdrop);
        const bool parametersMatch = control.appliedStyle == backdropStyle &&
            control.appliedRed == snapshot.red &&
            control.appliedGreen == snapshot.green &&
            control.appliedBlue == snapshot.blue &&
            control.appliedAlpha == snapshot.alpha &&
            control.appliedBlur == snapshot.blurAmount;
        if (parametersMatch && control.appliedFill &&
            currentFill == control.appliedFill)
            return;

        wux::Media::Brush brush{nullptr};
        const winrt::Windows::UI::Color tint{
            static_cast<std::uint8_t>(std::clamp(snapshot.alpha, 0.0f, 1.0f) * 255.0f),
            static_cast<std::uint8_t>(std::clamp(snapshot.red, 0.0f, 1.0f) * 255.0f),
            static_cast<std::uint8_t>(std::clamp(snapshot.green, 0.0f, 1.0f) * 255.0f),
            static_cast<std::uint8_t>(std::clamp(snapshot.blue, 0.0f, 1.0f) * 255.0f)
        };
        if ((backdropStyle & kStyleAcrylicBackdrop) != 0)
        {
            try
            {
                wux::Media::AcrylicBrush acrylic;
                // TranslucentTB uses Backdrop rather than HostBackdrop for the
                // taskbar: Explorer's XAML window is transparent, so Backdrop
                // samples the desktop while keeping the brush active when the
                // taskbar itself is not the foreground window.
                acrylic.BackgroundSource(
                    wux::Media::AcrylicBackgroundSource::Backdrop);
                acrylic.TintColor(tint);
                if (DecodeGradient(snapshot.gradient).enabled) acrylic.TintOpacity(0);
                acrylic.FallbackColor(tint);
                brush = std::move(acrylic);
            }
            catch (...)
            {
                // Some Windows builds or accessibility configurations reject
                // AcrylicBrush activation. Preserve the existing composition
                // blur as a functional fallback.
            }
        }
        if (!brush && (backdropStyle & kStyleGlassBackdrop) != 0)
        {
            auto compositor = wuxh::ElementCompositionPreview::
                GetElementVisual(control.control).Compositor();
            brush = winrt::make<XamlBlurBrush>(std::move(compositor),
                std::clamp(snapshot.blurAmount, 0.0f, 48.0f),
                wfn::float4{
                    tint.R / 255.0f, tint.G / 255.0f,
                    tint.B / 255.0f, tint.A / 255.0f
                });
        }
        if (!brush)
        {
            wux::Media::SolidColorBrush solid;
            solid.Color(tint);
            brush = std::move(solid);
        }
        control.control.Fill(brush);
        control.appliedFill = brush;
        control.appliedStyle = backdropStyle;
        control.appliedRed = snapshot.red;
        control.appliedGreen = snapshot.green;
        control.appliedBlue = snapshot.blue;
        control.appliedAlpha = snapshot.alpha;
        control.appliedBlur = snapshot.blurAmount;
    }

    static void ApplySolidFill(ControlInfo& control, float red, float green,
        float blue, float alpha)
    {
        if (!control.control)
            return;
        const auto currentFill = control.control.Fill();
        RememberNativeFill(control, currentFill);
        const bool parametersMatch = control.appliedStyle == 0 &&
            control.appliedRed == red && control.appliedGreen == green &&
            control.appliedBlue == blue && control.appliedAlpha == alpha &&
            control.appliedBlur == 0.0f;
        if (parametersMatch && control.appliedFill &&
            currentFill == control.appliedFill)
            return;

        wux::Media::SolidColorBrush brush;
        brush.Color(winrt::Windows::UI::Color{
            static_cast<std::uint8_t>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f),
            static_cast<std::uint8_t>(std::clamp(red, 0.0f, 1.0f) * 255.0f),
            static_cast<std::uint8_t>(std::clamp(green, 0.0f, 1.0f) * 255.0f),
            static_cast<std::uint8_t>(std::clamp(blue, 0.0f, 1.0f) * 255.0f)
        });
        control.control.Fill(brush);
        control.appliedFill = brush;
        control.appliedStyle = 0;
        control.appliedRed = red;
        control.appliedGreen = green;
        control.appliedBlue = blue;
        control.appliedAlpha = alpha;
        control.appliedBlur = 0.0f;
    }

    static void EnsureMaterialVisual(ControlInfo& control)
    {
        const auto current = wuxh::ElementCompositionPreview::GetElementChildVisual(control.control);
        if (control.materialVisual && current == control.materialVisual) return;
        control.originalChildVisual = current;
        auto compositor = wuxh::ElementCompositionPreview::GetElementVisual(control.control).Compositor();
        if (!control.materialVisual) control.materialVisual = compositor.CreateContainerVisual();
        if (current)
        {
            wuxh::ElementCompositionPreview::SetElementChildVisual(control.control, nullptr);
            control.materialVisual.Children().InsertAtBottom(current);
        }
        wuxh::ElementCompositionPreview::SetElementChildVisual(control.control, control.materialVisual);
    }

    static void RenderEdges(ControlInfo& control)
    {
        if (!control.control || !control.edgeVisual) return;
        auto host = wuxh::ElementCompositionPreview::GetElementVisual(control.control);
        const auto size = host.Size();
        const float scale = static_cast<float>(GetDpiForWindow(control.edgeTaskbar)) / 96.f;
        if (size.x <= 0 || size.y <= 0 || scale <= 0) return;
        const auto width = static_cast<UINT>(std::ceil(size.x * scale));
        const auto height = static_cast<UINT>(std::ceil(size.y * scale));
        auto compositor = host.Compositor();
        if (!control.edgeDevice)
        {
            winrt::com_ptr<ID3D11Device> d3d;
            HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, d3d.put(), nullptr, nullptr);
            if (FAILED(hr)) hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, d3d.put(), nullptr, nullptr);
            winrt::check_hresult(hr);
            const auto dxgi = d3d.as<IDXGIDevice>();
            winrt::com_ptr<ID2D1Factory1> factory;
            winrt::check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                __uuidof(ID2D1Factory1), nullptr, factory.put_void()));
            winrt::com_ptr<ID2D1Device> device;
            winrt::check_hresult(factory->CreateDevice(dxgi.get(), device.put()));
            winrt::check_hresult(compositor.as<ABI::Windows::UI::Composition::ICompositorInterop>()->
                CreateGraphicsDevice(device.get(), reinterpret_cast<ABI::Windows::UI::Composition::ICompositionGraphicsDevice**>(
                    winrt::put_abi(control.edgeDevice))));
        }
        const auto surface = control.edgeDevice.CreateDrawingSurface(
            {static_cast<float>(width), static_cast<float>(height)},
            winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
            winrt::Windows::Graphics::DirectX::DirectXAlphaMode::Premultiplied);
        const auto interop = surface.as<ABI::Windows::UI::Composition::ICompositionDrawingSurfaceInterop>();
        winrt::com_ptr<ID2D1DeviceContext> context;
        POINT offset{};
        winrt::check_hresult(interop->BeginDraw(nullptr, __uuidof(ID2D1DeviceContext), context.put_void(), &offset));
        context->SetDpi(96.f, 96.f);
        context->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(offset.x), static_cast<float>(offset.y)));
        context->Clear(D2D1::ColorF(0, 0));
        const HRESULT drawResult = DrawTaskbarEdges(context.get(), width, height, scale, control.edgeStyle,
            ResolveTaskbarMaterialEdge(control.edgeTaskbar));
        const HRESULT endResult = interop->EndDraw();
        winrt::check_hresult(drawResult);
        winrt::check_hresult(endResult);
        if (!control.edgeEffectFactory)
            control.edgeEffectFactory = snowdesktop::backdrop_srgb::CreateSceneFactory(compositor);
        const auto scene = control.edgeEffectFactory.CreateBrush();
        scene.SetSourceParameter(L"backdrop", compositor.CreateBackdropBrush());
        scene.SetSourceParameter(L"scene", compositor.CreateSurfaceBrush(surface));
        control.edgeVisual.Brush(scene);
        control.edgeVisual.Size(size);
    }

    static void ApplyEdges(const Frame& frame, const Snapshot& snapshot)
    {
        auto& control = frame->background;
        if (!control.control) return;
        control.edgeStyle.red = snapshot.red; control.edgeStyle.green = snapshot.green;
        control.edgeStyle.blue = snapshot.blue; control.edgeStyle.alpha = snapshot.alpha;
        control.edgeStyle.borderRed = snapshot.borderRed; control.edgeStyle.borderGreen = snapshot.borderGreen;
        control.edgeStyle.borderBlue = snapshot.borderBlue; control.edgeStyle.borderAlpha = snapshot.borderAlpha;
        control.edgeStyle.edge = snapshot.edge;
        control.edgeStyle.style = snapshot.style;
        control.edgeTaskbar = frame->taskbar;
        if (snapshot.borderAlpha <= 0 && (!snapshot.edge.highlightEnabled || snapshot.edge.highlightStrength <= 0))
        {
            if (control.edgeVisual)
            {
                control.materialVisual.Children().Remove(control.edgeVisual);
                control.edgeVisual.Close(); control.edgeVisual = nullptr;
            }
            return;
        }
        EnsureMaterialVisual(control);
        if (!control.edgeVisual)
        {
            control.edgeVisual = control.materialVisual.Compositor().CreateSpriteVisual();
            control.materialVisual.Children().InsertAtTop(control.edgeVisual);
        }
        if (!control.edgeSizeSubscribed)
        {
            control.edgeSizeToken = control.control.SizeChanged(
                [weak = std::weak_ptr<TaskbarInfo>(frame), thread = frame->thread](const auto& sender, const auto&) {
                if (g_retired.load() || thread != GetCurrentThreadId()) return;
                const auto current = weak.lock();
                if (!current || current->removed || !current->background.edgeSizeSubscribed ||
                    sender != current->background.control) return;
                try { RenderEdges(current->background); }
                catch (...) { SetHookStatus(kStatusFailed, ERROR_INVALID_DATA); }
            });
            control.edgeSizeSubscribed = true;
        }
        RenderEdges(control);
    }

    static void ApplyGradient(ControlInfo& control, const Gradient& value)
    {
        if (!control.control) return;
        const auto gradient = DecodeGradient(value);
        if (!gradient.enabled)
        {
            if (control.gradientVisual)
            {
                if (control.materialVisual) control.materialVisual.Children().Remove(control.gradientVisual);
                control.gradientVisual.Close(); control.gradientVisual = nullptr;
                control.appliedGradient = {};
            }
            return;
        }
        EnsureMaterialVisual(control);
        if (control.gradientVisual && control.appliedGradient == value) return;
        auto host = wuxh::ElementCompositionPreview::GetElementVisual(control.control);
        auto compositor = host.Compositor();
        auto brush = compositor.CreateLinearGradientBrush();
        brush.MappingMode(wuc::CompositionMappingMode::Absolute);
        brush.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
        for (const auto& stop : gradient.stops)
        {
            const winrt::Windows::UI::Color color{
                static_cast<std::uint8_t>(stop.opacity * 255 + .5),
                static_cast<std::uint8_t>(stop.color >> 16),
                static_cast<std::uint8_t>(stop.color >> 8), static_cast<std::uint8_t>(stop.color)};
            brush.ColorStops().Append(compositor.CreateColorGradientStop(static_cast<float>(stop.position), color));
        }
        // Match ResolvePanelGradientLine in physical aspect ratio. Expressions
        // follow taskbar resizing without a UI timer or a continuous frame loop.
        const auto angle = gradient.angle * 3.14159265358979323846 / 180;
        const auto point = [&](const wchar_t* property, double offset) {
            auto expression = compositor.CreateExpressionAnimation(
                L"Vector2(host.Size.X * 0.5 + dx * (adx * host.Size.X + ady * host.Size.Y) * offset, "
                L"host.Size.Y * 0.5 + dy * (adx * host.Size.X + ady * host.Size.Y) * offset)");
            expression.SetReferenceParameter(L"host", host);
            expression.SetScalarParameter(L"dx", static_cast<float>(std::cos(angle)));
            expression.SetScalarParameter(L"dy", static_cast<float>(std::sin(angle)));
            expression.SetScalarParameter(L"adx", static_cast<float>(std::abs(std::cos(angle))));
            expression.SetScalarParameter(L"ady", static_cast<float>(std::abs(std::sin(angle))));
            expression.SetScalarParameter(L"offset", static_cast<float>(offset));
            brush.StartAnimation(property, expression);
        };
        point(L"StartPoint", gradient.start - .5); point(L"EndPoint", gradient.end - .5);
        auto visual = compositor.CreateSpriteVisual(); visual.Brush(brush);
        auto size = compositor.CreateExpressionAnimation(L"host.Size"); size.SetReferenceParameter(L"host", host);
        visual.StartAnimation(L"Size", size);
        if (control.gradientVisual)
        {
            control.materialVisual.Children().Remove(control.gradientVisual);
            control.gradientVisual.Close();
        }
        if (control.edgeVisual) control.materialVisual.Children().InsertBelow(visual, control.edgeVisual);
        else control.materialVisual.Children().InsertAtTop(visual);
        control.gradientVisual = visual; control.appliedGradient = value;
    }

    static bool RestoreControl(ControlInfo& control)
    {
        const bool wasApplied = control.appliedFill != nullptr;
        ApplyGradient(control, {});
        if (control.edgeSizeSubscribed)
        {
            control.edgeSizeSubscribed = false;
            control.control.SizeChanged(control.edgeSizeToken);
        }
        if (control.materialVisual)
        {
            control.materialVisual.Children().RemoveAll();
            if (wuxh::ElementCompositionPreview::GetElementChildVisual(control.control) == control.materialVisual)
                wuxh::ElementCompositionPreview::SetElementChildVisual(control.control, control.originalChildVisual);
            if (control.edgeVisual) control.edgeVisual.Close();
            control.edgeVisual = nullptr; control.edgeDevice = nullptr;
            control.materialVisual.Close(); control.materialVisual = nullptr; control.originalChildVisual = nullptr;
        }
        if (control.control && wasApplied && control.control.Fill() == control.appliedFill)
        {
            if (control.originalFillWasUnset)
                control.control.ClearValue(wux::Shapes::Shape::FillProperty());
            else
                control.control.Fill(control.originalFill);
        }
        control.appliedFill = nullptr;
        control.appliedStyle = -1;
        return wasApplied;
    }

    template<typename T>
    T TryFromHandle(InstanceHandle handle) const noexcept
    {
        // A cached handle can outlive the diagnostics reference to its element.
        wf::IInspectable inspectable{nullptr};
        if (FAILED(diagnostics_->GetIInspectableFromHandle(handle,
                reinterpret_cast<::IInspectable**>(winrt::put_abi(inspectable)))))
            return nullptr;
        return inspectable.try_as<T>();
    }

    static wux::FrameworkElement FindTaskbarFrame(wux::FrameworkElement element)
    {
        while (element)
        {
            if (element.Name() == L"TaskbarFrame" ||
                winrt::get_class_name(element) == L"Taskbar.TaskbarFrame")
                return element;
            auto parent = wux::Media::VisualTreeHelper::GetParent(element)
                .try_as<wux::FrameworkElement>();
            if (!parent)
                return nullptr;
            element = std::move(parent);
        }
        return nullptr;
    }

    Frame RegisterTaskbarFrame(InstanceHandle frameHandle, const wux::FrameworkElement& frame)
    {
        if (auto existing = FindFrame(frameHandle)) return existing;
        const DWORD thread = GetCurrentThreadId();
        std::vector<InstanceHandle> sources;
        {
            std::lock_guard lock(treeMutex_);
            for (const auto& [handle, owner] : xamlSources_)
                if (owner == thread) sources.push_back(handle);
        }
        const auto xamlRoot = frame.XamlRoot();
        auto rootContent = xamlRoot ? xamlRoot.Content() : wux::UIElement{nullptr};
        if (!rootContent)
        {
            // Diagnostics can report the frame before XamlRoot is populated.
            rootContent = frame;
            while (auto parent = wux::Media::VisualTreeHelper::GetParent(rootContent)
                .try_as<wux::UIElement>())
                rootContent = std::move(parent);
        }
        // One island can acquire a new frame without rebuilding its XAML source.
        // Retain the source handles until their own Remove notifications.
        for (const auto sourceHandle : sources)
        {
            const auto source = TryFromHandle<wuxh::DesktopWindowXamlSource>(sourceHandle);
            if (!source) continue;
            wux::UIElement content{nullptr};
            try
            {
                content = source.Content();
            }
            catch (const winrt::hresult_wrong_thread&)
            {
                continue;
            }
            if (content != rootContent)
                continue;

            HWND xamlWindow = nullptr;
            const auto nativeSource = source.try_as<IDesktopWindowXamlSourceNative>();
            if (!nativeSource || FAILED(nativeSource->get_WindowHandle(&xamlWindow)) || !xamlWindow)
                continue;
            HWND taskbar = GetAncestor(xamlWindow, GA_PARENT);
            if (GetWindowThreadProcessId(taskbar, nullptr) != thread) continue;
            wchar_t type[64]{};
            GetClassNameW(taskbar, type, 64);
            const bool primary = wcscmp(type, L"Shell_TrayWnd") == 0;
            const bool secondary = wcscmp(type, L"Shell_SecondaryTrayWnd") == 0;
            if (!primary && !secondary) continue;
            if (!IsCurrentHookInstance() && !g_retired.load() && primary)
            {
                const DWORD error = ClaimHookInstance(taskbar);
                if (error) { SetHookStatus(kStatusFailed, error); return {}; }
            }
            if (!IsCurrentHookInstance()) return {};
            auto info = std::make_shared<TaskbarInfo>();
            info->xamlWindow = xamlWindow;
            info->taskbar = taskbar;
            info->secondaryTaskbar = secondary;
            info->rootElement = rootContent.try_as<wux::FrameworkElement>();
            if (info->rootElement)
                info->nativeRequestedTheme = info->rootElement.RequestedTheme();
            DWORD_PTR attached = 0;
            const auto reference = reinterpret_cast<DWORD_PTR>(this);
            if (!GetWindowSubclass(taskbar, TaskbarSubclassProc, kTaskbarSubclassId, &attached) ||
                attached != reference)
            {
                if (AttachHookOwner(taskbar) != ERROR_SUCCESS ||
                    !SetWindowSubclass(taskbar, TaskbarSubclassProc, kTaskbarSubclassId, reference))
                {
                    SetHookStatus(kStatusFailed, ERROR_INVALID_FUNCTION);
                    return {};
                }
            }
            std::lock_guard lock(treeMutex_);
            const auto origin = xamlSources_.find(sourceHandle);
            if (origin == xamlSources_.end() || origin->second != thread) return {};
            const auto& stored = taskbars_.try_emplace(frameHandle, info).first->second;
            return stored->thread == thread ? stored : nullptr;
        }
        return {};
    }

    void RegisterTaskbarControl(InstanceHandle parentHandle,
        InstanceHandle controlHandle, bool border)
    {
        const auto parent = TryFromHandle<wux::FrameworkElement>(parentHandle);
        const auto frame = FindTaskbarFrame(parent);
        if (!frame)
            return;
        InstanceHandle frameHandle = 0;
        if (FAILED(diagnostics_->GetHandleFromIInspectable(
                reinterpret_cast<::IInspectable*>(winrt::get_abi(frame)), &frameHandle)))
            return;
        const auto shape = TryFromHandle<wux::Shapes::Shape>(controlHandle);
        if (!shape) return;
        auto info = RegisterTaskbarFrame(frameHandle, frame);
        if (!info) return;
        ControlInfo& control = border ? info->border : info->background;
        if (control.control) RestoreControl(control);
        if (info->removed) return;
        control.control = shape;
        info->appliedGeneration = -1;
        ApplyTaskbar(info->taskbar);
    }

    void UnregisterTaskbar(InstanceHandle handle)
    {
        Frame info;
        {
            std::lock_guard lock(treeMutex_);
            xamlSources_.erase(handle);
            const auto it = taskbars_.find(handle);
            if (it == taskbars_.end() || it->second->thread != GetCurrentThreadId()) return;
            info = std::move(it->second);
            taskbars_.erase(it);
            info->removed = true;
        }
        // Restore can reenter diagnostics, including a replacement frame on
        // this same HWND. Only detach after checking the live registry again.
        const HWND taskbar = info->taskbar;
        RestoreTaskbarVisuals(*info);
        DWORD_PTR attached = 0;
        if (ThreadFrames(taskbar).empty() &&
            GetWindowSubclass(taskbar, TaskbarSubclassProc, kTaskbarSubclassId, &attached) &&
            attached == reinterpret_cast<DWORD_PTR>(this))
            RemoveWindowSubclass(taskbar, TaskbarSubclassProc, kTaskbarSubclassId);
    }

    bool RetireTaskbar(HWND taskbar)
    {
        // Park the pinned TAP permanently; it must never adopt a later host
        // session or write its protection properties over the new instance.
        MarkHookInstanceRetired();
        g_forceRestore.store(true);
        const bool revealStopped = autohide_observer::Disable();
        const bool nativeStopped = native::Retire(taskbar);
        for (const auto& frame : ThreadFrames(taskbar))
        {
            if (!frame->removed && RestoreTaskbarVisuals(*frame))
                PostMessageW(taskbar, WM_DWMCOMPOSITIONCHANGED, 1, 0);
        }
        if (!revealStopped || !nativeStopped) return false;
        RemoveWindowSubclass(taskbar, TaskbarSubclassProc, kTaskbarSubclassId);
        return true;
    }

    void ClearSecondaryTaskbarBackground(HWND window)
    {
        {
            std::lock_guard lock(treeMutex_);
            if (!std::any_of(taskbars_.begin(), taskbars_.end(), [window](const auto& entry) {
                    const auto& info = *entry.second;
                    return info.thread == GetCurrentThreadId() && info.taskbar == window &&
                        info.secondaryTaskbar && info.appliedEnabled && info.background.appliedFill;
                })) return;
        }

        // Explorer's legacy surface can cover the XAML brush. Clear it before
        // Explorer paints, leaving the normal WM_PAINT chain in place.
        RECT rect{};
        if (!GetClientRect(window, &rect))
            return;
        if (const HDC dc = GetDCEx(window, nullptr, DCX_WINDOW | DCX_CACHE))
        {
            FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            ReleaseDC(window, dc);
        }
    }

    static LRESULT CALLBACK TaskbarSubclassProc(HWND window, UINT message,
        WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR reference)
    {
        if (message != g_applyMessage && message != WM_PAINT && message != WM_NCDESTROY)
            return DefSubclassProc(window, message, wParam, lParam);
        auto self = CurrentVisualTreeWatcher();
        if (message == WM_NCDESTROY)
            RemoveWindowSubclass(window, TaskbarSubclassProc, kTaskbarSubclassId);
        if (!self || reinterpret_cast<DWORD_PTR>(self.get()) != reference)
            return DefSubclassProc(window, message, wParam, lParam);
        if (message == g_applyMessage && IsCurrentHookInstance())
        {
            try
            {
                self->ApplyTaskbar(window);
            }
            catch (...)
            {
                SetHookStatus(kStatusFailed,
                    static_cast<DWORD>(winrt::to_hresult()));
            }
            // Native restoration and the lifecycle control subclass must also
            // observe graceful shutdown; a TAP must not consume their Apply.
            return DefSubclassProc(window, message, wParam, lParam);
        }
        if (message == WM_PAINT && !g_forceRestore.load() && IsCurrentHookInstance())
            self->ClearSecondaryTaskbarBackground(window);
        return DefSubclassProc(window, message, wParam, lParam);
    }

    winrt::com_ptr<IXamlDiagnostics> diagnostics_;
    std::mutex treeMutex_;
    std::unordered_map<InstanceHandle, DWORD> xamlSources_;
    std::unordered_map<InstanceHandle, Frame> taskbars_;
};

winrt::com_ptr<VisualTreeWatcher> CurrentVisualTreeWatcher()
{
    std::lock_guard lock(g_watcherMutex);
    return g_visualTreeWatcher;
}

LRESULT CALLBACK HookOwnerSubclass(HWND window, UINT message, WPARAM wParam,
    LPARAM lParam, UINT_PTR, DWORD_PTR)
{
    if (message == RegisterWindowMessageW(kResumeHookMessageName))
    {
        try
        {
            if (!IsCurrentHookInstance() || !OpenSharedState() || !g_sharedState->enabled ||
                g_sharedState->ownerProcessId != static_cast<DWORD>(wParam) || !lParam)
                return 0;
            // Keep the existing TAP and trampolines. A new host only adopts IPC and
            // native state; a retired instance is never brought back to life.
            if (AttachHookOwner(window) != ERROR_SUCCESS ||
                !SetPropW(window, kHookConnectionProperty, reinterpret_cast<HANDLE>(lParam)))
                return 0;
            ApplyTaskbarActivationProtection(window);
            const bool classic = native::IsClassicTaskbarPlatform();
            native::Attach(window, g_sharedState, classic);
            try
            {
                if (const auto watcher = CurrentVisualTreeWatcher()) watcher->ApplyTaskbar(window);
            }
            catch (...)
            {
                // Appearance failure does not invalidate the native connection.
                SetHookStatus(kStatusFailed, static_cast<DWORD>(winrt::to_hresult()));
            }
            ReplayHookStatus();
            if (!classic && g_sharedState->appearanceEnabled)
                StartTaskbarTapIfNeeded();
            return lParam;
        }
        catch (...)
        {
            SetHookStatus(kStatusFailed, static_cast<DWORD>(winrt::to_hresult()));
            SignalReady();
            return 0;
        }
    }
    if (message == RegisterWindowMessageW(kRetireHookMessageName) &&
        reinterpret_cast<HMODULE>(wParam) == g_module)
    {
        try
        {
            MarkHookInstanceRetired();
            g_forceRestore.store(true);
            bool stopped;
            if (const auto watcher = CurrentVisualTreeWatcher()) stopped = watcher->RetireTaskbar(window);
            else
            {
                const bool revealStopped = autohide_observer::Disable();
                const bool nativeStopped = native::Retire(window);
                stopped = revealStopped && nativeStopped;
            }
            if (!stopped) return 0;
            if (!RemoveWindowSubclass(window, HookOwnerSubclass, kHookOwnerSubclassId))
                return 0;
            if (GetPropW(window, kHookOwnerProperty) == g_module)
            {
                RemovePropW(window, autohide_observer::kActivationProtectionProperty);
                RemovePropW(window, kHookHostProcessProperty);
                RemovePropW(window, kHookConnectionProperty);
                RemovePropW(window, kHookResumeProtocolProperty);
                RemovePropW(window, kHookOwnerProperty);
            }
            return 1;
        }
        catch (...) { return 0; }
    }
    if (message == g_applyMessage && IsCurrentHookInstance())
        ApplyTaskbarActivationProtection(window);
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(window, HookOwnerSubclass, kHookOwnerSubclassId);
        if (GetPropW(window, kHookOwnerProperty) == g_module)
        {
            RemovePropW(window, autohide_observer::kActivationProtectionProperty);
            RemovePropW(window, kHookHostProcessProperty);
            RemovePropW(window, kHookConnectionProperty);
            RemovePropW(window, kHookResumeProtocolProperty);
            RemovePropW(window, kHookOwnerProperty);
        }
        if (g_primaryTaskbar.load() == window) g_primaryTaskbar.store(nullptr);
    }
    return IsCurrentHookInstance()
        ? autohide_observer::Dispatch(window, message, wParam, lParam)
        : DefSubclassProc(window, message, wParam, lParam);
}

class TapSite : public winrt::implements<TapSite, IObjectWithSite,
    winrt::non_agile>
{
public:
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) override try
    {
        if (g_sharedState)
            InterlockedExchange(&g_sharedState->diagnosticStage, 220);
        site_.copy_from(site);
        if (site_)
        {
            auto watcher = winrt::make_self<VisualTreeWatcher>(site_);
            // Advise can call back immediately. Publish a strong reference
            // before starting it, and release the old site outside the lock.
            winrt::com_ptr<VisualTreeWatcher> previous;
            {
                std::lock_guard lock(g_watcherMutex);
                previous = std::move(g_visualTreeWatcher);
                g_visualTreeWatcher = watcher;
            }
            watcher->Start();
        }
        return S_OK;
    }
    catch (...)
    {
        SetHookStatus(kStatusFailed, static_cast<DWORD>(winrt::to_hresult()));
        SignalReady();
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID iid, void** object) noexcept override
    {
        return site_.as(iid, object);
    }

private:
    winrt::com_ptr<IUnknown> site_;
};

template<typename T>
class SimpleFactory : public winrt::implements<SimpleFactory<T>, IClassFactory,
    winrt::non_agile>
{
public:
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid,
        void** object) override try
    {
        if (g_sharedState)
            InterlockedExchange(&g_sharedState->diagnosticStage, 210);
        if (outer) return CLASS_E_NOAGGREGATION;
        if (!object) return E_POINTER;
        *object = nullptr;
        return winrt::make<T>().as(iid, object);
    }
    catch (...)
    {
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override
    {
        return S_OK;
    }
};

using InitializeXamlDiagnosticsExProc = decltype(&InitializeXamlDiagnosticsEx);

DWORD WINAPI InstallTaskbarTap(void* parameter)
{
    const HMODULE selfReference = static_cast<HMODULE>(parameter);
    // Keep one XAML reference per pinned instance, including failed attempts:
    // diagnostics can retain callbacks even when initialization reports failure.
    static HMODULE xaml = nullptr;
    // Failure leaves only the passive owner subclass, which must remain
    // callable until retirement on its window thread. Its module is pinned.
    const auto finish = [selfReference](DWORD result, bool keepLoaded) -> DWORD {
        if (!keepLoaded)
        {
            // Release only after the attempt has finished publishing status;
            // callbacks and the passive owner remain pinned independently.
            std::lock_guard lock(g_taskbarTapMutex);
            g_taskbarTapFailureTick = GetTickCount64();
            g_taskbarTapStarted = false;
        }
        if (selfReference && !keepLoaded)
            FreeLibraryAndExitThread(selfReference, result);
        return result;
    };

    if (!OpenSharedState())
    {
        SetHookStatus(kStatusFailed, ERROR_FILE_NOT_FOUND);
        SignalReady();
        return finish(ERROR_FILE_NOT_FOUND, false);
    }
    g_sharedState->explorerProcessId = GetCurrentProcessId();
    InterlockedExchange(&g_sharedState->diagnosticStage, 90); // TAP worker entered
    SetHookStatus(kStatusInjecting);

    // XAML Diagnostics can only own a taskbar visual tree once. Refuse to
    // compete with an already loaded TranslucentTB TAP; the settings UI tells
    // the user not to run both tools at the same time.
    if (GetModuleHandleW(L"ExplorerTAP.dll"))
    {
        SetHookStatus(kStatusFailed, ERROR_ALREADY_EXISTS);
        SignalReady();
        return finish(ERROR_ALREADY_EXISTS, false);
    }

    if (!xaml) xaml = LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr,
        LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto initialize = xaml ? reinterpret_cast<InitializeXamlDiagnosticsExProc>(
        GetProcAddress(xaml, "InitializeXamlDiagnosticsEx")) : nullptr;
    if (!initialize)
    {
        const DWORD error = GetLastError();
        SetHookStatus(kStatusFailed, error);
        SignalReady();
        return finish(error, false);
    }

    wchar_t modulePath[32768]{};
    const DWORD length = GetModuleFileNameW(g_module, modulePath,
        static_cast<DWORD>(std::size(modulePath)));
    if (!length || length >= std::size(modulePath))
    {
        const DWORD error = GetLastError();
        SetHookStatus(kStatusFailed, error);
        SignalReady();
        return finish(error, false);
    }

    const auto readiness = WaitForTaskbarXaml([&](unsigned endpoint) {
        wchar_t connection[64]{};
        swprintf_s(connection, L"VisualDiagConnection%u", endpoint);
        InterlockedExchange(&g_sharedState->diagnosticStage,
            static_cast<LONG>(100 + endpoint));
        HRESULT result = E_FAIL;
        std::thread([&, connectionName = std::wstring(connection)] {
            result = initialize(connectionName.c_str(), GetCurrentProcessId(),
                nullptr, modulePath, kTapSiteClsid, nullptr);
        }).join();
        return result;
    }, [] { return GetTickCount64(); }, [](DWORD duration) { Sleep(duration); },
        [] { return g_retired.load(); });
    const HRESULT result = readiness.error;
    wchar_t diagnostic[256]{};
    swprintf_s(diagnostic, L"SnowDesktop XAML readiness: endpoint=%u attempts=%u passes=%u result=0x%08X\n",
        readiness.endpoint, readiness.attempts, readiness.passes, static_cast<unsigned>(result));
    OutputDebugStringW(diagnostic);
    if (FAILED(result))
    {
        SetHookStatus(kStatusFailed, static_cast<DWORD>(result));
        SignalReady();
        return finish(static_cast<DWORD>(result), false);
    }
    StartTaskViewMonitorIfNeeded();
    // Owner attachment has already pinned the module, even on failure.
    // InitializeXamlDiagnosticsEx also pins the TAP. Keep our explicit
    // reference too so a hook timeout can never unmap code still used by the
    // visual-tree callback or its owner-process watcher.
    return finish(static_cast<DWORD>(result), true);
}

bool IsExplorerProcess()
{
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path))))
        return false;
    const wchar_t* fileName = path;
    for (const wchar_t* cursor = path; *cursor; ++cursor)
    {
        if (*cursor == L'\\' || *cursor == L'/')
            fileName = cursor + 1;
    }
    return _wcsicmp(fileName, L"explorer.exe") == 0;
}

void StartTaskbarTapIfNeeded()
{
    if (!IsExplorerProcess() || g_retired.load())
        return;
    std::lock_guard lock(g_taskbarTapMutex);
    const DWORD owner = g_sharedState ? g_sharedState->ownerProcessId : 0;
    constexpr ULONGLONG retryDelayMs = 10000;
    if (g_taskbarTapStarted || (g_taskbarTapFailureTick && owner == g_taskbarTapOwner &&
            GetTickCount64() - g_taskbarTapFailureTick < retryDelayMs))
    {
        if (ReplayHookStatus()) SignalReady();
        return;
    }
    g_taskbarTapOwner = owner;
    g_taskbarTapStarted = true;
    SetHookStatus(kStatusInjecting);
    // Acquire the worker's reference before publishing its entry point.
    HMODULE selfReference = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(&InstallTaskbarTap), &selfReference))
    {
        const DWORD error = GetLastError();
        g_taskbarTapStarted = false;
        g_taskbarTapFailureTick = GetTickCount64();
        SetHookStatus(kStatusFailed, error);
        SignalReady();
        return;
    }
    HANDLE thread = CreateThread(
        nullptr, 0, InstallTaskbarTap, selfReference, 0, nullptr);
    if (!thread)
    {
        const DWORD error = GetLastError();
        FreeLibrary(selfReference);
        g_taskbarTapStarted = false;
        g_taskbarTapFailureTick = GetTickCount64();
        SetHookStatus(kStatusFailed, error);
        SignalReady();
        return;
    }
    CloseHandle(thread);
}
}

namespace
{
using RaiseDesktop = void(__cdecl*)(void*, int);
RaiseDesktop originalRaiseDesktop = nullptr;
std::atomic<HWND> showDesktopTaskbar = nullptr;

void __cdecl BeforeRaiseDesktop(void* tray, int flags)
{
    namespace show = snowdesktop::taskbar_hook::show_desktop;
    namespace minimize = snowdesktop::dock_minimize;
    // Explorer passes 3 to minimize the group and 2 to restore it.
    static thread_local bool preparing = false;
    const DWORD lastError = GetLastError();
    HWND receiver = nullptr;
    if ((flags == 3 || flags == 2) && !preparing)
    {
        const HWND taskbar = showDesktopTaskbar.load();
        receiver = reinterpret_cast<HWND>(GetPropW(taskbar, show::kReceiverProperty));
        DWORD process = 0;
        if (GetWindowThreadProcessId(receiver, &process) &&
            GetPropW(taskbar, snowdesktop::hook_entry::kOwnerProperty) == ULongToHandle(process) &&
            GetPropW(receiver, minimize::kShowDesktopSlideEnabledProperty))
        {
            if (flags == 2) minimize::ArmShowDesktopAction(receiver);
            else if (const UINT message = show::PrepareMessage())
            {
                DWORD_PTR ignored = 0;
                DWORD deadline = GetTickCount() + show::kPrepareBudgetMs;
                if (!deadline) --deadline;
                preparing = true;
                SendMessageTimeoutW(receiver, message, reinterpret_cast<WPARAM>(taskbar),
                    static_cast<LPARAM>(deadline), SMTO_ABORTIFHUNG, show::kPrepareBudgetMs, &ignored);
                preparing = false;
            }
        }
        else receiver = nullptr;
    }
    SetLastError(lastError);
    // Explorer raises the desktop above ordinary windows inside this call.
    // Keep native widgets in the topmost band below the Dock presentation
    // before that happens, and release them before a restore raises the apps.
    if (receiver && (flags == 3 || flags == 2))
    {
        const UINT message = flags == 3 ? show::ProtectOrderMessage() : show::ReleaseOrderMessage();
        if (message)
        {
            DWORD_PTR ignored = 0;
            SendMessageTimeoutW(receiver, message, 0, 0, SMTO_ABORTIFHUNG, show::kSyncOrderBudgetMs, &ignored);
        }
    }
    originalRaiseDesktop(tray, flags);
    // Refresh the anchored order after Explorer moved the desktop.
    if (receiver && flags == 3)
        if (const UINT message = show::SyncOrderMessage())
        {
            DWORD_PTR ignored = 0;
            SendMessageTimeoutW(receiver, message, 0, 0, SMTO_ABORTIFHUNG, show::kSyncOrderBudgetMs, &ignored);
        }
}

void AttachShowDesktopObserver(const CWPSTRUCT& message)
{
    namespace show = snowdesktop::taskbar_hook::show_desktop;
    namespace minimize = snowdesktop::dock_minimize;
    if (message.hwnd != FindWindowW(L"Shell_TrayWnd", nullptr) || !IsExplorerProcess()) return;
    const DWORD owner = static_cast<DWORD>(message.wParam);
    if (!owner || GetPropW(message.hwnd, snowdesktop::hook_entry::kOwnerProperty) != ULongToHandle(owner))
        return;
    const HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, show::MappingName(owner).c_str());
    if (!mapping) return;
    const auto* shared = static_cast<const show::Request*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0,
        sizeof(show::Request)));
    show::Request request;
    if (shared)
    {
        request = *shared;
        UnmapViewOfFile(shared);
    }
    CloseHandle(mapping);
    DWORD process = 0;
    if (!GetWindowThreadProcessId(request.receiver, &process) || process != owner ||
        !GetPropW(request.receiver, minimize::kShowDesktopSlideEnabledProperty))
        return;
    if (GetPropW(message.hwnd, show::kHookProperty))
    {
        SetPropW(message.hwnd, show::kReceiverProperty, request.receiver);
        return;
    }
    if (showDesktopTaskbar.load())
    {
        SetPropW(message.hwnd, show::kHookProperty, g_module);
        SetPropW(message.hwnd, show::kReceiverProperty, request.receiver);
        showDesktopTaskbar.store(message.hwnd);
        return;
    }

    auto* base = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    MEMORY_BASIC_INFORMATION region{};
    if (!base || !VirtualQuery(base, &region, sizeof(region)) || region.RegionSize < 4096) return;
    const AutoHideImageView header({base, 4096});
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!header.Read(0, dos) || dos.e_lfanew <= 0 || !header.Read(static_cast<std::size_t>(dos.e_lfanew), nt) ||
        nt.OptionalHeader.SizeOfImage != request.adapter.image.imageSize) return;
    const AutoHideImageView image({base, nt.OptionalHeader.SizeOfImage});
    const auto identity = image.Identity();
    if (!identity || *identity != request.adapter.image) return;
    const auto function = image.Function(request.adapter.raiseDesktop.begin);
    if (!function || function->end != request.adapter.raiseDesktop.end ||
        function->entry != request.adapter.raiseDesktop.entry) return;

    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&BeforeRaiseDesktop), &pinned)) return;
    const auto init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return;
    void* address = base + function->begin;
    if (MH_CreateHook(address, reinterpret_cast<void*>(&BeforeRaiseDesktop),
            reinterpret_cast<void**>(&originalRaiseDesktop)) != MH_OK) return;
    if (MH_EnableHook(address) != MH_OK)
    {
        MH_RemoveHook(address);
        return;
    }
    showDesktopTaskbar.store(message.hwnd);
    SetPropW(message.hwnd, show::kHookProperty, pinned);
    SetPropW(message.hwnd, show::kReceiverProperty, request.receiver);
}
}

extern "C" __declspec(dllexport) LRESULT CALLBACK SnowDesktopMinimizeAllHookProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HC_ACTION && wParam == PM_REMOVE && lParam)
    {
        const auto& hotkey = *reinterpret_cast<const MSG*>(lParam);
        constexpr WORD modifiers = MOD_WIN | MOD_SHIFT | MOD_CONTROL | MOD_ALT;
        if (hotkey.message == WM_HOTKEY && HIWORD(hotkey.lParam) == 'M' &&
            (LOWORD(hotkey.lParam) & modifiers) == MOD_WIN)
        {
            namespace show = snowdesktop::taskbar_hook::show_desktop;
            namespace minimize = snowdesktop::dock_minimize;
            const DWORD lastError = GetLastError();
            const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
            const HWND receiver = reinterpret_cast<HWND>(GetPropW(taskbar, show::kMinimizeAllReceiverProperty));
            const UINT message = show::PrepareMinimizeAllMessage();
            static thread_local bool preparing = false;
            if (taskbar && hotkey.hwnd == taskbar && !preparing && message &&
                minimize::HasLiveOwner(receiver) && GetPropW(receiver, minimize::kMinimizeAllEnabledProperty))
            {
                DWORD_PTR ignored = 0;
                DWORD deadline = GetTickCount() + show::kPrepareBudgetMs;
                if (!deadline) --deadline;
                preparing = true;
                SendMessageTimeoutW(receiver, message, reinterpret_cast<WPARAM>(taskbar),
                    static_cast<LPARAM>(deadline), SMTO_ABORTIFHUNG, show::kPrepareBudgetMs, &ignored);
                preparing = false;
            }
            SetLastError(lastError);
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

extern "C" __declspec(dllexport) LRESULT CALLBACK
SnowDesktopTaskbarHookProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code >= 0 && lParam)
    {
        const auto& message = *reinterpret_cast<const CWPSTRUCT*>(lParam);
        if (message.message == RegisterWindowMessageW(show_desktop::kInstallMessage))
        {
            try { AttachShowDesktopObserver(message); }
            catch (...) { /* Keep Explorer's original Show Desktop available. */ }
            return CallNextHookEx(nullptr, code, wParam, lParam);
        }
    }
    if (code >= 0 && lParam && IsExplorerProcess() && OpenSharedState())
    {
        const auto* message = reinterpret_cast<const CWPSTRUCT*>(lParam);
        const UINT connectMessage = RegisterWindowMessageW(kConnectHookMessageName);
        if (message->message != WM_NULL && message->message != connectMessage &&
            message->message != RegisterWindowMessageW(kApplyMessageName))
            return CallNextHookEx(nullptr, code, wParam, lParam);
        wchar_t className[64]{};
        GetClassNameW(message->hwnd, className, 64);
        if (wcscmp(className, L"Shell_TrayWnd") != 0 && wcscmp(className, L"Shell_SecondaryTrayWnd") != 0)
            return CallNextHookEx(nullptr, code, wParam, lParam);
        if (g_retired.load())
            return CallNextHookEx(nullptr, code, wParam, lParam);
        if (wcscmp(className, L"Shell_TrayWnd") == 0 && !IsCurrentHookInstance())
        {
            const DWORD error = ClaimHookInstance(message->hwnd);
            if (error)
            {
                SetHookStatus(kStatusFailed, error);
                SignalReady();
                return CallNextHookEx(nullptr, code, wParam, lParam);
            }
        }
        if (!IsCurrentHookInstance())
            return CallNextHookEx(nullptr, code, wParam, lParam);
        if (const DWORD error = AttachHookOwner(message->hwnd))
        {
            SetHookStatus(kStatusFailed, error);
            SignalReady();
            return CallNextHookEx(nullptr, code, wParam, lParam);
        }
        if (message->message == connectMessage && !SetPropW(message->hwnd,
                kHookConnectionProperty, reinterpret_cast<HANDLE>(message->wParam)))
            return CallNextHookEx(nullptr, code, wParam, lParam);
        ApplyTaskbarActivationProtection(message->hwnd);
        const bool classic = native::IsClassicTaskbarPlatform();
        {
            const bool applied = native::Attach(message->hwnd, g_sharedState, classic);
            if (!applied && g_sharedState->suppressTaskbar)
                InterlockedExchange(&g_sharedState->suppressionStatus, kStatusFailed);
            if (classic)
            {
                g_sharedState->explorerProcessId = GetCurrentProcessId();
                // Native attachment and appearance application are independent:
                // keep a rendering failure visible even while cloaking works.
                if (!applied) SetHookStatus(kStatusFailed);
                SignalReady();
                if (applied) StartTaskViewMonitorIfNeeded();
            }
        }
        if (!classic) StartTaskbarTapIfNeeded();
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

extern "C" __declspec(dllexport) LRESULT CALLBACK
SnowDesktopStartPinHookProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HC_ACTION && lParam)
    {
        const auto* message = reinterpret_cast<const CWPSTRUCT*>(lParam);
        if (message->message == RegisterWindowMessageW(
                snowdesktop::shell_start_pin::kMessage))
        {
            snowdesktop::shell_start_pin::Receive(
                static_cast<DWORD>(message->wParam),
                static_cast<std::uint64_t>(message->lParam));
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

extern "C" __declspec(dllexport) LRESULT CALLBACK
SnowDesktopRegistryQueryHookProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HC_ACTION && lParam)
    {
        if (!g_registryQueryMessage)
            g_registryQueryMessage =
                RegisterWindowMessageW(kRegistryQueryMessageName);
        const auto* message = reinterpret_cast<const CWPSTRUCT*>(lParam);
        if (g_registryQueryMessage &&
            message->message == g_registryQueryMessage)
        {
            ProcessRegistryQuery(static_cast<DWORD>(message->wParam));
        }
        if (message->message == RegisterWindowMessageW(snowdesktop::thumbnail_toolbar::kMessage))
            snowdesktop::thumbnail_toolbar::Process(message->hwnd, static_cast<DWORD>(message->wParam),
                static_cast<std::uint64_t>(message->lParam));
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

_Use_decl_annotations_ STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid,
    LPVOID* object) try
{
    if (g_sharedState)
        InterlockedExchange(&g_sharedState->diagnosticStage, 200);
    if (clsid != kTapSiteClsid)
        return CLASS_E_CLASSNOTAVAILABLE;
    if (!object)
        return E_POINTER;
    *object = nullptr;
    return winrt::make<SimpleFactory<TapSite>>().as(iid, object);
}
catch (...)
{
    return winrt::to_hresult();
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_module = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
