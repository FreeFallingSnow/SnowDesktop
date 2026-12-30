#include "ui/render/choice_dialog.h"
#include "app/app.h"

#include "common/constants.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "settings/settings_window.h"
#include "ui/input/private_pointer.h"
#include "ui/preview/component_preview.h"
#include "widget/runtime/widget_engine.h"

#include <commctrl.h>
#include <objbase.h>
#include <algorithm>
#include <set>
#include <thread>

namespace
{
bool NeedsNativeHelperConsent(const snowdesktop::widget::InstalledPackage& package)
{
    if (package.manifest.nativeHelpers.empty()) return false;
    if (package.permissionState != snowdesktop::widget::PermissionDecisionState::Granted) return true;
    return std::ranges::any_of(package.manifest.permissions, [&](const auto& required) {
        return std::ranges::find(package.grantedPermissions, required) == package.grantedPermissions.end();
    });
}

const wchar_t* WidgetPermissionLabel(std::string_view permission)
{
    if (const char* key = snowdesktop::widget::
            WidgetPermissionLabelLocalizationKey(permission))
        return _LW(key);
    static thread_local std::wstring fallback;
    fallback = Utf8ToWide(std::string(permission));
    return fallback.c_str();
}

enum class WidgetConsentChoice
{
    AllowAll,
    AllowRequired,
    Deny,
    Cancel,
};

struct WidgetConsentDialogPresentation
{
    std::wstring title;
    std::wstring instruction;
    std::wstring content;
    std::wstring allowAllLabel;
    std::wstring allowRequiredLabel;
    std::wstring denyLabel;
    std::wstring cancelLabel;
    PersonalizationSettings appearance;
    bool showRequiredOnly = false;
};

WidgetConsentDialogPresentation BuildWidgetConsentDialogPresentation(
    const snowdesktop::widget::InstalledPackage& package,
    const std::wstring& displayName,
    std::span<const std::string> requiredPermissions,
    std::span<const std::string> optionalPermissions)
{
    WidgetConsentDialogPresentation presentation;
    presentation.title = _LW("app.widget_permission.title");
    presentation.cancelLabel = _LW("settings.dialog.cancel");
    presentation.instruction = _LFW(
        "app.widget_permission.instruction", displayName);
    presentation.allowAllLabel = _LW("app.widget_permission.allow");
    presentation.allowRequiredLabel =
        _LW("app.widget_permission.allow_required");
    presentation.denyLabel = _LW("app.widget_permission.deny");
    presentation.showRequiredOnly = !optionalPermissions.empty();
    std::wstring content;
    if (package.builtin)
        content = _LW("app.widget_permission.source_builtin");
    else if (package.development)
        content = _LW("app.widget_permission.source_development");
    else
        content = _LFW("app.widget_permission.source_external",
            Utf8ToWide(package.source.providerId));
    content += L"\n\n";
    if (!requiredPermissions.empty())
    {
        content += _LW("app.widget_permission.permissions_required_heading");
        for (const auto& permission : requiredPermissions)
        {
            content += L"\n  • ";
            content += WidgetPermissionLabel(permission);
        }
    }
    if (!optionalPermissions.empty())
    {
        if (!requiredPermissions.empty()) content += L"\n\n";
        content += _LW("app.widget_permission.permissions_optional_heading");
        for (const auto& permission : optionalPermissions)
        {
            content += L"\n  • ";
            content += WidgetPermissionLabel(permission);
        }
    }
    if (!package.manifest.networkDomains.empty())
    {
        content += L"\n\n";
        content += _LW("app.widget_permission.domains_heading");
        for (const auto& domain : package.manifest.networkDomains)
        {
            content += L"\n  • ";
            content += Utf8ToWide(domain);
        }
    }
    content += L"\n\n";
    content += _LW("app.widget_permission.runtime_notice");
    presentation.content = std::move(content);
    return presentation;
}

WidgetConsentChoice ShowWidgetConsentDialog(
    const WidgetConsentDialogPresentation& presentation,
    HWND resultWindow, std::uint64_t sessionId,
    POINT anchorScreenPoint)
{
    // Snapshot text and appearance on the UI thread. The worker has no
    // owner and must never block the desktop thread while awaiting consent.
    snowdesktop::choice_dialog::Request prompt{presentation.instruction, presentation.content,
        {{100, presentation.allowAllLabel}}, snowdesktop::choice_dialog::Tone::CommandLinks,
        101, anchorScreenPoint};
    prompt.caption = presentation.title;
    if (presentation.showRequiredOnly)
        prompt.actions.push_back({102, presentation.allowRequiredLabel});
    prompt.actions.push_back({101, presentation.denyLabel});
    prompt.actions.push_back({IDCANCEL, presentation.cancelLabel});
    prompt.opened = [resultWindow, sessionId](HWND dialog) {
        if (resultWindow)
            PostMessageW(resultWindow, kWidgetConsentOpenedMessage,
                static_cast<WPARAM>(sessionId), reinterpret_cast<LPARAM>(dialog));
    };
    const int selected = snowdesktop::choice_dialog::Show(nullptr, presentation.appearance, std::move(prompt));
    if (selected == 100) return WidgetConsentChoice::AllowAll;
    if (selected == 102) return WidgetConsentChoice::AllowRequired;
    if (selected == 101) return WidgetConsentChoice::Deny;
    return WidgetConsentChoice::Cancel;
}

void StartWidgetConsentDialog(HWND resultWindow,
    std::uint64_t sessionId,
    WidgetConsentDialogPresentation presentation,
    POINT anchorScreenPoint)
{
    std::thread([resultWindow, sessionId,
                    presentation = std::move(presentation),
                    anchorScreenPoint]() {
        const HRESULT initialized = CoInitializeEx(
            nullptr, COINIT_APARTMENTTHREADED);
        const WidgetConsentChoice choice =
            ShowWidgetConsentDialog(
                presentation, resultWindow, sessionId,
                anchorScreenPoint);
        PostMessageW(resultWindow, kWidgetConsentResolvedMessage,
            static_cast<WPARAM>(choice),
            static_cast<LPARAM>(sessionId));
        if (SUCCEEDED(initialized)) CoUninitialize();
    }).detach();
}

void ReportWidgetPermissionSaveFailure(const std::string& error)
{
    const auto message = _LFW("app.widget_permission.save_failed", Utf8ToWide(error));
    snowdesktop::operation_feedback::ShowMessageBox(nullptr, message.c_str(),
        _LW("app.widget_permission.title"), MB_OK | MB_ICONERROR);
}

bool SameStringSet(const std::vector<std::string>& left,
    const std::vector<std::string>& right)
{
    return std::set<std::string>(left.begin(), left.end()) ==
        std::set<std::string>(right.begin(), right.end());
}
}

/**
 * @brief 在右键菜单位置添加 Lua 脚本组件。
 * @param screenPoint 屏幕坐标点。
 * @param packageId 组件包 ID。
 * @return 是否已在桌面建立实例。
 */
bool DesktopApp::AddLuaWidgetAt(POINT screenPoint, const std::wstring& packageId)
{
    if (packageId.empty()) return false;
    const auto package = WidgetEngine::GetWidgetPackage(packageId);
    if (!package) return false;

    const auto createWidget = [&] {
        int defaultColumns = 1;
        int defaultRows = 1;
        WidgetEngine::GetWidgetDefaultSpan(
            packageId, defaultColumns, defaultRows);
        snowdesktop::component_preview::ApplySettings settings;
        settings.kind =
            snowdesktop::component_preview::ApplyKind::LuaScript;
        settings.packageId = packageId;
        settings.columns = defaultColumns;
        settings.rows = defaultRows;
        return ApplyWidgetPreviewSettings(screenPoint, settings);
    };
    const bool needsNativeConsent = NeedsNativeHelperConsent(*package);
    const bool alreadyGranted = package->permissionState ==
        snowdesktop::widget::PermissionDecisionState::Granted;
    if (needsNativeConsent ||
        (!alreadyGranted &&
            (!snowdesktop::widget::PermissionsRequiringConsent(
                 package->manifest.permissions).empty() ||
             !snowdesktop::widget::PermissionsRequiringConsent(
                 package->manifest.optionalPermissions).empty())))
    {
        if (!needsNativeConsent && pendingLuaWidgetConsent_) return false;
        const std::wstring createdId = createWidget();
        if (createdId.empty()) return false;
        BeginLuaWidgetConsent(screenPoint, packageId, createdId);
        return true;
    }
    if (!alreadyGranted)
    {
        std::string error;
        const bool applied = widgetEngine_
            ? widgetEngine_->ApplyWidgetPermissionDecision(
                packageId,
                snowdesktop::widget::PermissionDecisionState::Granted,
                snowdesktop::widget::DeclaredPermissions(
                    package->manifest),
                package->manifest.networkDomains,
                error)
            : WidgetEngine::SetWidgetPermissionDecision(
                packageId,
                snowdesktop::widget::PermissionDecisionState::Granted,
                snowdesktop::widget::DeclaredPermissions(
                    package->manifest),
                package->manifest.networkDomains,
                error);
        if (!applied)
        {
            ReportWidgetPermissionSaveFailure(error);
            return false;
        }
    }
    return !createWidget().empty();
}

bool DesktopApp::DeferBarWidgetPreviewApply(POINT screenPoint,
    const snowdesktop::component_preview::ApplySettings& settings)
{
    const auto package = WidgetEngine::GetWidgetPackage(settings.packageId);
    if (!package) return false;
    const bool needsConsent = NeedsNativeHelperConsent(*package) ||
        (package->permissionState != snowdesktop::widget::PermissionDecisionState::Granted &&
            (!snowdesktop::widget::PermissionsRequiringConsent(package->manifest.permissions).empty() ||
                !snowdesktop::widget::PermissionsRequiringConsent(package->manifest.optionalPermissions).empty()));
    if (!needsConsent)
    {
        // Match AddLuaWidgetAt for scopes that the host grants without a prompt.
        if (settings.barPosition == snowdesktop::WidgetBarPosition::NativeDesktop &&
            package->permissionState != snowdesktop::widget::PermissionDecisionState::Granted)
        {
            std::string error;
            if (!widgetEngine_ || !widgetEngine_->ApplyWidgetPermissionDecision(settings.packageId,
                    snowdesktop::widget::PermissionDecisionState::Granted,
                    snowdesktop::widget::DeclaredPermissions(package->manifest),
                    package->manifest.networkDomains, error))
            {
                ReportWidgetPermissionSaveFailure(error);
                return true;
            }
        }
        return false;
    }
    BeginLuaWidgetConsent(screenPoint, settings.packageId, {}, [this, screenPoint, settings] {
        ApplyWidgetPreviewSettings(screenPoint, settings);
    });
    return true;
}

void DesktopApp::BeginLuaWidgetConsent(POINT screenPoint,
    const std::wstring& packageId,
    const std::wstring& targetWidgetId, std::function<void()> createOnGrant)
{
    if (targetWidgetId.empty() && !createOnGrant) return;
    const auto package = WidgetEngine::GetWidgetPackage(packageId);
    if (!package) return;

    // The ordinary permission dialog cannot grant native execution.
    if (!package->manifest.nativeHelpers.empty())
    {
        auto route = snowdesktop::SettingsRoute::ForPage(
            snowdesktop::SettingsPage::Widgets, "widgets.permissions");
        route.itemKey = packageId;
        ShowSettingsWindow(std::move(route));
        return;
    }
    if (pendingLuaWidgetConsent_)
    {
        const HWND dialogWindow =
            pendingLuaWidgetConsent_->dialogWindow;
        constexpr ULONGLONG ConsentOpeningTimeoutMs = 3000;
        const ULONGLONG elapsed = GetTickCount64() -
            pendingLuaWidgetConsent_->startedAt;
        const auto sessionAction = snowdesktop::widget_runtime::
            ConsentSessionActionFor(true, dialogWindow != nullptr,
                dialogWindow && IsWindow(dialogWindow), elapsed,
                ConsentOpeningTimeoutMs);
        if (sessionAction == snowdesktop::widget_runtime::
                WidgetConsentSessionAction::ActivateWindow)
        {
            ShowWindow(dialogWindow, SW_SHOWNORMAL);
            SetWindowPos(dialogWindow, HWND_TOPMOST, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            snowdesktop::private_pointer::SetInputForeground(dialogWindow);
            return;
        }
        if (sessionAction == snowdesktop::widget_runtime::
                WidgetConsentSessionAction::WaitForWindow)
            return;

        // The worker failed to publish a live window or a former dialog was
        // destroyed without delivering its result. Retire that session so an
        // explicit retry click cannot be swallowed indefinitely.
        pendingLuaWidgetConsent_.reset();
    }
    const auto requiredConsentPermissions =
        snowdesktop::widget::PermissionsRequiringConsent(
            package->manifest.permissions);
    const auto optionalConsentPermissions =
        snowdesktop::widget::PermissionsRequiringConsent(
            package->manifest.optionalPermissions);
    if (requiredConsentPermissions.empty() &&
        optionalConsentPermissions.empty()) return;

    const std::wstring displayName =
        WidgetEngine::GetWidgetDisplayName(packageId);
    WidgetConsentDialogPresentation presentation =
        BuildWidgetConsentDialogPresentation(*package,
            displayName.empty() ? packageId : displayName,
            requiredConsentPermissions,
            optionalConsentPermissions);
    std::uint64_t sessionId = ++nextLuaWidgetConsentSessionId_;
    if (sessionId == 0)
        sessionId = ++nextLuaWidgetConsentSessionId_;
    pendingLuaWidgetConsent_ = PendingLuaWidgetConsent{
        sessionId, screenPoint, packageId, targetWidgetId,
        package->source, package->manifest.permissions,
        package->manifest.optionalPermissions,
        package->manifest.networkDomains, GetTickCount64(), nullptr, std::move(createOnGrant) };
    presentation.appearance = collectionPopupAppearance_;
    StartWidgetConsentDialog(
        hwnd_, sessionId, std::move(presentation), screenPoint);
}

void DesktopApp::NotifyLuaWidgetConsentDialogOpened(
    WPARAM rawSessionId, LPARAM rawDialogWindow)
{
    const std::uint64_t sessionId =
        static_cast<std::uint64_t>(rawSessionId);
    const HWND dialogWindow = reinterpret_cast<HWND>(rawDialogWindow);
    if (!pendingLuaWidgetConsent_ ||
        pendingLuaWidgetConsent_->sessionId != sessionId ||
        !dialogWindow || !IsWindow(dialogWindow))
        return;
    pendingLuaWidgetConsent_->dialogWindow = dialogWindow;
}

void DesktopApp::CompleteLuaWidgetConsent(
    WPARAM rawChoice, LPARAM rawSessionId)
{
    const std::uint64_t sessionId =
        static_cast<std::uint64_t>(rawSessionId);
    if (!pendingLuaWidgetConsent_ ||
        pendingLuaWidgetConsent_->sessionId != sessionId)
        return;
    PendingLuaWidgetConsent pending =
        std::move(*pendingLuaWidgetConsent_);
    pendingLuaWidgetConsent_.reset();

    const WidgetConsentChoice choice =
        static_cast<WidgetConsentChoice>(rawChoice);
    if (choice == WidgetConsentChoice::Cancel) return;
    const auto package = WidgetEngine::GetWidgetPackage(
        pending.packageId);
    if (!package) return;
    if (package->source != pending.source ||
        !SameStringSet(package->manifest.permissions,
            pending.requestedPermissions) ||
        !SameStringSet(package->manifest.optionalPermissions,
            pending.requestedOptionalPermissions) ||
        !SameStringSet(package->manifest.networkDomains,
            pending.requestedNetworkDomains))
    {
        BeginLuaWidgetConsent(pending.screenPoint,
            pending.packageId, pending.targetWidgetId, std::move(pending.createOnGrant));
        return;
    }

    const bool grant = choice == WidgetConsentChoice::AllowAll ||
        choice == WidgetConsentChoice::AllowRequired;
    const auto decision = grant
        ? snowdesktop::widget::PermissionDecisionState::Granted
        : snowdesktop::widget::PermissionDecisionState::Denied;
    std::vector<std::string> grantedPermissions;
    std::vector<std::string> grantedNetworkDomains;
    if (grant)
    {
        grantedPermissions = pending.requestedPermissions;
        for (const auto& permission :
            pending.requestedOptionalPermissions)
        {
            if (choice == WidgetConsentChoice::AllowAll ||
                !snowdesktop::widget::PermissionRequiresConsent(
                    permission))
            {
                grantedPermissions.push_back(permission);
            }
        }
        if (std::find(grantedPermissions.begin(),
                grantedPermissions.end(), "network.http") !=
                grantedPermissions.end() ||
            std::find(grantedPermissions.begin(),
                grantedPermissions.end(), "network.internet") !=
                grantedPermissions.end())
        {
            grantedNetworkDomains =
                pending.requestedNetworkDomains;
        }
    }
    std::string error;
    const bool applied = widgetEngine_
        ? widgetEngine_->ApplyWidgetPermissionDecision(
            pending.packageId, decision,
            grantedPermissions, grantedNetworkDomains, error)
        : WidgetEngine::SetWidgetPermissionDecision(
            pending.packageId, decision,
            grantedPermissions, grantedNetworkDomains, error);
    if (!applied)
    {
        ReportWidgetPermissionSaveFailure(error);
        return;
    }
    if (grant && pending.createOnGrant)
        pending.createOnGrant();
    else if (grant && widgetEngine_)
    {
        (void)widgetEngine_->RetryWidget(
            pending.targetWidgetId, pending.packageId);
    }
    if (widgetEngine_)
    {
        SyncBarWidgetRuntime();
        for (const auto& widget : widgets_)
        {
            if (widget.type != DesktopWidgetType::LuaScript || widget.packageId != pending.packageId)
                continue;
            const auto& owner = ResolveLuaWidgetFrameOwner(widget);
            if (owner.barPlacement.OnBar())
                QueueBarWidgetRefresh(widget.id,
                    snowdesktop::IsDockWidgetPosition(owner.barPlacement.position));
        }
    }
    if (settingsWindow_)
        settingsWindow_->RefreshWidgetsPage();
    InvalidateRect(hwnd_, nullptr, FALSE);
}
