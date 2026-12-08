// SPDX-FileCopyrightText: 2026 SnowDesktop contributors
// SPDX-License-Identifier: MIT

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace snowdesktop::steam_bridge
{
enum class SkillInstallState
{
    Unavailable,
    NotInstalled,
    UpdateAvailable,
    Current,
};

enum class AgentSkillPackage { LuaWidget, Control };

enum class AgentSkillTargetKind
{
    Shared,
    Codex,
    ClaudeCode,
    GrokBuild,
    GitHubCopilot,
    Antigravity,
};

struct AgentSkillTarget
{
    AgentSkillTargetKind kind = AgentSkillTargetKind::Shared;
    std::string id;
    std::filesystem::path skillsRoot;
    std::filesystem::path legacySkillsRoot{};
};

struct SkillInstallStatus
{
    AgentSkillPackage package = AgentSkillPackage::LuaWidget;
    SkillInstallState state = SkillInstallState::Unavailable;
    AgentSkillTarget agent;
    std::filesystem::path source;
    std::filesystem::path cliSource;
    std::filesystem::path target;
    unsigned int bundledRevision = 0;
    unsigned int installedRevision = 0;
    bool basicEdition = false;
    bool installedBasicEdition = false;
    std::filesystem::path legacyTarget;
    bool currentAtTarget = false;
};

std::vector<AgentSkillTarget> DefaultAgentSkillTargets();
SkillInstallStatus InspectAgentSkill(
    const std::filesystem::path& bundledSkill,
    const std::filesystem::path& bundledCli,
    AgentSkillTarget target,
    std::string& error,
    AgentSkillPackage package = AgentSkillPackage::LuaWidget,
    std::optional<bool> basicEdition = std::nullopt);
bool InstallOrUpdateAgentSkill(const SkillInstallStatus& status,
    std::string& error);
bool UninstallAgentSkill(const SkillInstallStatus& status,
    std::string& error);
}
