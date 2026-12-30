#include "ui/render/choice_dialog.h"
#include "app/app.h"

#include "common/l10n.h"
#include "common/utils.h"
#include "platform/operation_feedback.h"
#include "settings/settings_window.h"
#include "steam/steam_entitlement.h"
#include "widget/runtime/widget_engine.h"
#include "widget/runtime/widget_multiplayer.h"

#include <algorithm>

void DesktopApp::ConfigureSteamWidgetMultiplayer(const std::filesystem::path& bridge)
{
    widgetEngine_->ConfigureSteamMultiplayer(bridge,
        [this] {
            if (exitRequested_ || !steamEntitlementService_) return 0;
            const auto state = steamEntitlementService_->Current();
            if (!state.widgetMultiplayerAvailable) return 0;
            if (!state.registered) return 1;
            using Multiplayer = snowdesktop::widget_runtime::WidgetMultiplayer;
            return Multiplayer::kUnlocked |
                (generalSettings_.steamRoomVisible ? Multiplayer::kBackgroundListening : 0) |
                (generalSettings_.steamShowRunningStatus ? Multiplayer::kReportRunningStatus : 0);
        },
        [this](bool locked) {
            ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(
                snowdesktop::SettingsPage::General, locked ? "general.advancedFeatures.unlockRequired" : "general.steamRoom"));
        },
        [this](const std::vector<std::string>& friends) -> std::optional<std::size_t> {
            if (friends.empty()) return std::nullopt;
            std::vector<std::wstring> labels;
            labels.reserve(friends.size());
            for (const auto& name : friends)
            {
                auto& label = labels.emplace_back(Utf8ToWide(name));
                std::replace_if(label.begin(), label.end(), [](wchar_t ch) { return ch < L' '; }, L' ');
            }
            const HWND settings = settingsWindow_ ? settingsWindow_->Window() : nullptr;
            snowdesktop::choice_dialog::Request prompt{
                _LW("app.steam.widget_invite_instruction"), {},
                {{IDOK, _LW("settings.dialog.confirm")}, {IDCANCEL, _LW("settings.dialog.cancel")}}};
            prompt.options = std::move(labels);
            std::size_t selected = 0;
            if (snowdesktop::choice_dialog::Show(settings ? settings : ShellDialogOwnerHwnd(),
                    collectionPopupAppearance_, std::move(prompt), &selected) != IDOK ||
                selected >= friends.size()) return std::nullopt;
            return selected;
        },
        [this] { if (settingsWindow_) settingsWindow_->RefreshGeneralRuntimeState(); });
}
