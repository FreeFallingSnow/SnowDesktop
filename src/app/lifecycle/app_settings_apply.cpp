#include "app/widgets/system_readout_placements.h"
#include "app/widgets/lua_floating_windows.h"
#include "platform/force_restart_hotkey.h"
#include "diagnostics/diagnostic_retention.h"
#include "ui/input/touch_simulator.h"
#include "ui/input/private_pointer.h"
#include "platform/application_version.h"
#include "dock/dock_fullscreen_applications.h"
#include "dock/dock_fullscreen_policy.h"
#include "shell/shell_extension_service.h"
#include "app/app.h"
#include "app/features/app_control_runtime.h"
#include "app/navigation/quick_navigation_state.h"
#include "platform/usage_guide.h"
#include "navigation/navigation_settings.h"
#include "theme/surface_theme.h"
#include "dock/dock_window_preview.h"
#include "common/l10n.h"
#include "ui/render/app_font.h"
#include "ui/render/native_tooltip_preferences.h"
#include "diagnostics/diagnostic_log.h"
#include "widget/runtime/widget_engine.h"
#include "widget/storage/widget_storage_persistence.h"
#include "widgets/collection_renderer_drop_target.h"
#include "settings/settings_snapshot.h"
#include "settings/settings_store.h"
#include "settings/general_settings.h"
#include "common/utils.h"
#include "data/data_paths.h"
#include "diagnostics/crashlog.h"
#include "desktop/desktop_content_directory.h"
#include "desktop/desktop_source.h"
#include "theme/taskbar_appearance.h"
#include "settings/settings_window.h"
#include "settings/settings_controller.h"
#include "app/dock/persistent_dock_host.h"
#include "dock/dock_settings.h"
#include "system/tray/tray_service.h"
#include "system/panel/system_panel.h"
#include "app/dock/dock_platform_helpers.h"
#include "app/input/software_desktop_hotkey.h"
#include "platform/single_instance.h"
#include "data/atomic_file.h"
#include "platform/auto_start_manager.h"
#include "platform/deployment_context.h"
#include "data/layout_storage.h"
#include "layout/page_navigation_rules.h"
#include "settings/settings_update_rules.h"
#include "theme/theme_library_settings.h"

#include <cstring>
#include <cwctype>
#include <mutex>
#include <utility>

namespace
{
constexpr wchar_t kAutoStartRunSubKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kAutoStartRunValue[] = L"SnowDesktop";
constexpr wchar_t kAutoStartApprovalSubKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\"
    L"StartupApproved\\Run";

std::wstring RegisteredExecutablePath(std::wstring_view command) noexcept
{
    while (!command.empty() && iswspace(command.front()))
        command.remove_prefix(1);
    if (command.empty()) return {};
    std::wstring path;
    if (command.front() == L'"')
    {
        command.remove_prefix(1);
        const std::size_t end = command.find(L'"');
        if (end == std::wstring_view::npos) return {};
        path.assign(command.substr(0, end));
    }
    else
    {
        const std::size_t end = command.find_first_of(L" \t\r\n");
        path.assign(command.substr(0, end));
    }
    if (path.empty()) return {};
    std::wstring expanded(32768, L'\0');
    const DWORD expandedLength = ExpandEnvironmentStringsW(
        path.c_str(), expanded.data(), static_cast<DWORD>(expanded.size()));
    if (expandedLength > 0 && expandedLength <= expanded.size())
    {
        expanded.resize(expandedLength - 1);
        path = std::move(expanded);
    }
    return path;
}

bool RegistryValueMissing(LONG result) noexcept
{
    return result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND;
}

struct LegacyRegistrySnapshot
{
    bool known = false;
    bool exists = false;
    snowdesktop::deployment::UnvirtualizedRegistryValue value;
};

LegacyRegistrySnapshot QueryLegacyRegistryValue(
    const wchar_t* subKey, const wchar_t* valueName) noexcept
{
    LegacyRegistrySnapshot snapshot;
    snapshot.value = snowdesktop::deployment::
        QueryUnvirtualizedCurrentUserValue(
            subKey, valueName);
    const LONG result = static_cast<LONG>(snapshot.value.win32Result);
    if (RegistryValueMissing(result))
    {
        snapshot.known = true;
        return snapshot;
    }
    snapshot.known = result == ERROR_SUCCESS &&
        snapshot.value.size <= snapshot.value.data.size();
    snapshot.exists = snapshot.known;
    return snapshot;
}

bool ApplyLegacyRegistrySnapshot(const LegacyRegistrySnapshot& snapshot,
    const wchar_t* subKey, const wchar_t* valueName) noexcept
{
    if (!snapshot.known)
        return false;
    const std::uint32_t result = snapshot.exists
        ? snowdesktop::deployment::SetUnvirtualizedCurrentUserValue(
            subKey, valueName, snapshot.value.type,
            snapshot.value.data.data(), snapshot.value.size)
        : snowdesktop::deployment::DeleteUnvirtualizedCurrentUserValue(
            subKey, valueName);
    return result == ERROR_SUCCESS || RegistryValueMissing(
        static_cast<LONG>(result));
}

bool DeleteLegacyRegistryValue(const LegacyRegistrySnapshot& snapshot,
    const wchar_t* subKey, const wchar_t* valueName) noexcept
{
    if (!snapshot.known)
        return false;
    if (!snapshot.exists)
        return true;
    const std::uint32_t result = snowdesktop::deployment::
        DeleteUnvirtualizedCurrentUserValue(subKey, valueName);
    return result == ERROR_SUCCESS || RegistryValueMissing(
        static_cast<LONG>(result));
}

std::wstring DecodeLegacyRunCommand(
    const LegacyRegistrySnapshot& snapshot) noexcept
{
    if (!snapshot.known || !snapshot.exists ||
        (snapshot.value.type != REG_SZ &&
            snapshot.value.type != REG_EXPAND_SZ) ||
        snapshot.value.size <= sizeof(wchar_t) ||
        snapshot.value.size % sizeof(wchar_t) != 0)
    {
        return {};
    }
    std::wstring command(
        snapshot.value.size / sizeof(wchar_t), L'\0');
    memcpy(command.data(), snapshot.value.data.data(),
        snapshot.value.size);
    while (!command.empty() && command.back() == L'\0')
        command.pop_back();
    return command;
}

bool IsSnowDesktopExecutable(std::wstring_view command) noexcept
{
    const std::wstring executable = RegisteredExecutablePath(command);
    if (executable.empty())
        return false;
    const std::wstring filename =
        std::filesystem::path(executable).filename().wstring();
    return CompareStringOrdinal(filename.c_str(),
        static_cast<int>(filename.size()), L"SnowDesktop.exe", -1,
        TRUE) == CSTR_EQUAL;
}

snowdesktop::PortableAutoStartApprovalState DecodeLegacyApproval(
    const LegacyRegistrySnapshot& snapshot) noexcept
{
    using snowdesktop::PortableAutoStartApprovalState;
    if (!snapshot.known)
        return PortableAutoStartApprovalState::Error;
    if (!snapshot.exists)
        return PortableAutoStartApprovalState::Missing;
    if (snapshot.value.type != REG_BINARY || snapshot.value.size == 0)
        return PortableAutoStartApprovalState::Error;
    return snowdesktop::DecodePortableAutoStartApprovalState(
        snapshot.value.data[0]);
}

struct LegacyPortableAutoStart
{
    snowdesktop::LegacyAutoStartState state =
        snowdesktop::LegacyAutoStartState::Unavailable;
    LegacyRegistrySnapshot run;
    LegacyRegistrySnapshot approval;
    snowdesktop::auto_start::Target target;
    std::wstring command;
};

LegacyPortableAutoStart QueryLegacyPortableAutoStart() noexcept
{
    using snowdesktop::LegacyAutoStartState;
    using snowdesktop::PortableAutoStartApprovalState;
    LegacyPortableAutoStart result;
    result.run = QueryLegacyRegistryValue(
        kAutoStartRunSubKey, kAutoStartRunValue);
    result.approval = QueryLegacyRegistryValue(
        kAutoStartApprovalSubKey, kAutoStartRunValue);
    if (!result.run.known || !result.approval.known)
        return result;
    if (!result.run.exists)
    {
        result.state = LegacyAutoStartState::Missing;
        return result;
    }
    result.command = DecodeLegacyRunCommand(result.run);
    if (result.command.empty() ||
        !IsSnowDesktopExecutable(result.command))
    {
        return result;
    }
    result.target = snowdesktop::auto_start::
        PortableTargetFromLegacyCommand(result.command);
    if (result.target.executable.empty())
        return result;
    const PortableAutoStartApprovalState approval =
        DecodeLegacyApproval(result.approval);
    if (approval == PortableAutoStartApprovalState::Error)
        return result;
    result.state = snowdesktop::IsPortableAutoStartApprovalActive(approval)
        ? LegacyAutoStartState::Enabled
        : LegacyAutoStartState::Disabled;
    return result;
}

snowdesktop::LegacyAutoStartState QueryLegacyPackagedAutoStart() noexcept
{
    using snowdesktop::LegacyAutoStartState;
    using snowdesktop::deployment::PackagedAutoStartState;
    const bool packaged = snowdesktop::deployment::IsPackaged();
    if (!packaged && !snowdesktop::deployment::
            IsInstalledPackageRegisteredForCurrentUser())
    {
        return LegacyAutoStartState::Missing;
    }
    const PackagedAutoStartState state = packaged
        ? snowdesktop::deployment::GetPackagedAutoStartState()
        : snowdesktop::deployment::GetInstalledPackagedAutoStartState();
    if (state == PackagedAutoStartState::Unavailable)
        return LegacyAutoStartState::Unavailable;
    return snowdesktop::deployment::IsPackagedAutoStartStateEnabled(state)
        ? LegacyAutoStartState::Enabled
        : LegacyAutoStartState::Disabled;
}

bool SetLegacyPackagedAutoStart(bool enabled) noexcept
{
    const auto state = snowdesktop::deployment::IsPackaged()
        ? snowdesktop::deployment::SetPackagedAutoStartEnabled(enabled)
        : snowdesktop::deployment::
            SetInstalledPackagedAutoStartEnabled(enabled);
    return state != snowdesktop::deployment::
            PackagedAutoStartState::Unavailable &&
        snowdesktop::deployment::IsPackagedAutoStartStateEnabled(state) ==
            enabled;
}

bool RemoveLegacyPortableAutoStart(
    const LegacyPortableAutoStart& legacy) noexcept
{
    if (!DeleteLegacyRegistryValue(
            legacy.run, kAutoStartRunSubKey, kAutoStartRunValue))
    {
        return false;
    }
    if (DeleteLegacyRegistryValue(legacy.approval,
            kAutoStartApprovalSubKey, kAutoStartRunValue))
    {
        return true;
    }
    (void)ApplyLegacyRegistrySnapshot(
        legacy.run, kAutoStartRunSubKey, kAutoStartRunValue);
    return false;
}

void RestoreLegacyPortableAutoStart(
    const LegacyPortableAutoStart& legacy) noexcept
{
    (void)ApplyLegacyRegistrySnapshot(
        legacy.run, kAutoStartRunSubKey, kAutoStartRunValue);
    (void)ApplyLegacyRegistrySnapshot(
        legacy.approval, kAutoStartApprovalSubKey, kAutoStartRunValue);
}

void SuppressLegacySourcesForEstablishedTask() noexcept
{
    const LegacyPortableAutoStart portable =
        QueryLegacyPortableAutoStart();
    if (portable.state != snowdesktop::LegacyAutoStartState::Unavailable)
        (void)RemoveLegacyPortableAutoStart(portable);

    // Once the unified task exists it is the only authoritative state. A
    // portable build must not make settings availability depend on activating
    // the installed package merely to inspect its transitional StartupTask.
    // The packaged build can still retire its own legacy source directly.
    if (!snowdesktop::deployment::IsPackaged())
        return;
    if (QueryLegacyPackagedAutoStart() ==
        snowdesktop::LegacyAutoStartState::Enabled)
    {
        (void)SetLegacyPackagedAutoStart(false);
    }
}

struct ReconciledAutoStart
{
    bool known = false;
    snowdesktop::auto_start::State task;
};

ReconciledAutoStart ReconcileAutoStart() noexcept
{
    using snowdesktop::LegacyAutoStartState;
    using snowdesktop::UnifiedAutoStartOwner;
    using snowdesktop::UnifiedAutoStartTaskState;
    static std::mutex mutex;
    std::lock_guard lock(mutex);

    ReconciledAutoStart result;
    result.task = snowdesktop::auto_start::Query();
    if (result.task.status == UnifiedAutoStartTaskState::Foreign ||
        result.task.status == UnifiedAutoStartTaskState::Unavailable)
    {
        return result;
    }

    if (!result.task.migrationPending &&
        (result.task.status == UnifiedAutoStartTaskState::Enabled ||
            result.task.status == UnifiedAutoStartTaskState::Disabled))
    {
        result.known = true;
        SuppressLegacySourcesForEstablishedTask();
        return result;
    }

    const LegacyPortableAutoStart portable =
        QueryLegacyPortableAutoStart();
    const LegacyAutoStartState packaged =
        QueryLegacyPackagedAutoStart();
    if (portable.state == LegacyAutoStartState::Unavailable ||
        packaged == LegacyAutoStartState::Unavailable)
    {
        return result;
    }

    if (result.task.migrationPending)
    {
        if (result.task.status == UnifiedAutoStartTaskState::Enabled &&
            !snowdesktop::auto_start::SetEnabled(false))
        {
            return result;
        }
        const bool packagedRemoved =
            packaged != LegacyAutoStartState::Enabled ||
            SetLegacyPackagedAutoStart(false);
        const bool portableRemoved = packagedRemoved &&
            RemoveLegacyPortableAutoStart(portable);
        if (!portableRemoved || !snowdesktop::auto_start::Configure(
                result.task.target, result.task.enableAfterMigration))
        {
            return result;
        }
        result.task = snowdesktop::auto_start::Query();
        result.known = !result.task.migrationPending &&
            (result.task.status == UnifiedAutoStartTaskState::Enabled ||
                result.task.status == UnifiedAutoStartTaskState::Disabled);
        return result;
    }

    if (result.task.status == UnifiedAutoStartTaskState::Missing)
    {
        const auto deploymentKind = snowdesktop::deployment::
            GetRuntimeDeploymentContext().kind;
        const UnifiedAutoStartOwner currentOwner =
            deploymentKind == snowdesktop::deployment::
                    RuntimeDeploymentKind::Packaged
                ? UnifiedAutoStartOwner::Packaged
                : deploymentKind == snowdesktop::deployment::
                        RuntimeDeploymentKind::SteamManaged
                    ? UnifiedAutoStartOwner::Steam
                    : deploymentKind == snowdesktop::deployment::
                            RuntimeDeploymentKind::Portable
                        ? UnifiedAutoStartOwner::Portable
                        : UnifiedAutoStartOwner::Unknown;
        const snowdesktop::AutoStartMigrationDecision decision =
            snowdesktop::SelectAutoStartMigration(
                currentOwner, portable.state, packaged);
        if (!decision.canMigrate)
            return result;

        snowdesktop::auto_start::Target target;
        if (decision.owner == currentOwner)
            target = snowdesktop::auto_start::CurrentDeploymentTarget();
        else if (decision.owner == UnifiedAutoStartOwner::Portable)
            target = portable.target;
        else if (decision.owner == UnifiedAutoStartOwner::Packaged)
            target = snowdesktop::auto_start::PackagedDeploymentTarget();
        if (target.executable.empty() ||
            !snowdesktop::auto_start::ConfigureMigration(
                target, decision.enableUnifiedTask))
        {
            return result;
        }

        const bool packagedWasEnabled =
            packaged == LegacyAutoStartState::Enabled;
        const bool packagedRemoved = !packagedWasEnabled ||
            SetLegacyPackagedAutoStart(false);
        const bool portableRemoved = packagedRemoved &&
            RemoveLegacyPortableAutoStart(portable);
        const bool unifiedEnabled = portableRemoved &&
            snowdesktop::auto_start::Configure(
                target, decision.enableUnifiedTask);
        if (!unifiedEnabled)
        {
            RestoreLegacyPortableAutoStart(portable);
            if (packagedWasEnabled)
                (void)SetLegacyPackagedAutoStart(true);
            (void)snowdesktop::auto_start::Delete();
            return result;
        }
        result.task = snowdesktop::auto_start::Query();
        result.known = result.task.status ==
                UnifiedAutoStartTaskState::Enabled ||
            result.task.status == UnifiedAutoStartTaskState::Disabled;
        return result;
    }

    const bool taskWasEnabled = result.task.status ==
        UnifiedAutoStartTaskState::Enabled;
    const bool legacyActive = portable.state ==
            LegacyAutoStartState::Enabled ||
        packaged == LegacyAutoStartState::Enabled;
    bool taskTemporarilyDisabled = false;
    if (taskWasEnabled && legacyActive)
    {
        if (!snowdesktop::auto_start::SetEnabled(false))
            return result;
        taskTemporarilyDisabled = true;
    }

    const bool packagedWasEnabled =
        packaged == LegacyAutoStartState::Enabled;
    const bool packagedRemoved = !packagedWasEnabled ||
        SetLegacyPackagedAutoStart(false);
    const bool portableRemoved = packagedRemoved &&
        RemoveLegacyPortableAutoStart(portable);
    const bool taskRestored = portableRemoved &&
        (!taskTemporarilyDisabled ||
            snowdesktop::auto_start::SetEnabled(true));
    if (!taskRestored)
    {
        RestoreLegacyPortableAutoStart(portable);
        if (packagedWasEnabled)
            (void)SetLegacyPackagedAutoStart(true);
        if (taskTemporarilyDisabled)
            (void)snowdesktop::auto_start::SetEnabled(true);
        return result;
    }

    result.task = snowdesktop::auto_start::Query();
    result.known = result.task.status ==
            UnifiedAutoStartTaskState::Enabled ||
        result.task.status == UnifiedAutoStartTaskState::Disabled;
    return result;
}
snowdesktop::AutoStartQueryResult ProjectAutoStartState(
    const snowdesktop::auto_start::State& task, bool known)
{
    snowdesktop::AutoStartQueryResult result;
    result.packaged = snowdesktop::deployment::IsPackaged();
    result.stateKnown = known;
    result.taskStatus = task.status;
    result.taskOwner = task.target.owner;
    result.taskOwnedByCurrentDeployment = result.stateKnown &&
        snowdesktop::auto_start::IsCurrentDeploymentTarget(
            task.target);
    result.enabled = result.taskOwnedByCurrentDeployment &&
        result.taskStatus ==
            snowdesktop::UnifiedAutoStartTaskState::Enabled;
    if (known && task.status == snowdesktop::UnifiedAutoStartTaskState::Enabled && !task.migrationPending)
        result.priority = task.priority;
    result.ownerCommand = task.target.executable;
    return result;
}

bool IsKnownAutoStartRegistration(const snowdesktop::auto_start::State& task) noexcept
{
    return task.status == snowdesktop::UnifiedAutoStartTaskState::Enabled ||
        task.status == snowdesktop::UnifiedAutoStartTaskState::Disabled;
}

snowdesktop::AutoStartApplyResult ApplyAutoStartPriority(std::wstring_view value)
{
    const auto& choices = snowdesktop::kAutoStartPriorityChoices;
    const auto selected = std::find_if(choices.begin(), choices.end(), [value](int priority) {
        return std::to_wstring(priority) == value;
    });
    std::wstring error;
    const bool applied = selected != choices.end() && snowdesktop::auto_start::SetPriority(*selected, &error);
    const auto task = snowdesktop::auto_start::Query();
    snowdesktop::AutoStartApplyResult result;
    result.state = ProjectAutoStartState(task, IsKnownAutoStartRegistration(task));
    if (applied && result.state.priority == *selected)
        result.status = snowdesktop::AutoStartApplyStatus::Applied;
    else
    {
        result.message = _LW("app.settings.auto_start_priority_failed");
        if (!error.empty()) result.message += L"\n" + error;
    }
    return result;
}
} // namespace

// Settings application, desktop passthrough and retained-surface visibility.

snowdesktop::AutoStartQueryResult DesktopApp::QueryAutoStartState() noexcept
{
    const ReconciledAutoStart reconciled = ReconcileAutoStart();
    return ProjectAutoStartState(reconciled.task, reconciled.known);
}

snowdesktop::AutoStartApplyResult DesktopApp::ApplyAutoStartEnabled(
    bool enabled)
{
    using snowdesktop::AutoStartApplyResult;
    using snowdesktop::AutoStartApplyStatus;

    // A user request writes the task or its current-user fallback. Do not run legacy
    // reconciliation before/after it: a stale task or failed migration must
    // not prevent Windows from accepting this explicit choice.
    AutoStartApplyResult result;
    std::wstring error;
    const bool applied = snowdesktop::auto_start::Apply(
        snowdesktop::auto_start::CurrentDeploymentTarget(), enabled, &error);
    const auto task = snowdesktop::auto_start::Query();
    result.state = ProjectAutoStartState(task, IsKnownAutoStartRegistration(task));
    if (applied && result.state.stateKnown && result.state.enabled == enabled &&
        result.state.taskOwnedByCurrentDeployment)
    {
        result.status = AutoStartApplyStatus::Applied;
        return result;
    }
    result.status = AutoStartApplyStatus::Failed;
    if (!task.error.empty())
    {
        if (!error.empty() && error != task.error) error += L"\n" + task.error;
        else if (error.empty()) error = task.error;
    }
    if (error.empty())
        error = L"AutoStart.VerifyRequestedState (0x8007000D): " +
            std::wstring(L"expected enabled=") + (enabled ? L"true" : L"false") +
            L", actual enabled=" + (result.state.enabled ? L"true" : L"false") +
            L", owner=" + task.target.executable;
    result.message = _LW(enabled
        ? "app.settings.auto_start_enable_failed"
        : "app.settings.auto_start_disable_failed");
    result.message += L"\n" + error;
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings, result.message.c_str(), DiagnosticLogLevel::Error);
    return result;
}

snowdesktop::SettingsActionResult DesktopApp::OpenStoreUpdates()
{
    using snowdesktop::SettingsActionResult;
    // Portable deployments have no managed update action.
    if (!snowdesktop::deployment::IsPackaged())
        return SettingsActionResult::Success();

    const std::wstring target =
        snowdesktop::deployment::GetStoreProductPageUri();
    if (target.empty() || reinterpret_cast<INT_PTR>(ShellExecuteW(
            controlHwnd_, L"open", target.c_str(), nullptr, nullptr,
            SW_SHOWNORMAL)) <= 32)
    {
        return SettingsActionResult::Failure(
            _LW("settings.about.link.openFailed"));
    }
    return SettingsActionResult::Success();
}

void DesktopApp::PublishHomeAboutStatus()
{
    const auto snapshot = settingsController_
        ? settingsController_->Snapshot() : nullptr;
    if (!snapshot || !snapshot->sessionActive || !settingsWindow_) return;
    (void)settingsWindow_->PublishHomeAboutStatus(BuildHomeAboutStatus(snapshot->generation));
}

snowdesktop::settings::HomeAboutStatusPatch DesktopApp::BuildHomeAboutStatus(std::uint64_t generation)
{
    // Pushes and snapshot-triggered reads share one sequence. Controller
    // revisions cannot order session-only changes such as temporary layouts.
    auto patch = homeAboutStatusSequence_.Next(generation);
    patch.applicationVersion = Utf8ToWide(snowdesktop::ApplicationVersion());
    patch.installedWidgetCount = widgets_.size();
    patch.usageGuideExpanded = usageGuideExpanded_;
    patch.packaged = snowdesktop::deployment::IsPackaged();
    patch.animationDiagnosticsEnabled =
        uiAnimationScheduler_.DiagnosticsEnabled();
    patch.touchSimulationActive = snowdesktop::touch_simulation::Enabled();
    patch.temporaryInitializationEnabled = !initializationExperimentDirectory_.empty();
    const auto& profile = snowdesktop::debug_profile::Current();
    snowdesktop::debug_profile::Configuration configuration;
    std::string profileError;
    if (!snowdesktop::debug_profile::Read(profile.paths, configuration, profileError))
        configuration = profile.configuration;
    patch.debugProfileEnabled = snowdesktop::debug_profile::Enabled();
    const auto selectedPaths = snowdesktop::debug_profile::ResolvePaths(
        profile.paths.normalData, configuration.selectedEnvironment);
    patch.debugDataDirectory = selectedPaths.data.wstring();
    patch.debugDesktopDirectory = configuration.desktop.wstring();
    patch.debugEnvironmentId = configuration.selectedEnvironment;
    patch.debugEnvironments = std::vector<snowdesktop::settings::DebugEnvironmentSummary>{};
    for (const auto& environment : configuration.environments)
    {
        patch.debugEnvironments->push_back({environment.id, environment.name});
        if (environment.id == configuration.selectedEnvironment)
            patch.debugEnvironmentName = environment.name;
    }

    patch.animationDiagnosticsStatus =
        BuildAnimationDiagnosticsStatus();
    return patch;
}

std::wstring DesktopApp::BuildAnimationDiagnosticsStatus() const
{
    if (!uiAnimationScheduler_.DiagnosticsEnabled())
        return {};
    const auto metrics = uiAnimationScheduler_.Metrics();
    const auto decimal = [](double value, int precision) {
        wchar_t text[64]{};
        swprintf_s(text, L"%.*f", precision, value);
        return std::wstring(text);
    };
    return _LFW(
        "app.settings.animation_diagnostics_status",
        decimal(metrics.targetRefreshHz, 1),
        decimal(metrics.effectiveRefreshHz, 1),
        std::to_wstring(static_cast<unsigned long long>(
            metrics.requestedFrames)),
        std::to_wstring(static_cast<unsigned long long>(
            metrics.deliveredFrames)),
        std::to_wstring(static_cast<unsigned long long>(
            metrics.skippedFrames)),
        std::to_wstring(static_cast<unsigned long long>(
            metrics.activeAnimations)),
        std::to_wstring(static_cast<unsigned long long>(
            metrics.activeTimers)),
        decimal(metrics.frameIntervalP50Ms, 2),
        decimal(metrics.frameIntervalP95Ms, 2),
        decimal(metrics.frameIntervalP99Ms, 2),
        decimal(metrics.uiWorkP50Ms, 2),
        decimal(metrics.uiWorkP95Ms, 2),
        decimal(metrics.uiWorkP99Ms, 2),
        decimal(metrics.commitP50Ms, 2),
        decimal(metrics.commitP95Ms, 2),
        decimal(metrics.commitP99Ms, 2));
}

snowdesktop::SettingsActionResult DesktopApp::CommitLayoutRestore(
    snowdesktop::winui::LayoutRestorePayload payload,
    std::function<void(snowdesktop::SettingsActionResult)> completion)
{
    using snowdesktop::SettingsActionResult;

    if (!settingsController_ || exitRequested_ || reloading_ ||
        layoutReload_.Pending() || layoutRestoreCompletion_ ||
        shellFileOperationInFlight_ > 0 || !pendingRenames_.empty() || dragSession_.HasContext() ||
        dragDropController_.IsTransportActive())
    {
        return SettingsActionResult::Failure(
            _LW("settings.backup.restoreLayout.busy"));
    }

    // Capture edits made while the worker validated the backup before the
    // live-file transaction begins.
    const SettingsActionResult flushed = settingsController_->FlushAll();
    if (!flushed.Succeeded())
        return flushed;

    // Finish every queued layout write before replacing the live file with a
    // backup. No earlier snapshot may race the restore or its rollback.
    if (layoutSavePending_ && !SaveLayoutSlots())
        return SettingsActionResult::Failure(_LW("settings.backup.restoreLayout.commitFailed"));
    CancelDeferredLayoutSave();
    FlushQueuedLayoutSave();

    std::string validationError;
    if (!snowdesktop::layout_storage::ValidateDocument(
            payload.layoutDocument, &validationError))
    {
        return SettingsActionResult::Failure(
            _LW("settings.backup.restoreLayout.commitFailed"));
    }

    const std::filesystem::path layoutPath = GetLayoutPath();
    const std::filesystem::path storagePath = GetActiveWidgetStoragePath();
    std::string previousLayout;
    if (!snowdesktop::atomic_file::ReadAll(
            layoutPath, previousLayout, &validationError) ||
        !snowdesktop::layout_storage::ValidateDocument(
            previousLayout, &validationError))
    {
        return SettingsActionResult::Failure(
            _LW("settings.backup.restoreLayout.commitFailed"));
    }

    if (payload.clearLayout && widgetEngine_)
    {
        // Emptying the layout model alone does not stop loaded Lua instances.
        // Retire callbacks/timers before clearing storage, including final
        // writes from onHidden/dispose, so old runtimes cannot repopulate it.
        std::vector<std::wstring> instances;
        for (const auto& widget : widgetEngine_->GetWidgets())
            if (!widget.preview)
                instances.push_back(widget.widgetId);
        for (const auto& id : instances)
            widgetEngine_->UnloadWidget(id);
    }

    std::string commitError;
    const bool saved = payload.clearLayout
        ? snowdesktop::layout_storage::ClearLayoutAndStorage(
              layoutPath, storagePath, &commitError)
        : snowdesktop::layout_storage::SaveDocument(
              layoutPath, payload.layoutDocument, &commitError);
    if (!saved)
    {
        if (payload.clearLayout && widgetEngine_)
        {
            widgetEngine_->ReloadStorage();
            RebuildContainersAndItems();
        }
        return SettingsActionResult::Failure(
            _LW("settings.backup.restoreLayout.commitFailed"));
    }

    if (!payload.clearLayout && payload.storageDocument &&
        !snowdesktop::widget_runtime::storage_persistence::ReplaceStorageDocument(
            storagePath, *payload.storageDocument, &commitError))
    {
        std::string rollbackError;
        const bool layoutRolledBack =
            snowdesktop::layout_storage::SaveDocument(
                layoutPath, previousLayout, &rollbackError);
        const auto message = L"Widget storage restore failed: " + Utf8ToWide(commitError);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings, message.c_str(), DiagnosticLogLevel::Error);
        if (!layoutRolledBack)
        {
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings, L"Layout restore rollback failed",
                DiagnosticLogLevel::Error);
        }
        return SettingsActionResult::Failure(
            _LW("settings.backup.restoreLayout.commitFailed"));
    }

    // ReloadItems reads both restored documents and writes only the newly
    // reconstructed model. Synchronizing the mirrors prevents a later close
    // from persisting the pre-restore desktop values.
    if (payload.clearLayout)
    {
        firstPageMonitorId_.clear();
        lastPageMonitorId_.clear();
    }
    return ReloadLayoutAndSynchronizeSettings(std::move(completion));
}

bool DesktopApp::SynchronizeReloadedLayoutSettings()
{
    ++readoutLayoutGeneration_;
    if (!generalSettings_.statusBar.pendingReadoutMigration)
        snowdesktop::system_readouts::ReflectPlacements(generalSettings_.statusBar, widgets_);
    // LoadLayoutSlots owns dockEnabled and the layout portion of DockSettings.
    // Reconcile input only after those values have actually been loaded and
    // containers rebuilt, including reloads requested during startup reads.
    ApplyFloatingDockHotkey();
    if (!settingsController_) return false;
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
    const bool generalSynchronized =
        settingsController_->SynchronizeGeneral(generalSettings_);
    const bool desktopSynchronized =
        settingsController_->SynchronizeDesktop(std::move(desktop));
    const bool dockSynchronized =
        settingsController_->SynchronizeDock(dockSettings_);
    if (!generalSynchronized || !desktopSynchronized || !dockSynchronized)
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings,
            L"Layout restored but settings mirror synchronization failed",
            DiagnosticLogLevel::Error);
    }
    wchar_t state[192]{};
    swprintf_s(state,
        L"Reloaded layout settings applied: dockEnabled=%d pointerMonitor=%d hotkeyRegistered=%d mirrors=%d",
        generalSettings_.dockEnabled, floatingDockEdgeSwipeHwnd_ != nullptr,
        floatingDockHotkeyRegistered_,
        generalSynchronized && desktopSynchronized && dockSynchronized);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings, state);
    return generalSynchronized && desktopSynchronized && dockSynchronized;
}

void DesktopApp::CompleteLayoutRestore(snowdesktop::SettingsActionResult result)
{
    auto completion = std::exchange(layoutRestoreCompletion_, {});
    if (completion) completion(std::move(result));
}

snowdesktop::SettingsActionResult DesktopApp::ReloadLayoutAndSynchronizeSettings(
    std::function<void(snowdesktop::SettingsActionResult)> completion)
{
    // This only queues a Shell read. Runtime input and settings mirrors must
    // follow the disk load and model rebuild, not this request.
    if (layoutReload_.Pending() || layoutRestoreCompletion_)
        return snowdesktop::SettingsActionResult::Failure(
            _LW("settings.backup.restoreLayout.busy"));
    layoutRestoreCompletion_ = std::move(completion);
    ReloadItems(true);
    return snowdesktop::SettingsActionResult::Success();
}

snowdesktop::SettingsActionResult DesktopApp::ChangeDebugProfile(
    const snowdesktop::SettingsHostActions::Request& request)
{
    namespace profile = snowdesktop::debug_profile;
    using Action = snowdesktop::SettingsHostActions::Action;
    using Result = snowdesktop::SettingsActionResult;
    const auto snapshot = settingsController_ ? settingsController_->Snapshot() : nullptr;
    if (!snapshot || !snapshot->initialized || exitRequested_ || reloading_ ||
        layoutReload_.Pending() || layoutRestoreCompletion_ ||
        shellFileOperationInFlight_ > 0 || !pendingRenames_.empty() ||
        dragSession_.HasContext() || dragDropController_.IsTransportActive() ||
        snowdesktop::winui::HasPendingBackupDataWork() || snapshot->externalReplacementPending)
        return Result::Failure(_LW("settings.backup.restoreLayout.busy"));
    if (!initializationExperimentDirectory_.empty())
        return Result::Failure(_LW("settings.debug.profile.exclusive"));
    const auto flushed = settingsController_->FlushAll();
    if (!flushed.Succeeded()) return flushed;
    if (!SaveLayoutSlots()) return Result::Failure(_LW("settings.debug.profile.failed"));
    const auto& sessionPaths = profile::Current().paths;
    profile::Configuration previous;
    std::string error;
    const auto failure = [&]() {
        return Result::Failure(std::wstring(_LW("settings.debug.profile.failed")) + L"\n" + Utf8ToWide(error));
    };
    if (!profile::Read(sessionPaths, previous, error)) return failure();
    auto next = previous;
    auto paths = profile::ResolvePaths(sessionPaths.normalData, previous.selectedEnvironment);
    if (request.action == Action::CreateDebugEnvironment)
    {
        if (!profile::CreateEnvironment(paths, next, request.value, error)) return failure();
        paths = profile::ResolvePaths(sessionPaths.normalData, next.selectedEnvironment);
        if (!profile::Prepare(paths, next, snowdesktop::desktop_source::SystemDesktops(), error)) return failure();
    }
    else if (request.action == Action::SelectDebugEnvironment)
    {
        if (request.value == previous.selectedEnvironment) return Result::Success();
        if (!profile::SelectEnvironment(next, request.value, error)) return failure();
        paths = profile::ResolvePaths(sessionPaths.normalData, next.selectedEnvironment);
        if (next.enabled && !profile::Prepare(paths, next, snowdesktop::desktop_source::SystemDesktops(), error)) return failure();
    }
    else if (request.action == Action::RenameDebugEnvironment)
    {
        if (!profile::RenameEnvironment(next, request.value, error) || !profile::Write(paths, next, error)) return failure();
        PublishHomeAboutStatus();
        return Result::Success();
    }
    else if (request.action == Action::SetDebugProfileEnabled)
    {
        next.enabled = request.boolValue;
        if (next.enabled == profile::Enabled()) return Result::Success();
        if (next.enabled && !profile::Prepare(paths, next, snowdesktop::desktop_source::SystemDesktops(), error))
            return failure();
    }
    else if (request.action == Action::SetDebugDesktopDirectory)
    {
        if (!profile::ValidateDesktop(paths, request.value, snowdesktop::desktop_source::SystemDesktops(), error))
            return failure();
        if (snowdesktop::single_instance::DataDirectoriesMatch(previous.desktop.wstring(), request.value))
            return Result::Success();
        next.desktop = request.value;
        next.pendingDesktopChange = true;
    }
    else if (request.action == Action::ClearDebugProfile)
    {
        next.pendingReset = true;
        if (!profile::Write(paths, next, error)) return failure();
        if (!profile::Enabled())
        {
            if (!profile::Clear(paths, error)) return failure();
            next.pendingReset = false;
            next.pendingDesktopChange = false;
            if (!profile::Write(paths, next, error)) return failure();
            PublishHomeAboutStatus();
            return Result::Success();
        }
    }
    if (!profile::Write(paths, next, error)) return failure();
    if (!profile::Enabled() && !next.enabled)
    {
        PublishHomeAboutStatus();
        return Result::Success();
    }
    if (!RequestRestart())
    {
        std::string rollbackError;
        if (!profile::Write(paths, previous, rollbackError)) error += " " + rollbackError;
        return failure();
    }
    return Result::Success();
}

snowdesktop::SettingsActionResult DesktopApp::SetTemporaryGridInitialization(bool enabled)
{
    using snowdesktop::SettingsActionResult;
    if (enabled && snowdesktop::debug_profile::Enabled())
        return SettingsActionResult::Failure(_LW("settings.debug.profile.exclusive"));
    if (enabled == !initializationExperimentDirectory_.empty())
        return SettingsActionResult::Success();
    const auto snapshot = settingsController_ ? settingsController_->Snapshot() : nullptr;
    if (!settingsController_ || exitRequested_ || reloading_ ||
        layoutReload_.Pending() || layoutRestoreCompletion_ ||
        shellFileOperationInFlight_ > 0 || !pendingRenames_.empty() ||
        dragSession_.HasContext() || dragDropController_.IsTransportActive() ||
        snowdesktop::winui::HasPendingBackupDataWork() ||
        !snapshot || snapshot->externalReplacementPending)
        return SettingsActionResult::Failure(_LW("settings.backup.restoreLayout.busy"));
    const auto flushed = settingsController_->FlushAll();
    if (!flushed.Succeeded()) return flushed;

    std::filesystem::path nextDirectory;
    std::string error;
    if (enabled)
    {
        if (!SaveLayoutSlots())
            return SettingsActionResult::Failure(_LW("settings.debug.initialization.failed"));
        nextDirectory = std::filesystem::path(GetDataSubdirectoryPath(L"initialization-experiments")) /
            (L"session-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                std::to_wstring(GetTickCount64()));
        if (!snowdesktop::layout_storage::PrepareInitializationExperiment(
                GetLayoutPath(), nextDirectory, &error))
            return SettingsActionResult::Failure(_LW("settings.debug.initialization.failed"));
    }
    else
    {
        // A failed read leaves the experiment active and its off switch available.
        std::string original;
        if (!snowdesktop::atomic_file::ReadAll(GetDataFilePath(L"SnowDesktop.layout.json"), original, &error) ||
            !snowdesktop::layout_storage::ValidateDocument(original, &error))
            return SettingsActionResult::Failure(_LW("settings.debug.initialization.failed"));
    }

    // Dispose writes belong to the current storage file. Retire previews too,
    // before switching the global Lua store to the other data set.
    CancelDeferredLayoutSave();
    FlushQueuedLayoutSave();
    if (widgetEngine_)
    {
        std::vector<std::wstring> instances;
        for (const auto& widget : widgetEngine_->GetWidgets())
            instances.push_back(widget.widgetId);
        for (const auto& id : instances) widgetEngine_->UnloadWidget(id);
    }
    const auto previousDirectory = initializationExperimentDirectory_;
    settingsController_->SetTemporaryBarLayout(enabled, generalSettings_);
    initializationExperimentDirectory_ = std::move(nextDirectory);
    if (widgetEngine_)
        widgetEngine_->SetInitializationExperimentStoragePath(GetActiveWidgetStoragePath());
    firstPageMonitorId_.clear();
    lastPageMonitorId_.clear();
    usageGuideWelcomePending_ = usageGuideWelcomeQueued_ = false;
    usageGuideTopic_.reset();
    usageGuidePlacement_.EndDrag();
    usageGuidePressedButton_ = 0;
    usageGuideFrame_ = {};
    usageGuideWaitingForDesktop_ = false;
    usageGuidePauseRect_ = usageGuideSettingsRect_ = usageGuideOpenSettingsRect_ = {};
    usageGuideScroll_ = {};
    const auto result = ReloadLayoutAndSynchronizeSettings();
    PublishHomeAboutStatus();

    if (!enabled)
    {
        // Only remove this experiment's known files, never the original tree.
        std::error_code cleanupError;
        const auto layout = previousDirectory / L"SnowDesktop.layout.json";
        const auto storage = previousDirectory / L"SnowDesktop.storage.json";
        for (const auto& file : {layout, snowdesktop::layout_storage::BackupPath(layout),
                 storage, snowdesktop::atomic_file::RecoveryPath(storage)})
            std::filesystem::remove(file, cleanupError);
        std::filesystem::remove(previousDirectory, cleanupError);
    }
    return result;
}

class DesktopApp::SettingsHostActionsAdapter final
    : public snowdesktop::SettingsHostActions
{
    void ApplyIconAppearance(const snowdesktop::DesktopDisplaySettings& desktop, bool preview)
    {
        const float opacity = std::clamp(desktop.iconOpacity, 0.1f, 1.0f);
        const float widgetOpacity = std::clamp(desktop.exposedWidgetIconOpacity, 0.1f, 1.0f);
        using Effects = snowdesktop::ItemTitleRenderer::Effects;
        const Effects desktopTitles{std::clamp(desktop.titleOpacity, 0.1f, 1.0f),
            std::clamp(desktop.titleShadowStrength, 0.0f, 1.0f)};
        const Effects widgetTitles{std::clamp(desktop.exposedWidgetTitleOpacity, 0.1f, 1.0f),
            std::clamp(desktop.exposedWidgetTitleShadowStrength, 0.0f, 1.0f)};
        auto& titles = app_.itemTitleRenderer_;
        if (opacity == app_.desktopIconOpacity_ && widgetOpacity == app_.exposedWidgetIconOpacity_ &&
            desktopTitles == titles.desktopEffects && widgetTitles == titles.widgetEffects &&
            (preview || !app_.iconAppearancePreviewActive_)) return;
        app_.desktopIconOpacity_ = opacity;
        app_.exposedWidgetIconOpacity_ = widgetOpacity;
        titles.desktopEffects = desktopTitles;
        titles.widgetEffects = widgetTitles;
        app_.iconAppearancePreviewActive_ = preview;
        app_.InvalidateDragStaticScene();
        if (!preview) app_.SaveLayoutSlots();
        else if (app_.hwnd_) InvalidateRect(app_.hwnd_, nullptr, FALSE);
    }

public:
    explicit SettingsHostActionsAdapter(DesktopApp& app) : app_(app) {}

    snowdesktop::SettingsActionResult OnSettingsPreview(
        const snowdesktop::SettingsSnapshot& snapshot,
        snowdesktop::SettingsDomain domains) override
    {
        using snowdesktop::HasSettingsDomain;
        using snowdesktop::SettingsDomain;

        if (HasSettingsDomain(domains, SettingsDomain::General))
        {
            // Preview animation and surface appearance only; other General fields
            // retain their commit side effects and old-value comparisons.
            const auto& general = snapshot.values.general;
            auto& statusBar = app_.generalSettings_.statusBar;
            auto barPreview = general.statusBar;
            // Multi-monitor placement is discrete. Keep the currently applied
            // visibility until commit can also rebuild the Dock layout.
            barPreview.enabled = statusBar.enabled;
            barPreview.monitorScope = statusBar.monitorScope;
            barPreview.monitorVisibility = statusBar.monitorVisibility;
            // Preview must never add or remove saved placements.
            for (const auto& metric : snowdesktop::kStatusBarMetricFields)
                barPreview.*(metric.enabled) = statusBar.*(metric.enabled);
            for (const auto& field : snowdesktop::kStatusBarItemMonitorVisibilityFields)
                if (snowdesktop::StatusBarMetricForKey(field.key))
                    barPreview.itemMonitorVisibility.*(field.member) = statusBar.itemMonitorVisibility.*(field.member);
            const bool statusBarChanged = statusBar != barPreview;
            app_.generalSettings_.tooltipFontSize = general.tooltipFontSize;
            app_.generalSettings_.animationMode = general.animationMode;
            if (statusBarChanged)
                statusBar = std::move(barPreview);
            app_.generalSettings_.popupAnimationEffect = general.popupAnimationEffect;
            app_.generalSettings_.barPopupAnimationEffect = general.barPopupAnimationEffect;
            app_.generalSettings_.widgetHoverExpandEffect = general.widgetHoverExpandEffect;
            app_.generalSettings_.widgetHoverVisibilityEffect = general.widgetHoverVisibilityEffect;
            app_.generalSettings_.animationSpeed = general.animationSpeed;
            app_.generalSettings_.animationSpeedOverrides = general.animationSpeedOverrides;
            app_.generalSettings_.animationFrameLimit = general.animationFrameLimit;
            app_.generalSettings_.animationEnergySaver = general.animationEnergySaver;
            app_.generalSettings_.animationOnBattery = general.animationOnBattery;
            app_.generalSettings_.quickNavigationAppearance = general.quickNavigationAppearance;
            app_.generalSettings_.collectionPopupAppearance = general.collectionPopupAppearance;
            app_.generalSettings_.globalQuickNavigationAppearance = general.globalQuickNavigationAppearance;
            app_.generalSettings_.globalCollectionPopupAppearance = general.globalCollectionPopupAppearance;
            app_.generalSettings_.tooltipAppearanceOverride = general.tooltipAppearanceOverride;
            app_.generalSettings_.barPanelAppearanceOverride = general.barPanelAppearanceOverride;
            app_.ApplyQuickNavigationAppearance();
            app_.ApplyCollectionPopupAppearance();
            if (statusBarChanged) app_.SyncStatusBarWhenDesktopReady();
            app_.ApplyAnimationPreferences();
            if (app_.widgetEngine_)
                app_.widgetEngine_->SetCalendarDisplayPreferences(app_.generalSettings_.calendarDisplay);
        }
        if (HasSettingsDomain(domains, SettingsDomain::Personalization))
        {
            app_.personalizationSettings_ = snapshot.values.personalization;
            if (app_.dockWindowPreview_)
                app_.dockWindowPreview_->SetPinBorderAppearance(app_.personalizationSettings_);
            app_.ApplyQuickNavigationAppearance();
            app_.ApplyCollectionPopupAppearance();
            app_.ApplyPersistentDockHostAppearance();
            app_.SyncStatusBarWhenDesktopReady();
            if (app_.dockSettings_.systemTaskbarFollowPersonalization)
                app_.RefreshSystemTaskbarAppearance(false);
            app_.InvalidateAllWidgetSlots();
            if (app_.hwnd_)
                InvalidateRect(app_.hwnd_, nullptr, FALSE);
        }
        if (HasSettingsDomain(domains, SettingsDomain::Dock))
        {
            // Taskbar display mode and alignment take effect on commit. In
            // particular, previews must not change Windows auto-hide or
            // suppression before the taskbar position has been validated.
            const bool committedTaskbarAutoHide =
                app_.dockSettings_.systemTaskbarAutoHide;
            const int committedTaskbarAlignment =
                app_.dockSettings_.systemTaskbarAlignment;
            const bool committedTaskbarSuppression = app_.dockSettings_.suppressSystemTaskbar;
            const bool committedTaskbarSuppressionAllMonitors = app_.dockSettings_.suppressSystemTaskbarAllMonitors;
            const bool committedFreeItemOrder = app_.dockSettings_.freeItemOrder;
            RefreshDockMinimizedWindowMode(snapshot.values.dock.minimizeWindowsIntoApplicationIcon);
            app_.dockSettings_ = snapshot.values.dock;
            app_.dockSettings_.freeItemOrder = committedFreeItemOrder;
            app_.dockSettings_.systemTaskbarAutoHide = committedTaskbarAutoHide;
            app_.dockSettings_.systemTaskbarAlignment = committedTaskbarAlignment;
            app_.dockSettings_.suppressSystemTaskbar = committedTaskbarSuppression;
            app_.dockSettings_.suppressSystemTaskbarAllMonitors = committedTaskbarSuppressionAllMonitors;
            app_.ApplyPersistentDockHostAppearance();
            app_.SyncStatusBarWhenDesktopReady();
            NormalizeDockSettings(app_.dockSettings_);
            app_.ApplyAnimationPreferences();
            if (app_.widgetEngine_)
                app_.widgetEngine_->SetCalendarDisplayPreferences(app_.generalSettings_.calendarDisplay);
            app_.ApplyFloatingDockHotkey();
            app_.UpdateLayoutWorkArea();
            app_.LayoutItems();
            app_.InvalidateDragStaticScene();
            // Taskbar color, opacity, blur, and dynamic-rule sliders are
            // continuous controls.  Apply their coalesced preview immediately
            // while keeping the Windows-owned auto-hide/alignment values at
            // their last committed state above.
            app_.RefreshSystemTaskbarAppearance(false);
            if (app_.hwnd_)
                InvalidateRect(app_.hwnd_, nullptr, TRUE);
        }
        if (HasSettingsDomain(domains, SettingsDomain::Desktop))
        {
            app_.desktopTitleLines_ = std::clamp(snapshot.values.desktop.desktopTitleLines, 1, 2);
            app_.largeFolderTitleLines_ = std::clamp(snapshot.values.desktop.largeFolderTitleLines, 1, 2);
            app_.scrollingTitleLines_ = std::clamp(snapshot.values.desktop.scrollingTitleLines, 1, 2);
            app_.titleEllipsis_ = snapshot.values.desktop.titleEllipsis;
            app_.InvalidateAllWidgetSlots();
            app_.PreviewContentSpacing(
                snapshot.values.desktop.scrollingIconSpacingYScale,
                snapshot.values.desktop.listRowSpacingScale);
            app_.PreviewIconSpacing(
                snapshot.values.desktop.iconSpacingScale);
            app_.PreviewItemIconSize(
                snapshot.values.desktop.itemIconSizeScale);
            ApplyIconAppearance(snapshot.values.desktop, true);
            app_.PreviewItemFontSize(
                snapshot.values.desktop.itemFontSizeCu);
            app_.PreviewListItemFontSize(
                snapshot.values.desktop.listItemFontSizeCu);
            app_.PreviewFanTitleFontSize(
                snapshot.values.desktop.fanTitleFontSizeCu);
            app_.PreviewItemFontWeight(static_cast<DWRITE_FONT_WEIGHT>(
                snapshot.values.desktop.itemFontWeight));
            app_.SetIconShadows(snapshot.values.desktop.iconShadows);
            app_.SetIconBeautifySettings(
                snapshot.values.desktop.iconBeautify,
                snapshot.values.desktop.beautifyFileThumbnails,
                snowdesktop::IconBeautifyUpdateKind::Preview);
        }
        return snowdesktop::SettingsActionResult::Success(domains);
    }

    snowdesktop::SettingsActionResult OnSettingsCommitted(
        const snowdesktop::SettingsSnapshot& snapshot,
        snowdesktop::SettingsDomain domains) override
    {
        using snowdesktop::HasSettingsDomain;
        using snowdesktop::SettingsDomain;

        const auto updateTouchSimulation = [&](const GeneralSettings& requested) {
            const auto& current = app_.generalSettings_;
            if (current.touchSimulationEnabled == requested.touchSimulationEnabled &&
                current.touchSimulationModifiers == requested.touchSimulationModifiers &&
                current.touchSimulationKey == requested.touchSimulationKey) return;
            if (!snowdesktop::touch_simulation::Configure(requested.touchSimulationEnabled,
                    requested.touchSimulationModifiers, requested.touchSimulationKey))
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input,
                    L"Mouse-to-touch simulation could not start", DiagnosticLogLevel::Warning);
            app_.PublishHomeAboutStatus();
        };

        // Shortcut edits only need to update the in-memory mirror and the
        // relevant registration. Running the full domain pipeline here would
        // rebuild desktop layout and erase the desktop host even though no
        // desktop pixels changed. That erase is visible through the Settings
        // backdrop as a brief black frame when the recorder closes.
        if (domains == SettingsDomain::Navigation &&
            snowdesktop::settings_update_rules::
                IsNavigationShortcutOnlyCommit(
                    app_.navigationSettings_, snapshot.values.navigation))
        {
            app_.navigationSettings_ = snapshot.values.navigation;
            app_.ApplyNavigationHotkey();
            app_.EnsureQuickNavTextFormats();
            app_.EnsureQuickNavigationSearchEdit();
            if (app_.quickNavigation_->open)
            {
                app_.RefreshQuickNavigationTypedResults();
                app_.PositionQuickNavigationWindow();
                app_.InvalidateQuickNavigationWindow();
            }
            return snowdesktop::SettingsActionResult::Success(domains);
        }
        const bool unchangedDockContentStorage =
            app_.generalSettings_.nativeStorageWidgetsEnabled == snapshot.values.general.nativeStorageWidgetsEnabled &&
            app_.generalSettings_.dockContentStorageEnabled == snapshot.values.general.dockContentStorageEnabled &&
            app_.generalSettings_.dockContentStorageDirectory == snapshot.values.general.dockContentStorageDirectory;
        if (HasSettingsDomain(domains, SettingsDomain::General) && !unchangedDockContentStorage &&
            app_.dockContentMigrationInFlight_)
            return snowdesktop::SettingsActionResult::Failure(_LW("settings.desktopContentStorage.migrationBusy"));
        if (HasSettingsDomain(domains, SettingsDomain::General) &&
            app_.generalSettings_.dockContentStorageDirectory != snapshot.values.general.dockContentStorageDirectory &&
            (app_.generalSettings_.UsesContentStorage() || !app_.desktopContentManagedDirectory_.empty()))
            return snowdesktop::SettingsActionResult::Failure(_LW("settings.desktopContentStorage.locationLocked"));
        if (HasSettingsDomain(domains, SettingsDomain::General) &&
            !snowdesktop::desktop_content_directory::CanChangeDirectory(app_.generalSettings_.dockContentStorageDirectory,
                snapshot.values.general.dockContentStorageDirectory))
            return snowdesktop::SettingsActionResult::Failure(
                _LW("settings.desktopContentStorage.chooseEmptyLocation"), SettingsDomain::General);
        if (HasSettingsDomain(domains, SettingsDomain::General) && app_.generalSettings_.UsesContentStorage() &&
            !snapshot.values.general.UsesContentStorage() && app_.desktopContentManagedDirectory_.empty())
        {
            // Settings can close storage before the first maintenance pass.
            // Keep its authorized path across that transition and a restart.
            auto directory = app_.ActiveDesktopContentDirectory();
            if (!directory.empty() && snowdesktop::desktop_content_directory::ValidDirectory(directory))
            {
                app_.desktopContentManagedDirectory_ = std::move(directory);
                if (!app_.SaveLayoutSlots(false))
                {
                    app_.desktopContentManagedDirectory_.clear();
                    return snowdesktop::SettingsActionResult::Failure(
                        _LW("app.operation.layoutUnsaved"), SettingsDomain::General);
                }
            }
        }
        if (domains == SettingsDomain::General &&
            app_.generalSettings_.showAgentInputBorder != snapshot.values.general.showAgentInputBorder)
        {
            // A border-only change must not reapply desktop presentation during a gesture.
            auto updated = app_.generalSettings_;
            updated.showAgentInputBorder = snapshot.values.general.showAgentInputBorder;
            if (updated == snapshot.values.general)
            {
                app_.generalSettings_.showAgentInputBorder = updated.showAgentInputBorder;
                if (app_.applicationControlRuntime_)
                    app_.applicationControlRuntime_->UpdatePrivateInputBorder(app_.instance_, updated.showAgentInputBorder);
                return snowdesktop::SettingsActionResult::Success(domains);
            }
        }
        if (domains == SettingsDomain::General && unchangedDockContentStorage &&
            snowdesktop::settings_update_rules::IsGeneralLoggingOnlyCommit(
                app_.generalSettings_, snapshot.values.general))
        {
            app_.generalSettings_ = snapshot.values.general;
            snowdesktop::diagnostics::SetLogModules(app_.generalSettings_.diagnosticLogModules);
            snowdesktop::diagnostics::activeRetention.store(app_.generalSettings_.diagnosticRetention);
            const auto message = L"Diagnostic settings changed mask=" +
                std::to_wstring(app_.generalSettings_.diagnosticLogModules);
            WriteDiagnosticLogEntry(message.c_str());
            return snowdesktop::SettingsActionResult::Success(domains);
        }
        if (domains == SettingsDomain::General && unchangedDockContentStorage &&
            snowdesktop::settings_update_rules::IsGeneralShortcutOnlyCommit(
                app_.generalSettings_, snapshot.values.general))
        {
            updateTouchSimulation(snapshot.values.general);
            app_.generalSettings_ = snapshot.values.general;
            snowdesktop::EmergencyRestartHotkey().Apply(app_.generalSettings_.forceRestartHotkeyEnabled,
                app_.generalSettings_.forceRestartHotkeyModifiers, app_.generalSettings_.forceRestartHotkeyVirtualKey);
            snowdesktop::SoftwareDesktopHotkey().Apply(app_.controlHwnd_, app_.generalSettings_);
            app_.ApplyWindowEdgeRevealSettings();
            app_.SyncStatusBarWhenDesktopReady();
            snowdesktop::shell_extensions::SharedMenuService().Configure(app_.generalSettings_.shellExtensions);
            app_.ApplyDesktopPassthroughHotkey();
            app_.ApplyGameModeSettings();
            return snowdesktop::SettingsActionResult::Success(domains);
        }
        if (domains == SettingsDomain::Dock &&
            app_.dockSettings_.desktopStylePresets != snapshot.values.dock.desktopStylePresets)
        {
            const auto& options = snapshot.values.dock.desktopStylePresets;
            if ((app_.dockSettings_.desktopStylePresets.last != options.last ||
                app_.dockSettings_.desktopStylePresets.other != options.other) && !app_.CanEditBarMonitorOverrides())
                return snowdesktop::SettingsActionResult::Failure(_LW("settings.bar.monitorOverrides"), domains);
            auto updated = app_.dockSettings_;
            updated.desktopStylePresets = options;
            if (updated == snapshot.values.dock)
            {
                app_.dockSettings_.desktopStylePresets = options;
                return snowdesktop::SettingsActionResult::Success(domains);
            }
        }
        if (domains == SettingsDomain::Dock &&
            snowdesktop::settings_update_rules::
                IsFloatingDockShortcutOnlyCommit(
                    app_.dockSettings_, snapshot.values.dock))
        {
            app_.dockSettings_ = snapshot.values.dock;
            app_.ApplyPersistentDockHostAppearance();
            app_.SyncStatusBarWhenDesktopReady();
            NormalizeDockSettings(app_.dockSettings_);
            app_.ApplyFloatingDockHotkey();
            return snowdesktop::SettingsActionResult::Success(domains);
        }

        DockSettings requestedDockSettings = snapshot.values.dock;
        NormalizeDockSettings(requestedDockSettings);
        const bool dockCommitted = HasSettingsDomain(domains, SettingsDomain::Dock);
        const bool generalCommitted = HasSettingsDomain(domains, SettingsDomain::General);
        bool taskbarMovedToBottom = false;
        if (dockCommitted)
        {
            const bool autoHideChanged =
                app_.dockSettings_.systemTaskbarAutoHide !=
                    requestedDockSettings.systemTaskbarAutoHide;
            const bool alignmentChanged =
                app_.dockSettings_.systemTaskbarAlignment !=
                    requestedDockSettings.systemTaskbarAlignment;
            const bool suppressionChanged =
                app_.dockSettings_.suppressSystemTaskbar != requestedDockSettings.suppressSystemTaskbar ||
                app_.dockSettings_.suppressSystemTaskbarAllMonitors != requestedDockSettings.suppressSystemTaskbarAllMonitors;

            if ((autoHideChanged || suppressionChanged) &&
                (requestedDockSettings.systemTaskbarAutoHide || requestedDockSettings.suppressSystemTaskbar))
            {
                const auto location = MoveSystemTaskbarToBottomForAutoHide();
                if (location == SystemTaskbarBottomResult::Failed)
                {
                    return snowdesktop::SettingsActionResult::Failure(
                        _LW("settings.taskbar.position.moveToBottomFailed"), SettingsDomain::Dock);
                }
                taskbarMovedToBottom = location == SystemTaskbarBottomResult::Moved;
            }

            // Queue system-owned changes before mutating the application
            // mirror.  A rejected request leaves the Dock domain pending so
            // SettingsController can surface the error and retry safely.
            // Only a transition to Always show can queue an off request.
            // Switching between hidden modes also reasserts auto-hide.
            if ((autoHideChanged || (suppressionChanged && requestedDockSettings.systemTaskbarAutoHide)) &&
                !RequestSystemTaskbarAutoHideEnabled(
                    requestedDockSettings.systemTaskbarAutoHide))
            {
                return snowdesktop::SettingsActionResult::Failure(
                    _LW("settings.taskbar.autoHide.queueFailed"),
                    SettingsDomain::Dock);
            }
            if (alignmentChanged &&
                !RequestSystemTaskbarAlignmentCentered(
                    requestedDockSettings.systemTaskbarAlignment == 1))
            {
                return snowdesktop::SettingsActionResult::Failure(
                    _LW("settings.taskbar.alignment.queueFailed"),
                    SettingsDomain::Dock);
            }
        }

        const bool dockContentStorageChanged = generalCommitted && !unchangedDockContentStorage;
        const bool storageOnly = dockContentStorageChanged && domains == SettingsDomain::General &&
            snowdesktop::settings_update_rules::IsGeneralContentStorageOnlyCommit(
                app_.generalSettings_, snapshot.values.general);
        const bool nativeStorageChanged = app_.generalSettings_.nativeStorageWidgetsEnabled !=
            snapshot.values.general.nativeStorageWidgetsEnabled;
        std::optional<bool> startingStorage;
        if (nativeStorageChanged)
            startingStorage = snapshot.values.general.nativeStorageWidgetsEnabled;
        else if (app_.generalSettings_.dockContentStorageEnabled != snapshot.values.general.dockContentStorageEnabled)
            startingStorage = snapshot.values.general.dockContentStorageEnabled;
        const bool dockEnabledChanged = generalCommitted &&
            app_.generalSettings_.dockEnabled != snapshot.values.general.dockEnabled;
        const bool keepIdleHidden = app_.desktopIconsHidden_ && app_.desktopIdleHide_.AutoHidden() &&
            app_.generalSettings_.softwareDesktopEnabled == snapshot.values.general.softwareDesktopEnabled;
        const auto& oldBar = app_.generalSettings_.statusBar;
        const auto& newBar = snapshot.values.general.statusBar;
        if (generalCommitted && !app_.applyingReadoutChanges_ && !oldBar.pendingReadoutMigration)
            app_.QueueStatusReadoutChanges(oldBar, newBar);
        const bool statusBarVisibilityChanged = generalCommitted &&
            (oldBar.enabled != newBar.enabled || (newBar.enabled &&
                BarMonitorVisibility(oldBar.monitorScope, oldBar.monitorVisibility) !=
                BarMonitorVisibility(newBar.monitorScope, newBar.monitorVisibility)));
        const bool languageChanged = generalCommitted && std::strcmp(
            app_.generalSettings_.language, snapshot.values.general.language) != 0;
        // Publish both domain mirrors before any layout, surface or hotkey
        // observes a desktop-style preset. Shell request rejection above must
        // still leave both mirrors untouched.
        if (dockCommitted)
        {
            const bool dockOrderChanged = app_.dockSettings_.freeItemOrder != requestedDockSettings.freeItemOrder;
            const bool windowTitlesChanged = requestedDockSettings.showWindowTitles != app_.dockSettings_.showWindowTitles ||
                (requestedDockSettings.showWindowTitles &&
                 requestedDockSettings.windowTitlesOnlyMultiple != app_.dockSettings_.windowTitlesOnlyMultiple);
            const auto& previousDock = app_.dockSettings_;
            const bool runningAreaChanged =
                requestedDockSettings.runningAreaCurrentMonitorOnly != previousDock.runningAreaCurrentMonitorOnly ||
                requestedDockSettings.lastMonitorOverride.showRunningArea != previousDock.lastMonitorOverride.showRunningArea ||
                requestedDockSettings.otherMonitorOverride.showRunningArea != previousDock.otherMonitorOverride.showRunningArea ||
                (requestedDockSettings.runningAreaCurrentMonitorOnly &&
                    (requestedDockSettings.monitorScope != previousDock.monitorScope ||
                     requestedDockSettings.monitorVisibility != previousDock.monitorVisibility));
            if (windowTitlesChanged || (requestedDockSettings.showWindowTitles && app_.dockTaskWindowTitles_.empty()))
                app_.dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
            RefreshDockMinimizedWindowMode(requestedDockSettings.minimizeWindowsIntoApplicationIcon);
            app_.dockSettings_ = requestedDockSettings;
            if (windowTitlesChanged || runningAreaChanged)
            {
                app_.HideDockWindowPreview();
                app_.InvalidateDockContainers();
            }
            if (dockOrderChanged)
            {
                app_.EndDragSession();
                app_.ClearDockPressedState();
                app_.NormalizeDockRecycleBinPosition();
                app_.InvalidateDockContainers();
            }
        }
        if (generalCommitted)
        {
            const bool revokeAgentAccess = app_.generalSettings_.agentOperationsEnabled &&
                !snapshot.values.general.agentOperationsEnabled;
            const bool borderChanged = app_.generalSettings_.showAgentInputBorder !=
                snapshot.values.general.showAgentInputBorder;
            updateTouchSimulation(snapshot.values.general);
            app_.generalSettings_ = snapshot.values.general;
            if (revokeAgentAccess && app_.applicationControlRuntime_)
                app_.applicationControlRuntime_->RevokeAccess();
            else if (borderChanged && app_.applicationControlRuntime_)
                app_.applicationControlRuntime_->UpdatePrivateInputBorder(
                    app_.instance_, app_.generalSettings_.showAgentInputBorder);
            app_.ApplyScreenTimeEnabled();
        }

        if (HasSettingsDomain(domains, SettingsDomain::Personalization))
        {
            app_.personalizationSettings_ = snapshot.values.personalization;
            if (app_.dockWindowPreview_)
                app_.dockWindowPreview_->SetPinBorderAppearance(app_.personalizationSettings_);
            app_.ApplyQuickNavigationAppearance();
            app_.ApplyCollectionPopupAppearance();
            app_.ApplyPersistentDockHostAppearance();
            app_.SyncStatusBarWhenDesktopReady();
            app_.RefreshSystemTaskbarAppearance(false);
            app_.InvalidateAllWidgetSlots();
        }
        // A combined commit rebuilds and presents Dock hosts from the
        // new geometry in the General layout pass below.
        if (dockCommitted && !generalCommitted)
        {
            app_.ApplyPersistentDockHostAppearance();
            app_.SyncStatusBarWhenDesktopReady();
            app_.ApplyAnimationPreferences();
            if (app_.widgetEngine_)
                app_.widgetEngine_->SetCalendarDisplayPreferences(app_.generalSettings_.calendarDisplay);
            app_.ApplyFloatingDockHotkey();
            app_.UpdateLayoutWorkArea();
            app_.LayoutItems();
            app_.SaveLayoutSlots();
            app_.InvalidateDragStaticScene();
            app_.RefreshSystemTaskbarAppearance(true);
        }
        if (HasSettingsDomain(domains, SettingsDomain::Navigation))
        {
            app_.navigationSettings_ = snapshot.values.navigation;
            app_.ApplyNavigationHotkey();
            app_.EnsureQuickNavTextFormats();
            app_.EnsureQuickNavigationSearchEdit();
            if (app_.quickNavigation_->open)
            {
                app_.RefreshQuickNavigationTypedResults();
                app_.PositionQuickNavigationWindow();
                app_.InvalidateQuickNavigationWindow();
            }
        }
        if (generalCommitted)
        {
            if (dockContentStorageChanged)
            {
                app_.nextDesktopContentCheck_ = 0;
                app_.SyncFolderChangeNotifications();
                // Publish the direction before replying to Settings, but leave
                // directory scans, identity checks and queueing to a later turn.
                if (startingStorage && app_.settingsController_ && !app_.dockContentMigrationInFlight_)
                    app_.settingsController_->SetDesktopContentMigrationStatus(
                        {0, 0, true, false, *startingStorage, true});
                app_.uiAnimationScheduler_.ScheduleOnce(1u, [app = &app_](snowdesktop::UiScheduleToken) {
                    app->ContinueDockContentMigration();
                });
                app_.RequestShellRefresh();
                if (storageOnly)
                {
                    // Storage changes do not toggle the desktop. Keep Explorer
                    // and unrelated Lua windows live, retiring outgoing input.
                    if (nativeStorageChanged && !app_.generalSettings_.dockEnabled)
                        app_.ApplyFloatingDockHotkey();
                    if (nativeStorageChanged && !app_.customDesktopVisible_ && !app_.generalSettings_.softwareDesktopEnabled)
                    {
                        if (app_.NativeStorageActive()) app_.desktopIconsHidden_ = false;
                        else if (std::ranges::any_of(app_.widgets_, [](const auto& widget) { return widget.IsProjectedStorage(); }))
                            app_.RetireDesktopSurfaceInput(true);
                        app_.RefreshNativeWidgets();
                    }
                    return snowdesktop::SettingsActionResult::Success(domains);
                }
            }
            app_.UpdateSteamPresence();
            app_.ApplyRuntimeModulePolicy();
            app_.SyncStatusBarWhenDesktopReady();
            snowdesktop::shell_extensions::SharedMenuService().Configure(app_.generalSettings_.shellExtensions);
            Locale::Instance().SetLanguage(app_.generalSettings_.language);
            app_.ApplyAnimationPreferences();
            if (app_.widgetEngine_)
                app_.widgetEngine_->SetCalendarDisplayPreferences(app_.generalSettings_.calendarDisplay);
            // Reapplying desktop presentation reveals its items. Keep an
            // automatic hide in place while applying the idle preferences.
            if (!keepIdleHidden)
                app_.SetSoftwareDesktopEnabled(
                    app_.generalSettings_.softwareDesktopEnabled, false);
            app_.UpdateDesktopIdleHide();
            snowdesktop::EmergencyRestartHotkey().Apply(app_.generalSettings_.forceRestartHotkeyEnabled,
                app_.generalSettings_.forceRestartHotkeyModifiers, app_.generalSettings_.forceRestartHotkeyVirtualKey);
            snowdesktop::SoftwareDesktopHotkey().Apply(app_.controlHwnd_, app_.generalSettings_);
            app_.ApplyWindowEdgeRevealSettings();
            app_.ApplyDesktopPassthroughHotkey();
            app_.ApplyGameModeSettings();
            app_.ApplyFloatingDockHotkey();
            if (dockEnabledChanged)
            {
                if (!app_.generalSettings_.dockEnabled)
                    app_.dockWindowThumbnails_.Clear();
                app_.dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
                if (app_.settingsController_)
                {
                    auto desktop = snapshot.values.desktop;
                    desktop.dockEnabled =
                        app_.generalSettings_.dockEnabled;
                    (void)app_.settingsController_->SynchronizeDesktop(
                        std::move(desktop));
                }
            }
            if (dockCommitted || dockEnabledChanged || statusBarVisibilityChanged)
            {
                app_.UpdateLayoutWorkArea();
                if (dockEnabledChanged && !app_.generalSettings_.dockEnabled)
                    app_.RestoreDockEntriesToDesktop();
                app_.LayoutItems();
                if (dockCommitted || dockEnabledChanged)
                    app_.SaveLayoutSlots();
                app_.InvalidateDragStaticScene();
            }
            app_.ApplyQuickNavigationAppearance();
            app_.ApplyCollectionPopupAppearance();
            if (languageChanged)
                app_.ApplyLanguageChange();
            if (dockCommitted)
                app_.RefreshSystemTaskbarAppearance(true);
        }
        if (HasSettingsDomain(domains, SettingsDomain::Category))
        {
            const bool collectionPolicyChanged = app_.categorySettings_.collectProgramsEnabled !=
                snapshot.values.category.collectProgramsEnabled ||
                app_.categorySettings_.rules.size() != snapshot.values.category.rules.size() ||
                !std::equal(app_.categorySettings_.rules.begin(), app_.categorySettings_.rules.end(),
                    snapshot.values.category.rules.begin(), [](const CategoryRule& before, const CategoryRule& after) {
                        return before.id == after.id && before.enabled == after.enabled &&
                            before.extensions == after.extensions;
                    });
            app_.categorySettings_ = snapshot.values.category;
            NormalizeCategorySettings(app_.categorySettings_);
            for (auto& container : app_.containers_)
            {
                if (auto* categories =
                        dynamic_cast<FileCategories*>(container.get()))
                    categories->InvalidateCategoryCache();
                else if (auto* mapping =
                             dynamic_cast<FolderMapping*>(container.get()))
                    mapping->InvalidateFilterCache();
                else if (auto* group =
                             dynamic_cast<FileGroup*>(container.get()))
                    group->InvalidateHostedView();
            }
            if (collectionPolicyChanged)
            {
                app_.ApplyAutoCollectFileCategoryWidgets();
                app_.LayoutItems();
                app_.RebuildContainersAndItems();
                app_.SaveLayoutSlots();
            }
            if (app_.dockFolderPopupContainer_)
                app_.dockFolderPopupContainer_->InvalidateFilterCache();
            app_.InvalidateCollectionPopupContent();
            app_.InvalidateFloatingPopupWindow(false);
        }
        if (HasSettingsDomain(domains, SettingsDomain::Desktop))
        {
            const auto& desktop = snapshot.values.desktop;
            app_.desktopTitleLines_ = std::clamp(desktop.desktopTitleLines, 1, 2);
            app_.largeFolderTitleLines_ = std::clamp(desktop.largeFolderTitleLines, 1, 2);
            app_.scrollingTitleLines_ = std::clamp(desktop.scrollingTitleLines, 1, 2);
            app_.titleEllipsis_ = desktop.titleEllipsis;
            app_.InvalidateAllWidgetSlots();
            app_.SetIconSpacing(desktop.iconSpacingScale);
            app_.SetContentSpacing(desktop.scrollingIconSpacingYScale,
                desktop.listRowSpacingScale);
            app_.SetItemIconSize(desktop.itemIconSizeScale);
            ApplyIconAppearance(desktop, false);
            app_.SetItemFontSize(desktop.itemFontSizeCu);
            app_.SetListItemFontSize(desktop.listItemFontSizeCu);
            app_.SetFanTitleFontSize(desktop.fanTitleFontSizeCu);
            app_.SetItemFontWeight(static_cast<DWRITE_FONT_WEIGHT>(
                desktop.itemFontWeight));
            app_.SetShortcutArrowMode(desktop.shortcutArrowMode);
            app_.SetGroupComponentBadges(desktop.groupComponentBadges);
            app_.SetIconShadows(desktop.iconShadows);
            app_.SetIconBeautifySettings(
                desktop.iconBeautify,
                desktop.beautifyFileThumbnails,
                snowdesktop::IconBeautifyUpdateKind::Commit);
        }
        if (app_.hwnd_)
            InvalidateRect(app_.hwnd_, nullptr, TRUE);
        auto result = snowdesktop::SettingsActionResult::Success(domains);
        if (taskbarMovedToBottom)
            result.message = _LW("settings.taskbar.position.movedToBottom");
        return result;
    }

    snowdesktop::SettingsActionResult OnSettingsRouteChanged(
        const snowdesktop::SettingsRoute& route) override
    {
        if (!app_.iconAppearanceTarget_.empty() && route.page != snowdesktop::SettingsPage::AppearanceIconBeautification)
        {
            snowdesktop::IconAppearanceRequest close; close.action = "close";
            (void)app_.EditIconAppearance(std::move(close));
        }
        // Windows owns these taskbar values. Reconcile them whenever the
        // already-open settings window enters either route that exposes them;
        // reopening the window is not the only way to reveal those controls.
        if (route.page == snowdesktop::SettingsPage::Taskbar ||
            route.page == snowdesktop::SettingsPage::DesktopStyle)
            app_.SyncSystemTaskbarSettingsFromWindows();
        return snowdesktop::SettingsActionResult::Success();
    }

    snowdesktop::SettingsActionResult Invoke(
        const Request& request) override
    {
        switch (request.action)
        {
        case Action::ApplyLanguage:
            app_.ApplyLanguageChange();
            break;
        case Action::RegisterHotkeys:
            snowdesktop::EmergencyRestartHotkey().Apply(app_.generalSettings_.forceRestartHotkeyEnabled,
                app_.generalSettings_.forceRestartHotkeyModifiers, app_.generalSettings_.forceRestartHotkeyVirtualKey);
            snowdesktop::SoftwareDesktopHotkey().Apply(app_.controlHwnd_, app_.generalSettings_);
            app_.ApplyWindowEdgeRevealSettings();
            app_.ApplyNavigationHotkey();
            app_.EnsureQuickNavTextFormats();
            app_.EnsureQuickNavigationSearchEdit();
            if (app_.quickNavigation_->open)
            {
                app_.RefreshQuickNavigationTypedResults();
                app_.PositionQuickNavigationWindow();
                app_.InvalidateQuickNavigationWindow();
            }
            app_.ApplyDesktopPassthroughHotkey();
            app_.ApplyGameModeSettings();
            app_.ApplyFloatingDockHotkey();
            break;
        case Action::ApplyDock:
            app_.ApplyFloatingDockHotkey();
            app_.UpdateLayoutWorkArea();
            app_.LayoutItems();
            break;
        case Action::GetDockRunningApplications:
        case Action::GetDockTrayApplications:
        {
            auto result = snowdesktop::SettingsActionResult::Success();
            result.dockApplications = snowdesktop::dock_fullscreen::CollectApplications(
                app_.dockUnpinnedRunningApps_, app_.dockRunningWindows_,
                [this](HWND window, const std::wstring& cachedName, const std::wstring& cachedPath)
                    -> std::optional<DockFullscreenApplication> {
                    if (!IsWindow(window)) return std::nullopt;
                    const auto path = cachedPath.empty() ? QueryDockWindowExecutablePath(window) : cachedPath;
                    std::wstring name = cachedName;
                    if (name.empty())
                    {
                        wchar_t title[512]{};
                        GetWindowTextW(window, title, static_cast<int>(std::size(title)));
                        name = title;
                    }
                    if (name.empty()) name = std::filesystem::path(path).filename().wstring();
                    return DockFullscreenApplication{name, path};
                });
            if (request.action == Action::GetDockTrayApplications)
            {
                const auto snapshot = app_.EnsureDockTrayService()->Current();
                for (const auto& icon : snapshot.icons)
                {
                    if (icon.application.empty() || (icon.state & NIS_HIDDEN)) continue;
                    if (std::none_of(result.dockApplications.begin(), result.dockApplications.end(), [&](const auto& application) {
                            return snowdesktop::dock_fullscreen::SameExecutable(application.executable, icon.application);
                        }))
                        result.dockApplications.push_back({std::filesystem::path(icon.application).filename().wstring(), icon.application});
                }
            }
            return result;
        }
        case Action::GetGameModeRunningApplications:
        {
            auto result = snowdesktop::SettingsActionResult::Success();
            EnumWindows([](HWND window, LPARAM data) -> BOOL {
                auto& apps = *reinterpret_cast<std::vector<DockFullscreenApplication>*>(data);
                if (!IsWindowVisible(window) ||
                    !snowdesktop::dock_window_rules::IsTaskWindowStyleEligible(
                        GetWindowLongPtrW(window, GWL_EXSTYLE), GetWindow(window, GW_OWNER) != nullptr))
                    return TRUE;
                DWORD process = 0;
                GetWindowThreadProcessId(window, &process);
                if (!process || process == GetCurrentProcessId()) return TRUE;
                DWORD cloaked = 0;
                if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
                    cloaked) return TRUE;
                auto path = snowdesktop::dock_fullscreen::NormalizeExecutable(QueryDockProcessExecutablePath(process));
                if (path.empty() || std::any_of(apps.begin(), apps.end(), [&](const auto& app) {
                        return snowdesktop::dock_fullscreen::SameExecutable(app.executable, path);
                    })) return TRUE;
                wchar_t title[512]{};
                GetWindowTextW(window, title, static_cast<int>(std::size(title)));
                auto name = title[0] ? std::wstring(title) : std::filesystem::path(path).stem().wstring();
                apps.push_back({std::move(name), std::move(path)});
                return apps.size() < GameModeSettings::MaxApplications;
            }, reinterpret_cast<LPARAM>(&result.dockApplications));
            return result;
        }
        case Action::ApplyTaskbar:
            app_.RefreshSystemTaskbarAppearance(true);
            break;
        case Action::RetrySystemTaskbarAutoHide:
        {
            if (!app_.dockSettings_.systemTaskbarAutoHide &&
                !ShouldSuppressSystemTaskbar(app_.dockSettings_, app_.generalSettings_.dockEnabled))
                break;
            const auto location = MoveSystemTaskbarToBottomForAutoHide();
            if (location == SystemTaskbarBottomResult::Failed)
                return snowdesktop::SettingsActionResult::Failure(_LW("settings.taskbar.position.moveToBottomFailed"));
            if (!RequestSystemTaskbarAutoHideEnabled(true))
                return snowdesktop::SettingsActionResult::Failure(_LW("settings.taskbar.autoHide.queueFailed"));
            auto result = snowdesktop::SettingsActionResult::Success();
            if (location == SystemTaskbarBottomResult::Moved)
                result.message = _LW("settings.taskbar.position.movedToBottom");
            return result;
        }
        case Action::ApplyDesktopLayout:
            app_.UpdateLayoutWorkArea();
            app_.LayoutItems();
            app_.SaveLayoutSlots();
            break;
        case Action::ApplyCategories:
            if (app_.hwnd_)
                InvalidateRect(app_.hwnd_, nullptr, FALSE);
            break;
        case Action::RefreshDesktop:
            app_.ReloadItems();
            break;
        case Action::RefreshWidgets:
            if (app_.widgetEngine_)
            {
                for (const auto& widget : app_.widgets_)
                {
                    if (widget.type == DesktopWidgetType::LuaScript)
                        app_.widgetEngine_->ReloadWidget(widget.id);
                }
            }
            break;
        case Action::AddWidgetToDesktop:
        {
            if (!app_.AddLuaWidgetAt(POINT{ -32000, -32000 }, request.value))
            {
                return snowdesktop::SettingsActionResult::Failure(
                    L"The widget could not be added to the desktop.");
            }
            break;
        }
        case Action::ReloadWidgetInstance:
            if (!app_.widgetEngine_ ||
                !app_.widgetEngine_->ReloadWidget(request.widgetInstanceId))
            {
                return snowdesktop::SettingsActionResult::Failure(
                    L"The widget instance could not be reloaded.");
            }
            break;
        case Action::RestartExplorer:
            if (!app_.RestartExplorerWithRecovery())
            {
                return snowdesktop::SettingsActionResult::Failure(
                    _LW("app.interact.restart_explorer_fail"));
            }
            break;
        case Action::RestartApplication:
            if (!app_.RequestRestart())
            {
                return snowdesktop::SettingsActionResult::Failure(
                    _LW("app.run.restart_failed"));
            }
            break;
        case Action::OpenDataDirectory:
        {
            const std::wstring path = GetDataDirectoryPath();
            if (!snowdesktop::ShellLaunchWorker::ExecuteInteractive(
                    app_.controlHwnd_, path, nullptr, SW_SHOWNORMAL, false))
            {
                return snowdesktop::SettingsActionResult::Failure(
                    _LW("settings.backup.error.openLocation"));
            }
            break;
        }
        case Action::SetAutoStartEnabled:
        case Action::SetAutoStartPriority:
        {
            ++app_.settingsAutoStartMutationRevision_;
            const snowdesktop::AutoStartApplyResult result = request.action == Action::SetAutoStartEnabled
                ? app_.ApplyAutoStartEnabled(request.boolValue) : ApplyAutoStartPriority(request.value);
            app_.settingsAutoStartState_ = result.state;

            // The unified per-user logon task is authoritative. Publish the
            // actual state even when Windows rejected the requested value so
            // the toggle never remains optimistically out of sync and the
            // General JSON domain never becomes dirty for a runtime setting.
            app_.generalSettings_.autoStartEnabled =
                result.state.stateKnown && result.state.enabled;
            app_.generalSettings_.autoStartPriority = result.state.priority;
            if (app_.settingsController_)
            {
                app_.settingsController_->SynchronizeAutoStart(
                    app_.generalSettings_.autoStartEnabled, app_.generalSettings_.autoStartPriority);
            }
            if (!result.Succeeded())
            {
                return snowdesktop::SettingsActionResult::Failure(
                    result.message);
            }
            break;
        }
        case Action::CheckForUpdates:
            return app_.OpenStoreUpdates();
        case Action::OpenProject:
            if (reinterpret_cast<INT_PTR>(ShellExecuteW(
                    app_.controlHwnd_, L"open",
                    L"https://github.com/FreeFallingSnow/SnowDesktop",
                    nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            {
                return snowdesktop::SettingsActionResult::Failure(
                    _LW("settings.about.link.openFailed"));
            }
            break;
        case Action::OpenLicense:
        case Action::OpenThirdPartyNotices:
        {
            const wchar_t* filename = request.action == Action::OpenLicense
                ? L"LICENSE" : L"THIRD_PARTY_NOTICES.md";
            std::filesystem::path target =
                std::filesystem::path(GetExecutableDirectoryPath()) /
                filename;
            if (!std::filesystem::exists(target))
            {
                target = request.action == Action::OpenLicense
                    ? L"https://github.com/FreeFallingSnow/"
                      L"SnowDesktop/blob/main/LICENSE"
                    : L"https://github.com/FreeFallingSnow/"
                      L"SnowDesktop/blob/main/THIRD_PARTY_NOTICES.md";
            }
            if (!snowdesktop::ShellLaunchWorker::ExecuteInteractive(
                    app_.controlHwnd_, target.wstring(), nullptr, SW_SHOWNORMAL, false))
            {
                return snowdesktop::SettingsActionResult::Failure(
                    _LW("settings.about.link.openFailed"));
            }
            break;
        }
        case Action::ClearScreenTime:
        {
            app_.EnsureScreenTimeTracker();
            std::string error;
            if (!app_.screenTime_->Clear(&error))
            {
                const auto diagnostic = L"[ScreenTime] Could not clear history: " + Utf8ToWide(error);
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings, diagnostic.c_str(), DiagnosticLogLevel::Error);
                return snowdesktop::SettingsActionResult::Failure(_LW("settings.status.saveFailed"));
            }
            break;
        }
        case Action::SetAnimationDiagnostics:
            app_.uiAnimationScheduler_.SetDiagnosticsEnabled(
                request.boolValue);
            app_.PublishHomeAboutStatus();
            break;
        case Action::SetDebugProfileEnabled:
        case Action::SetDebugDesktopDirectory:
        case Action::ClearDebugProfile:
        case Action::CreateDebugEnvironment:
        case Action::SelectDebugEnvironment:
        case Action::RenameDebugEnvironment:
            return app_.ChangeDebugProfile(request);
        case Action::SetTemporaryGridInitialization:
            return app_.SetTemporaryGridInitialization(request.boolValue);
        case Action::StartUsageGuidePractice:
        {
            const auto task = snowdesktop::usage_guide::ParseTopic(WideToUtf8(request.value));
            if (!task) return snowdesktop::SettingsActionResult::Failure(
                _LW("start.error.unavailable"));
            return app_.StartUsageGuidePractice(*task);
        }
        case Action::SetUsageGuideExpanded:
            return app_.SetUsageGuideExpanded(request.boolValue);
        case Action::TriggerCrashTest:
            TriggerCrashForTesting();
            break;
        case Action::ProbeHotkeyAvailability:
            if (request.hotkeyTarget == HotkeyTarget::None)
            {
                return snowdesktop::SettingsActionResult::Failure(
                    std::wstring(_LW("app.settings.hotkey_status_in_use")) + L" — " +
                        _LW("app.settings.hotkey_conflict_system"));
            }
            const HotkeyProbeResult hotkeyProbe = ProbeHotkeyAvailability(
                request.hotkeyTarget,
                request.modifiers,
                request.virtualKey);
            if (hotkeyProbe.available)
            {
                return snowdesktop::SettingsActionResult::Success();
            }
            if (hotkeyProbe.conflictTarget != HotkeyTarget::None)
            {
                return snowdesktop::SettingsActionResult::Failure(
                    std::wstring(_LW("app.settings.hotkey_status_conflict")) + L" — " +
                    _LFW("app.settings.hotkey_conflict_with",
                        _LW(HotkeyTargetLabelKey(
                            hotkeyProbe.conflictTarget))));
            }
            return snowdesktop::SettingsActionResult::Failure(
                std::wstring(_LW("app.settings.hotkey_status_in_use")) + L" — " +
                    _LW("app.settings.hotkey_conflict_system"));
        }
        return snowdesktop::SettingsActionResult::Success();
    }

private:
    struct HotkeyProbeResult
    {
        bool available = false;
        HotkeyTarget conflictTarget = HotkeyTarget::None;
    };

    static const char* HotkeyTargetLabelKey(HotkeyTarget target) noexcept
    {
        switch (target)
        {
        case HotkeyTarget::QuickNavigation:
            return "app.settings.quick_navigation";
        case HotkeyTarget::DesktopPassthrough:
            return "app.settings.desktop_passthrough_hotkey";
        case HotkeyTarget::ForceRestart:
            return "settings.debug.forceRestartHotkey";
        case HotkeyTarget::SoftwareDesktop:
            return "app.settings.software_desktop_hotkey";
        case HotkeyTarget::FloatingDock:
            return "app.settings.dock_bar";
        case HotkeyTarget::PagePrevious:
            return "app.settings.page_navigation_previous";
        case HotkeyTarget::PageNext:
            return "app.settings.page_navigation_next";
        case HotkeyTarget::GridPreview:
            return "settings.pages.gridPreview";
        case HotkeyTarget::GameMode:
            return "settings.gameMode.hotkey";
        case HotkeyTarget::None:
        default:
            return "app.settings.hotkey";
        }
    }

    HotkeyProbeResult ProbeHotkeyAvailability(
        HotkeyTarget target,
        UINT modifiers,
        UINT virtualKey) const
    {
        if (virtualKey == 0)
            return {};

        const UINT normalizedModifiers = modifiers &
            (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN);
        const auto matches = [normalizedModifiers, virtualKey](
            UINT configuredModifiers,
            UINT configuredVirtualKey) {
            return normalizedModifiers ==
                    (configuredModifiers &
                        (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN)) &&
                virtualKey == configuredVirtualKey;
        };

        const auto conflictsWith = [target, &matches](
            HotkeyTarget configuredTarget,
            bool enabled,
            UINT configuredModifiers,
            UINT configuredVirtualKey) {
            return target != configuredTarget && enabled &&
                matches(configuredModifiers, configuredVirtualKey);
        };
        if (conflictsWith(HotkeyTarget::QuickNavigation,
                app_.navigationSettings_.enabled,
                app_.navigationSettings_.modifiers,
                app_.navigationSettings_.virtualKey))
            return { false, HotkeyTarget::QuickNavigation };
        if (conflictsWith(HotkeyTarget::DesktopPassthrough,
                app_.generalSettings_.desktopPassthroughHotkeyEnabled,
                app_.generalSettings_.desktopPassthroughHotkeyModifiers,
                app_.generalSettings_.desktopPassthroughHotkeyVirtualKey))
            return { false, HotkeyTarget::DesktopPassthrough };
        if (conflictsWith(HotkeyTarget::ForceRestart,
                app_.generalSettings_.forceRestartHotkeyEnabled,
                app_.generalSettings_.forceRestartHotkeyModifiers,
                app_.generalSettings_.forceRestartHotkeyVirtualKey))
            return { false, HotkeyTarget::ForceRestart };
        if (conflictsWith(HotkeyTarget::SoftwareDesktop,
                app_.generalSettings_.softwareDesktopHotkeyEnabled,
                app_.generalSettings_.softwareDesktopHotkeyModifiers,
                app_.generalSettings_.softwareDesktopHotkeyVirtualKey))
            return { false, HotkeyTarget::SoftwareDesktop };
        if (conflictsWith(HotkeyTarget::FloatingDock,
                app_.generalSettings_.dockEnabled &&
                    app_.dockSettings_.floatingShortcutMode,
                app_.dockSettings_.floatingHotkeyModifiers,
                app_.dockSettings_.floatingHotkeyVirtualKey))
            return { false, HotkeyTarget::FloatingDock };
        if (conflictsWith(HotkeyTarget::PagePrevious,
                app_.generalSettings_.pageNavigationKeyboardEnabled,
                app_.generalSettings_.pageNavigationPreviousModifiers,
                app_.generalSettings_.pageNavigationPreviousVirtualKey))
            return { false, HotkeyTarget::PagePrevious };
        if (conflictsWith(HotkeyTarget::PageNext,
                app_.generalSettings_.pageNavigationKeyboardEnabled,
                app_.generalSettings_.pageNavigationNextModifiers,
                app_.generalSettings_.pageNavigationNextVirtualKey))
            return { false, HotkeyTarget::PageNext };
        if (conflictsWith(HotkeyTarget::GridPreview,
                app_.generalSettings_.gridPreviewHotkeyEnabled,
                app_.generalSettings_.gridPreviewHotkeyModifiers,
                app_.generalSettings_.gridPreviewHotkeyVirtualKey))
            return { false, HotkeyTarget::GridPreview };
        if (conflictsWith(HotkeyTarget::GameMode,
                app_.generalSettings_.gameMode.hotkeyVirtualKey != 0,
                app_.generalSettings_.gameMode.hotkeyModifiers,
                app_.generalSettings_.gameMode.hotkeyVirtualKey))
            return { false, HotkeyTarget::GameMode };

        if ((target == HotkeyTarget::PagePrevious ||
                target == HotkeyTarget::PageNext ||
                target == HotkeyTarget::GridPreview) &&
            snowdesktop::page_navigation_rules::
                IsReservedDesktopSingleKey(
                    normalizedModifiers, virtualKey))
        {
            return {};
        }
        if (target == HotkeyTarget::PagePrevious ||
            target == HotkeyTarget::PageNext)
        {
            // Page navigation is dispatched inside SnowDesktop's desktop
            // input path. Once reserved keys and application conflicts have
            // been rejected it must not be tested with RegisterHotKey.
            return { true, HotkeyTarget::None };
        }

        switch (target)
        {
        case HotkeyTarget::GameMode:
            if (matches(app_.generalSettings_.gameMode.hotkeyModifiers,
                    app_.generalSettings_.gameMode.hotkeyVirtualKey))
                return { app_.gameMode_.hotkeyRegistered, HotkeyTarget::None };
            break;
        case HotkeyTarget::ForceRestart:
            if (app_.generalSettings_.forceRestartHotkeyEnabled &&
                matches(app_.generalSettings_.forceRestartHotkeyModifiers,
                    app_.generalSettings_.forceRestartHotkeyVirtualKey))
                return { snowdesktop::EmergencyRestartHotkey().Matches(modifiers, virtualKey),
                    HotkeyTarget::None };
            break;
        case HotkeyTarget::SoftwareDesktop:
            if (app_.generalSettings_.softwareDesktopHotkeyEnabled &&
                matches(app_.generalSettings_.softwareDesktopHotkeyModifiers,
                    app_.generalSettings_.softwareDesktopHotkeyVirtualKey))
                return { snowdesktop::SoftwareDesktopHotkey().Matches(modifiers, virtualKey),
                    HotkeyTarget::None };
            break;
        case HotkeyTarget::QuickNavigation:
            if (app_.navigationSettings_.enabled &&
                matches(app_.navigationSettings_.modifiers,
                    app_.navigationSettings_.virtualKey))
            {
                return { app_.navigationHotkeyRegistered_,
                    HotkeyTarget::None };
            }
            break;
        case HotkeyTarget::DesktopPassthrough:
            if (app_.generalSettings_.desktopPassthroughHotkeyEnabled &&
                app_.customDesktopVisible_ &&
                matches(app_.generalSettings_.
                        desktopPassthroughHotkeyModifiers,
                    app_.generalSettings_.
                        desktopPassthroughHotkeyVirtualKey))
            {
                return { app_.desktopPassthroughHotkeyRegistered_,
                    HotkeyTarget::None };
            }
            break;
        case HotkeyTarget::FloatingDock:
            if (app_.generalSettings_.dockEnabled &&
                app_.dockSettings_.floatingShortcutMode &&
                matches(app_.dockSettings_.floatingHotkeyModifiers,
                    app_.dockSettings_.floatingHotkeyVirtualKey))
            {
                return { app_.floatingDockHotkeyRegistered_,
                    HotkeyTarget::None };
            }
            break;
        case HotkeyTarget::PagePrevious:
        case HotkeyTarget::PageNext:
            return { true, HotkeyTarget::None };
        case HotkeyTarget::GridPreview:
            return { normalizedModifiers != MOD_ALT || virtualKey != VK_F4,
                HotkeyTarget::None };
        case HotkeyTarget::None:
            return {};
        }

        HWND probeWindow =
            app_.controlHwnd_ && IsWindow(app_.controlHwnd_)
                ? app_.controlHwnd_
                : (app_.inputHwnd_ && IsWindow(app_.inputHwnd_)
                    ? app_.inputHwnd_ : app_.hwnd_);
        if (!probeWindow || !IsWindow(probeWindow))
            return {};

        const BOOL registered = RegisterHotKey(
            probeWindow,
            kSettingsHotkeyProbeId,
            normalizedModifiers | MOD_NOREPEAT,
            virtualKey);
        if (!registered)
            return {};

        UnregisterHotKey(probeWindow, kSettingsHotkeyProbeId);
        return { true, HotkeyTarget::None };
    }

    void RefreshDockMinimizedWindowMode(bool groupMinimizedWindows)
    {
        if (app_.dockSettings_.minimizeWindowsIntoApplicationIcon == groupMinimizedWindows) return;
        app_.dockWindowThumbnails_.Clear();
        app_.HideDockWindowPreview();
        app_.dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
    }

    DesktopApp& app_;
};

void DesktopApp::InitializeSettingsController()
{
    settingsHostActions_ =
        std::make_unique<SettingsHostActionsAdapter>(*this);
    settingsController_ = std::make_unique<snowdesktop::SettingsController>(
        snowdesktop::CreateNativeSettingsStore(),
        settingsHostActions_.get());

    const snowdesktop::SettingsActionResult result =
        settingsController_->Initialize();
    const auto snapshot = settingsController_->Snapshot();
    if (snapshot && snapshot->initialized)
    {
        personalizationSettings_ = snapshot->values.personalization;
        dockSettings_ = snapshot->values.dock;
        navigationSettings_ = snapshot->values.navigation;
        generalSettings_ = snapshot->values.general;
        snowdesktop::shell_extensions::SharedMenuService().Configure(generalSettings_.shellExtensions);
        ApplyAnimationPreferences();
        categorySettings_ = snapshot->values.category;
        // External task state is refreshed when settings are opened. Startup
        // must not wait for Task Scheduler RPC or migrate legacy tasks here.
        (void)settingsController_->SynchronizeGeneral(generalSettings_);
    }
    if (!result.Succeeded())
    {
        std::wstring message =
            L"SettingsController initialized with recoverable load errors";
        if (!result.message.empty())
        {
            message += L": ";
            message += result.message;
        }
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings, message.c_str(), DiagnosticLogLevel::Warning);
    }
}

void DesktopApp::ShowSettingsWindow(snowdesktop::SettingsRoute route, bool activate)
{
    settingsWindowOpenRequest_.Request(std::move(route), activate);
    TryShowPendingSettingsWindow();
}

bool DesktopApp::IsSettingsApplicationWindow(HWND window) const noexcept
{
    if (!window || !settingsWindow_)
        return false;
    const HWND settings = settingsWindow_->Window();
    if (!settings || !IsWindow(settings))
        return false;

    HWND root = GetAncestor(window, GA_ROOT);
    if (!root)
        root = window;
    HWND rootOwner = GetAncestor(window, GA_ROOTOWNER);
    if (!rootOwner)
        rootOwner = root;
    return root == settings || rootOwner == settings;
}

void DesktopApp::TryShowPendingSettingsWindow()
{
    if (!settingsWindowOpenRequest_.Pending() ||
        !startupInitializationComplete_ || settingsWindowOpening_)
        return;

    const snowdesktop::SettingsRoute route =
        settingsWindowOpenRequest_.Route();
    const auto revision = settingsWindowOpenRequest_.Revision();
    const bool activate = settingsWindowOpenRequest_.Activate();
    if (activate)
        CloseQuickNavigation(false);
    if (settingsWindow_ && !settingsWindow_->HostOptions().widgetSettingsRuntimeStatus)
    {
        using snowdesktop::widget_runtime::WidgetHostAction;
        using snowdesktop::winui::WidgetSettingsRuntimeStatus;
        settingsWindow_->SetWidgetSettingsRecovery(
            [this](std::wstring_view id) -> std::optional<WidgetSettingsRuntimeStatus> {
                const auto index = FindWidgetIndexById(std::wstring(id));
                if (!widgetEngine_ || index >= widgets_.size() ||
                    widgets_[index].type != DesktopWidgetType::LuaScript)
                    return std::nullopt;
                const auto& widget = widgets_[index];
                const auto state = widgetEngine_->GetWidgetHostState(widget.id, widget.packageId);
                auto name = widget.title.empty()
                    ? WidgetEngine::GetWidgetDisplayName(widget.packageId) : widget.title;
                return WidgetSettingsRuntimeStatus{std::move(name), state.kind, state.imageQuota};
            },
            [this](std::wstring_view id, WidgetHostAction action) {
                const auto index = FindWidgetIndexById(std::wstring(id));
                if (!widgetEngine_ || index >= widgets_.size() ||
                    widgets_[index].type != DesktopWidgetType::LuaScript)
                    return false;
                const auto widgetId = widgets_[index].id;
                const auto packageId = widgets_[index].packageId;
                const auto state = widgetEngine_->GetWidgetHostState(widgetId, packageId);
                const auto currentAction = snowdesktop::widget_runtime::HostActionFor(state.kind);
                if (action == WidgetHostAction::RequestPermission && action == currentAction)
                {
                    POINT screen{};
                    if (!snowdesktop::private_pointer::CursorPosition(&screen))
                    {
                        RECT bounds{};
                        if (GetWindowRect(settingsWindow_->Window(), &bounds))
                            screen = {bounds.left + (bounds.right - bounds.left) / 2,
                                bounds.top + (bounds.bottom - bounds.top) / 2};
                    }
                    BeginLuaWidgetConsent(screen, packageId, widgetId);
                    return true;
                }
                if (action == WidgetHostAction::Reload &&
                    (currentAction == WidgetHostAction::Reload ||
                        currentAction == WidgetHostAction::IgnorePackageImageQuota))
                {
                    (void)widgetEngine_->RetryWidget(widgetId, packageId);
                    const auto current = FindWidgetIndexById(widgetId);
                    if (current < widgets_.size())
                    {
                        const auto& owner = ResolveLuaWidgetFrameOwner(widgets_[current]);
                        if (owner.barPlacement.OnBar())
                        {
                            QueueBarWidgetRefresh(widgetId,
                                snowdesktop::IsDockWidgetPosition(owner.barPlacement.position));
                            SyncBarWidgetRuntime();
                        }
                    }
                }
                return false;
            });
    }
    settingsWindowOpening_ = true;
    if (!settingsWindow_ || !settingsWindow_->Open(route,
        [this, route, revision](bool shown) {
            CompleteSettingsWindowOpen(route, revision, shown);
        }, activate))
        CompleteSettingsWindowOpen(route, revision, false);
}

void DesktopApp::CompleteSettingsWindowOpen(const snowdesktop::SettingsRoute& route,
    std::uint64_t revision, bool shown)
{
    settingsWindowOpening_ = false;
    // Only acknowledge the settings route from the latest request.
    if (!settingsWindowOpenRequest_.IsCurrent(revision))
    {
        TryShowPendingSettingsWindow();
        return;
    }
    if (shown)
    {
        if (route.page == snowdesktop::SettingsPage::General &&
            route.focusId.starts_with("start."))
            usageGuideWelcomePending_ = false;
        settingsWindowOpenRequest_.MarkShown();
        if (controlHwnd_ && IsWindow(controlHwnd_))
            KillTimer(controlHwnd_, kSettingsWindowRetryTimerId);
        RefreshDockRunningWindows();
        const HWND settingsHwnd = settingsWindow_->Window();
        const HWND foregroundHwnd = GetForegroundWindow();
        wchar_t message[256]{};
        swprintf_s(message,
            L"SettingsWindow shown (hwnd=%p, visible=%d, foreground=%p, foregroundMatch=%d, activate=%d)",
            settingsHwnd,
            settingsHwnd && IsWindowVisible(settingsHwnd) ? 1 : 0,
            foregroundHwnd,
            settingsHwnd && foregroundHwnd == settingsHwnd ? 1 : 0,
            settingsWindowOpenRequest_.Activate() ? 1 : 0);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings, message);
        return;
    }

    if (settingsWindowOpenRequest_.RecordFailure(
            kSettingsWindowMaximumAutomaticRetries) &&
        controlHwnd_ && IsWindow(controlHwnd_))
    {
        if (SetTimer(controlHwnd_, kSettingsWindowRetryTimerId,
                kSettingsWindowRetryIntervalMs, nullptr) != 0)
        {
            std::wstring message =
                L"SettingsWindow show failed; retry scheduled";
            if (settingsWindow_ && !settingsWindow_->LastError().empty())
            {
                message += L": ";
                message += settingsWindow_->LastError();
            }
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings, message.c_str(), DiagnosticLogLevel::Warning);
            return;
        }
        wchar_t message[192]{};
        swprintf_s(message,
            L"SettingsWindow retry timer failed (error=%lu)",
            GetLastError());
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings, message, DiagnosticLogLevel::Warning);
    }

    std::wstring message =
        L"SettingsWindow show failed; request remains pending";
    if (settingsWindow_ && !settingsWindow_->LastError().empty())
    {
        message += L": ";
        message += settingsWindow_->LastError();
    }
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings, message.c_str(), DiagnosticLogLevel::Error);
    const bool activate = settingsWindowOpenRequest_.Activate();
    settingsWindowOpenRequest_.Cancel();
    if (activate)
        snowdesktop::operation_feedback::Report({"settings.process.startFailed", message});
}

/**
 * @brief 加载导航设置并应用热键注册
 */
void DesktopApp::LoadNavigationSettingsAndApply()
{
    NavigationSettings settings;
    LoadNavigationSettings(GetNavigationSettingsPath().c_str(), settings);
    snowdesktop::themes::RestoreBuiltinQuickPanel(settings, generalSettings_, CurrentPersonalization());
    navigationSettings_ = settings;
    ApplyNavigationHotkey();
}

bool DesktopApp::IsDesktopPassthroughPointerDown() const
{
    constexpr int pointerKeys[] = {
        VK_LBUTTON, VK_RBUTTON, VK_MBUTTON,
        VK_XBUTTON1, VK_XBUTTON2
    };
    for (const int virtualKey : pointerKeys)
    {
        if ((GetAsyncKeyState(virtualKey) & 0x8000) != 0)
            return true;
    }
    return false;
}

void DesktopApp::EndDesktopPassthrough(
    bool restoreDesktop)
{
    desktopPassthroughIndicator_.Hide();
    if (!desktopPassthroughActive_)
        return;
    desktopPassthroughActive_ = false;

    if (!restoreDesktop || ExplorerRecoveryActive())
        return;
    UpdatePersistentDockHostVisibility();
    if (!customDesktopVisible_ ||
        !hwnd_ || !IsWindow(hwnd_))
        return;

    if (!ShowAttachedDesktop(SW_SHOWNOACTIVATE)) return;
    if (inputHwnd_ && IsWindow(inputHwnd_))
        ShowWindow(inputHwnd_, SW_SHOWNA);
    desktopBackdropCompositor_.SetVisible(true);
    ReconcileDesktopHoverState(
        snowdesktop::desktop_hover_rules::
            ReconcileMode::AllowImmediateActivation);
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateWindow(hwnd_);
}

void DesktopApp::ToggleDesktopPassthrough()
{
    if (ExplorerRecoveryActive()) return;
    // Do not interrupt an in-flight wallpaper gesture when toggling back.
    if (IsDesktopPassthroughPointerDown())
        return;
    if (desktopPassthroughActive_)
    {
        EndDesktopPassthrough();
        return;
    }
    if (!desktopPassthroughHotkeyRegistered_ ||
        !generalSettings_.desktopPassthroughHotkeyEnabled ||
        !customDesktopVisible_ ||
        !hwnd_ || !IsWindow(hwnd_) ||
        !desktopPassthroughHotkeyHwnd_ ||
        !IsWindow(desktopPassthroughHotkeyHwnd_))
        return;

    // Hiding in the middle of a desktop drag would prevent SnowDesktop from
    // receiving the matching button-up event and leave its interaction state
    // latched. The shortcut can be pressed again after the current gesture.
    if (mouseDown_ || marqueeActive_ ||
        dragSession_.IsActive() ||
        dragDropController_.IsTransportActive() ||
        GetCapture() != nullptr)
        return;

    // Never hide the desktop if its visible mouse escape surface failed.
    if (!desktopPassthroughIndicator_.Show(instance_,
            desktopPassthroughHotkeyHwnd_, kDesktopPassthroughExitMessage,
            _LW("app.desktop_passthrough.exit_hint"), dcompDevice_.Get(), dwriteFactory_.Get()))
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings, L"Desktop passthrough edge indicator creation failed", DiagnosticLogLevel::Warning);
        return;
    }

    desktopModifierPassthrough_.Restore();
    desktopPassthroughActive_ = true;
    if (quickNavigation_->open)
    {
        CloseQuickNavigation();
        FinalizeCloseQuickNavigation();
    }
    HideDockWindowPreview();
    HideDragHintWindow();
    pendingCollectionPopupOpen_.reset();
    CloseCollectionPopup(false);
    FinalizeCloseCollectionPopup();
    CloseAllFloatingDocks();
    // CloseAllFloatingDocks also hides every independent content/backdrop
    // pair through the shared visibility rule, including idle desktop Docks.
    if (widgetEngine_)
    {
        widgetEngine_->DismissExpandedSelects();
        widgetEngine_->SetAllWidgetDesktopVisible(false);
    }
    ResetPageNotify();
    ClearOperationHint(operationHintKind_);
    desktopBackdropCompositor_.SetVisible(false);
    ShowWindow(hwnd_, SW_HIDE);
    if (inputHwnd_ && IsWindow(inputHwnd_))
        ShowWindow(inputHwnd_, SW_HIDE);
}

void DesktopApp::UnregisterDesktopPassthroughHotkey()
{
    EndDesktopPassthrough();
    if (desktopPassthroughHotkeyRegistered_ &&
        desktopPassthroughHotkeyHwnd_)
    {
        UnregisterHotKey(desktopPassthroughHotkeyHwnd_,
            kDesktopPassthroughHotkeyId);
    }
    desktopPassthroughHotkeyRegistered_ = false;
    desktopPassthroughHotkeyHwnd_ = nullptr;
}

void DesktopApp::ApplyDesktopPassthroughHotkey()
{
    UnregisterDesktopPassthroughHotkey();
    if (!generalSettings_.desktopPassthroughHotkeyEnabled ||
        !customDesktopVisible_ ||
        generalSettings_.desktopPassthroughHotkeyVirtualKey == 0)
        return;

    HWND target =
        controlHwnd_ && IsWindow(controlHwnd_)
            ? controlHwnd_
            : (inputHwnd_ && IsWindow(inputHwnd_)
                ? inputHwnd_ : hwnd_);
    if (!target)
        return;

    const UINT modifiers =
        generalSettings_.desktopPassthroughHotkeyModifiers |
        MOD_NOREPEAT;
    desktopPassthroughHotkeyRegistered_ =
        RegisterHotKey(target, kDesktopPassthroughHotkeyId,
            modifiers,
            generalSettings_.desktopPassthroughHotkeyVirtualKey) != FALSE;
    if (desktopPassthroughHotkeyRegistered_)
    {
        desktopPassthroughHotkeyHwnd_ = target;
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings,
            L"Desktop passthrough toggle hotkey registered");
    }
    else
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Settings,
            L"Desktop passthrough toggle hotkey registration failed", DiagnosticLogLevel::Warning);
    }
}

void DesktopApp::LoadGeneralSettingsAndApply()
{
    // Keep the latest Windows task projection across settings file reloads.
    const bool autoStartEnabled = generalSettings_.autoStartEnabled;
    const int autoStartPriority = generalSettings_.autoStartPriority;
    const bool dockEnabled = generalSettings_.dockEnabled;
    const bool demoModeEnabled = generalSettings_.demoModeEnabled;
    GeneralSettings settings;
    LoadGeneralSettings(GetGeneralSettingsPath().c_str(), settings);
    const bool revokeAgentAccess = generalSettings_.agentOperationsEnabled &&
        !settings.agentOperationsEnabled;
    const bool borderChanged = generalSettings_.showAgentInputBorder != settings.showAgentInputBorder;
    generalSettings_ = settings;
    if (revokeAgentAccess && applicationControlRuntime_)
        applicationControlRuntime_->RevokeAccess();
    else if (borderChanged && applicationControlRuntime_)
        applicationControlRuntime_->UpdatePrivateInputBorder(instance_, settings.showAgentInputBorder);
    ApplyRuntimeModulePolicy();
    snowdesktop::diagnostics::SetLogModules(settings.diagnosticLogModules);
    snowdesktop::diagnostics::activeRetention.store(settings.diagnosticRetention);
    snowdesktop::app_fonts::Select(settings.font, std::filesystem::path(GetExecutableDirectoryPath()) / L"Assets", GetDataDirectoryPath());
    SyncStatusBarWhenDesktopReady();
    snowdesktop::shell_extensions::SharedMenuService().Configure(generalSettings_.shellExtensions);
    if (widgetEngine_) widgetEngine_->SetCalendarDisplayPreferences(generalSettings_.calendarDisplay);
    ApplyAnimationPreferences();
    generalSettings_.autoStartEnabled = autoStartEnabled;
    generalSettings_.autoStartPriority = autoStartPriority;
    if (std::strcmp(generalSettings_.language, "system") != 0 &&
        !Locale::Instance().HasLanguage(generalSettings_.language))
    {
        std::strncpy(generalSettings_.language, "system",
            sizeof(generalSettings_.language) - 1);
        generalSettings_.language[sizeof(generalSettings_.language) - 1] = '\0';
    }
    Locale::Instance().SetLanguage(generalSettings_.language);
    generalSettings_.dockEnabled = dockEnabled;
    generalSettings_.quickNavTheme =
        NormalizeFourThemeSelection(generalSettings_.quickNavTheme);
    generalSettings_.collectionPopupTheme =
        NormalizeFourThemeSelection(
            generalSettings_.collectionPopupTheme);
    SetSoftwareDesktopEnabled(generalSettings_.softwareDesktopEnabled, false);
    ApplyQuickNavigationAppearance();
    ApplyCollectionPopupAppearance();
    if (demoModeEnabled != generalSettings_.demoModeEnabled)
    {
        InvalidateDragStaticScene();
        InvalidateDockContainers();
        if (hwnd_ && IsWindow(hwnd_))
            InvalidateRect(hwnd_, nullptr, TRUE);
        InvalidateFloatingDockWindow(false);
    }
    ApplyScreenTimeEnabled();
}

void DesktopApp::ApplyQuickNavigationAppearance()
{
    const PersonalizationSettings globalAppearance = CurrentPersonalization();
    const PersonalizationSettings appearance = snowdesktop::ResolveSurfaceTheme(
        generalSettings_.quickNavigationAppearance, globalAppearance,
        generalSettings_.quickNavTheme, true, &generalSettings_.globalQuickNavigationAppearance);
    quickNavigation_->lightTheme = appearance.contentTheme == 1;
    quickNavigation_->glassTheme = appearance.glassEnabled;
    quickNavigation_->blurRadius = std::clamp(appearance.glassBlurRadius, 4.0f, 48.0f);
    quickNavigation_->appearance = appearance;
    if (quickNavigation_->hwnd && IsWindow(quickNavigation_->hwnd))
        UpdateQuickNavigationBackdrop();
}

void DesktopApp::ApplyCollectionPopupAppearance()
{
    SyncPopupMouseLeaveTimer();
    const PersonalizationSettings globalAppearance = CurrentPersonalization();

    collectionPopupAppearance_ = snowdesktop::ResolveSurfaceTheme(
        generalSettings_.collectionPopupAppearance, globalAppearance,
        generalSettings_.collectionPopupTheme, false, &generalSettings_.globalCollectionPopupAppearance);
    // Panel presets control the surface; menus keep the global style.
    collectionPopupAppearance_.contextMenuStyle = globalAppearance.contextMenuStyle;
    const auto tooltip = snowdesktop::ResolvePopupRuleTheme(
        generalSettings_.tooltipAppearanceOverride, collectionPopupAppearance_);
    if (snowdesktop::SetNativeTooltipPreferences(generalSettings_.tooltipFontSize, tooltip))
    {
        InvalidateAllWidgetSlots();
        InvalidateDockContainers();
        InvalidateFloatingDockWindow(false);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
    barPanelPopupAppearance_ = snowdesktop::ResolvePopupRuleTheme(
        generalSettings_.barPanelAppearanceOverride, collectionPopupAppearance_);
    if (systemPanel_)
        systemPanel_->SetAppearance(barPanelPopupAppearance_);
    collectionPopupLightTheme_ =
        collectionPopupAppearance_.contentTheme == 1;
    collectionPopupGlassTheme_ =
        collectionPopupAppearance_.glassEnabled;
    collectionPopupBlurRadius_ = std::clamp(
        collectionPopupAppearance_.glassBlurRadius,
        4.0f, 48.0f);

    if (widgetEngine_)
    {
        widgetEngine_->SetPanelTheme(GetLuaWidgetPanelAppearance(),
            luaWidgetPanelRequest_.CornerRadius(GetLuaWidgetPanelRect()));
        widgetEngine_->SetPanelTheme(collectionPopupAppearance_, snowdesktop::widget_api::kPanelCornerRadius, true);
    }
    if (luaFloatingWindows_) luaFloatingWindows_->Refresh();
    RefreshNativeWidgets();
    ResetLuaWidgetPanelAnimationCache();
    if (luaWidgetPanelAnimation_.IsAnimating())
        EnsureUiAnimationFrame();
    UpdateCollectionPopupBackdrop();
    if (GetOpenPopupWidget() || !luaWidgetPanelRequest_.widgetId.empty())
        InvalidateFloatingPopupWindow(true);
}

PersonalizationSettings DesktopApp::ResolveSystemTaskbarAppearance(
    const DockSettings& settings) const
{
    return snowdesktop::ResolveTaskbarAppearance(settings, CurrentPersonalization());
}

PersonalizationSettings DesktopApp::CurrentDockAppearance(HMONITOR monitor) const
{
    const auto observed = observedMonitorWindows_.find(monitor);
    const bool known = monitor && observed != observedMonitorWindows_.end();
    return ResolveDockMonitorAppearance(dockSettings_, CurrentPersonalization(), BarRoleForMonitor(monitor),
        known && observed->second.visible, known && observed->second.MaximizedOrFullscreen());
}

void DesktopApp::LoadDockSettingsAndApply()
{
    DockSettings settings;
    LoadDockSettings(GetDockSettingsPath().c_str(), settings);
    NormalizeDockSettings(settings);
    dockSettings_ = settings;
    ApplyAnimationPreferences();
    SyncSystemTaskbarSettingsFromWindows();
    ApplyFloatingDockHotkey();
    windowObservationRevision_.fetch_add(1,
        std::memory_order_relaxed);
    RefreshSystemTaskbarAppearance(true);
    if (hwnd_ && IsWindow(hwnd_))
        InvalidateRect(hwnd_, nullptr, FALSE);
}

void DesktopApp::SyncSystemTaskbarSettingsFromWindows()
{
    // During Explorer restart ABM_GETSTATE returns zero before Shell_TrayWnd
    // exists. Treat that interval as unavailable, not as an external request
    // to disable auto-hide and overwrite the saved software mirror.
    if (!FindWindowW(L"Shell_TrayWnd", nullptr))
        return;

    // The settings controller keeps a pending Always visible request separate
    // from live Shell status, including retries after Explorer replacement.
    const bool autoHide = dockSettings_.systemTaskbarAutoHide || IsSystemTaskbarAutoHideEnabled();
    const int alignment = IsSystemTaskbarAlignmentCentered() ? 1 : 0;
    bool dockDraftPending = false;

    // Reflect external enables and alignment changes without overwriting an
    // in-progress Dock edit or losing the application's auto-hide requirement.
    if (settingsController_)
    {
        const auto snapshot = settingsController_->Snapshot();
        if (snapshot)
        {
            if (snapshot->externalReplacementPending)
                return;
            dockDraftPending = snowdesktop::HasSettingsDomain(
                snapshot->dirtyDomains,
                snowdesktop::SettingsDomain::Dock);
        }
        if (!settingsController_->SynchronizeSystemTaskbarState(
                autoHide, alignment == 1))
            return;
    }

    const bool persistedMirrorChanged =
        dockSettings_.systemTaskbarAutoHide != autoHide ||
        dockSettings_.systemTaskbarAlignment != alignment;
    dockSettings_.systemTaskbarAutoHide = autoHide;
    dockSettings_.systemTaskbarAlignment = alignment;
    // Avoid persisting other in-memory Dock previews ahead of their commit.
    // A later successful Dock commit writes the reconciled system mirror too.
    if (persistedMirrorChanged && !dockDraftPending)
        SaveDockSettings(GetDockSettingsPath().c_str(), dockSettings_);
}

void DesktopApp::LoadCategorySettingsAndApply()
{
    CategorySettings settings = CategorySettings::Defaults();
    LoadCategorySettings(GetCategorySettingsPath().c_str(), settings);
    categorySettings_ = settings;

    for (auto& c : containers_)
    {
        if (auto* fc = dynamic_cast<FileCategories*>(c.get()))
            fc->InvalidateCategoryCache();
        else if (auto* mapping =
                     dynamic_cast<FolderMapping*>(c.get()))
            mapping->InvalidateFilterCache();
        else if (auto* group =
                     dynamic_cast<FileGroup*>(c.get()))
            group->InvalidateHostedView();
    }
    if (auto* mapping = dynamic_cast<FolderMapping*>(dockFolderPopupContainer_.get()))
        mapping->InvalidateFilterCache();
    InvalidateCollectionPopupContent();
    InvalidateFloatingPopupWindow(false);
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, FALSE);
}

void DesktopApp::ApplyLanguageChange()
{
    QueueBarWidgetMenuCatalogueUpdate();
    LoadCategorySettingsAndApply();
    const bool widgetRuntimeReloadAllowed = !settingsWindow_ ||
        settingsWindow_->PrepareLanguageChange();
    PublishHomeAboutStatus();
    if (quickNavigation_->hwnd && IsWindow(quickNavigation_->hwnd))
        SetWindowTextW(quickNavigation_->hwnd, _LW("app.interact.snow_nav_title"));
    if (quickNavigation_->searchEdit && IsWindow(quickNavigation_->searchEdit))
    {
        SendMessageW(quickNavigation_->searchEdit, EM_SETCUEBANNER, TRUE,
            reinterpret_cast<LPARAM>(_LW("app.nav.search_hint")));
    }

    bool titleChanged = false;
    for (auto& widget : widgets_)
    {
        std::wstring defaultTitle;
        switch (widget.type)
        {
        case DesktopWidgetType::Collection:
            defaultTitle = _LW("widget.collection");
            break;
        case DesktopWidgetType::CollectionGroup:
            defaultTitle = _LW("widget.collection_group");
            break;
        case DesktopWidgetType::FileGroup:
            defaultTitle = _LW("widget.file_group");
            break;
        case DesktopWidgetType::FileCategories:
            defaultTitle = _LW("widget.desktop_files");
            break;
        case DesktopWidgetType::Guide:
            defaultTitle = _LW("app.guide.title");
            break;
        case DesktopWidgetType::LuaScript:
            if (widgetEngine_ && !widget.packageId.empty())
            {
                if (widgetRuntimeReloadAllowed)
                {
                    if (!widgetEngine_->ReloadWidget(widget.id))
                    {
                        widgetEngine_->EnsureWidgetLoaded(
                            widget.id, widget.packageId);
                    }
                    widgetEngine_->NotifyLanguageChanged(widget.id);
                }
                const auto& runtimeWidgets = widgetEngine_->GetWidgets();
                auto runtime = std::find_if(runtimeWidgets.begin(), runtimeWidgets.end(),
                    [&](const LuaWidget& loaded) {
                        return loaded.widgetId == widget.id;
                    });
                if (runtime != runtimeWidgets.end())
                    defaultTitle = Utf8ToWide(runtime->name);
            }
            break;
        case DesktopWidgetType::FolderMapping:
        default:
            break;
        }

        if (widget.customTitle.empty() &&
            !defaultTitle.empty() &&
            (widget.type != DesktopWidgetType::LuaScript ||
                widget.scriptTitle.empty()) &&
            widget.title != defaultTitle)
        {
            widget.title = std::move(defaultTitle);
            titleChanged = true;
        }
    }

    if (settingsWindow_)
    {
        settingsWindow_->ApplyLanguageChange(
            widgetRuntimeReloadAllowed);
    }

    if (titleChanged)
        SaveLayoutSlots();
    if (quickNavigation_->open)
    {
        RefreshQuickNavigationTypedResults();
        InvalidateQuickNavigationWindow();
    }
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, TRUE);
}

void DesktopApp::ToggleDesktopIconsVisibility(bool automatic)
{
    if (!automatic)
    {
        if (IsDesktopPlacementDragActive()) return;
        desktopIdleHide_.Reset(GetTickCount64());
    }
    if (layoutScrollSave_.Pending()) SaveLayoutSlots();
    SetDesktopIconsHidden(!desktopIconsHidden_);
}

void DesktopApp::SetDesktopIconsHidden(bool hidden)
{
    desktopIconsHidden_ = hidden;
    // The control-window timer also maintains the Explorer taskbar hook and
    // the blurred desktop background. Keep it alive while icons are hidden.
    ClearHiddenHint();

    if (desktopIconsHidden_)
    {
        for (auto& item : items_) if (!IsRetainedLargeIcon(item)) item.selected = false;
        if (GetOpenPopupWidget() && !IsOpenPopupRetained())
            CloseCollectionPopup();
        if (!luaWidgetPanelRequest_.widgetId.empty())
        {
            const auto source = std::find_if(
                widgets_.begin(), widgets_.end(),
                [&](const DesktopWidget& widget) {
                    return widget.id ==
                        luaWidgetPanelRequest_.widgetId;
                });
            if (source == widgets_.end() ||
                !source->keepWhenDesktopHidden)
            {
                CloseLuaWidgetPanel(
                    luaWidgetPanelRequest_.widgetId,
                    "desktop-hidden");
            }
        }
    }

    if (hwnd_ && IsWindow(hwnd_))
        InvalidateRect(hwnd_, nullptr, TRUE);
    UpdateLargeIconHover();
    InvalidateDragStaticScene();
    UpdatePersistentDockHostVisibility();
}

bool DesktopApp::HasRetainedElements() const
{
    for (const auto& item : items_) if (IsRetainedLargeIcon(item)) return true;
    for (const auto& container : containers_)
        if (const auto* dock = dynamic_cast<const DockContainer*>(container.get());
            dock && dock->MonitorLayout().keepWhenDesktopHidden)
            return true;
    for (const auto& widgetData : widgets_)
        if (widgetData.keepWhenDesktopHidden &&
            !IsRectEmptyRect(widgetData.bounds))
            return true;
    return false;
}

bool DesktopApp::IsOpenPopupRetained() const
{
    if (!desktopIconsHidden_)
        return GetOpenPopupWidget() != nullptr;
    if (!GetOpenPopupWidget())
        return false;
    const auto retainedOnDesktop = [&](size_t index) {
        if (index >= widgets_.size()) return false;
        const auto stack = snowdesktop::lua_stack::Owner(widgets_, widgets_[index].id);
        return widgets_[stack < widgets_.size() ? stack : index].keepWhenDesktopHidden;
    };
    if (folderPreview_ && !popupAnchoredToDock_)
    {
        if (folderPreview_->IsTemporary()) return false;
        const size_t host = FindWidgetIndexById(folderPreview_->hostWidgetId.empty()
            ? folderPreview_->sourceWidgetId : folderPreview_->hostWidgetId);
        return retainedOnDesktop(host);
    }
    if (dockFolderPopupOpen_ && !popupAnchoredToDock_ && !dockFolderPopupMappingWidgetId_.empty())
        return retainedOnDesktop(FindWidgetIndexById(dockFolderPopupMappingWidgetId_));
    if (dockFolderPopupOpen_ || popupAnchoredToDock_)
    {
        if (collectionPopupDockHost_)
            return DockLayoutForMonitor(collectionPopupDockHost_->monitor).keepWhenDesktopHidden ||
                IsPersistentDockHostEffectivelyFloating(*collectionPopupDockHost_);
        const POINT screen{popupAnchorPoint_.x + virtualLeft_, popupAnchorPoint_.y + virtualTop_};
        return DockLayoutForMonitor(MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST)).keepWhenDesktopHidden;
    }
    return retainedOnDesktop(popupWidgetIndex_);
}

bool DesktopApp::IsRetainedContainer(
    const Container* container) const
{
    if (!container)
        return false;
    if (!desktopIconsHidden_)
        return true;
    if (dynamic_cast<const DesktopGrid*>(container))
    {
        if (!dragSession_.IsActive()) return false;
        const auto& sources = dragSession_.Items();
        if (sources.empty())
        {
            const auto* target = HitTestIcon(dragSession_.CurrentPoint());
            return target && target->GetDesktopItem() &&
                IsRetainedLargeIcon(*target->GetDesktopItem());
        }
        return std::all_of(sources.begin(), sources.end(), [&](const Item* item) {
            const auto* icon = dynamic_cast<const DesktopIcon*>(item);
            return icon && icon->GetDesktopItem() &&
                IsRetainedLargeIcon(*icon->GetDesktopItem());
        });
    }
    if (const auto* dock = dynamic_cast<const DockContainer*>(container))
        return dock->MonitorLayout().keepWhenDesktopHidden || IsDockContainerEffectivelyFloating(dock);
    if (container == dockFolderPopupContainer_.get())
        return IsOpenPopupRetained();
    if (const auto* initial = dynamic_cast<const snowdesktop::collection_renderer::InitialDropTarget*>(container))
        return ResolveLuaWidgetFrameOwner(*initial->Renderer()).keepWhenDesktopHidden;
    const auto* widget =
        dynamic_cast<const WidgetContainer*>(container);
    const DesktopWidget* widgetData = widget
        ? widget->GetWidgetData()
        : nullptr;
    if (widgetData && popupAnchoredToDock_ &&
        GetOpenPopupWidget() == widgetData && IsOpenPopupRetained())
        return true;
    if (!widgetData) return false;
    const auto owner = snowdesktop::lua_stack::Owner(widgets_, widgetData->id);
    return owner < widgets_.size() ? widgets_[owner].keepWhenDesktopHidden : widgetData->keepWhenDesktopHidden;
}

bool DesktopApp::IsPointOnRetainedElement(POINT pt) const
{
    for (const auto& item : items_)
    {
        if (!IsRetainedLargeIcon(item)) continue;
        const auto frame = GetLargeIconFrameRect(item);
        if (PtInRect(&frame, pt)) return true;
    }
    if (IsOpenPopupRetained() &&
        IsPointInsideOpenPopup(pt))
        return true;
    if (const DockContainer* dock =
            GetDockContainerAtPoint(pt);
        dock &&
        (dock->MonitorLayout().keepWhenDesktopHidden ||
            IsDockContainerEffectivelyFloating(dock)))
        return true;
    for (const auto& widgetData : widgets_)
    {
        if (!widgetData.keepWhenDesktopHidden) continue;
        if (luaWidgetPanelRequest_.widgetId == widgetData.id &&
            luaWidgetPanelAnimation_.IsInteractive())
        {
            const RECT panel = GetLuaWidgetPanelRect();
            if (!IsRectEmptyRect(panel) && PtInRect(&panel, pt))
                return true;
        }
        const size_t standalone =
            HitTestStandaloneWidgetIndex(pt);
        if (standalone < widgets_.size() &&
            &widgets_[standalone] == &widgetData)
            return true;
        if (!IsRectEmptyRect(widgetData.bounds) &&
            PtInRect(&widgetData.bounds, pt))
            return true;
        for (const auto& c : containers_)
        {
            auto* wc = dynamic_cast<WidgetContainer*>(c.get());
            if (!wc || wc->GetWidgetData() != &widgetData) continue;
            const RECT bodyRect = wc->GetBodyRect();
            if (PtInRect(&bodyRect, pt))
                return true;
            break;
        }
    }
    return false;
}

void DesktopApp::ShowHiddenHint()
{
    if (generalSettings_.doubleClickHideDesktop && hwnd_ && IsWindow(hwnd_))
    {
        POINT cursor{};
        (void)snowdesktop::private_pointer::CursorPosition(&cursor);
        if (SetTimer(hwnd_, kHiddenHintTimerId, kHiddenHintVisibleMs, nullptr))
            ShowOperationHint(OperationHint::DesktopHidden, _LW("app.overlay.hide_hint"), cursor);
    }
}

void DesktopApp::ClearHiddenHint()
{
    ClearOperationHint(OperationHint::DesktopHidden);
    if (hwnd_ && IsWindow(hwnd_))
        KillTimer(hwnd_, kHiddenHintTimerId);
}

void DesktopApp::ShowWidgetAddedHint()
{
    if (!IsUsageGuideVisible() && hwnd_ && IsWindow(hwnd_))
    {
        POINT cursor{};
        (void)snowdesktop::private_pointer::CursorPosition(&cursor);
        if (SetTimer(hwnd_, kWidgetAddedHintTimerId, kWidgetAddedHintVisibleMs, nullptr))
            ShowOperationHint(OperationHint::WidgetAdded, _LW("app.overlay.widget_move_hint"), cursor);
    }
}

void DesktopApp::ClearWidgetAddedHint()
{
    ClearOperationHint(OperationHint::WidgetAdded);
    if (hwnd_ && IsWindow(hwnd_))
        KillTimer(hwnd_, kWidgetAddedHintTimerId);
}

/**
 * @brief 刷新拖拽目标：根据鼠标位置更新目标容器、槽位和区域
 * @param clientPoint 客户端坐标点
 * @param mods 修饰键状态
 */
