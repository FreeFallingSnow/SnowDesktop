#pragma once

#include "single_instance.h"
#include "ui/render/choice_dialog.h"

namespace snowdesktop::single_instance
{
std::wstring DeploymentSuffix(const InstanceInfo& instance);
choice_dialog::Request VersionConflictPrompt(
    const InstanceInfo& running, const InstanceInfo& requested);
void ShowVersionSwitchFailure(const InstanceInfo& running);
}
