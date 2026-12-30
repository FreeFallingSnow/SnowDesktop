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
    std::wstring content = _LFW(
        "app.run.other_version_details",
        running.version,
        DeploymentSuffix(running),
        DisplayDataDirectory(running.dataDirectory),
        requested.version,
        DeploymentSuffix(requested),
        DisplayDataDirectory(requested.dataDirectory));
    content += L"\n\n";
    content += sharedData
        ? _LW("app.run.other_version_shared_data")
        : _LW("app.run.other_version_separate_data");

    const std::wstring instruction = _LFW(
        "app.run.other_version_instruction",
        running.version,
        DeploymentSuffix(running));
    const std::wstring switchButton = _LFW(
        "app.run.other_version_switch",
        requested.version,
        DeploymentSuffix(requested));
    const std::wstring keepButton = _LFW(
        "app.run.other_version_keep",
        running.version,
        DeploymentSuffix(running));
    choice_dialog::Request prompt{instruction, std::move(content),
        {{IDYES, switchButton}, {IDNO, keepButton}, {IDCANCEL, _LW("settings.dialog.cancel")}},
        choice_dialog::Tone::CommandLinks, IDNO};
    prompt.caption = _LW("app.run.other_version_title");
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
