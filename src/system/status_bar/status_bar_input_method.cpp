#include "status_bar_input_method.h"
#include "ui/menu/modern_menu.h"
#include "status_bar_input_method_native.h"
#include "status_bar_input_method_profiles.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/performance_trace.h"
#include <atomic>
#include <cstring>
#include "system/tray/tray_icon_pixels.h"
#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

namespace snowdesktop::status_bar_input_method
{
namespace
{
// Windows' private InputSwitch ABI, restricted to its common Win10/Win11
// prefix through ClickImeModeItem. Later slots/structures changed in Win11 and
// MUST NOT be called here; opaque profile data is declared but never queried.
// ABI reference: https://github.com/valinet/ExplorerPatcher/blob/master/ExplorerPatcher/InputSwitch.h
// No hotkey registration, callbacks, patches or forced global profile changes.
struct __declspec(uuid("b9bc2a50-43c3-41aa-a082-5db14e184bae")) InputSwitch : IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE Init(int clientType) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCallback(IUnknown*) = 0;
    virtual HRESULT STDMETHODCALLTYPE ShowInputSwitch(const RECT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProfileCount(UINT*, BOOL*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentProfile(void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE RegisterHotkeys() = 0;
    virtual HRESULT STDMETHODCALLTYPE ClickImeModeItem(int clickType, POINT, const RECT*) = 0;
};
constexpr CLSID kInputSwitch{0xb9bc2a50, 0x43c3, 0x41aa, {0xa0, 0x86, 0x5d, 0xb1, 0x4e, 0x18, 0x4b, 0xae}};
// IMM's scalar query commands, omitted from current public imm.h. Keep them
// local to this compatibility boundary; unsuccessful queries remain unknown.
constexpr WPARAM kGetConversionMode = 0x0001, kGetOpenStatus = 0x0005;
constexpr ULONGLONG kProfileSettleMs = 96;

struct Apartment
{
    const HRESULT result;
    explicit Apartment(DWORD flags = COINIT_APARTMENTTHREADED)
        : result(CoInitializeEx(nullptr, flags)) {}
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    Apartment(const Apartment&) = delete;
    Apartment& operator=(const Apartment&) = delete;
};

struct NativeState
{
    // Released after the interface, even if the bar is destroyed from a nested
    // native menu/COM message loop or Run() releases the app's OLE reference.
    Apartment apartment;
    Microsoft::WRL::ComPtr<InputSwitch> picker;
};

Snapshot Target()
{
    Snapshot result;
    result.foreground = GetForegroundWindow();
    if (!result.foreground) return result;
    result.thread = GetWindowThreadProcessId(result.foreground, nullptr);
    if (!result.thread) return result;
    GUITHREADINFO info{sizeof(info)};
    if (GetGUIThreadInfo(result.thread, &info))
    {
        result.menuActive = (info.flags & GUI_INMENUMODE) != 0;
        // XAML islands and attached GUI queues may focus a child on a different
        // thread. Read that input thread, not just the top-level frame's HKL.
        if (info.hwndFocus)
        {
            result.focus = info.hwndFocus;
            result.thread = GetWindowThreadProcessId(result.focus, nullptr);
            if (!result.thread) return result;
        }
    }
    result.layout = GetKeyboardLayout(result.thread);
    return result;
}
bool ValidTarget(const Snapshot& target)
{
    if (!target.foreground || !target.thread || !target.layout || !IsWindow(target.foreground)) return false;
    const HWND input = target.focus ? target.focus : target.foreground;
    return IsWindow(input) && GetWindowThreadProcessId(input, nullptr) == target.thread;
}
void TraceTarget(const wchar_t* stage, const Snapshot& target, const Snapshot& observed,
    HRESULT result, unsigned polls, double elapsed)
{
    wchar_t message[640]{};
    swprintf_s(message, L"StatusBar input method stage=%ls hr=0x%08lX polls=%u elapsedMs=%.3f "
        L"target=%p targetFocus=%p targetThread=%lu targetLayout=%p "
        L"foreground=%p focus=%p thread=%lu layout=%p menu=%u",
        stage, static_cast<unsigned long>(result), polls, elapsed,
        static_cast<void*>(target.foreground), static_cast<void*>(target.focus), target.thread,
        static_cast<void*>(target.layout), static_cast<void*>(observed.foreground),
        static_cast<void*>(observed.focus), observed.thread, static_cast<void*>(observed.layout),
        static_cast<unsigned>(observed.menuActive));
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message, FAILED(result) ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
}
std::optional<ProfileIcon> ReadProfileIcon(const TF_INPUTPROCESSORPROFILE& profile)
{
    wchar_t service[40]{}, id[40]{}, language[16]{};
    StringFromGUID2(profile.clsid, service, static_cast<int>(std::size(service)));
    StringFromGUID2(profile.guidProfile, id, static_cast<int>(std::size(id)));
    swprintf_s(language, L"0x%08x", static_cast<unsigned>(profile.langid));
    const std::wstring path = std::wstring(L"SOFTWARE\\Microsoft\\CTF\\TIP\\") + service +
        L"\\LanguageProfile\\" + language + L"\\" + id;
    for (const auto root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE})
    {
        wchar_t file[4096]{}, expanded[4096]{};
        DWORD bytes = sizeof(file), index = 0, indexBytes = sizeof(index);
        if (RegGetValueW(root, path.c_str(), L"IconFile", RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND,
                nullptr, file, &bytes) != ERROR_SUCCESS || !file[0]) continue;
        const DWORD length = ExpandEnvironmentStringsW(file, expanded, static_cast<DWORD>(std::size(expanded)));
        if (!length || length > std::size(expanded)) continue;
        RegGetValueW(root, path.c_str(), L"IconIndex", RRF_RT_REG_DWORD, nullptr, &index, &indexBytes);
        HICON icon = nullptr;
        // Extract the resource registered by this exact profile; no loading or
        // calling input-method code, and no fabricated language-code icon.
        if (SUCCEEDED(SHDefExtractIconW(expanded, static_cast<int>(index), 0, &icon, nullptr, 32)) && icon)
        {
            tray::Event image{};
            tray::Pixels(icon, image);
            DestroyIcon(icon);
            if (image.width && image.height)
                return ProfileIcon{image.width, image.height,
                    {image.pixels.begin(), image.pixels.begin() + image.width * image.height}};
        }
    }
    return {};
}
std::optional<ProfileIcon> ProfileImage(const TF_INPUTPROCESSORPROFILE& profile)
{
    // One sampler owns this cache. Failed resource reads retry after five
    // seconds; foreground polling never repeatedly extracts the same icon.
    thread_local TF_INPUTPROCESSORPROFILE previous{};
    thread_local std::optional<ProfileIcon> image;
    thread_local ULONGLONG retry = 0;
    const auto now = GetTickCount64();
    if (!SameProfile(previous, profile) || (!image && now >= retry))
    {
        previous = profile;
        image = ReadProfileIcon(profile);
        retry = now + 5000;
    }
    return image;
}
Snapshot Read(detail::ProfileReader& profiles, Snapshot result, const TF_INPUTPROCESSORPROFILE& active)
{
    if (!result.layout || result.menuActive) return {};
    const LANGID language = LOWORD(reinterpret_cast<ULONG_PTR>(result.layout));
    wchar_t locale[LOCALE_NAME_MAX_LENGTH]{}, name[256]{}, abbreviation[16]{};
    if (LCIDToLocaleName(MAKELCID(language, SORT_DEFAULT), locale, LOCALE_NAME_MAX_LENGTH, 0))
    {
        GetLocaleInfoEx(locale, LOCALE_SLOCALIZEDDISPLAYNAME, name, static_cast<int>(std::size(name)));
        GetLocaleInfoEx(locale, LOCALE_SISO639LANGNAME, abbreviation, static_cast<int>(std::size(abbreviation)));
        CharUpperBuffW(abbreviation, static_cast<DWORD>(wcslen(abbreviation)));
    }
    result.description = name;
    wchar_t imeName[256]{};
    if (ImmGetDescriptionW(result.layout, imeName, static_cast<UINT>(std::size(imeName))) && imeName[0])
        result.description = imeName;
    // TSF input programs may share a language/HKL. Prefer the active profile's
    // own name so the layout button is distinct from the IME conversion mode.
    if (active.dwProfileType && active.langid == language)
    {
        result.profileKnown = true;
        if (active.dwProfileType == TF_PROFILETYPE_INPUTPROCESSOR)
        {
            BSTR description = nullptr;
            if (SUCCEEDED(profiles.Description(active, &description)) && description)
                result.description.assign(description, SysStringLen(description));
            SysFreeString(description);
            result.layoutIcon = ProfileImage(active);
        }
    }
    result.layoutLabel = detail::LayoutLabel(result.description, abbreviation);
    std::optional<bool> open;
    std::optional<DWORD> conversion;
    const auto primary = PRIMARYLANGID(language);
    if (primary == LANG_CHINESE || primary == LANG_JAPANESE || primary == LANG_KOREAN)
    {
        if (result.focus)
        {
            const HWND ime = ImmGetDefaultIMEWnd(result.focus);
            DWORD_PTR opened = 0, mode = 0;
            constexpr UINT flags = SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT;
            // A foreign IME may be hung or disallow messages (UIPI). Each query
            // has a hard budget on this worker; failure cannot replace a good sample.
            if (ime && SendMessageTimeoutW(ime, WM_IME_CONTROL, kGetOpenStatus, 0, flags, 20, &opened) &&
                SendMessageTimeoutW(ime, WM_IME_CONTROL, kGetConversionMode, 0, flags, 20, &mode))
            { open = opened != 0; conversion = static_cast<DWORD>(mode); }
        }
    }
    result.label = detail::Label(language, abbreviation, open, conversion);
    // Do not publish a sample collected across a foreground/layout transition.
    const auto current = Target();
    if (!detail::Matches(result, current.foreground, current.thread, current.layout, current.focus)) return {};
    return result;
}
}

namespace
{
std::wstring LanguageName(LANGID language)
{
    wchar_t locale[LOCALE_NAME_MAX_LENGTH]{}, name[256]{};
    if (LCIDToLocaleName(MAKELCID(language, SORT_DEFAULT), locale, LOCALE_NAME_MAX_LENGTH, 0))
        GetLocaleInfoEx(locale, LOCALE_SLOCALIZEDDISPLAYNAME, name, static_cast<int>(std::size(name)));
    return name;
}
std::wstring KeyboardName(HKL layout)
{
    wchar_t name[256]{};
    if (ImmGetDescriptionW(layout, name, static_cast<UINT>(std::size(name)))) return name;
    // Ordinary layouts use their high word as KLID. Unknown/substituted
    // layouts fall back to their localized language; never activate one just
    // to call GetKeyboardLayoutName on our own thread.
    const auto device = HIWORD(reinterpret_cast<ULONG_PTR>(layout));
    wchar_t keyName[16]{};
    swprintf_s(keyName, L"%08X", static_cast<unsigned>(device));
    const std::wstring root = L"SYSTEM\\CurrentControlSet\\Control\\Keyboard Layouts\\";
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, (root + keyName).c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS)
        return {};
    DWORD size = sizeof(name);
    if (RegLoadMUIStringW(key, L"Layout Display Name", name, sizeof(name), nullptr, 0, nullptr) != ERROR_SUCCESS)
        RegGetValueW(key, nullptr, L"Layout Text", RRF_RT_REG_SZ, nullptr, name, &size);
    RegCloseKey(key);
    return name;
}
}
TargetCallbacks WindowsTargetCallbacks()
{
    TargetCallbacks result;
    result.sample = Target;
    result.desktop = [] {
        Snapshot desktop;
        desktop.foreground = GetShellWindow();
        if (desktop.foreground)
        {
            desktop.thread = GetWindowThreadProcessId(desktop.foreground, nullptr);
            if (desktop.thread) desktop.layout = GetKeyboardLayout(desktop.thread);
        }
        return desktop;
    };
    result.valid = ValidTarget;
    result.activate = [](const Snapshot& target) -> HRESULT {
        // SetForegroundWindow does not document a GetLastError result.
        return SetForegroundWindow(target.foreground) ? S_OK : E_ACCESSDENIED;
    };
    result.trace = TraceTarget;
    return result;
}
TargetCallbacks SelectedModeTargetCallbacks(const Snapshot& target, const TF_INPUTPROCESSORPROFILE& selected)
{
    // A successful selection only submits a request. Wait for the actual TIP
    // on the restored target before toggling its mode, even for a shared HKL.
    auto callbacks = WindowsTargetCallbacks();
    callbacks.desktop = [] { return Snapshot{}; };
    // The new TIP can reset conversion mode shortly after TSF publishes its
    // identity. Require a stable run of samples before sending a single click.
    // The scheduler and the final posted check share the same observation.
    struct Observation
    {
        Apartment apartment;
        detail::ProfileReader profiles;
        std::optional<ULONGLONG> activeSince;
    };
    const auto observation = std::make_shared<Observation>();
    callbacks.valid = [target, selected, observation](const Snapshot& observed) {
        auto& since = observation->activeSince;
        TF_INPUTPROCESSORPROFILE active{};
        if (selected.dwProfileType != TF_PROFILETYPE_INPUTPROCESSOR ||
            !SameTarget(target, observed) ||
            LOWORD(reinterpret_cast<ULONG_PTR>(observed.layout)) != selected.langid ||
            FAILED(observation->apartment.result) || observation->profiles.Active(active) != S_OK ||
            !SameProfile(active, selected) || !SameTarget(target, Target()))
        {
            since.reset();
            return false;
        }
        const auto now = GetTickCount64();
        if (!since) since = now;
        return now - *since >= kProfileSettleMs;
    };
    return callbacks;
}
Selection CaptureSelection(const Snapshot& target)
{
    Selection result;
    result.target = target;
    const auto failed = [&](const wchar_t* stage, HRESULT hr) {
        TraceTarget(stage, target, Target(), hr, 0, 0);
        return result;
    };
    if (!ValidTarget(target)) return failed(L"profiles-target-invalid", HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE));
    Apartment apartment;
    if (FAILED(apartment.result)) return failed(L"profiles-apartment", apartment.result);
    Microsoft::WRL::ComPtr<ITfInputProcessorProfiles> profiles;
    HRESULT hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&profiles));
    if (FAILED(hr)) return failed(L"profiles-create", hr);
    Microsoft::WRL::ComPtr<ITfInputProcessorProfileMgr> manager;
    hr = profiles.As(&manager);
    if (FAILED(hr)) return failed(L"profiles-manager", hr);
    TF_INPUTPROCESSORPROFILE active{};
    const bool known = manager->GetActiveProfile(GUID_TFCAT_TIP_KEYBOARD, &active) == S_OK;
    Microsoft::WRL::ComPtr<IEnumTfInputProcessorProfiles> entries;
    hr = manager->EnumProfiles(0, &entries);
    if (FAILED(hr)) return failed(L"profiles-enumerate", hr);
    TF_INPUTPROCESSORPROFILE profile{};
    ULONG fetched = 0;
    for (unsigned index = 0; index < 1024 && result.choices.size() < 256 &&
        entries->Next(1, &profile, &fetched) == S_OK && fetched == 1; ++index)
    {
        if (!(profile.dwFlags & TF_IPP_FLAG_ENABLED) ||
            (profile.dwFlags & TF_IPP_FLAG_SUBSTITUTEDBYINPUTPROCESSOR) ||
            (profile.dwProfileType != TF_PROFILETYPE_KEYBOARDLAYOUT &&
                (profile.dwProfileType != TF_PROFILETYPE_INPUTPROCESSOR || profile.catid != GUID_TFCAT_TIP_KEYBOARD))) continue;
        Choice choice;
        choice.profile = profile;
        choice.language = LanguageName(profile.langid);
        if (profile.dwProfileType == TF_PROFILETYPE_INPUTPROCESSOR)
        {
            BSTR description = nullptr;
            if (SUCCEEDED(profiles->GetLanguageProfileDescription(profile.clsid, profile.langid, profile.guidProfile, &description)) && description)
                choice.name.assign(description, SysStringLen(description));
            SysFreeString(description);
        }
        else choice.name = KeyboardName(profile.hkl);
        if (choice.name.empty()) choice.name = choice.language;
        if (choice.name.empty()) continue;
        choice.selected = known ? SameProfile(profile, active) :
            profile.dwProfileType == TF_PROFILETYPE_KEYBOARDLAYOUT && profile.hkl == result.target.layout;
        if (std::none_of(result.choices.begin(), result.choices.end(), [&](const auto& item) { return SameProfile(item.profile, profile); }))
            result.choices.push_back(std::move(choice));
    }
    wchar_t message[192]{};
    swprintf_s(message, L"StatusBar input method stage=profiles-ready choices=%zu activeKnown=%u target=%p focus=%p thread=%lu",
        result.choices.size(), static_cast<unsigned>(known), static_cast<void*>(target.foreground),
        static_cast<void*>(target.focus), target.thread);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message);
    return result;
}
bool MenuAvailable(const std::vector<Choice>& choices, HKL layout)
{
    return std::any_of(choices.begin(), choices.end(), [](const auto& choice) {
        return choice.selected && choice.profile.dwProfileType == TF_PROFILETYPE_INPUTPROCESSOR;
    }) || (layout && ImmIsIME(layout));
}
HRESULT Select(const Selection& selection, const Choice& choice)
{
    const Snapshot current = Target();
    const auto finish = [&](const wchar_t* stage, HRESULT hr) {
        TraceTarget(stage, selection.target, Target(), hr, 0, 0);
        const auto& profile = choice.profile;
        wchar_t clsid[40]{}, guid[40]{}, message[256]{};
        StringFromGUID2(profile.clsid, clsid, static_cast<int>(std::size(clsid)));
        StringFromGUID2(profile.guidProfile, guid, static_cast<int>(std::size(guid)));
        swprintf_s(message, L"StatusBar input method profile stage=%ls hr=0x%08lX type=%lu lang=0x%04X clsid=%ls guid=%ls hkl=%p substitute=%p",
            stage, static_cast<unsigned long>(hr), profile.dwProfileType, static_cast<unsigned>(profile.langid),
            clsid, guid, static_cast<void*>(profile.hkl), static_cast<void*>(profile.hklSubstitute));
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message, hr != S_OK ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
        return hr;
    };
    if (std::none_of(selection.choices.begin(), selection.choices.end(), [&](const auto& item) {
        return SameProfile(item.profile, choice.profile);
    })) return finish(L"select-choice-invalid", E_INVALIDARG);
    // Restoration is asynchronous and owned by the caller's cancellable request.
    // Recheck just before executing; never reactivate a target behind its back.
    if (!ValidTarget(selection.target) || !SameTarget(selection.target, current))
        return finish(L"select-target-changed", HRESULT_FROM_WIN32(ERROR_CANCELLED));
    Apartment apartment;
    if (FAILED(apartment.result)) return finish(L"select-apartment", apartment.result);
    Microsoft::WRL::ComPtr<ITfInputProcessorProfileMgr> manager;
    const HRESULT created = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&manager));
    if (FAILED(created)) return finish(L"select-manager", created);
    TF_INPUTPROCESSORPROFILE live{};
    const auto& profile = choice.profile;
    const HRESULT found = manager->GetProfile(profile.dwProfileType, profile.langid, profile.clsid,
        profile.guidProfile, profile.hkl, &live);
    if (found != S_OK) return finish(L"select-profile-query", found);
    if (!(live.dwFlags & TF_IPP_FLAG_ENABLED)) return finish(L"select-profile-disabled", HRESULT_FROM_WIN32(ERROR_NOT_FOUND));
    // COM setup/profile queries may dispatch messages. Confirm the same input
    // target again after them, before posting or requesting session activation.
    const auto activeTarget = Target();
    if (!ValidTarget(selection.target) || !SameTarget(selection.target, activeTarget))
        return finish(L"select-target-changed", HRESULT_FROM_WIN32(ERROR_CANCELLED));
    if (profile.dwProfileType == TF_PROFILETYPE_KEYBOARDLAYOUT)
    {
        // Windows posts this request to the original focused input window.
        // The recipient may reject it; queuing is not acceptance/readback.
        const HWND input = selection.target.focus ? selection.target.focus : selection.target.foreground;
        if (PostMessageW(input, WM_INPUTLANGCHANGEREQUEST, 0, reinterpret_cast<LPARAM>(profile.hkl)))
            return finish(L"select-layout-request-queued", S_OK);
        return finish(L"select-layout-message", HRESULT_FROM_WIN32(GetLastError()));
    }
    HKL languageLayout = profile.hklSubstitute;
    if (LOWORD(reinterpret_cast<ULONG_PTR>(activeTarget.layout)) != profile.langid && !languageLayout)
    {
        const int count = GetKeyboardLayoutList(0, nullptr);
        std::vector<HKL> layouts(static_cast<std::size_t>((std::max)(0, count)));
        const int received = count > 0 ? GetKeyboardLayoutList(count, layouts.data()) : 0;
        for (int index = 0; index < received; ++index)
            if (LOWORD(reinterpret_cast<ULONG_PTR>(layouts[static_cast<std::size_t>(index)])) == profile.langid)
            { languageLayout = layouts[static_cast<std::size_t>(index)]; break; }
        if (!languageLayout) return finish(L"select-language-unavailable", HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED));
    }
    // A TIP can share its language/HKL with other programs. The documented
    // session activation reaches the restored external application; changing
    // only our own thread would select the panel's IME instead. This is an
    // explicit user selection, not a registry/default-profile change.
    const HRESULT activated = manager->ActivateProfile(profile.dwProfileType, profile.langid, profile.clsid,
        profile.guidProfile, profile.hkl, TF_IPPMF_FORSESSION | TF_IPPMF_DONTCARECURRENTINPUTLANGUAGE);
    if (activated != S_OK) return finish(L"select-profile-activation", activated);
    // DONTCARECURRENTINPUTLANGUAGE defers a cross-language TIP until its input
    // locale is selected. Post that selection to the restored typing window.
    if (LOWORD(reinterpret_cast<ULONG_PTR>(activeTarget.layout)) != profile.langid)
    {
        const HWND input = selection.target.focus ? selection.target.focus : selection.target.foreground;
        if (!PostMessageW(input, WM_INPUTLANGCHANGEREQUEST, 0, reinterpret_cast<LPARAM>(languageLayout)))
            return finish(L"select-language-message", HRESULT_FROM_WIN32(GetLastError()));
    }
    return finish(L"select-profile-requested", S_OK);
}

struct Service::Impl
{
    static constexpr DWORD idleIntervalMs = 1000;
    mutable std::mutex mutex;
    std::condition_variable_any wake;
    Snapshot snapshot;
    TF_INPUTPROCESSORPROFILE activeProfile{};
    HKL activeLayout = nullptr;
    std::uint64_t selectionRequest = 0;
    std::uint64_t sampledRequest = 0;
    ULONGLONG modeReadUntil = 0;
    ULONGLONG modeReadAt = 0;
    ULONGLONG pickerReadUntil = 0;
    detail::DisplayCache display;
    std::shared_ptr<NativeState> native;
    std::wstring nativeModeName = native_menu::ModeButtonName();
    std::wstring nativeLayoutName = native_menu::LayoutButtonName();
    struct ContextRequest { ULONGLONG deadline; Snapshot target; bool layoutPanel = false; };
    std::optional<ContextRequest> contextRequest;
    struct ModeRequest
    {
        Snapshot target;
        std::wstring shown;
        ULONGLONG deadline = GetTickCount64() + 250;
        std::atomic<ModeAction> action{ModeAction::Wait};

        bool Matches(const Snapshot& current) const
        {
            return !current.menuActive && detail::Matches(target, current.foreground,
                current.thread, current.layout, current.focus);
        }

        ModeAction Resolve(const Snapshot& observed, const Snapshot& sample,
            ULONGLONG started, ULONGLONG stableAt) const
        {
            if (!Matches(observed) || GetTickCount64() >= deadline) return ModeAction::Cancel;
            // A TIP can restore its own mode just after TSF reports the
            // new profile, even when the keyboard layout hasn't changed.
            if (started < stableAt) return ModeAction::Wait;
            // ClickImeModeItem only flips. Don't reverse a Windows change
            // to the requested mode. Unknown conversion data is inconclusive.
            if (Matches(sample) && !sample.label.empty() && sample.label != shown)
                return ModeAction::Satisfied;
            return ModeAction::Toggle;
        }
    };
    std::shared_ptr<ModeRequest> modeRequest;
    // Declared last so shutdown joins before its state/mutex are destroyed.
    std::jthread worker{[this](std::stop_token stop) {
        Snapshot previousTarget;
        ULONGLONG nextIdleRead = 0;
        ULONGLONG nextModeRead = 0;
        ULONGLONG stableAt = 0;
        std::uint64_t confirmingRequest = 0;
        while (!stop.stop_requested())
        {
            std::optional<ContextRequest> request;
            std::shared_ptr<ModeRequest> mode;
            bool samplePending = false;
            bool pickerActive = false;
            bool confirmOpening = false;
            std::uint64_t selection = 0;
            {
                std::lock_guard lock(mutex);
                request = std::exchange(contextRequest, {});
                mode = modeRequest;
                selection = selectionRequest;
                const auto tick = GetTickCount64();
                const bool readBack = modeReadAt && tick >= modeReadAt;
                if (readBack) modeReadAt = 0;
                samplePending = mode || readBack || selection != sampledRequest ||
                    (tick < modeReadUntil && tick >= nextModeRead);
                pickerActive = tick < pickerReadUntil;
            }
            if (request && !stop.stop_requested())
            {
                // The Shell UI Automation client needs a windowless MTA.
                Apartment apartment{COINIT_MULTITHREADED};
                HRESULT hr = apartment.result;
                if (SUCCEEDED(hr))
                {
                    try { hr = native_menu::ShowInputButton(request->layoutPanel ? nativeLayoutName : nativeModeName,
                        request->layoutPanel, request->deadline, stop,
                        request->target.foreground, request->target.thread, request->target.layout); }
                    catch (...) { hr = E_UNEXPECTED; }
                }
                wchar_t message[128]{};
                swprintf_s(message, L"StatusBar input method native %ls provider hr=0x%08lX",
                    request->layoutPanel ? L"layout" : L"context", static_cast<unsigned long>(hr));
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message, FAILED(hr) ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
            }
            auto target = Target();
            LASTINPUTINFO input{sizeof(input)};
            const bool recentlyActive = !GetLastInputInfo(&input) || GetTickCount() - input.dwTime < idleIntervalMs;
            const auto now = GetTickCount64();
            const bool readMode = request || samplePending || target != previousTarget ||
                (recentlyActive && now >= nextModeRead) || now >= nextIdleRead;
            if (readMode || pickerActive)
            {
                // Identical HKLs can have different TSF profiles and IME
                // conversion modes. Keep periodic readback for programmatic
                // switches while input and focus are still.
                if (target != previousTarget) stableAt = now + kProfileSettleMs;
                previousTarget = target;
                bool publishSnapshot = readMode;
                Snapshot next;
                TF_INPUTPROCESSORPROFILE active{};
                {
                    performance::Scope trace("shared.status_bar", "input_method.sample");
                    // The UI thread's TSF manager can lag until the panel gains
                    // focus. Read on an independent STA and release both TSF
                    // interfaces before the next sample, even for the same HKL.
                    Apartment apartment;
                    detail::ProfileReader profiles;
                    if (SUCCEEDED(apartment.result) && target.layout && !target.menuActive)
                        profiles.Active(active);
                    // A click may beat Windows publishing the new TIP. If we
                    // still see the previous TIP, confirm it once BEFORE the
                    // picker draws. A new identity can be used immediately.
                    {
                        std::lock_guard lock(mutex);
                        if (selection != selectionRequest) continue;
                        const bool changed = activeProfile.dwProfileType && active.dwProfileType &&
                            active.langid == LOWORD(reinterpret_cast<ULONG_PTR>(target.layout)) &&
                            !SameProfile(activeProfile, active);
                        if (changed || (!activeProfile.dwProfileType && active.dwProfileType))
                            stableAt = GetTickCount64() + kProfileSettleMs;
                        publishSnapshot = publishSnapshot || changed;
                        confirmOpening = selection != sampledRequest && selection != confirmingRequest && !changed;
                        if (confirmOpening) confirmingRequest = selection;
                        else
                        {
                            sampledRequest = selection;
                            activeProfile = active;
                            activeLayout = target.layout;
                        }
                    }
                    if (!confirmOpening && publishSnapshot && SUCCEEDED(apartment.result))
                    {
                        nextIdleRead = now + idleIntervalMs;
                        nextModeRead = now + 200;
                        try { next = Read(profiles, std::move(target), active); } catch (...) { /* Unavailable, never stale. */ }
                    }
                }
                std::lock_guard lock(mutex);
                if (!confirmOpening && publishSnapshot && selection == selectionRequest)
                {
                    snapshot = std::move(next);
                    // A sample begun before the click cannot decide that click.
                    if (mode && mode == modeRequest)
                    {
                        const auto decision = mode->Resolve(previousTarget, snapshot, now, stableAt);
                        if (decision != ModeAction::Wait)
                        {
                            mode->action = decision;
                            modeRequest.reset();
                        }
                    }
                }
            }
            std::unique_lock lock(mutex);
            const auto tick = GetTickCount64();
            ULONGLONG delay = confirmOpening ? 80 : tick < pickerReadUntil ? 32 : 200;
            if (mode && mode == modeRequest && !confirmOpening)
                delay = (std::min)(delay, stableAt > tick ? stableAt - tick : 1ULL);
            if (modeReadAt) delay = (std::min)(delay, modeReadAt > tick ? modeReadAt - tick : 1ULL);
            wake.wait_for(lock, stop, std::chrono::milliseconds(delay), [this, selection, &mode, readAt = modeReadAt] {
                return contextRequest.has_value() || selectionRequest != selection || modeReadAt != readAt ||
                    (modeRequest && modeRequest != mode);
            });
        }
    }};
};
Service::Service() : impl_(std::make_unique<Impl>()) {}
Service::~Service() = default;
bool Service::OwnsWorkerThread(DWORD thread) const noexcept
{
    return thread && thread == GetThreadId(impl_->worker.native_handle());
}
Snapshot Service::Current() const
{
    const auto current = Target();
    std::lock_guard lock(impl_->mutex);
    return impl_->display.Get(impl_->snapshot, current,
        current.menuActive || modern_menu::ActiveRootWindow() != nullptr);
}
std::function<ModeAction()> Service::PrepareModeToggle(const std::wstring& shown)
{
    const auto target = Target();
    if (!target.focus || target.menuActive || !ValidTarget(target) ||
        PRIMARYLANGID(LOWORD(reinterpret_cast<ULONG_PTR>(target.layout))) != LANG_CHINESE ||
        (shown != L"中" && shown != L"英")) return {}; // l10n-allow: intrinsic Chinese IME mode symbols
    auto mode = std::make_shared<Impl::ModeRequest>();
    mode->target = target;
    mode->shown = shown;
    {
        std::lock_guard lock(impl_->mutex);
        impl_->modeRequest = mode;
        impl_->wake.notify_one();
    }
    // Only the ticket survives a bar rebuild. The posted action checks the
    // original focus again without keeping the service or its worker alive.
    return [mode, cancelled = false]() mutable {
        cancelled = cancelled || GetTickCount64() >= mode->deadline || !mode->Matches(Target());
        if (cancelled) return ModeAction::Cancel;
        return mode->action.load();
    };
}
void Service::RequestSelectionSample()
{
    std::lock_guard lock(impl_->mutex);
    ++impl_->selectionRequest;
    impl_->pickerReadUntil = GetTickCount64() + 250;
    impl_->wake.notify_one();
}
bool Service::SelectionSampleReady() const
{
    std::lock_guard lock(impl_->mutex);
    return impl_->sampledRequest == impl_->selectionRequest;
}
void Service::RefreshSelection(std::vector<Choice>& choices, bool& menuAvailable) const
{
    // A sample that started before this opening (including a rapid reopen)
    // must never replace the picker's initial selection.
    TF_INPUTPROCESSORPROFILE active{};
    HKL layout = nullptr;
    {
        std::lock_guard lock(impl_->mutex);
        // Only the open picker keeps fast identity sampling alive. IME mode
        // reads keep their usual cadence, including foreign-window messages.
        impl_->pickerReadUntil = GetTickCount64() + 150;
        if (impl_->sampledRequest != impl_->selectionRequest || !impl_->activeProfile.dwProfileType ||
            impl_->activeProfile.langid != LOWORD(reinterpret_cast<ULONG_PTR>(impl_->activeLayout))) return;
        active = impl_->activeProfile;
        layout = impl_->activeLayout;
    }
    if (std::any_of(choices.begin(), choices.end(), [&](const auto& choice) {
        return choice.selected && SameProfile(choice.profile, active);
    })) return;
    for (auto& choice : choices) choice.selected = SameProfile(choice.profile, active);
    menuAvailable = MenuAvailable(choices, layout);
}
HRESULT Service::Show(RECT anchor, bool context, bool layoutPanel)
{
    if (IsRectEmpty(&anchor)) return E_INVALIDARG;
    if ((layoutPanel || (context && !impl_->nativeModeName.empty())) && native_menu::HasModernTaskbar())
    {
        // Modern Shell owns the language picker and the IME's XAML anchor.
        // The legacy picker can fail with E_ACCESSDENIED; IME context calls
        // can queue S_OK without displaying a menu. Invoke the matching button.
        // Keep Win10/classic-shell and mode-toggle behavior on the common ABI.
        std::lock_guard lock(impl_->mutex);
        impl_->contextRequest = Impl::ContextRequest{GetTickCount64() + 1500, Target(), layoutPanel};
        impl_->wake.notify_one();
        return S_OK; // Queued, not a claim that the popup has been displayed.
    }
    if (!context && !layoutPanel)
    {
        // The pre-click sample just reset the regular 200 ms cadence.
        // Read back once after dispatch, even if Windows reports idle input.
        std::lock_guard lock(impl_->mutex);
        const auto now = GetTickCount64();
        impl_->modeReadUntil = now + Impl::idleIntervalMs;
        impl_->modeReadAt = now + 32;
        impl_->wake.notify_one();
    }
    if (!impl_->native) impl_->native = std::make_shared<NativeState>();
    // Retain native state for the whole call. No Service/Impl access may follow
    // a foreign COM call: a nested message can disable or rebuild the bar.
    const auto native = impl_->native;
    if (FAILED(native->apartment.result)) return native->apartment.result;
    if (!native->picker)
    {
        auto hr = CoCreateInstance(kInputSwitch, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(native->picker.ReleaseAndGetAddressOf()));
        if (FAILED(hr)) return hr;
        hr = native->picker->Init(0); // Desktop client, common to Windows 10/11.
        if (FAILED(hr)) { native->picker.Reset(); return hr; }
    }
    const auto picker = native->picker;
    taskbar_hook::native::MenuAccess access;
    if (context)
    {
        const HRESULT prepared = access.Begin(FindWindowW(L"Shell_TrayWnd", nullptr));
        if (FAILED(prepared)) return prepared;
    }
    // The bar is no-activate. Windows therefore receives the original typing
    // target, including its per-window input preference, and owns dismissal.
    const POINT point{anchor.left + (anchor.right - anchor.left) / 2,
        anchor.top + (anchor.bottom - anchor.top) / 2};
    // The mode indicator differs from the language-list button: left toggles
    // conversion mode, right opens the active IME's own menu on both OS versions.
    auto hr = layoutPanel ? picker->ShowInputSwitch(&anchor) :
        picker->ClickImeModeItem(context ? 1 : 0, point, &anchor);
    // A missing context menu can fall back to the language picker. A mode
    // click must never open a different system surface on a stale indicator.
    if (context && !layoutPanel && (hr == S_FALSE || hr == E_NOTIMPL))
        hr = picker->ShowInputSwitch(&anchor);
    if (FAILED(hr) && native->picker.Get() == picker.Get())
        native->picker.Reset(); // Allow recovery after Shell restart.
    if (SUCCEEDED(hr)) access.HandOff();
    return hr;
}
}
