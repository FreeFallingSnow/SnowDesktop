#include "widgets/lua_stack.h"
#include "app/widgets/system_readout_placements.h"
#include "app/widgets/lua_floating_windows.h"
#include "app/shell/display_change_dispatch.h"
#include "platform/force_restart_hotkey.h"
#include "ui/input/touch_input.h"
#include "ui/input/touch_simulator.h"
#include "ui/input/touchscreen_observer.h"
#include "platform/application_version.h"
#include "diagnostics/debug_profile.h"
#include "platform/window_support/window_support_runtime.h"
#include "platform/window_support/window_support_pointer_metadata.h"
#include "settings/settings_search_catalog.h"
#include "settings/bar_settings_rules.h"
#include "app/app.h"
#include "app/widgets/native_widget_layer.h"
#include "settings/settings_search_index.h"
#include "dock/dock_window_preview.h"
#include "common/l10n.h"
#include "icons/icon_library.h"
#include "ui/render/app_font.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/window_order_log.h"
#include "widget/packages/widget_package_host.h"
#include "widget/runtime/widget_engine.h"
#include "platform/single_instance.h"
#include "settings/settings_snapshot.h"
#include "settings/general_settings.h"
#include "settings/animation_settings.h"
#include "common/utils.h"
#include "ui/input/text_input_window.h"
#include "layout/floating_popup_rules.h"
#include "system/panel/system_panel.h"
#include "widget/view/widget_accessibility_provider.h"
#include "steam/steam_entitlement.h"
#include "steam/steam_presence.h"
#include "settings/settings_window.h"
#include "settings/settings_controller.h"
#include "app/features/steam_workshop_subscription_poll_state.h"
#include "app/dock/persistent_dock_host.h"
#include "ui/input/private_pointer.h"
#include "app/features/app_control_runtime.h"
#include "app/input/software_desktop_hotkey.h"
#include "app/input/grid_preview_shortcut.h"
#include "app/navigation/quick_navigation_state.h"
#include "ui/menu/modern_menu.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include <chrono>
#include "system/controls/system_control_prompt.h"
#include "shell/native_start_menu.h"
#include "app/dock/dock_taskbar_diagnostics.h"
#include "startup_animation.h"
#include "startup_diagnostics.h"
#include "settings_external_state_refresh.h"
#include "data/data_paths.h"
#include "platform/deployment_context.h"
#include "platform/shell_overlay_window.h"
#include "drag_drop/drag_input_rules.h"
#include "desktop/desktop_hover_rules.h"
#include "common/types.h"
#include "desktop/desktop_layer_recovery.h"
#include "dock/dock_minimize_protocol.h"
#include "dock/dock_settings.h"
#include "steam/steam_app_identity.h"
#include "steam/steam_child_environment.h"
#include "steam/steam_runtime_startup.h"
#include "steam/steam_workshop_cache.h"
#include "widget/settings/widget_engine_settings_backend.h"
#include "widget/settings/widget_settings_service.h"
#include "widget/data/widget_system_data_provider.h"
#include "system/thermal_detection.h"

#include "diagnostics/slow_call_limiter.h"
#include "diagnostics/performance_trace.h"
#include "diagnostics/input_diagnostics.h"
#include <commoncontrols.h>
#include <imm.h>
#include <new>
#include <shobjidl.h>

namespace
{
bool CanSeparateStartupDesktop(const DesktopWindows& current)
{
    namespace layer = snowdesktop::desktop_layer_recovery;
    return current.progman && current.host == current.progman && current.defView && current.listView &&
        IsWindowVisible(current.host) && current.progman == GetShellWindow() &&
        layer::OverlayParent(current.host, current.defView) == current.defView;
}

bool StartupDesktopSeparated(const DesktopWindows& before, const DesktopWindows& after)
{
    namespace layer = snowdesktop::desktop_layer_recovery;
    return before.progman == GetShellWindow() && after.progman == before.progman &&
        after.defView == before.defView && after.host != before.progman &&
        layer::IsHostReady(after.host, after.defView, layer::WindowProcessId(before.progman));
}

DesktopWindows SeparateStartupDesktop(const DesktopWindows& current, bool afterHandoff)
{
    // Classic Explorer can temporarily hide DefView when moving it out of
    // Progman for Win+D. Check the actual parent after this private message.
    DWORD_PTR result = 0;
    SetLastError(ERROR_SUCCESS);
    const bool sent = SendMessageTimeoutW(current.progman, 0x052C, 0xD, 1,
        SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, 350, &result) != 0;
    const DWORD error = sent ? ERROR_SUCCESS : GetLastError();
    const auto observed = FindDesktopWindows();
    wchar_t message[256]{};
    swprintf_s(message, L"Desktop separation: %ls progman=%p view=%p host=%p sent=%d error=%lu separated=%d",
        afterHandoff ? L"settled" : L"initial", current.progman, observed.defView, observed.host,
        sent, error, StartupDesktopSeparated(current, observed));
    WriteDiagnosticLogEntry(message);
    return observed;
}

snowdesktop::SlowCallLimiter slowCallLimiter;
constexpr const wchar_t* slowCallPhaseNames[] = {
    L"DispatchMessage", L"FlushComposition", L"FlushQuickNavigation", L"DispatchDue" };
void LogSlowMessageLoopCall(snowdesktop::SlowCallPhase phase, double started,
    const MSG* message = nullptr) noexcept try
{
    if (!snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Runtime)) return;
    const double elapsed = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds() - started;
    if (elapsed <= 50.0) return;
    const auto summary = slowCallLimiter.Record(phase,
        snowdesktop::UiAnimationScheduler::MonotonicMilliseconds(), elapsed);
    if (!summary) return;
    // Wall time includes any nested modal loop. Record no text, key payloads or
    // window titles; a slow entry is a timing observation, not a hang verdict.
    wchar_t line[320]{};
    swprintf_s(line, L"MessageLoopSlowCall phase=%ls elapsedMs=%.3f suppressed=%llu maxSuppressedMs=%.3f hwnd=%p message=0x%04X timer=%llu",
        slowCallPhaseNames[static_cast<std::size_t>(phase)], elapsed,
        static_cast<unsigned long long>(summary->count), summary->maximumMs,
        message ? static_cast<void*>(message->hwnd) : nullptr,
        message ? message->message : 0U,
        message && message->message == WM_TIMER ? static_cast<unsigned long long>(message->wParam) : 0ULL);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, line);
}
catch (...) { /* Diagnostics must not interrupt the message pump. */ }

void LogDelayedInputMessage(const MSG& message) noexcept try
{
    switch (message.message)
    {
    case WM_LBUTTONDOWN: case WM_LBUTTONUP:
    case WM_RBUTTONDOWN: case WM_RBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP:
    case WM_XBUTTONDOWN: case WM_XBUTTONUP:
        break;
    default:
        return;
    }
    const DWORD now = GetTickCount();
    // MSG::time and GetTickCount share the wrapping 32-bit millisecond clock.
    const DWORD age = now - message.time;
    snowdesktop::performance::Value("desktop.input", "button.queue_age_ms", {}, age);
    if (age <= 250) return;
    static bool logged = false;
    static DWORD lastLog = 0;
    static std::uint64_t delayedCount = 0;
    ++delayedCount;
    // Always retain the first delayed click; a released backlog must not flood
    // the synchronous diagnostic sink. No coordinates or button payloads.
    if (logged && now - lastLog < 1000) return;
    logged = true;
    lastLog = now;
    wchar_t line[192]{};
    swprintf_s(line, L"InputMessageDelayed ageMs=%lu hwnd=%p message=0x%04X delayedCount=%llu",
        age, static_cast<void*>(message.hwnd), message.message,
        static_cast<unsigned long long>(delayedCount));
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, line, DiagnosticLogLevel::Warning);
}
catch (...) { /* Diagnostics must not interrupt the message pump. */ }

LuaWidgetFilePickerResult ShowLuaWidgetFilePicker(HWND owner,
    const LuaWidgetFilePickerRequest& request)
{
    LuaWidgetFilePickerResult result;
    ComPtr<IFileDialog> dialog;
    const CLSID& classId = request.kind == LuaWidgetFilePickerKind::SaveFile
        ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
    if (FAILED(CoCreateInstance(classId, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&dialog))) || !dialog)
    {
        result.error = "pickerUnavailable";
        return result;
    }

    DWORD options = 0;
    if (FAILED(dialog->GetOptions(&options)))
    {
        result.error = "pickerFailed";
        return result;
    }
    options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
    if (request.kind == LuaWidgetFilePickerKind::OpenFile)
        options |= FOS_FILEMUSTEXIST;
    else if (request.kind == LuaWidgetFilePickerKind::SaveFile)
        options |= FOS_OVERWRITEPROMPT;
    else
        options |= FOS_PICKFOLDERS;
    if (request.multiple && request.kind != LuaWidgetFilePickerKind::SaveFile)
        options |= FOS_ALLOWMULTISELECT;
    if (FAILED(dialog->SetOptions(options)))
    {
        result.error = "pickerFailed";
        return result;
    }

    std::vector<std::wstring> patterns;
    std::vector<COMDLG_FILTERSPEC> filters;
    if (request.kind != LuaWidgetFilePickerKind::Folder &&
        !request.extensions.empty())
    {
        patterns.reserve(request.extensions.size());
        for (const auto& extension : request.extensions)
            patterns.push_back(L"*." + extension);
        if (request.multiple)
        {
            std::wstring combined;
            for (const auto& pattern : patterns)
            {
                if (!combined.empty()) combined += L';';
                combined += pattern;
            }
            patterns.insert(patterns.begin(), std::move(combined));
        }
        filters.reserve(patterns.size());
        for (const auto& pattern : patterns)
            filters.push_back({ pattern.c_str(), pattern.c_str() });
        if (FAILED(dialog->SetFileTypes(
                static_cast<UINT>(filters.size()), filters.data())))
        {
            result.error = "pickerFailed";
            return result;
        }
    }

    if (request.kind == LuaWidgetFilePickerKind::SaveFile)
    {
        ComPtr<IFileSaveDialog> saveDialog;
        if (FAILED(dialog.As(&saveDialog)) || !saveDialog)
        {
            result.error = "pickerFailed";
            return result;
        }
        if (!request.suggestedName.empty())
            (void)saveDialog->SetFileName(request.suggestedName.c_str());
        if (!request.extensions.empty())
            (void)saveDialog->SetDefaultExtension(
                request.extensions.front().c_str());
    }

    const HRESULT shown = snowdesktop::operation_feedback::ShowModalWindow(dialog.Get(), owner);
    if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED))
    {
        result.canceled = true;
        return result;
    }
    if (FAILED(shown))
    {
        result.error = "pickerFailed";
        return result;
    }

    if (request.multiple)
    {
        ComPtr<IFileOpenDialog> open;
        ComPtr<IShellItemArray> items;
        DWORD count = 0;
        if (FAILED(dialog.As(&open)) || FAILED(open->GetResults(&items)) ||
            FAILED(items->GetCount(&count)) || count == 0 || count > 128)
        {
            result.error = count > 128 ? "tooManySelections" : "invalidSelection";
            return result;
        }
        for (DWORD index = 0; index < count; ++index)
        {
            ComPtr<IShellItem> selectedItem;
            PWSTR selectedPath = nullptr;
            if (FAILED(items->GetItemAt(index, &selectedItem)) ||
                FAILED(selectedItem->GetDisplayName(SIGDN_FILESYSPATH, &selectedPath)) ||
                !selectedPath)
            {
                if (selectedPath) CoTaskMemFree(selectedPath);
                result.error = "invalidSelection";
                return result;
            }
            result.paths.emplace_back(selectedPath);
            CoTaskMemFree(selectedPath);
        }
        result.path = result.paths.front();
        return result;
    }
    ComPtr<IShellItem> item;
    if (FAILED(dialog->GetResult(&item)) || !item)
    {
        result.error = "invalidSelection";
        return result;
    }
    PWSTR selected = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &selected)) ||
        !selected)
    {
        if (selected) CoTaskMemFree(selected);
        result.error = "invalidSelection";
        return result;
    }
    result.path = std::filesystem::path(selected);
    CoTaskMemFree(selected);
    return result;
}

std::wstring QuoteProcessArgument(std::wstring_view argument)
{
    std::wstring result = L"\"";
    std::size_t backslashes = 0;
    for (const wchar_t character : argument)
    {
        if (character == L'\\')
        {
            ++backslashes;
            continue;
        }
        if (character == L'\"')
        {
            result.append(backslashes * 2 + 1, L'\\');
            result.push_back(L'\"');
            backslashes = 0;
            continue;
        }
        result.append(backslashes, L'\\');
        backslashes = 0;
        result.push_back(character);
    }
    result.append(backslashes * 2, L'\\');
    result.push_back(L'\"');
    return result;
}

std::filesystem::path SteamWorkshopManagerPath()
{
    return std::filesystem::path(GetExecutableDirectoryPath()) /
        L"SnowDesktopWorkshopManager.exe";
}

bool IsSteamWorkshopPublisherAvailable()
{
    if (!WidgetEngine::IsSteamWorkshopBridgeAvailable())
        return false;
    const std::filesystem::path manager = SteamWorkshopManagerPath();
    std::error_code error;
    if (!std::filesystem::is_regular_file(manager, error) || error)
        return false;
    const DWORD attributes = GetFileAttributesW(manager.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool LaunchSteamWorkshopPublisher(
    const std::filesystem::path& developmentRoot,
    const std::filesystem::path& projectDirectory)
{
    if (!IsSteamWorkshopPublisherAvailable())
        return false;
    const std::filesystem::path manager = SteamWorkshopManagerPath();
    const std::string effectiveLanguage =
        Locale::Instance().GetEffectiveLanguage();
    const std::wstring managerLanguage(
        effectiveLanguage.begin(), effectiveLanguage.end());
    std::wstring commandLine = QuoteProcessArgument(manager.wstring()) +
        L" --development-root " +
        QuoteProcessArgument(developmentRoot.wstring()) +
        L" --data-directory " +
        QuoteProcessArgument(GetDataDirectoryPath()) +
        L" --language " + QuoteProcessArgument(managerLanguage) +
        L" --settings-file " +
        QuoteProcessArgument(GetGeneralSettingsPath());
    if (!projectDirectory.empty())
    {
        commandLine += L" --project-directory " +
            QuoteProcessArgument(projectDirectory.wstring());
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> environment =
        snowdesktop::BuildSnowDesktopSteamChildEnvironment();
    if (environment.empty())
        return false;
    const std::wstring workingDirectory = GetDataDirectoryPath();
    if (!CreateProcessW(manager.c_str(), commandLine.data(), nullptr,
            nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT,
            environment.data(), workingDirectory.c_str(), &startup,
            &process))
    {
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

snowdesktop::winui::GeneralAdvancedFeatureStatus
ToGeneralAdvancedFeatureStatus(
    const snowdesktop::steam_entitlement::Snapshot& source,
    snowdesktop::deployment::RuntimeDeploymentKind deploymentKind)
{
    using SourceFailure = snowdesktop::steam_entitlement::Failure;
    using SourceState = snowdesktop::steam_entitlement::State;
    using TargetFailure =
        snowdesktop::winui::GeneralAdvancedFeatureFailure;
    using TargetState = snowdesktop::winui::GeneralAdvancedFeatureState;

    snowdesktop::winui::GeneralAdvancedFeatureStatus target;
    target.bridgeAvailable = source.bridgeAvailable;
    target.registered = source.registered;
    target.validUntil = source.validUntil;
    target.connectionProblem = source.connectionProblem;
    target.errorDetail = Utf8ToWide(source.errorDetail);
    target.cardVisible = source.registered || source.bridgeAvailable ||
        deploymentKind == snowdesktop::deployment::RuntimeDeploymentKind::Portable;
    target.offerSteamStore = !source.registered && !source.bridgeAvailable &&
        deploymentKind == snowdesktop::deployment::RuntimeDeploymentKind::Portable;
    switch (source.state)
    {
    case SourceState::BridgeUnavailable:
        target.state = TargetState::BridgeUnavailable;
        break;
    case SourceState::Unregistered:
        target.state = TargetState::Unregistered;
        break;
    case SourceState::Checking:
        target.state = TargetState::Checking;
        break;
    case SourceState::Registered:
        target.state = TargetState::Registered;
        break;
    case SourceState::RegistrationFailed:
        target.state = TargetState::RegistrationFailed;
        break;
    }
    switch (source.failure)
    {
    case SourceFailure::None:
        target.failure = TargetFailure::None;
        break;
    case SourceFailure::SteamUnavailable:
        target.failure = TargetFailure::SteamUnavailable;
        break;
    case SourceFailure::NotOwned:
        target.failure = TargetFailure::NotOwned;
        break;
    case SourceFailure::BridgeError:
        target.failure = TargetFailure::BridgeError;
        break;
    case SourceFailure::StorageError:
        target.failure = TargetFailure::StorageError;
        break;
    }
    return target;
}
}

// Application bootstrap and top-level message loop.

void DesktopApp::StartSteamEntitlementRegistration(bool revalidateRegistered)
{
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, revalidateRegistered
        ? L"[SteamActivation] entry=startup revalidation"
        : L"[SteamActivation] entry=manual registration");
    if (!steamEntitlementService_)
        return;
    const HWND notificationWindow = controlHwnd_;
    const bool started = steamEntitlementService_->StartRegistration(
        [notificationWindow]() {
            if (notificationWindow && IsWindow(notificationWindow))
                PostMessageW(notificationWindow,
                    kSteamEntitlementChangedMessage, 0, 0);
        }, revalidateRegistered);
    if (started && settingsWindow_)
        settingsWindow_->RefreshGeneralRuntimeState();
}

int DesktopApp::Run(HINSTANCE instance, int showCommand, bool restoringExtremeGameMode)
{
    (void)showCommand;
    snowdesktop::operation_feedback::Session operationFeedback(
        &uiAnimationScheduler_, [this] {
            FlushPendingCompositionCommit();
            FlushPendingQuickNavigationCompositionCommit();
        }, [this](const std::wstring& title, const std::wstring& message,
            snowdesktop::operation_feedback::WarningAction action) {
            if (exitRequested_ || !startupInitializationComplete_ || desktopStartupPresentationPending_)
                return false;
            if (action == snowdesktop::operation_feedback::WarningAction::RestartApplication)
                return trayIconController_.ShowRestartNotification(controlHwnd_, title, message);
            return trayIconController_.ShowBalloon(controlHwnd_, {}, title, message);
        });
    snowdesktop::text_input::SetMenuHandler(
        [this](HWND window, POINT point, const snowdesktop::text_input::MenuState& state,
            snowdesktop::text_input::MenuKind kind) {
            using Command = snowdesktop::text_input::MenuCommand;
            using Kind = snowdesktop::text_input::MenuKind;
            namespace glyphs = snowdesktop::menu_fluent_glyphs;
            HMENU menu = CreatePopupMenu();
            if (!menu)
                return Command::None;
            PrepareMenuIconsForPoint(point);

            const auto add = [&](UINT id, const wchar_t* label, bool enabled,
                const wchar_t* glyph, bool quick = false) {
                AppendMenuW(menu, MF_STRING | (enabled ? 0 : MF_GRAYED), id, label);
                SetMenuItemIcon(menu, id, glyph, MenuIconFont::FluentRegular);
                if (quick) SetMenuItemQuickAction(menu, id);
            };
            add(kContextCutCommand, _LW("app.menu.cut"), state.cut, L"\uF33A", true);
            add(kContextCopyCommand, _LW("app.menu.copy"), state.copy, glyphs::kCopy, true);
            add(kContextPasteCommand, _LW("app.menu.paste"), state.paste, L"\uF2D5", true);
            add(kContextSelectAllCommand, _LW("app.menu.select_all"), state.selectAll,
                glyphs::kSelectAll, true);
            if (state.undo)
                add(kFileUndoCommand, _LW("app.menu.undo"), true, L"\uF199", true);
            if (state.redo)
                add(kFileRedoCommand, _LW("app.menu.redo"), true, L"\uF16E", true);
            if (kind != Kind::Editor)
            {
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                add(kContextWidgetOpenComponentPanel, _LW("app.interact.open_component_panel"),
                    true, glyphs::kChevronRight);
            }

            const HWND root = GetAncestor(window, GA_ROOT);
            const bool topmostEditor = kind == Kind::Editor && root &&
                (GetWindowLongPtrW(root, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
            const UINT command = ShowModernMenu(menu, point, window, false, false, nullptr,
                {}, {}, {}, nullptr, {}, topmostEditor);
            DestroyMenu(menu);
            ClearMenuIcons();
            switch (command)
            {
            case kContextCutCommand: return Command::Cut;
            case kContextCopyCommand: return Command::Copy;
            case kContextPasteCommand: return Command::Paste;
            case kContextSelectAllCommand: return Command::SelectAll;
            case kFileUndoCommand: return Command::Undo;
            case kFileRedoCommand: return Command::Redo;
            case kContextWidgetOpenComponentPanel: return Command::OpenComponentPanel;
            default: return Command::None;
            }
        });
    struct InputMenuSession{~InputMenuSession(){snowdesktop::text_input::SetMenuHandler({});}} inputMenuSession;

    const ULONGLONG startupStarted = GetTickCount64();
    const auto logStartupStage = [startupStarted](const wchar_t* stage) {
        const std::wstring message = std::wstring(L"Startup stage: ") +
            stage + L" elapsed_ms=" +
            std::to_wstring(GetTickCount64() - startupStarted);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, message.c_str());
    };

    namespace startup = snowdesktop::startup_diagnostics;
    MigrateLegacyDataPaths();
    const std::wstring startupIdentity = L"Run start version=" + Utf8ToWide(snowdesktop::ApplicationVersion()) +
        L" pid=" + std::to_wstring(GetCurrentProcessId()) +
        L" logModules=" + std::to_wstring(snowdesktop::diagnostics::enabledLogModules.load(std::memory_order_relaxed));
    WriteDiagnosticLogEntry(startupIdentity.c_str());
    logStartupStage(L"data paths ready");
    startup::Scope loadStartupLayout(L"LoadStartupLayout", true);

    {
        std::wstring langDir = GetExecutableDirectoryPath();
        langDir += L"\\lang";
        startup::Call(L"InitializeLocale", [&] { Locale::Instance().Init(langDir.c_str()); });
    }

    const auto& deployment = snowdesktop::deployment::GetRuntimeDeploymentContext();
    if (!deployment.warning.empty())
        snowdesktop::operation_feedback::Report({"app.launcher.warning", Utf8ToWide(deployment.warning), 0, true});

    LoadUsageGuidePreferences();

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_WIN95_CLASSES };
    InitCommonControlsEx(&icc);

    const HRESULT oleInitializeResult = OleInitialize(nullptr);
    if (FAILED(oleInitializeResult))
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"OleInit FAILED", DiagnosticLogLevel::Error);
        return static_cast<int>(oleInitializeResult);
    }
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"OleInit ok");

    // OleInitialize returns S_FALSE when this STA was already initialized, and
    // that successful call still requires a matching OleUninitialize. Keep the
    // pairing scoped to Run so every later bootstrap failure unwinds it too.
    struct OleUninitializeOnExit final
    {
        ~OleUninitializeOnExit() noexcept { OleUninitialize(); }
    };
    const OleUninitializeOnExit oleUninitializeOnExit;
    startup::Call(L"InitializeSettingsController", [&] { InitializeSettingsController(); });

    if (!uiAnimationScheduler_.Initialize())
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime,
            L"UiAnimationScheduler initialization failed", DiagnosticLogLevel::Error);
        return static_cast<int>(ERROR_GEN_FAILURE);
    }

    instance_ = instance;
    initialShellReadPending_ = true;

    // Resolve the persisted desktop mode before touching Explorer's icon layer.
    startup::Call(L"LoadGeneralSettingsAndApply", [&] { LoadGeneralSettingsAndApply(); });

    // Discover Explorer now, but retain its icons until our first complete
    // composition frame has been prepared. Bootstrap can take several seconds.
    // Limit separation to classic Explorer startup. Leave existing wallpaper
    // hosts and periodic desktop discovery alone (issue #29).
    const bool separateDesktop = customDesktopVisible_ && IsClassicSystemTaskbar();
    desktopWindows_ = startup::Call(L"FindDesktopWindows", [separateDesktop] {
        const auto current = FindDesktopWindows();
        return separateDesktop && CanSeparateStartupDesktop(current)
            ? SeparateStartupDesktop(current, false) : current;
    });
    if (desktopWindows_.host && IsWindow(desktopWindows_.host))
        GetWindowThreadProcessId(desktopWindows_.host,
            &desktopHostExplorerProcessId_);
    {
        wchar_t buf[256];
        wsprintfW(buf, L"Desktop: progman=%p defView=%p listView=%p host=%p",
            desktopWindows_.progman, desktopWindows_.defView,
            desktopWindows_.listView, desktopWindows_.host);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, buf);
    }
    snowdesktop::StartupAnimation startupAnimation;
    if (customDesktopVisible_)
    {
        (void)startupAnimation.Start(instance_, desktopWindows_.host,
            snowdesktop::animation::RuntimeAnimationsEnabled(),
            snowdesktop::animation::RuntimeDurationScale(),
            Locale::Instance().TrW("app.startup.starting"),
            Locale::Instance().TrW("app.startup.cancel"));
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime,
            L"Explorer icon layer retained during startup");
    }
    else
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"Native desktop selected by persisted setting");
    }

    // Create desktop overlay window as child of desktop host
    virtualLeft_ = GetSystemMetrics(SM_XVIRTUALSCREEN);
    virtualTop_ = GetSystemMetrics(SM_YVIRTUALSCREEN);
    virtualWidth_ = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    virtualHeight_ = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    BeginIconLoadGeneration();
    startup::Call(L"LoadDockSettingsAndApply", [&] { LoadDockSettingsAndApply(); });
    startup::Call(L"LoadDockUsageStats", [&] { LoadDockUsageStats(); });
    startup::Call(L"LoadLayoutSlots", [&] { LoadLayoutSlots(); });
    if (!generalSettings_.statusBar.pendingReadoutMigration || readoutLayoutOwned_)
        snowdesktop::system_readouts::ReflectPlacements(generalSettings_.statusBar, widgets_);
    loadStartupLayout.Finish();
    logStartupStage(L"layout loaded");
    if (settingsController_)
    {
        // dockEnabled is persisted in the layout document rather than the
        // general-settings file. LoadLayoutSlots has just projected the
        // authoritative runtime value into generalSettings_; publish that
        // domain before any WinUI presenter can observe the controller's
        // earlier default-false snapshot.
        (void)settingsController_->SynchronizeGeneral(generalSettings_);

        // Layout-owned Dock values override the legacy Dock settings file.
        (void)settingsController_->SynchronizeDock(dockSettings_);

        snowdesktop::DesktopDisplaySettings desktopSettings;
        desktopSettings.dockEnabled = generalSettings_.dockEnabled;
        desktopSettings.iconSpacingScale = iconSpacingScale_;
        desktopSettings.scrollingIconSpacingYScale = scrollingIconSpacingYScale_;
        desktopSettings.listRowSpacingScale = listRowSpacingScale_;
        desktopSettings.itemIconSizeScale = itemIconSizeScale_;
        desktopSettings.iconOpacity = desktopIconOpacity_;
        desktopSettings.exposedWidgetIconOpacity = exposedWidgetIconOpacity_;
        desktopSettings.titleOpacity = itemTitleRenderer_.desktopEffects.opacity;
        desktopSettings.titleShadowStrength = itemTitleRenderer_.desktopEffects.shadowStrength;
        desktopSettings.exposedWidgetTitleOpacity = itemTitleRenderer_.widgetEffects.opacity;
        desktopSettings.exposedWidgetTitleShadowStrength = itemTitleRenderer_.widgetEffects.shadowStrength;
        desktopSettings.itemFontSizeCu = itemFontSizeCu_;
        desktopSettings.listItemFontSizeCu = listItemFontSizeCu_;
        desktopSettings.fanTitleFontSizeCu = fanTitleFontSizeCu_;
        desktopSettings.itemFontWeight = static_cast<int>(itemFontWeight_);
        desktopSettings.desktopTitleLines = desktopTitleLines_;
        desktopSettings.largeFolderTitleLines = largeFolderTitleLines_;
        desktopSettings.scrollingTitleLines = scrollingTitleLines_;
        desktopSettings.titleEllipsis = titleEllipsis_;
        desktopSettings.shortcutArrowMode = shortcutArrowMode_;
        desktopSettings.groupComponentBadges = groupComponentBadges_;
        desktopSettings.beautifyFileThumbnails = beautifyFileThumbnails_;
        desktopSettings.iconShadows = iconShadows_;
        desktopSettings.iconBeautify = iconBeautifySettings_;
        (void)settingsController_->SynchronizeDesktop(
            std::move(desktopSettings));
    }
    UpdateLayoutWorkArea();
    displayTopologySignature_ = CaptureDisplayTopologySignature(&settledMonitorLayout_);

    const HWND parent = desktopWindows_.host ? desktopWindows_.host : GetDesktopWindow();
    POINT origin{ virtualLeft_, virtualTop_ };
    ScreenToClient(parent, &origin);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"SnowDesktopWindow";
    RegisterClassExW(&wc);

    {
        WNDCLASSEXW input{};
        input.cbSize = sizeof(input);
        input.lpfnWndProc = InputWndProc;
        input.hInstance = instance;
        input.hbrBackground = nullptr;
        input.lpszClassName = kInputWindowClassName;
        RegisterClassExW(&input);
    }
    {
        WNDCLASSEXW nav{};
        nav.cbSize = sizeof(nav);
        nav.style = CS_DBLCLKS;
        nav.lpfnWndProc = QuickNavigationWndProc;
        nav.hInstance = instance;
        nav.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        nav.hbrBackground = nullptr;
        nav.lpszClassName = kQuickNavigationWindowClassName;
        RegisterClassExW(&nav);
    }
    {
        WNDCLASSEXW dock{};
        dock.cbSize = sizeof(dock);
        dock.style = CS_DBLCLKS;
        dock.lpfnWndProc = FloatingDockWndProc;
        dock.hInstance = instance;
        dock.hCursor =
            LoadCursorW(nullptr, IDC_ARROW);
        dock.hbrBackground = nullptr;
        dock.lpszClassName =
            kFloatingDockWindowClassName;
        RegisterClassExW(&dock);
    }
    {
        WNDCLASSEXW popup{};
        popup.cbSize = sizeof(popup);
        popup.style = CS_DBLCLKS;
        popup.lpfnWndProc = FloatingPopupWndProc;
        popup.hInstance = instance;
        popup.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        popup.hbrBackground = nullptr;
        popup.lpszClassName = kFloatingPopupWindowClassName;
        RegisterClassExW(&popup);
    }
    {
        WNDCLASSEXW preview{};
        preview.cbSize = sizeof(preview);
        preview.lpfnWndProc = DragPreviewWndProc;
        preview.hInstance = instance;
        preview.hbrBackground = nullptr;
        preview.lpszClassName = kDragPreviewWindowClassName;
        RegisterClassExW(&preview);
    }

    hwnd_ = snowdesktop::CreateShellOverlayWindowEx(WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED,
        wc.lpszClassName, L"SnowDesktop",
        WS_POPUP, virtualLeft_, virtualTop_, virtualWidth_, virtualHeight_,
        nullptr, nullptr, instance, this);
    if (!hwnd_) { const DWORD error = GetLastError(); WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"CreateWindow FAILED", DiagnosticLogLevel::Error); return static_cast<int>(error ? error : ERROR_GEN_FAILURE); }
    // Keep the main UI window unparented while initialization can block.
    // Cross-process child windows couple the main and Explorer input queues,
    // even when the child is hidden. The startup layer has its own UI thread.
    dockWindowPreview_ = std::make_unique<DockWindowPreview>();
    if (!dockWindowPreview_->Initialize(
            instance_, uiAnimationScheduler_,
            [this](HWND window) {
                ActivateDockWindowFromPreviewAnimated(window);
            },
            [this](HWND window) {
                CloseDockWindowFromPreview(window);
            }, [this] {
                if (exitRequested_) return;
                for (const auto& host : persistentDockHosts_)
                    if (host && host->active)
                    {
                        // Keep both layers opaque during Peek. The separate
                        // insertion-anchor resolver places the target below the pair.
                        host->backdrop.SetExcludedFromPeek(true);
                        UpdateFloatingDockWindowBounds(*host, false, true);
                    }
                InvalidateDockRects();
            }, [this](POINT screen) {
                const HWND hit = snowdesktop::private_pointer::WindowAtPoint(screen);
                const HWND root = hit ? GetAncestor(hit, GA_ROOT) : nullptr;
                return (IsBaseDesktopHoverSurfaceWindow(hit) ||
                    IsPersistentDockHostWindow(hit) || IsPersistentDockHostWindow(root) ||
                    IsPersistentDockBackdropWindow(hit) || IsPersistentDockBackdropWindow(root)) &&
                    ScreenToClient(hwnd_, &screen) && GetDockContainerAtPoint(screen);
            }))
        dockWindowPreview_.reset();
    if (dockWindowPreview_)
        dockWindowPreview_->SetPeekAnchorResolver([this](HWND owner) -> HWND {
            if (auto* host = FindPersistentDockHost(owner))
                return host->backdrop.PreparePeekInsertBefore(owner);
            return owner && IsWindow(owner) ? owner : nullptr;
        });
    if (dockWindowPreview_)
        dockWindowPreview_->SetPeekActivateCallback([this](HWND window) {
            ActivateDockWindowFromPreview(window);
        });
    if (dockWindowPreview_)
        dockWindowPreview_->SetPinBorderAppearance(CurrentPersonalization());
    if (dockWindowPreview_)
        dockWindowPreview_->SetCloakRecoveryCallback([this](HWND window) { RecoverDockWindowFromPreview(window); });
    if (!CreateDesktopInputWindow(parent))
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"CreateInputWindow FAILED", DiagnosticLogLevel::Error);
        return static_cast<int>(ERROR_GEN_FAILURE);
    }
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"Window created");
    {
        wchar_t buf[256];
        wsprintfW(buf, L"Parent=%p origin=(%d,%d) size=%dx%d exStyle=0x%08X",
            parent, origin.x, origin.y, virtualWidth_, virtualHeight_,
            static_cast<unsigned>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE)));
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, buf);
    }

    if (!InitGraphics()) { WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"InitGraphics FAILED", DiagnosticLogLevel::Error); return static_cast<int>(ERROR_GEN_FAILURE); }
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"InitGraphics ok");
    InitializeDockWindowTransition();

    // Create control window for tray icon ownership
    {
        WNDCLASSEXW cwc{};
        cwc.cbSize = sizeof(cwc);
        cwc.cbWndExtra = snowdesktop::display_change::WindowBytes;
        cwc.lpfnWndProc = ControlWndProc;
        cwc.hInstance = instance;
        cwc.lpszClassName = kControlWindowClassName;
        RegisterClassExW(&cwc);
    }
    controlHwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kControlWindowClassName, L"SnowDesktopControl", WS_POPUP,
        0, 0, 1, 1, nullptr, nullptr, instance, this);
    if (!controlHwnd_)
    {
        const DWORD error = GetLastError();
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"Control window creation failed", DiagnosticLogLevel::Error);
        return static_cast<int>(error ? error : ERROR_GEN_FAILURE);
    }
    SetPropW(controlHwnd_, L"SnowDesktop.DebugProfile",
        reinterpret_cast<HANDLE>(static_cast<INT_PTR>(snowdesktop::debug_profile::Enabled() ? 1 : 2)));
    snowdesktop::touch_simulation::SetTouchPressTarget(controlHwnd_);
    snowdesktop::touch_input::RegisterTouchscreenObserver(controlHwnd_);
    if (snowdesktop::debug_profile::Enabled())
        SetPropW(controlHwnd_, (L"SnowDesktop.DebugEnvironment." +
            snowdesktop::debug_profile::Current().configuration.selectedEnvironment).c_str(),
            reinterpret_cast<HANDLE>(1));
    auto& windowSupport = snowdesktop::window_support::WindowSupport();
    windowSupport.Start();
    windowSupport.SetStatusChangedHandler([this] {
        if (settingsWindow_) settingsWindow_->RefreshGeneralRuntimeState();
    });
    windowSupport.SetAuthorizationRequestHandler([this] {
        ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(
            snowdesktop::SettingsPage::General, "general.windowSupport"));
    });
    windowSupport.SetPointerCallback([this](const snowdesktop::window_support::protocol::PointerEvent& event) {
        if (snowdesktop::private_pointer::Active()) return;
        floatingDockEdgeSwipeMouseActivity_.store(true, std::memory_order_relaxed);
        const bool touchPress = (event.flags & snowdesktop::window_support::PointerTouchPress) != 0;
        // A touch can replace its menu before the global observer delivers the press.
        if (touchPress && snowdesktop::modern_menu::ActiveMenuOpenedAfterObservedPress(event.time))
            return;
        if ((touchPress || event.message == WM_LBUTTONDOWN) && !dockActivationIntent_.expired())
            ObserveDockActivationSelection(WindowFromPoint(event.point), event.time, true);
        if (event.message == WM_LBUTTONDOWN)
            snowdesktop::diagnostics::window_order::ObservePress(
                uiAnimationScheduler_, statusBar_.get(), event.point, event.time);
        // Local events only wake the original live sampler. Replaying their
        // queued positions/buttons can turn a completed gesture into a fresh
        // outside click. Remote events supply otherwise inaccessible input.
        if (!touchPress && snowdesktop::window_support::WindowSupport().Resolve(
            snowdesktop::window_support::Capability::PointerObservation).provider ==
            snowdesktop::window_support::Provider::Helper)
        {
            if (dockWindowPreview_) dockWindowPreview_->ObserveForwardedPointer(event.message, event.time);
            // The full view can move the point of the handled fan press outside
            // the popup. Apply the popup's generation cutoff to Dock dismissal too.
            const bool staleFanPress = event.message == WM_LBUTTONDOWN && popupFanShowAll_ &&
                popupAnchoredToDock_ && IsCollectionPopupHostedByFloatingWindow() &&
                static_cast<LONG>(event.time - floatingPopupPointerGenerationStartedAt_) <= 0;
            if (!staleFanPress) UpdateFloatingDockEdgeSwipe();
        }
        const bool down = event.message == WM_LBUTTONDOWN || event.message == WM_RBUTTONDOWN ||
            event.message == WM_MBUTTONDOWN || event.message == WM_XBUTTONDOWN;
        if (down && widgetEngine_)
        {
            const HWND pressedWindow =
                snowdesktop::private_pointer::WindowAtPoint(event.point);
            DWORD pressedProcess = 0;
            if (pressedWindow)
                GetWindowThreadProcessId(pressedWindow, &pressedProcess);
            if (pressedProcess != 0 && pressedProcess != GetCurrentProcessId())
            {
                std::optional<std::chrono::steady_clock::time_point> openedBefore;
                if (event.time != 0)
                {
                    const DWORD age = static_cast<DWORD>(GetTickCount() - event.time);
                    openedBefore = std::chrono::steady_clock::now() -
                        std::chrono::milliseconds(age);
                }
                widgetEngine_->DismissExpandedSelects({}, {}, {}, 0, 0, 1, openedBefore);
            }
        }
        if (down && dockWindowPreview_ && dockWindowPreview_->TouchOpened() &&
            !dockWindowPreview_->ContainsInteractionPoint(event.point) &&
            !PtInRect(&dockWindowPreviewAnchorScreen_, event.point))
            HideDockWindowPreview();
        if (down && floatingPopupHwnd_ && IsWindowVisible(floatingPopupHwnd_) &&
            static_cast<LONG>(event.time - floatingPopupPointerGenerationStartedAt_) > 0)
            HandleFloatingPopupExternalPointerDown(floatingPopupMouseHookGeneration_,
                snowdesktop::floating_popup_rules::PackScreenPoint(event.point));

        // Explorer can already be foreground, so a foreground change cannot
        // be used as the desktop click signal. Leave its input untouched.
        if (down && NativeStorageActive() && nativeWidgets_ &&
            IsBaseDesktopHoverSurfaceWindow(snowdesktop::private_pointer::WindowAtPoint(event.point)))
            HandleNativeStorageInput(nullptr, {}, event.message, 0, 0, event.point);

        if (!touchPress || dragSession_.HasContext() || dragDropController_.IsTransportActive()) return;
        const HWND target = snowdesktop::private_pointer::WindowAtPoint(event.point);
        if (!target || IsDesktopInteractionSurfaceWindow(target) || IsFolderPreviewSearchImeWindow(target) ||
            filePreview_.IsPreviewWindow(target) || quickNavigation_->externalDialogActive) return;
        const HWND owner = GetAncestor(target, GA_ROOTOWNER);
        DWORD process = 0, ownerProcess = 0;
        GetWindowThreadProcessId(target, &process);
        if (owner) GetWindowThreadProcessId(owner, &ownerProcess);
        if (!process || ((process == GetCurrentProcessId() || ownerProcess == GetCurrentProcessId()) &&
            !IsSettingsApplicationWindow(target))) return;

        const HMONITOR monitor = MonitorFromPoint(event.point, MONITOR_DEFAULTTONULL);
        if ((systemPanel_ && systemPanel_->RetainsExternalTouch(target, event.point)) ||
            (monitor && statusBar_ && statusBar_->ContainsTrayMenuPoint(monitor, event.point)) ||
            (dockStartMenu_ && dockStartMenu_->ContainsPoint(event.point))) return;

        if (HasActiveContextMenuSession()) DismissActiveContextMenuForPopupTransition();
        const snowdesktop::touch_input::RoutedTouch contact(event.point, MK_LBUTTON);
        if (dockWindowPreview_ && dockWindowPreview_->TouchOpened()) HideDockWindowPreview();
        OnMouseLeave();
        // The observer still owns this sample, including its touch position and press state.
        UpdateFloatingDockEdgeSwipe();
        if (statusBar_) statusBar_->DismissTemporaryReveal(nullptr);
        CancelStatusBarActivation(nullptr, false);
        if (quickNavigation_->open) CloseQuickNavigation(false);
        if (dockStartMenu_ && dockStartMenu_->Active()) dockStartMenu_->Cancel(true);
        ClearSelectionForExternalWindow(target);
    });
    uiAnimationScheduler_.ScheduleInterval(25, [this](snowdesktop::UiScheduleToken) {
        ObserveDesktopModifierPassthrough();
        snowdesktop::window_support::WindowSupport().Poll();
    });
    uiAnimationScheduler_.ScheduleInterval(400, [this](snowdesktop::UiScheduleToken) {
        SyncTouchEdgeWindows();
    });
    taskbarRestartMsg_ = RegisterWindowMessageW(L"TaskbarCreated");
    systemTaskbarTaskViewStateMsg_ = RegisterWindowMessageW(
        L"SnowDesktop.Taskbar.Dynamic.TaskView.v1");

    // Create DComp target and initial surface
    if (const HRESULT result = dcompDevice_->CreateTargetForHwnd(hwnd_, FALSE, &dcompTarget_); FAILED(result))
        { WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"CreateTargetForHwnd FAILED", DiagnosticLogLevel::Error); return static_cast<int>(result); }
    if (const HRESULT result = dcompDevice_->CreateVisual(&dcompVisual_); FAILED(result))
        { WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"CreateVisual FAILED", DiagnosticLogLevel::Error); return static_cast<int>(result); }
    dcompTarget_->SetRoot(dcompVisual_.Get());
    if (const HRESULT result = EnsureDesktopOutputComposition(); FAILED(result))
        { WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"CreateCompositionSurface FAILED", DiagnosticLogLevel::Error); return static_cast<int>(result); }
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"Composition target ready");

    LoadCategorySettingsAndApply();
    GetDemoIdentityIconDirectory();
    StartDemoIconLoader();
    logStartupStage(L"graphics ready");

    // Register the complete strip before Shell items/widgets are placed. The
    // bar stays hidden until the same handoff as the desktop and Dock, but its
    // approved work area and merged geometry must already be authoritative.
    systemDataProvider_ = std::make_shared<
        snowdesktop::widget_runtime::WidgetSystemDataProvider>();
    EnsureScreenTimeTracker();
    systemDataProvider_->SetScreenTimeSampleSource([this] {
        snowdesktop::widget_runtime::WidgetScreenTimeDataSnapshot snapshot;
        if (!screenTime_) return snapshot;
        const auto today = screenTime_->Today();
        snapshot.enabled = today.enabled;
        snapshot.totalSeconds = today.totalSeconds;
        snapshot.hours = today.hours;
        snapshot.apps.reserve(today.apps.size());
        for (const auto& app : today.apps)
            snapshot.apps.push_back(
                snowdesktop::widget_runtime::MakeScreenTimeAppSnapshot(
                    app.name, app.seconds, app.identity));
        return snapshot;
    });
    SyncStatusBar();
    if (!UpdateLayoutWorkArea())
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"Startup AppBar work area unavailable",
            DiagnosticLogLevel::Error);
        return static_cast<int>(ERROR_GEN_FAILURE);
    }
    displayTopologySignature_ = CaptureDisplayTopologySignature(&settledMonitorLayout_);
    logStartupStage(L"bar work area ready");

    // Use the same placement pipeline as runtime refreshes so a desktop that
    // already contains more items than the visible grids can create virtual
    // overflow pages during the initial load.
    {
        startup::Scope initialDesktopLoad(L"InitialDesktopLoad", true);
        startup::Call(L"StartInitialShellRead", [&] { StartInitialShellRead(); });
        startup::Call(L"PollInitialShellRead", [&] {
            PollInitialShellRead();
        });
        if (!desktopItemsReady_)
        {
            // Show the saved widgets/layout while Shell is still reading. Do not
            // feed an empty snapshot into placement, pruning or persistence.
            LayoutItems();
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime,
                L"Startup Shell read pending; saved widgets shown, desktop items deferred");
        }
        startup::Call(L"StartIconLoader", [&] { StartIconLoader(); });
    }
    logStartupStage(desktopItemsReady_
        ? L"desktop items ready" : L"desktop items deferred");

    // App icon
    if (HICON appIcon = LoadAppIcon())
    {
        SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(appIcon));
        SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(appIcon));
    }

    RegisterShellChangeNotifications();
    StartRecycleBinWatcher();
    RegisterOleDropTarget();
    LoadNavigationSettingsAndApply();
    snowdesktop::EmergencyRestartHotkey().Apply(generalSettings_.forceRestartHotkeyEnabled,
        generalSettings_.forceRestartHotkeyModifiers, generalSettings_.forceRestartHotkeyVirtualKey);
    if (!snowdesktop::touch_simulation::Configure(generalSettings_.touchSimulationEnabled,
            generalSettings_.touchSimulationModifiers, generalSettings_.touchSimulationKey))
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input,
            L"Mouse-to-touch simulation could not start", DiagnosticLogLevel::Warning);
    snowdesktop::SoftwareDesktopHotkey().Apply(controlHwnd_, generalSettings_);
    ApplyFloatingDockHotkey();
    ApplyDesktopPassthroughHotkey();
    if (restoringExtremeGameMode)
        GetWindowThreadProcessId(GetForegroundWindow(), &gameMode_.suppressedProcess);
    ApplyGameModeSettings();
    ApplyWindowEdgeRevealSettings();

    filePreview_.Start();

    // Timers
    SetTimer(hwnd_, kRecycleBinPollTimerId, kRecycleBinPollIntervalMs, nullptr);
    SetTimer(controlHwnd_, kDesktopHostWatchTimerId, kDesktopHostWatchIntervalMs, nullptr);
    SetTimer(hwnd_, kWidgetRefreshTimerId, kWidgetRefreshIntervalMs, nullptr);
    RegisterScreenTimeNotifications(controlHwnd_);
    SetTimer(hwnd_, kTaskbarRevealGuardTimerId,
        kTaskbarRevealGuardIntervalMs, nullptr);
    StartDockForegroundMonitor();

    const std::filesystem::path executableDirectory(
        GetExecutableDirectoryPath());
    steamEntitlementService_ =
        std::make_unique<snowdesktop::steam_entitlement::Service>(
            executableDirectory / L"SnowDesktopSteamBridge.exe",
            std::filesystem::path(snowdesktop::deployment::
                GetRuntimeFilePath(L"steam_api64.dll")),
            std::filesystem::path(
                GetDataFilePath(L"SnowDesktop.entitlement.bin")));

    steamPresenceService_ = std::make_unique<snowdesktop::steam_presence::Service>(
        executableDirectory / L"SnowDesktopSteamBridge.exe");
    UpdateSteamPresence();

    snowdesktop::winui::SettingsWindowHostOptions settingsHostOptions;
    settingsHostOptions.largeIconSettings = [this](auto request) { return EditLargeIcon(std::move(request)); };
    settingsHostOptions.iconAppearance = [this](auto request) { return EditIconAppearance(std::move(request)); };
    settingsHostOptions.iconLibrary = [this](auto request) { return EditIconLibrary(std::move(request)); };
    settingsHostOptions.windowTitle = _LW("app.settings.title");
    settingsHostOptions.localize = [](std::string_view key) {
        const std::string ownedKey(key);
        return std::wstring(Locale::Instance().TrW(ownedKey.c_str()));
    };
    settingsHostOptions.languageCatalog = []() {
        std::vector<std::pair<std::string, std::wstring>> languages;
        for (const auto& language :
            Locale::Instance().GetAvailableLanguages())
        {
            languages.emplace_back(language.code,
                Utf8ToWide(Locale::Instance().GetLanguageSelectionLabel(
                    language.code)));
        }
        return languages;
    };
    settingsHostOptions.searchInput = [this]() { return BuildSettingsSearchInput(); };
    settingsHostOptions.homeAboutStatus = [this](
        std::uint64_t generation,
        std::uint64_t) {
        return BuildHomeAboutStatus(generation);
    };
    settingsHostOptions.appliedFont = [] {
        const auto applied = snowdesktop::app_fonts::current.load();
        return applied ? applied->selection : snowdesktop::app_fonts::Selection{};
    };
    settingsHostOptions.startupConflict = [this]() {
        using snowdesktop::winui::GeneralStartupConflict;
        using snowdesktop::winui::GeneralStartupConflictKind;

        GeneralStartupConflict conflict;
        const snowdesktop::AutoStartQueryResult state =
            settingsAutoStartState_;
        const snowdesktop::AutoStartOwnershipNotice notice =
            snowdesktop::ClassifyAutoStartOwnershipNotice(
                state.stateKnown, state.taskStatus,
                state.taskOwnedByCurrentDeployment, state.taskOwner);
        if (notice == snowdesktop::AutoStartOwnershipNotice::OtherVersion)
        {
            conflict.kind =
                GeneralStartupConflictKind::NonPackagedVersionOwnsStartup;
            conflict.ownerCommand = state.ownerCommand;
        }
        else if (notice ==
            snowdesktop::AutoStartOwnershipNotice::InstalledVersion)
        {
            conflict.kind =
                GeneralStartupConflictKind::InstalledVersionOwnsStartup;
        }
        return conflict;
    };
    settingsHostOptions.thermalReadings = [this, detection = std::make_shared<snowdesktop::ThermalDetection>()](
        bool start, bool authorizationChanged) {
        return detection->Query(systemDataProvider_, generalSettings_.statusBar.gpuAdapterId, start, authorizationChanged);
    };
    settingsHostOptions.windowSupportStatus = [] {
        return snowdesktop::window_support::WindowSupport().Status();
    };
    settingsHostOptions.configureWindowSupport = [](bool enabled, HWND owner) {
        using namespace snowdesktop::window_support;
        WindowSupport().Configure(enabled, owner, [enabled](DWORD error) {
            if (error && error != ERROR_CANCELLED)
                NotifyWindowActionFailure(enabled ? WindowAction::ConfigureSupport : WindowAction::RevokeSupport, error);
        });
    };
    settingsHostOptions.advancedFeatureStatus = [this]() {
        return steamEntitlementService_
            ? ToGeneralAdvancedFeatureStatus(
                  steamEntitlementService_->Current(),
                  snowdesktop::deployment::GetRuntimeDeploymentContext().kind)
            : snowdesktop::winui::GeneralAdvancedFeatureStatus{};
    };
    settingsHostOptions.registerAdvancedFeatures = [this]() {
        StartSteamEntitlementRegistration();
    };
    settingsHostOptions.steamRoom = [this](snowdesktop::steam_room::Command command) {
        return widgetEngine_ ? widgetEngine_->ControlSteamRoom(command) : snowdesktop::steam_room::Status{};
    };
    settingsHostOptions.resetAdvancedFeatures = [this]() {
        const bool reset = steamEntitlementService_ &&
            steamEntitlementService_->ResetRegistration();
        if (controlHwnd_)
            PostMessageW(controlHwnd_, kSteamEntitlementChangedMessage, 0, 0);
        return reset;
    };
    settingsHostOptions.pageLayoutPage.capture = [this]() {
        return CapturePageLayoutSnapshot();
    };
    settingsHostOptions.pageLayoutPage.analyzeRemoval = [this](const std::wstring& id) {
        return AnalyzePageRemoval(id);
    };
    settingsHostOptions.pageLayoutPage.renamePage = [this](std::uint64_t revision,
        const std::wstring& id, const std::wstring& name) {
        return RenamePage(revision, id, name);
    };
    settingsHostOptions.pageLayoutPage.removePage = [this](std::uint64_t revision, const std::wstring& id) {
        return RemovePage(revision, id);
    };
    settingsHostOptions.pageLayoutPage.analyzeGrid = [this](
        const std::wstring& pageId, int columns, int rows) {
        return AnalyzePageGridChange(pageId, columns, rows);
    };
    settingsHostOptions.pageLayoutPage.applyOrder = [this](
        std::uint64_t expectedRevision,
        const std::vector<std::wstring>& pageIds) {
        return ApplyPageOrderFromSettings(expectedRevision, pageIds);
    };
    settingsHostOptions.pageLayoutPage.applyGrid = [this](
        std::uint64_t expectedRevision,
        const std::wstring& pageId, int columns, int rows) {
        return ApplyPageGridFromSettings(
            expectedRevision, pageId, columns, rows);
    };
    settingsHostOptions.pageLayoutPage.addPage = [this](
        std::uint64_t expectedRevision) {
        return AddPageFromSettings(expectedRevision);
    };
    const auto settingsExternalRefresh = std::make_shared<snowdesktop::SettingsExternalStateRefresh>();
    settingsHostOptions.refreshExternalStateAsync = [this, settingsExternalRefresh](std::function<void()> complete) {
        if (!settingsController_)
        {
            complete();
            return;
        }
        // Task Scheduler RPC and legacy registration reconciliation own only
        // platform state. Never lend a worker the application or controller.
        if (settingsExternalRefresh->Request(std::move(complete)))
        {
            const auto mutationRevision = settingsAutoStartMutationRevision_;
            const bool submitted = shellModelWork_.Submit(L"settings-auto-start",
                [] { return QueryAutoStartState(); },
                [this, settingsExternalRefresh, mutationRevision](snowdesktop::AutoStartQueryResult state) {
                    if (mutationRevision != settingsAutoStartMutationRevision_)
                    {
                        settingsExternalRefresh->Complete();
                        return;
                    }
                    settingsAutoStartState_ = std::move(state);
                    if (settingsController_ && settingsAutoStartState_.stateKnown)
                    {
                        generalSettings_.autoStartEnabled = settingsAutoStartState_.enabled;
                        generalSettings_.autoStartPriority = settingsAutoStartState_.priority;
                        settingsController_->SynchronizeAutoStart(
                            generalSettings_.autoStartEnabled, generalSettings_.autoStartPriority);
                    }
                    settingsExternalRefresh->Complete();
                }, controlHwnd_ ? controlHwnd_ : hwnd_, kBackgroundShellReadyMessage);
            if (!submitted) settingsExternalRefresh->Complete();
        }

        snowdesktop::DesktopDisplaySettings desktop;
        desktop.dockEnabled = generalSettings_.dockEnabled;
        desktop.iconSpacingScale = iconSpacingScale_;
        desktop.scrollingIconSpacingYScale = scrollingIconSpacingYScale_;
        desktop.listRowSpacingScale = listRowSpacingScale_;
        desktop.itemIconSizeScale = itemIconSizeScale_;
        desktop.iconOpacity = desktopIconOpacity_;
        desktop.exposedWidgetIconOpacity = exposedWidgetIconOpacity_;
        desktop.titleOpacity = itemTitleRenderer_.desktopEffects.opacity;
        desktop.titleShadowStrength = itemTitleRenderer_.desktopEffects.shadowStrength;
        desktop.exposedWidgetTitleOpacity = itemTitleRenderer_.widgetEffects.opacity;
        desktop.exposedWidgetTitleShadowStrength = itemTitleRenderer_.widgetEffects.shadowStrength;
        desktop.itemFontSizeCu = itemFontSizeCu_;
        desktop.listItemFontSizeCu = listItemFontSizeCu_;
        desktop.fanTitleFontSizeCu = fanTitleFontSizeCu_;
        desktop.itemFontWeight = static_cast<int>(itemFontWeight_);
        desktop.desktopTitleLines = desktopTitleLines_;
        desktop.largeFolderTitleLines = largeFolderTitleLines_;
        desktop.scrollingTitleLines = scrollingTitleLines_;
        desktop.titleEllipsis = titleEllipsis_;
        desktop.shortcutArrowMode = shortcutArrowMode_;
        desktop.groupComponentBadges = groupComponentBadges_;
        desktop.beautifyFileThumbnails = beautifyFileThumbnails_;
        desktop.iconShadows = iconShadows_;
        desktop.iconBeautify = iconBeautifySettings_;
        (void)settingsController_->SynchronizeDesktop(std::move(desktop));
        SyncSystemTaskbarSettingsFromWindows();
    };
    settingsHostOptions.diagnosticLogPath = snowdesktop::data_paths::GetDiagnosticLogPath;
    settingsHostOptions.debugVisible = [this]() {
        return snowdesktop::debug_profile::Enabled() || !initializationExperimentDirectory_.empty();
    };
    settingsHostOptions.modPages = [] {
        snowdesktop::winui::SettingsWindowHostOptions::ModPages pages;
        for (const auto& package : WidgetEngine::ListWidgetPackages())
            if (package.enabled && package.active && package.manifest.singleInstance &&
                !package.manifest.instanceSettings.empty())
                pages.push_back({WidgetEngine::SingleInstanceId(package.manifest.id),
                    WidgetEngine::GetWidgetDisplayName(Utf8ToWide(package.manifest.id)),
                    Utf8ToWide(package.manifest.settingsPageIcon), package.manifest.settingsPageInNavigation});
        return pages;
    };
    settingsHostOptions.widgetLocation = [this](std::wstring id, std::string requested) -> std::pair<std::wstring, std::wstring> {
        const auto index = FindWidgetIndexById(id);
        if (!widgetEngine_ || index >= widgets_.size()) return {};
        const auto& placement = widgets_[index].barPlacement;
        const auto package = WidgetEngine::GetWidgetPackage(widgets_[index].packageId);
        if (!package || !package->manifest.singleInstance) return {};
        const std::string_view surface = snowdesktop::lua_stack::SettingsSurface(widgets_, widgets_[index], requested);
        if (surface.empty()) return {};
        std::wstring label = _LW(surface == "desktop" ? "app.widget_preview.desktop" :
            surface == "dock" ? "settings.nav.dock" : "settings.nav.statusBar");
        if (surface != "desktop" && !placement.choice.empty())
            label += L" · " + widgetEngine_->BarChoiceTitle(id, placement.choice);
        return {widgetEngine_->ModSettingsTarget(id), std::move(label)};
    };
    settingsHostOptions.ensureWidgetSettingsInstance = [this](
        std::wstring_view instanceId) {
        if (!widgetEngine_ || instanceId.empty())
            return false;
        if (instanceId.starts_with(L"mod-"))
        {
            const std::wstring id(instanceId.substr(4));
            const auto package = WidgetEngine::GetWidgetPackage(id);
            return package && package->active && package->enabled &&
                package->manifest.singleInstance && !package->manifest.instanceSettings.empty() &&
                WidgetEngine::SingleInstanceId(package->manifest.id) == instanceId &&
                widgetEngine_->EnsureWidgetLoaded(std::wstring(instanceId), id);
        }
        const std::size_t index = FindWidgetIndexById(
            std::wstring(instanceId));
        if (index >= widgets_.size() ||
            widgets_[index].type != DesktopWidgetType::LuaScript)
        {
            return false;
        }
        return widgetEngine_->EnsureWidgetLoaded(
            widgets_[index].id, widgets_[index].packageId);
    };
    settingsHostOptions.backupDataPage.commitLayoutRestore = [this](
        snowdesktop::winui::LayoutRestorePayload payload,
        std::function<void(snowdesktop::SettingsActionResult)> completion) {
        return CommitLayoutRestore(std::move(payload), std::move(completion));
    };
    settingsHostOptions.backupDataPage.allowDataOperations = [this]() {
        return initializationExperimentDirectory_.empty()
            ? snowdesktop::SettingsActionResult::Success()
            : snowdesktop::SettingsActionResult::Failure(
                  _LW("settings.debug.initialization.backupBlocked"));
    };

    settingsHostOptions.widgetsPage.locale = []() {
        return Locale::Instance().GetEffectiveLanguage();
    };
    settingsHostOptions.widgetsPage.instances = [this]() {
        std::vector<snowdesktop::winui::WidgetsPageHostInstance> instances;
        instances.reserve(widgets_.size());
        for (const auto& widget : widgets_)
        {
            if (widget.type != DesktopWidgetType::LuaScript)
                continue;
            snowdesktop::winui::WidgetsPageHostInstance instance;
            instance.instanceId = widget.id;
            instance.packageId = widget.packageId;
            instance.displayName = widget.title;
            if (widgetSettingsBackend_)
            {
                snowdesktop::widget_runtime::
                    WidgetSettingsBackendDescriptor descriptor;
                const auto described = widgetSettingsBackend_->Describe(
                    widget.id, descriptor);
                instance.settingsAvailable = described.Succeeded() &&
                    (!descriptor.manifestFields.empty() ||
                        !descriptor.scriptFields.empty());
            }
            instances.push_back(std::move(instance));
        }
        return instances;
    };
    settingsHostOptions.widgetsPage.developerOverridesVisible = [] { return true; };
    settingsHostOptions.widgetsPage.openDevelopmentFolder = [this]() {
        const auto paths = WidgetEngine::GetWidgetPackagePaths();
        if (!snowdesktop::ShellLaunchWorker::ExecuteInteractive(
                controlHwnd_, paths.development.wstring(), nullptr))
        {
            return snowdesktop::winui::WidgetsPageHostOperationResult::
                Failure(_LW(
                    "settings.about.link.openFailed"));
        }
        return snowdesktop::winui::WidgetsPageHostOperationResult::Success(
            false);
    };
    settingsHostOptions.widgetsPage.developmentProjectCreated = [this](
        const std::filesystem::path& projectRoot) {
        if (!projectRoot.empty())
        {
            (void)snowdesktop::ShellLaunchWorker::ExecuteInteractive(
                controlHwnd_, projectRoot.wstring(), nullptr);
        }
        if (settingsWindow_)
        {
            ShowSettingsWindow(
                snowdesktop::SettingsRoute::ForPage(
                    snowdesktop::SettingsPage::DeveloperTools));
        }
    };
    settingsHostOptions.widgetsPage.canPublishDevelopmentPackage = []() {
        return IsSteamWorkshopPublisherAvailable();
    };
    settingsHostOptions.widgetsPage.workshopAvailable = []() {
        return WidgetEngine::IsSteamWorkshopBridgeAvailable();
    };
    settingsHostOptions.widgetsPage.publishDevelopmentPackage = [](
        const std::filesystem::path& projectDirectory) {
        const auto paths = WidgetEngine::GetWidgetPackagePaths();
        if (!LaunchSteamWorkshopPublisher(
                paths.development, projectDirectory))
        {
            return snowdesktop::winui::WidgetsPageHostOperationResult::
                Failure(_LW(
                    "app.settings.widgets_publisher_launch_failed"));
        }
        return snowdesktop::winui::WidgetsPageHostOperationResult::Success(
            false);
    };
    settingsHostOptions.widgetsPage.openWorkshopItem = [this](
        std::string_view externalItemId) {
        const std::string publishedFileId =
            snowdesktop::widget::SteamPublishedFileId(externalItemId);
        if (publishedFileId.empty())
        {
            return snowdesktop::winui::WidgetsPageHostOperationResult::
                Failure(_LW("settings.widgets.workshop.openFailed"));
        }
        const std::wstring client =
            snowdesktop::SnowDesktopSteamCommunityItemClientUrl(
                publishedFileId);
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(controlHwnd_, L"open",
                client.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        {
            const std::wstring web =
                snowdesktop::SnowDesktopSteamCommunityItemUrl(
                    publishedFileId);
            if (reinterpret_cast<INT_PTR>(ShellExecuteW(controlHwnd_, L"open",
                    web.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            {
                return snowdesktop::winui::WidgetsPageHostOperationResult::
                    Failure(_LW(
                        "settings.widgets.workshop.openFailed"));
            }
        }
        return snowdesktop::winui::WidgetsPageHostOperationResult::Success(
            false);
    };
    settingsHostOptions.widgetsPage.openWorkshop = [this](
        std::string_view) {
        if (!OpenSteamWorkshop())
            return snowdesktop::winui::WidgetsPageHostOperationResult::
                Failure(_LW("settings.widgets.workshop.openFailed"));
        return snowdesktop::winui::WidgetsPageHostOperationResult::Success(
            false);
    };
    settingsHostOptions.widgetsPage.addPackageToDesktop = [this](
        std::wstring_view packageId) {
        if (!AddLuaWidgetAt(POINT{-32000, -32000}, std::wstring(packageId)))
        {
            return snowdesktop::winui::WidgetsPageHostOperationResult::
                Failure(_LW("app.settings.widgets_add_to_desktop_failed"));
        }
        return snowdesktop::winui::WidgetsPageHostOperationResult::Success();
    };
    settingsHostOptions.widgetsPage.canSynchronizeSource = [](
        std::string_view sourceId) {
        return sourceId == "steam-workshop" &&
            WidgetEngine::IsSteamWorkshopBridgeAvailable();
    };
    settingsHostOptions.widgetsPage.synchronizeSource = [this](
        std::uint64_t,
        std::uint64_t,
        std::string sourceId,
        snowdesktop::winui::WidgetsPageBackendOptions::AsyncCompletion done) {
        if (sourceId != "steam-workshop")
        {
            done(snowdesktop::winui::WidgetsPageHostOperationResult::Failure(
                _LW("settings.widgets.source.syncFailed")));
            return;
        }
        {
            std::lock_guard lock(
                steamWorkshopSubscriptionPollState_->mutex);
            SteamWorkshopSubscriptionPollState::SettingsCompletion
                completion;
            // A background query may return before package validation ends.
            completion.queryId = steamWorkshopSubscriptionPollState_->nextQueryId;
            completion.done = std::move(done);
            steamWorkshopSubscriptionPollState_->settingsCompletions.
                push_back(std::move(completion));
        }
        PollSteamWorkshopSubscriptions(true);
    };
    settingsHostOptions.widgetsPage.unsubscribeWorkshop = [this](
        std::string packageId,
        std::string externalItemId,
        snowdesktop::winui::WidgetsPageBackendOptions::AsyncCompletion done) {
        using snowdesktop::winui::WidgetsPageHostOperationResult;
        const std::string publishedFileId = snowdesktop::widget::
            SteamPublishedFileId(externalItemId);
        if (publishedFileId.empty() || !applicationControlRuntime_)
        {
            done(WidgetsPageHostOperationResult::Failure(
                _LW("settings.widgets.source.syncFailed")));
            return;
        }
        auto& ownerTasks = applicationControlRuntime_->settingsOwnerTasks;
        if (!ownerTasks)
            ownerTasks = std::make_unique<snowdesktop::settings_ipc::Channel>();
        // The confirmed removal belongs to the host even if Settings closes
        // while Steam is responding.
        const auto removeLocally = [this, post = ownerTasks->Poster(),
            packageId = std::move(packageId), publishedFileId, done](
                bool unsubscribed, std::wstring successMessage) {
            std::wstring failureMessage = unsubscribed
                ? _LW("settings.widgets.workshop.unsubscribeNotReconciled")
                : _LW("app.settings.widgets_error_operation_failed");
            const bool scheduled = post([this, packageId, publishedFileId, done,
                successMessage = std::move(successMessage), failureMessage]() mutable {
                std::string error;
                const bool removed = widgetEngine_ && widgetEngine_->UninstallWidgetPackage(
                    packageId, error, true, publishedFileId);
                if (widgetEngine_) ReloadItems(false);
                if (settingsWindow_) settingsWindow_->RefreshWidgetsPage();
                if (!done) return;
                if (removed)
                    done(WidgetsPageHostOperationResult::Success(true, std::move(successMessage)));
                else
                {
                    if (!error.empty()) failureMessage += L" " + Utf8ToWide(error);
                    done(WidgetsPageHostOperationResult::Failure(std::move(failureMessage)));
                }
            });
            if (!scheduled && done)
                done(WidgetsPageHostOperationResult::Failure(std::move(failureMessage)));
        };
        const auto accountId = snowdesktop::widget::ReadSteamActiveUserAccountId();
        if (accountId.empty())
        {
            removeLocally(false, _LW("settings.widgets.workshop.uninstalledOffline"));
            return;
        }
        std::thread([removeLocally, externalItemId = std::move(externalItemId),
                        accountId, done = std::move(done)] {
            const auto result = WidgetEngine::UnsubscribeSteamWorkshopItem(externalItemId, accountId);
            if (result.succeeded)
                removeLocally(true, {});
            else if (result.errorCode == "item_not_subscribed_for_account")
                removeLocally(false, _LW("settings.widgets.workshop.notSubscribedForAccount"));
            else if (result.errorCode == "steam_not_logged_on" ||
                     result.errorCode == "steam_init_failed")
                removeLocally(false, _LW("settings.widgets.workshop.uninstalledOffline"));
            else if (done)
            {
                auto message = Utf8ToWide(result.error);
                if (result.errorCode == "steam_account_changed")
                    message = _LW("settings.widgets.workshop.accountChanged");
                done(WidgetsPageHostOperationResult::Failure(std::move(message)));
            }
        }).detach();
    };
    // Subscription queries do not expose a cooperative abort. The WinUI page
    // may detach its visible synchronization task, while its outstanding
    // operation ledger stays busy until this authoritative poll completes;
    // package mutations therefore cannot overlap the reconciliation.
    settingsHostOptions.widgetsPage.hostStateChanged = [this]() {
        ReloadItems(false);
        if (settingsWindow_)
            settingsWindow_->RefreshWidgetsPage();
    };

    settingsWindow_ = std::make_unique<SettingsWindow>();
    if (!settingsController_ ||
        !settingsWindow_->Init(instance, *settingsController_, nullptr,
            std::move(settingsHostOptions)))
    {
        std::wstring message =
            L"WinUI SettingsWindow startup initialization failed";
        if (settingsWindow_ && !settingsWindow_->LastError().empty())
        {
            message += L": ";
            message += settingsWindow_->LastError();
        }
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, message.c_str(), DiagnosticLogLevel::Warning);
    }
    StartSteamEntitlementRegistration(true);

    widgetEngine_ = std::make_unique<WidgetEngine>();
    widgetEngine_->EnableHostedInteractionTooltips();
    widgetEngine_->SetSystemDataProvider(systemDataProvider_);
    if (widgetEngine_->Init(d2dContext_.Get(), dwriteFactory_.Get()))
    {
        for (const auto& widget : widgets_)
            WidgetEngine::RememberBuiltinUse(widget.packageId);
        widgetEngine_->SetSettingsSurfaceProvider([this](const std::wstring& id, std::string_view requested) -> std::string {
            const auto index = FindWidgetIndexById(id);
            return index < widgets_.size() ? snowdesktop::lua_stack::SettingsSurface(widgets_, widgets_[index], requested) : "desktop";
        });
        widgetEngine_->SetMonitorRoleProvider([this](HMONITOR monitor) -> std::string {
            const auto role = BarRoleForMonitor(monitor);
            return role == BarMonitorRole::Last ? "last" : role == BarMonitorRole::Other ? "other" : "first";
        });
        widgetEngine_->SetBarChoiceProvider([this](const std::wstring& id) {
            if (barWidgetDrop_ && barWidgetDrop_->draggedId == id && !barWidgetDrop_->choice.empty())
                return barWidgetDrop_->choice;
            const auto index = FindWidgetIndexById(id);
            return index < widgets_.size() ? widgets_[index].barPlacement.choice : std::string{};
        });
        widgetEngine_->SetDesktopSnapshotProvider([this]() {
            return BuildLuaDesktopSnapshot(false);
        });
        widgetEngine_->SetSelectionProvider([this]() {
            return BuildLuaDesktopSnapshot(true);
        });
        widgetEngine_->SetWidgetSelectedProvider(
            [this](const std::wstring& widgetId) {
                for (const auto& widget : widgets_)
                    if (widget.id == widgetId &&
                        widget.type == DesktopWidgetType::LuaScript)
                        return ResolveLuaWidgetFrameOwner(widget).selected;
                return false;
            });
        widgetEngine_->SetSelectedWidgetPackageProvider(
            [this]() {
                std::wstring selectedPackageId;
                int selectedCount = 0;
                for (const auto& widget : widgets_)
                {
                    if (!widget.selected)
                        continue;
                    ++selectedCount;
                    if (const auto* content = ResolveLuaWidgetContent(&widget))
                        selectedPackageId = content->packageId;
                }
                return selectedCount == 1
                    ? selectedPackageId
                    : std::wstring{};
            });
        widgetEngine_->SetApplicationSearchProvider(
            [this](const std::string& query, int maxResults) {
                return BuildLuaApplicationSearch(
                    query, maxResults);
            });
        widgetEngine_->SetApplicationCatalogProvider([this]() {
            return BuildLuaApplicationCatalog();
        });
        widgetEngine_->SetApplicationIndexStatusProvider([this]() {
            return BuildLuaApplicationIndexStatus();
        });
        widgetEngine_->SetApplicationLaunchCallback(
            [this](const std::wstring& target) {
                return LuaOpenPath(target);
            });
        widgetEngine_->SetEverythingSearchProvider([this](const std::string& query, int maxResults) {
            return BuildLuaEverythingSearch(query, maxResults);
        });
        widgetEngine_->SetCalendarDisplayPreferences(generalSettings_.calendarDisplay);
        widgetEngine_->SetWidgetTitleCallback([this](const std::wstring& widgetId, const std::wstring& title) {
            LuaSetWidgetTitle(widgetId, title);
        });
        widgetEngine_->SetWidgetReloadedCallback([this](const std::wstring& id) {
            const auto index = FindWidgetIndexById(id);
            if (index >= widgets_.size()) return;
            // Only replace resize constraints. A tighter limit must not
            // relocate the widget or displace its neighbours during reload.
            auto& widget = widgets_[index];
            ConfigureWidgetGridLimits(widget);
            const auto owner = FindWidgetIndexById(ResolveLuaWidgetFrameOwner(widget).id);
            if (owner >= widgets_.size()) return;
            if (owner != index) ConfigureWidgetGridLimits(widgets_[owner]);
            if (nativeWidgets_) nativeWidgets_->UpdateGridLimits(widgets_[owner]);
        });
        widgetEngine_->SetInvalidateCallback([this](
                const std::wstring& widgetId,
                const std::optional<RECT>& requestedDirty,
                std::string_view surface, HMONITOR animationMonitor) {
            if (!hwnd_) return;
            if (snowdesktop::widget_runtime::IsFloatingSurface(surface))
            {
                if (luaFloatingWindows_) luaFloatingWindows_->Refresh(widgetId, surface);
                return;
            }
            if (widgetId.empty())
            {
                if (!customDesktopVisible_ && nativeWidgets_ &&
                    snowdesktop::widget_composition_layer_rules::SurfaceIncludesDesktop(surface))
                    for (const auto& widget : widgets_)
                        if (widget.barPlacement.Native()) nativeWidgets_->Invalidate(widget.id, std::nullopt);
                if (customDesktopVisible_)
                    InvalidateRect(hwnd_, nullptr, FALSE);
                return;
            }
            bool invalidated = false;
            if (snowdesktop::widget_composition_layer_rules::
                    SurfaceIncludesAuxiliary(surface) &&
                luaWidgetPanelRequest_.widgetId ==
                    widgetId &&
                !luaWidgetPanelAnimation_.IsHidden())
            {
                if (IsLuaPanelHostedByFloatingWindow())
                {
                    InvalidateFloatingPopupWindow(false);
                }
                else
                {
                    RECT dirty = GetLuaWidgetPanelRect();
                    InflateRect(&dirty, 3, 3);
                    InvalidateRect(hwnd_, &dirty, FALSE);
                }
                invalidated = true;
            }
            for (const auto& widget : widgets_)
            {
                if (widget.id != widgetId || widget.type != DesktopWidgetType::LuaScript)
                    continue;
                const auto owner = snowdesktop::lua_stack::DockOwner(widgets_, widgetId);
                const auto& dockFrame = owner < widgets_.size() ? widgets_[owner] : widget;
                if (widget.barPlacement.OnStatus() && (surface.empty() || surface == "statusBar"))
                {
                    if (requestedDirty && surface == "statusBar" && statusBar_)
                    {
                        if (animationMonitor)
                            statusBar_->RefreshWidgetFrame(animationMonitor, widgetId, *requestedDirty, false);
                        else
                            for (const auto monitor : BarWidgetMonitors(false))
                                statusBar_->RefreshWidgetFrame(monitor, widgetId, *requestedDirty, false);
                    }
                    else QueueBarWidgetRefresh(widgetId, false);
                }
                if (snowdesktop::IsDockWidgetPosition(dockFrame.barPlacement.position) && !gameMode_.dockMasked &&
                    (surface.empty() || surface == "dock") && ResolveDockWidgetContent(dockFrame) == &widget)
                {
                    if (surface == "dock" && requestedDirty)
                    {
                        for (const auto& candidate : containers_)
                        {
                            auto* strip = dynamic_cast<DockContainer*>(candidate.get());
                            if (!strip || (animationMonitor && strip->GetMonitor() != animationMonitor)) continue;
                            if (strip->IsMergedWithStatusBar())
                            {
                                if (statusBar_) statusBar_->RefreshWidgetFrame(
                                    strip->GetMonitor(), dockFrame.id, *requestedDirty, true);
                                continue;
                            }
                            auto dirty = strip->ProjectWidgetDamage(dockFrame.id, *requestedDirty);
                            if (!dirty || IsRectEmpty(&*dirty)) continue;
                            if (auto* host = FindPersistentDockHost(strip); host && host->active)
                                host->QueueWidgetPaint(*dirty);
                            else InvalidateRect(hwnd_, &*dirty, FALSE);
                        }
                    }
                    else QueueBarWidgetRefresh(widgetId, true);
                }
                if (ResolveLuaWidgetFrameOwner(widget).barPlacement.Native())
                {
                    if (nativeWidgets_ && snowdesktop::widget_composition_layer_rules::SurfaceIncludesDesktop(surface))
                        nativeWidgets_->Invalidate(widgetId, requestedDirty);
                    return;
                }
                if (snowdesktop::widget_composition_layer_rules::
                        SurfaceIncludesDesktop(surface) &&
                    customDesktopVisible_ && !gameMode_.active &&
                    (!desktopIconsHidden_ ||
                        ResolveLuaWidgetFrameOwner(widget).keepWhenDesktopHidden))
                {
                    const RECT widgetFrame =
                        GetStandaloneWidgetFrameRect(widget);
                    RECT dirty = widgetFrame;
                    if (requestedDirty)
                    {
                        RECT clipped{};
                        if (!IntersectRect(&clipped, &*requestedDirty,
                                &widgetFrame))
                            return;
                        dirty = clipped;
                    }
                    if (!IsRectEmpty(&dirty))
                    {
                        if (QueueDesktopWidgetComposition(widgetId,
                                requestedDirty ? std::optional<RECT>{dirty} : std::nullopt))
                        {
                            invalidated = true;
                        }
                        else
                        {
                            InflateRect(&dirty,
                                requestedDirty ? 1 : 3,
                                requestedDirty ? 1 : 3);
                            InvalidateRect(hwnd_, &dirty, FALSE);
                            invalidated = true;
                        }
                    }
                }
                return;
            }
            if (!invalidated && customDesktopVisible_)
                InvalidateRect(hwnd_, nullptr, FALSE);
        });
        widgetEngine_->SetDesktopOpenCallback([this](const std::wstring& path) {
            return LuaOpenPath(path);
        });
        widgetEngine_->SetStorageMemberOpenCallback([this](const std::wstring& rendererId, std::string_view reference) {
            return OpenStorageRendererMember(rendererId, reference);
        });
        widgetEngine_->SetHostSettingsPageCallback([this](std::string_view page) {
            if (page != "screen-time") return false;
            ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(
                snowdesktop::SettingsPage::ScreenTime, "screenTime.enabled"));
            return true;
        });
        widgetEngine_->SetDesktopPageSwitch([this](std::size_t index, std::string_view id) {
            return SwitchDesktopPage(index, id);
        });
        PublishDesktopPages();
        widgetEngine_->SetDesktopRevealCallback([this](const std::wstring& path) {
            return LuaRevealPath(path);
        });
        widgetEngine_->SetDesktopRefreshCallback([this]() {
            ReloadItems();
        });
        widgetEngine_->SetInlineTextEditCallback([this](const LuaInlineTextEditRequest& request) {
            BeginLuaInlineTextEdit(request);
        });
        widgetEngine_->SetHostInputFocusCallback([this]() {
            if (luaFloatingWindows_ && luaFloatingWindows_->HasInput()) return;
            for (auto& container : containers_)
            {
                auto* searchable =
                    dynamic_cast<ScrollingItemWidget*>(container.get());
                if (searchable)
                    searchable->SetSearchFocused(false);
            }
            RestoreInteractionInputFocus();
            UpdateHostInputImePosition();
        });
        widgetNotificationPresenter_.SetActionCallback(
            [this](const std::string& notificationId,
                const std::string& actionId) {
                if (widgetEngine_)
                    widgetEngine_->OnNotificationAction(
                        notificationId, actionId);
            });
        widgetEngine_->SetNotifyCallback([this](
            const snowdesktop::widget_runtime::
                WidgetNotificationHostRequest& request) {
            HWND owner = controlHwnd_ ? controlHwnd_ : hwnd_;
            using Operation = snowdesktop::widget_runtime::
                WidgetNotificationHostOperation;
            switch (request.operation)
            {
            case Operation::Show:
                if (!request.imagePath.empty() || request.progress ||
                    !request.actions.empty())
                    return widgetNotificationPresenter_.Show(owner, request);
                return trayIconController_.ShowBalloon(owner,
                    request.id, request.title, request.message);
            case Operation::Update:
                if (widgetNotificationPresenter_.Contains(request.id))
                    return widgetNotificationPresenter_.Update(owner, request);
                if (!request.imagePath.empty() || request.progress ||
                    !request.actions.empty())
                {
                    (void)trayIconController_.DismissBalloon(owner, request.id);
                    return widgetNotificationPresenter_.Show(owner, request);
                }
                return trayIconController_.UpdateBalloon(owner,
                    request.id, request.title, request.message);
            case Operation::Dismiss:
                if (widgetNotificationPresenter_.Contains(request.id))
                    return widgetNotificationPresenter_.Dismiss(request.id);
                return trayIconController_.DismissBalloon(
                    owner, request.id);
            }
            return false;
        });
        widgetEngine_->SetFilePickerCallback(
            [this](const LuaWidgetFilePickerRequest& request) {
                return ShowLuaWidgetFilePicker(ShellDialogOwnerHwnd(), request);
            });
        widgetEngine_->SetSystemControlPromptCallback([this](auto& request, const auto& identity, auto valid) {
            const auto state=std::make_shared<snowdesktop::SystemControlPromptState>();
            state->valid=[this,valid=std::move(valid)] { return !exitRequested_ && valid(); };
            const auto wifi=systemDataProvider_?systemDataProvider_->Controls()->Current("network.wifi"):std::nullopt;
            const bool accepted=snowdesktop::ConfirmSystemControl(ShellDialogOwnerHwnd(),request,state,collectionPopupAppearance_,identity,wifi?&*wifi:nullptr);
            return snowdesktop::system_control::Result{accepted,state->error,0};
        });
        widgetEngine_->SetLogicalSlotPickerCallback(
            [this](const LogicalSlotPickerRequest& request) {
                return OpenLuaLogicalSlotPicker(request);
            });
        widgetEngine_->SetCollectionSourceCallbacks(
            [this](const std::wstring& id) { return GetLuaCollectionSources(id); },
            [this](const std::wstring& id, std::uint64_t token, std::string_view reference) {
                return SelectLuaCollectionSource(id, token, reference);
            });
        widgetEngine_->SetCollectionIconPaint([this](ID2D1DeviceContext* context,
            const LuaCollectionIconSource& source, RECT bounds, RECT clip, float opacity,
            LuaCollectionIconPass pass, ID2D1Bitmap* fallback) {
            return DrawLuaCollectionIcon(context, source, bounds, clip, opacity, pass, fallback);
        });
        widgetEngine_->SetGameArtworkCallbacks(
            [this](std::uint64_t id, const LuaGameArtworkRequest& request) { return RequestLuaGameArtwork(id, request); },
            [this](std::uint64_t id) { return CancelLuaGameArtwork(id); });
        const HWND widgetAudioWakeWindow =
            controlHwnd_ ? controlHwnd_ : hwnd_;
        widgetEngine_->SetTaskWakeCallback(
            [widgetAudioWakeWindow]() {
                if (widgetAudioWakeWindow)
                    (void)PostMessageW(widgetAudioWakeWindow,
                        kWidgetTaskWakeMessage, 0, 0);
            });
        widgetEngine_->SetCalendarEventsChangedCallback([this] {
            if (systemPanel_) systemPanel_->RequestCalendarRefresh();
        });
        ConfigureSteamWidgetMultiplayer(executableDirectory / L"SnowDesktopSteamBridge.exe");
        const auto steamWidgetLobby = pendingSteamWidgetLobby_ ? pendingSteamWidgetLobby_ :
            snowdesktop::single_instance::ParseSteamWidgetLobby(GetCommandLineW());
        pendingSteamWidgetLobby_ = 0;
        widgetEngine_->OpenSteamWidgetInvitation(steamWidgetLobby);
        systemDataProvider_->Controls()->SetWake([widgetAudioWakeWindow] {
            if(widgetAudioWakeWindow)(void)PostMessageW(widgetAudioWakeWindow,kWidgetTaskWakeMessage,0,0);
        });
        widgetEngine_->SetAudioAnalysisWakeCallback(
            [widgetAudioWakeWindow]() {
                if (widgetAudioWakeWindow)
                {
                    (void)PostMessageW(widgetAudioWakeWindow,
                        kWidgetAudioAnalysisWakeMessage, 0, 0);
                }
            });
        widgetEngine_->SetWidgetTimerRequestCallback([this](const std::wstring& widgetId, UINT intervalMs) -> UINT_PTR {
            if (!hwnd_) return 0;
            const snowdesktop::UiScheduleToken token =
                uiAnimationScheduler_.ScheduleInterval(
                    intervalMs,
                    [this, widgetId](
                        snowdesktop::UiScheduleToken dueToken) {
                        if (widgetEngine_)
                        {
                            widgetEngine_->OnWidgetTimer(
                                widgetId,
                                static_cast<UINT_PTR>(dueToken));
                        }
                    }, snowdesktop::UiAnimationScheduler::IntervalOwner::Widget);
            if (!token)
                return 0;
            const UINT_PTR timerId =
                static_cast<UINT_PTR>(token);
            widgetTimerIds_[timerId] = widgetId;
            return timerId;
        });
        widgetEngine_->SetWidgetTimerKillCallback([this](UINT_PTR timerId) {
            if (!timerId) return;
            uiAnimationScheduler_.Cancel(
                static_cast<snowdesktop::UiScheduleToken>(timerId));
            widgetTimerIds_.erase(timerId);
        });
        widgetEngine_->SetWidgetAnimationTimerRequestCallback(
            [this](const std::wstring& widgetId, UINT intervalMs) -> UINT_PTR {
                if (!hwnd_) return 0;
                const auto token = uiAnimationScheduler_.ScheduleAnimationFrame(
                    intervalMs, [this, widgetId](snowdesktop::UiScheduleToken dueToken) {
                        if (widgetEngine_)
                            widgetEngine_->OnWidgetTimer(widgetId,
                                static_cast<UINT_PTR>(dueToken));
                    });
                if (!token) return 0;
                const auto timerId = static_cast<UINT_PTR>(token);
                widgetTimerIds_[timerId] = widgetId;
                return timerId;
            });
        widgetEngine_->SetOpenWidgetSettingsCallback([this](const std::wstring& widgetId, const std::wstring&) {
            for (size_t i = 0; i < widgets_.size(); ++i)
            {
                if (widgets_[i].id == widgetId && widgets_[i].type == DesktopWidgetType::LuaScript)
                {
                    ShowWidgetEditorHost(i);
                    break;
                }
            }
        });
        InitializeLuaFloatingWindows();
        widgetEngine_->SetOpenWidgetPanelCallback(
            [this](const LuaWidgetPanelRequest& request) {
                OpenLuaWidgetPanel(request);
            });
        widgetEngine_->SetCloseWidgetPanelCallback(
            [this](const std::wstring& widgetId) {
                CloseLuaWidgetPanel(widgetId, "widget");
            });
        widgetSettingsBackend_ = snowdesktop::widget_runtime::
            CreateWidgetEngineSettingsBackend(*widgetEngine_);
        widgetSettingsService_ = std::make_unique<
            snowdesktop::widget_runtime::WidgetSettingsService>(
                *widgetSettingsBackend_);
        widgetEngine_->SetWidgetSettingsRefreshCallback(
            [this](const std::wstring& widgetId) {
                if (widgetSettingsService_ && widgetSettingsService_->Snapshot(widgetId))
                    (void)widgetSettingsService_->Reload(widgetId);
            });
        if (settingsWindow_)
        {
            settingsWindow_->SetWidgetSettingsService(
                widgetSettingsService_.get());
            settingsWindow_->SetWidgetEngine(widgetEngine_.get());
        }
    }
    else
    {
        if (settingsWindow_)
            settingsWindow_->SetWidgetEngine(nullptr);
        widgetSettingsService_.reset();
        widgetSettingsBackend_.reset();
        widgetEngine_.reset();
    }
    widgetAccessibilityProvider_ = std::make_unique<
        snowdesktop::WidgetAccessibilityProviderHost>(
        [this]() {
            return widgetEngine_
                ? widgetEngine_->RuntimeAccessibilitySnapshots()
                : std::vector<LuaWidgetAccessibilitySnapshot>{};
        },
        [this](const std::wstring& widgetId,
            const std::string& nodeKey) {
            if (!hwnd_ || !IsWindow(hwnd_) || !widgetEngine_)
                return false;
            const size_t index = FindWidgetIndexById(widgetId);
            if (index >= widgets_.size() ||
                widgets_[index].type != DesktopWidgetType::LuaScript)
                return false;
            SelectWidgetOnly(FindWidgetIndexById(ResolveLuaWidgetFrameOwner(widgets_[index]).id));
            ::SetFocus(hwnd_);
            const bool focused = nodeKey.empty() ||
                widgetEngine_->RuntimeSetAccessibilityFocus(
                    widgetId, nodeKey);
            if (focused)
                InvalidateRect(hwnd_, nullptr, FALSE);
            return focused;
        },
        [this](const LuaWidgetAccessibilityActionRequest& request) {
            if (!hwnd_ || !IsWindow(hwnd_) || !widgetEngine_)
                return false;
            const size_t index = FindWidgetIndexById(request.widgetId);
            if (index >= widgets_.size() ||
                widgets_[index].type != DesktopWidgetType::LuaScript)
                return false;
            SelectWidgetOnly(FindWidgetIndexById(ResolveLuaWidgetFrameOwner(widgets_[index]).id));
            ::SetFocus(hwnd_);
            const bool accepted =
                widgetEngine_->RuntimePerformAccessibilityAction(request);
            if (accepted)
                InvalidateRect(hwnd_, nullptr, FALSE);
            return accepted;
        });
    widgetAccessibilityProvider_->AttachWindow(hwnd_);
    SyncBarWidgetRuntime();
    if (widgetEngine_)
    {
        WidgetEngine::SetWidgetPackageCatalogChangeCallback([window = hwnd_](bool filesChanged) {
            PostMessageW(window, kWidgetPackageCatalogChangedMessage, filesChanged ? 1 : 0, 0);
        });
        if (desktopItemsReady_ && !initialShellReadPending_) MigrateStatusReadouts();
        QueueBarWidgetMenuCatalogueUpdate();
    }
    StartSteamWorkshopWatcher();

    // Expose the tray menu only after SettingsWindow and all of its callbacks
    // are configured. Activation requests received during startup remain
    // pending until this point, including when native initialization is retried.
    startupInitializationComplete_ = true;
    InitializeApplicationControl();
    RefreshTrayNamespaceRegistrations();
    logStartupStage(L"services ready");
    const auto initializeDesktopBackdrop = [this] {
        if (startup::Call(L"InitializeDesktopBackdrop", [&] {
                return desktopBackdropCompositor_.Initialize(hwnd_, false);
            }))
        {
            nativeGlassPanelReadyLogged_ = false;
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime,
                L"Native desktop CompositionBackdropBrush initialized");
        }
        else
        {
            const std::wstring message =
                L"Native desktop CompositionBackdropBrush unavailable: " +
                desktopBackdropCompositor_.LastError();
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, message.c_str(), DiagnosticLogLevel::Warning);
        }
    };
    // The message loop cannot service a queued device loss yet. Share one
    // recovery attempt across both hidden frames, outside all drawing scopes.
    bool startupGraphicsRetried = false;
    const auto prepareDesktopFrame = [&](bool withBackdrop) {
        const auto submit = [&] {
            if (graphicsDeviceRecovery_.Pending() || exitRequested_) return false;
            if (withBackdrop) initializeDesktopBackdrop();
            const wchar_t* stage = withBackdrop ? L"PaintDesktopWithBackdrop" : L"PaintDesktop";
            const bool submitted = startup::Call(stage, [&] { return OnPaint(); }) &&
                startup::Call(L"FlushDesktopComposition", [&] { return FlushPendingCompositionCommit(); });
            // The device can fail asynchronously even if Commit succeeded.
            return !exitRequested_ && !RequestGraphicsDeviceRecovery(stage, S_OK) && submitted;
        };
        if (submit()) return true;
        if (startupGraphicsRetried || exitRequested_ || !graphicsDeviceRecovery_.Pending())
            return false;

        startupGraphicsRetried = true;
        startup::Call(L"RecoverStartupGraphics", [&] { ProcessGraphicsDeviceRecovery(); });
        return submit();
    };
    if (customDesktopVisible_)
    {
        startup::Scope prepareFirstFrame(L"PrepareDesktopFirstFrame", true);
        // Consume only already-completed icon work, without pumping unrelated
        // commands or waiting for slow Shell providers. Bound the batch even if
        // phase-two results arrive while phase-one completions are applied.
        startup::Call(L"PollInitialShellRead", [&] { PollInitialShellRead(); });
        startup::Call(L"DrainReadyIcons", [&] { iconWork_.Drain(); });
        startup::Call(L"FinishWidgetGroupTransitions", [&] { FinishWidgetGroupTransitions(); });
        if (!prepareDesktopFrame(false))
        {
            if (exitRequested_) return ERROR_CANCELLED;
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime,
                L"Startup first frame FAILED; native desktop retained",
                DiagnosticLogLevel::Error);
            return static_cast<int>(ERROR_GEN_FAILURE);
        }
        logStartupStage(L"first frame ready");
    }
    // Retire cancellation before any Explorer ownership change. If a click
    // wins this race, the animation thread terminates the process and this
    // thread cannot hide native icons or attach an input queue to Explorer.
    if (!startupAnimation.BeginDesktopHandoff())
        return ERROR_CANCELLED;
    startup::Scope prepareHandoff(L"PrepareDesktopHandoff", true);
    // Resolve the current host again after slow Shell/widget initialization.
    // Attach only once the full initial model and its first frame are ready.
    const bool attached = startup::Call(L"AttachDesktopHost", [&] {
        desktopWindows_ = FindDesktopWindows();
        // Native widgets and the Dock need the Shell identity for placement,
        // but even a hidden child would share Explorer's input queue.
        if (!customDesktopVisible_ || !desktopWindows_.defView ||
            !AttachWindowToDesktopHost(desktopWindows_.host))
            return false;
        desktopHostExplorerProcessId_ =
            snowdesktop::desktop_layer_recovery::WindowProcessId(desktopWindows_.host);
        return true;
    });
    if (customDesktopVisible_ && !attached)
    {
        // Keep native icons until the control window's host watch can
        // recreate the hidden renderer against a complete Explorer view.
        explorerDesktopRecreatePending_ = true;
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime,
            L"Startup desktop attachment deferred; native desktop retained", DiagnosticLogLevel::Warning);
    }
    else if (customDesktopVisible_)
    {
        // The first content frame precedes backdrop initialization. Collect
        // all visible panels while both desktop windows are still hidden;
        // WM_PAINT after ShowWindow may cover only part of the virtual screen.
        // A successful submission does not certify the eventual DWM pixels.
        if (!prepareDesktopFrame(true))
        {
            if (exitRequested_) return ERROR_CANCELLED;
            LogDesktopWidgetBackdropState(L"prepare-failed");
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime,
                L"Startup glass frame FAILED; native desktop retained",
                DiagnosticLogLevel::Error);
            return static_cast<int>(ERROR_GEN_FAILURE);
        }
        LogDesktopWidgetBackdropState(L"prepared");
        if (startupGraphicsRetried)
            WriteDiagnosticLogEntry(L"Startup desktop frames ready after WARP recovery");
    }
    desktopStartupPresentationPending_ = false;
    if (statusBar_) statusBar_->SetPresentationEnabled(true);
    ScheduleReservedLayerCheck();
    AddTrayIcon();
    if (attached || !customDesktopVisible_)
        SetSoftwareDesktopEnabled(customDesktopVisible_, false);
    if (customDesktopVisible_ && IsWindowVisible(hwnd_))
    {
        ReconcileDesktopHoverState(
            snowdesktop::desktop_hover_rules::
                ReconcileMode::AllowImmediateActivation);
        UpdateWindow(hwnd_);
        FlushPendingCompositionCommit();
        LogDesktopWidgetBackdropState(L"shown");
    }
    startupAnimation.Finish();
    // At logon Explorer may still be creating its desktop, or may move the
    // same view back to Progman after our initial discovery. Recheck only
    // during startup, sending at most one additional request while idle.
    if (separateDesktop)
    {
        const auto deadline = GetTickCount64() + 10'000;
        uiAnimationScheduler_.ScheduleInterval(kDesktopHostWatchIntervalMs,
            [this, deadline](snowdesktop::UiScheduleToken token) {
                namespace layer = snowdesktop::desktop_layer_recovery;
                namespace minimize = snowdesktop::dock_minimize;
                if (exitRequested_ || !customDesktopVisible_ || GetTickCount64() >= deadline)
                {
                    uiAnimationScheduler_.Cancel(token);
                    return;
                }
                if (desktopPassthroughActive_ || desktopHostRecoveryInProgress_ || ExplorerRecoveryActive() ||
                    mouseDown_ || dragSession_.IsActive() || HasActiveContextMenuSession() ||
                    minimize::CurrentShowDesktopAction(controlHwnd_) ||
                    minimize::CurrentMinimizeAllAction(controlHwnd_))
                    return;

                const auto current = FindDesktopWindows();
                if (!CanSeparateStartupDesktop(current) ||
                    layer::WindowProcessId(current.host) != desktopHostExplorerProcessId_ ||
                    !layer::IsOverlayVisibleOnHost(hwnd_, current.defView))
                    return;

                uiAnimationScheduler_.Cancel(token);
                const auto observed = SeparateStartupDesktop(current, true);
                if (!StartupDesktopSeparated(current, observed))
                {
                    // A timeout can still be followed by a late Explorer
                    // move. Verify once without issuing another request.
                    uiAnimationScheduler_.ScheduleOnce(kDesktopHostWatchIntervalMs,
                        [this, current](snowdesktop::UiScheduleToken) {
                            if (exitRequested_ || !customDesktopVisible_ || ExplorerRecoveryActive()) return;
                            const auto latest = FindDesktopWindows();
                            WriteDiagnosticLogEntry(StartupDesktopSeparated(current, latest)
                                ? L"Desktop separation: delayed separation confirmed"
                                : L"Desktop separation: unconfirmed; keeping existing desktop host");
                        });
                }
            });
    }
    // Queue background blur-factory work after the first frame. Only the
    // hidden HWND and host-device binding remain on their owning UI thread.
    uiAnimationScheduler_.ScheduleOnce(250u, [this](snowdesktop::UiScheduleToken) {
        if (!exitRequested_ && !mouseDown_ && !dragSession_.IsActive() &&
            !HasActiveContextMenuSession())
            (void)WarmFloatingPopupResources();
    });
    prepareHandoff.Finish();
    logStartupStage(L"desktop handoff complete");
    snowdesktop::steam_runtime::startup::Ready();
    const auto maintainData = [this](snowdesktop::UiScheduleToken) {
        snowdesktop::widget_runtime::QueueWidgetPackageQuarantineCleanup();
        ScheduleDataCleanup();
    };
    uiAnimationScheduler_.ScheduleOnce(30'000u, maintainData);
    uiAnimationScheduler_.ScheduleInterval(60u * 60 * 1000, maintainData);
    snowdesktop::InputDiagnostics inputDiagnostics(controlHwnd_);
    ShowUsageGuideWelcome();
    TryShowPendingSettingsWindow();
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, customDesktopVisible_ && IsWindowVisible(hwnd_)
        ? L"Window shown, entering loop" : L"Native desktop active, entering loop");

    MSG msg{};
    bool running = true;
    bool preferInput = true;
    const auto peekNextMessage = [&preferInput](MSG& message) {
        // Posted audio/data work precedes hardware input in an unfiltered
        // PeekMessage. Alternate queue classes so neither a replenished data
        // queue nor a continuous pointer stream can starve the other. Keep
        // this turn across bounded message batches, including slow handlers.
        const bool inputTurn = preferInput;
        preferInput = !preferInput;
        if (inputTurn && PeekMessageW(&message, nullptr, 0, 0,
                PM_REMOVE | PM_QS_INPUT))
            return true;
        return PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != FALSE;
    };
    while (running && !exitRequested_)
    {
        ProcessGraphicsDeviceRecovery();
        if (exitRequested_) break;
        HANDLE animationWait = uiAnimationScheduler_.WaitHandle();
        const DWORD handleCount = animationWait ? 1U : 0U;
        const DWORD waitResult = MsgWaitForMultipleObjectsEx(
            handleCount,
            animationWait ? &animationWait : nullptr,
            graphicsDeviceRecovery_.Pending() ? 250 : INFINITE,
            QS_ALLINPUT,
            MWMO_INPUTAVAILABLE);
        if (waitResult == WAIT_FAILED)
            break;
        const bool animationWasReady =
            handleCount == 1 &&
            waitResult == WAIT_OBJECT_0;
        // Drain a bounded batch of queued input/window work first. When the
        // waitable animation timer and mouse input are both ready, Windows
        // reports the lower-indexed handle first; advancing animation here
        // and again after every message lets a costly frame repeatedly jump
        // ahead of pointer feedback.
        unsigned processedMessages = 0;
        const double messageBatchStarted =
            snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
        while (!exitRequested_ &&
            snowdesktop::drag_input_rules::ShouldDrainAnotherMessage(
                processedMessages,
                snowdesktop::UiAnimationScheduler::MonotonicMilliseconds() -
                    messageBatchStarted) &&
            peekNextMessage(msg))
        {
            if (!snowdesktop::private_pointer::MessageAllowed(msg.hwnd, msg.message, msg.wParam, msg.lParam))
            { ++processedMessages; continue; }
            if (msg.message == WM_QUIT)
            {
                running = false;
                break;
            }
            // PeekMessage itself dispatches sent messages, including an exit
            // requested by a nested tray/settings callback.
            if (exitRequested_) break;
            LogDelayedInputMessage(msg);
            snowdesktop::InputDiagnostics::ObserveDequeued(msg);
            const bool nativeDragActive =
                snowdesktop::drag_input_rules::IsNativeDragActive(
                    dragSession_.IsActive(),
                    dragDropController_.IsTransportActive());
            const bool marqueePointerActive =
                IsMarqueePointerGesturePendingOrActive();
            const bool widgetActionActive =
                widgetAction_ != WidgetAction::None;
            const bool trayDragMove = msg.message == WM_MOUSEMOVE && trayDragPreview_ &&
                msg.hwnd == trayDragPreview_->captureOwner && (msg.wParam & MK_LBUTTON) != 0;
            const bool barWidgetDragMove = msg.message == WM_MOUSEMOVE && barWidgetPointer_.dragging &&
                msg.hwnd == barWidgetPointer_.window && (msg.wParam & barWidgetPointer_.buttonMask) != 0;
            const bool latencySensitivePointerActive =
                snowdesktop::drag_input_rules::
                    IsLatencySensitivePointerGesture(
                        nativeDragActive,
                        marqueePointerActive,
                        widgetActionActive,
                        mouseDownWidgetIndex_ < widgets_.size());
            const bool pointerMessageSurface =
                snowdesktop::drag_input_rules::
                    IsLatencySensitivePointerMessageSurface(
                        msg.hwnd == hwnd_,
                        IsPersistentDockHostWindow(msg.hwnd),
                        floatingPopupHwnd_ != nullptr &&
                            msg.hwnd == floatingPopupHwnd_);
            const bool passivePointerMove = snowdesktop::desktop_hover_rules::
                CanCoalescePassiveMouseMoves(
                    snowdesktop::desktop_hover_rules::ShouldResamplePassiveMouseMove(
                        mouseDown_, dragSession_.IsActive(),
                        widgetActionActive || middleButtonWidgetMove_ ||
                            detailColumnResizeActive_ || luaWidgetPanelMouseDown_),
                    (msg.wParam & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON |
                        MK_XBUTTON1 | MK_XBUTTON2)) != 0,
                    dragDropController_.IsTransportActive(), GetCapture() != nullptr);
            if (msg.message == WM_MOUSEMOVE)
            {
                snowdesktop::performance::Scope coalescingScope(
                    "desktop.input", "mouse.coalesce");
                const std::size_t coalesced = snowdesktop::drag_input_rules::
                    CoalesceQueuedMouseMoves(
                        snowdesktop::desktop_hover_rules::ShouldProbeMouseMoveQueue(
                            latencySensitivePointerActive || trayDragMove || barWidgetDragMove, passivePointerMove,
                            (HIWORD(GetQueueStatus(QS_ALLPOSTMESSAGE)) & QS_ALLPOSTMESSAGE) != 0),
                        pointerMessageSurface || trayDragMove || barWidgetDragMove,
                        msg,
                        [](MSG& next) {
                            return PeekMessageW(
                                &next, nullptr, 0, 0,
                                PM_NOREMOVE) != FALSE;
                        },
                        [](MSG& next) {
                            return PeekMessageW(
                                &next, nullptr, 0, 0,
                                PM_REMOVE) != FALSE;
                        },
                        [preserveModifiers = passivePointerMove || trayDragMove || barWidgetDragMove](
                            const MSG& left, const MSG& right) {
                            return left.hwnd == right.hwnd &&
                                (!preserveModifiers || left.wParam == right.wParam);
                        },
                        [](const MSG& message) {
                            return message.message == WM_MOUSEMOVE;
                        });
                if (coalesced != 0)
                    snowdesktop::performance::Value(
                        "desktop.input", "mouse.coalesced", {},
                        static_cast<double>(coalesced));
            }
            const bool settingsMessageHandled = settingsWindow_ &&
                (settingsWindow_->PreTranslateMessage(&msg) ||
                    settingsWindow_->ProcessTabNavigation(&msg));
            const bool systemPanelMessageHandled = !settingsMessageHandled && systemPanel_ && systemPanel_->PreTranslateMessage(&msg);
            if (!settingsMessageHandled && !systemPanelMessageHandled)
            {
                if (generalSettings_.desktopIdleHideEnabled)
                    ObserveDesktopIdleHideInput(msg);
                bool gridPreviewHandled = false;
                if ((msg.hwnd == inputHwnd_ || msg.hwnd == hwnd_) &&
                    (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN ||
                        msg.message == WM_KEYUP || msg.message == WM_SYSKEYUP) &&
                    (generalSettings_.gridPreviewHotkeyEnabled ||
                        snowdesktop::grid_preview_shortcut::IsActive(hwnd_)))
                {
                    namespace preview = snowdesktop::grid_preview_shortcut;
                    const bool down = msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN;
                    const bool shortcutKey = msg.wParam == generalSettings_.gridPreviewHotkeyVirtualKey;
                    const bool wasActive = preview::IsActive(hwnd_);
                    if (wasActive && ((down && !shortcutKey) || (!down && shortcutKey) ||
                            !preview::MatchesHeldKeys(generalSettings_)))
                        preview::SetActive(hwnd_, false);

                    const bool repeated = (static_cast<ULONG_PTR>(msg.lParam) & (ULONG_PTR{1} << 30)) != 0;
                    if (down && shortcutKey && !repeated && customDesktopVisible_ &&
                        !desktopIconsHidden_ && !desktopPassthroughActive_ &&
                        !renameController_.IsActive() && !typeToSelectImeComposing_ &&
                        !IsCollectionPopupInteractive() && luaWidgetPanelRequest_.widgetId.empty() &&
                        !HasActiveContextMenuSession() && !keyboardNavInsideWidget_ &&
                        !(widgetEngine_ && (widgetEngine_->HasHostViewKeyboardFocus() ||
                            widgetEngine_->HasFocusedHostInput())) &&
                        preview::MatchesHeldKeys(generalSettings_))
                    {
                        const bool searchFocused = std::any_of(containers_.begin(), containers_.end(),
                            [](const auto& container) {
                                const auto* searchable = dynamic_cast<const ScrollingItemWidget*>(container.get());
                                return searchable && searchable->IsSearchFocused();
                            });
                        if (!searchFocused) preview::SetActive(hwnd_, true);
                    }
                    gridPreviewHandled = shortcutKey &&
                        (preview::IsActive(hwnd_) || (!down && wasActive));
                }
                if (!gridPreviewHandled)
                {
                    TranslateMessage(&msg);
                    const double dispatchStarted = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
                    DispatchMessageW(&msg);
                    LogSlowMessageLoopCall(snowdesktop::SlowCallPhase::Message, dispatchStarted, &msg);
                }
            }
            if (exitRequested_) break;
            operationFeedback.Drain();
            FinishWidgetGroupTransitions();
            if (usageGuideWelcomeQueued_) ShowUsageGuideWelcome();
            if (usageGuideWaitingForDesktop_ &&
                (!settingsWindow_ || !IsWindowVisible(settingsWindow_->Window()) ||
                    IsIconic(settingsWindow_->Window())))
            {
                usageGuideWaitingForDesktop_ = false;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            // Pointer-driven desktop/Dock pixels must enter their own DComp
            // channel first. Quick Navigation is flushed independently so a
            // panel animation transaction cannot delay this presentation.
            const double commitStarted = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
            FlushPendingCompositionCommit();
            LogSlowMessageLoopCall(snowdesktop::SlowCallPhase::Composition, commitStarted, &msg);
            const double quickCommitStarted = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
            FlushPendingQuickNavigationCompositionCommit();
            LogSlowMessageLoopCall(snowdesktop::SlowCallPhase::QuickNavigation, quickCommitStarted, &msg);
            ++processedMessages;
        }
        if (!running || exitRequested_) break;
        if (animationWait &&
            (animationWasReady ||
                WaitForSingleObject(animationWait, 0) ==
                    WAIT_OBJECT_0))
        {
            // UiAnimationScheduler advances from the current monotonic time
            // and skips missed deadlines, so one callback batch per pump
            // iteration is sufficient and never creates catch-up bursts. The
            // initial wait result must be retained because the high-resolution
            // waitable timer is auto-reset and that wait consumes its signal.
            const double dispatchStarted = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
            uiAnimationScheduler_.DispatchDue();
            LogSlowMessageLoopCall(snowdesktop::SlowCallPhase::Due, dispatchStarted);
            FinishWidgetGroupTransitions();
            const double commitStarted = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
            FlushPendingCompositionCommit();
            LogSlowMessageLoopCall(snowdesktop::SlowCallPhase::Composition, commitStarted);
            const double quickCommitStarted = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
            FlushPendingQuickNavigationCompositionCommit();
            LogSlowMessageLoopCall(snowdesktop::SlowCallPhase::QuickNavigation, quickCommitStarted);
        }
    }
    for (std::size_t phase = 0; phase < static_cast<std::size_t>(snowdesktop::SlowCallPhase::Count); ++phase)
    {
        if (const auto summary = slowCallLimiter.Flush(static_cast<snowdesktop::SlowCallPhase>(phase)))
        {
            wchar_t line[224]{};
            swprintf_s(line, L"MessageLoopSlowCallSummary phase=%ls suppressed=%llu maxSuppressedMs=%.3f",
                slowCallPhaseNames[phase], static_cast<unsigned long long>(summary->count), summary->maximumMs);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, line);
        }
    }
    WriteDiagnosticLogEntry(L"Application message loop stopped");
    applicationControl_.Stop();
    if (applicationControlRuntime_) applicationControlRuntime_->Stop();
    operationFeedback.Drain();
    widgetAccessibilityProvider_.reset();
    ShutdownSettingsInfrastructure();
    uiAnimationScheduler_.Shutdown();
    return exitRequested_ ? 0 : static_cast<int>(msg.wParam);
}

snowdesktop::SettingsSearchIndexInput DesktopApp::BuildSettingsSearchInput()
{
        snowdesktop::SettingsSearchIndexInput input;
        input.languageTag = Locale::Instance().GetEffectiveLanguage();
        input.debugVisible = snowdesktop::debug_profile::Enabled() || !initializationExperimentDirectory_.empty();
        snowdesktop::PopulateSettingsSearchCatalog(input, [](std::string_view key) {return std::wstring(_LW(std::string(key).c_str()));},
            steamEntitlementService_ && ToGeneralAdvancedFeatureStatus(steamEntitlementService_->Current(),
                snowdesktop::deployment::GetRuntimeDeploymentContext().kind).cardVisible,
            snowdesktop::StatusBarSupportsSystemQuickSettings(),
            CurrentPersonalization().contextMenuStyle,
            snowdesktop::ResolveBarSettingsAvailability(generalSettings_.dockEnabled, dockSettings_, generalSettings_.statusBar, GetSystemMetrics(SM_CMONITORS)).anyMerged,
            steamEntitlementService_ && steamEntitlementService_->Current().bridgeAvailable,
            steamEntitlementService_ && steamEntitlementService_->Current().widgetMultiplayerAvailable);
        return input;
}
