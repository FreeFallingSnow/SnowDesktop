#include "version_conflict_prompt.h"

#include "common/l10n.h"
#include "theme/personalization.h"

#include <utility>

namespace snowdesktop::single_instance
{
static std::wstring DisplayDataDirectory(const std::wstring& path)
{
    return path.empty()
        ? std::wstring(_LW("app.run.other_version_unknown_path"))
        : path;
}

std::wstring DeploymentSuffix(
    const InstanceInfo& instance)
{
    if (!instance.packaged)
        return {};
    return _LFW(
        "app.run.other_version_deployment_suffix",
        _LW("app.run.other_version_installed"));
}

choice_dialog::Request VersionConflictPrompt(
    const InstanceInfo& running, const InstanceInfo& requested)
{
    const bool sharedData = DataDirectoriesMatch(running.dataDirectory, requested.dataDirectory);
    choice_dialog::Request prompt{
        _LFW("app.run.other_version_instruction", requested.version, DeploymentSuffix(requested)),
        sharedData ? _LFW("app.run.other_version_shared_data", running.version, DeploymentSuffix(running))
                   : _LFW("app.run.other_version_separate_data", running.version, DeploymentSuffix(running)),
        {{IDYES, _LW("app.run.other_version_switch")}, {IDNO, _LW("app.run.other_version_keep")},
            {IDCANCEL, _LW("settings.dialog.cancel")}},
        choice_dialog::Tone::Normal, IDNO};
    prompt.caption = _LW("app.run.other_version_title");
    prompt.primaryId = IDYES;

    std::wstring details = _LFW("app.run.other_version_details",
        running.version, DeploymentSuffix(running), DisplayDataDirectory(running.dataDirectory),
        requested.version, DeploymentSuffix(requested), DisplayDataDirectory(requested.dataDirectory));
    if (!sharedData)
    {
        const auto route = std::wstring(_LW("app.menu.settings")) + L" → " +
            _LW("settings.nav.backupData") + L" → " + _LW("app.settings.migrate_all_data");
        details += L"\n\n" + _LFW("app.run.other_version_migration", route);
    }
    prompt.details = choice_dialog::Details{_LW("settings.backup.directory"), std::move(details)};
    return prompt;
}

void ShowVersionSwitchFailure(const InstanceInfo& running)
{
    const auto title = _LW("app.run.other_version_title");
    choice_dialog::Request prompt{title, _LFW("app.run.other_version_switch_failed",
        running.version, DeploymentSuffix(running)),
        {{IDOK, _LW("settings.dialog.confirm")}}, choice_dialog::Tone::Warning, IDOK};
    prompt.caption = title;
    choice_dialog::Show(nullptr, PersonalizationSettings{}, std::move(prompt));
}
}
