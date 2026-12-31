// SPDX-FileCopyrightText: 2026 SnowDesktop contributors
// SPDX-License-Identifier: MIT

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include "authoring_toolchain.h"
#include "bridge_json.h"

#include <algorithm>
#include <climits>
#include <cwctype>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <optional>
#include <string_view>
#include <vector>

namespace snowdesktop::steam_bridge
{
namespace
{
const wchar_t* SkillDirectoryName(AgentSkillPackage package)
{
    return package == AgentSkillPackage::Control
        ? L"snowdesktop-control" : L"snowdesktop-lua-widget";
}

std::filesystem::path SkillEditionSource(
    const std::filesystem::path& bundledSkill, bool basicEdition)
{
    return basicEdition ? bundledSkill / L"editions" / L"basic" : bundledSkill;
}

std::filesystem::path EnvironmentPath(const wchar_t* name)
{
    const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
    if (required <= 1) return {};
    std::wstring value(required, L'\0');
    const DWORD length = GetEnvironmentVariableW(
        name, value.data(), required);
    if (length == 0 || length >= required) return {};
    value.resize(length);
    return std::filesystem::path(value);
}

std::filesystem::path UserProfilePath()
{
    PWSTR profile = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Profile,
            KF_FLAG_DEFAULT, nullptr, &profile)))
        return {};
    const std::filesystem::path result(profile);
    CoTaskMemFree(profile);
    return result;
}

std::wstring ComparablePath(const std::filesystem::path& path)
{
    std::wstring value = path.lexically_normal().wstring();
    std::transform(value.begin(), value.end(), value.begin(),
        [](wchar_t character) { return std::towlower(character); });
    return value;
}

bool IsReparsePoint(const std::filesystem::path& path)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool IsRegularNonReparseFile(const std::filesystem::path& path)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool ContainsExistingReparsePoint(const std::filesystem::path& path)
{
    std::filesystem::path current = path.root_path();
    for (const auto& component : path.relative_path())
    {
        current /= component;
        const DWORD attributes = GetFileAttributesW(current.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES)
        {
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
                return true;
            continue;
        }
        if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return true;
    }
    return false;
}

enum class SkillDestination { Missing, Directory, DirectorySymlink, Unsafe };

SkillDestination InspectSkillDestination(const std::filesystem::path& path)
{
    WIN32_FIND_DATAW data{};
    const HANDLE search = FindFirstFileW(path.c_str(), &data);
    if (search == INVALID_HANDLE_VALUE)
    {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
            ? SkillDestination::Missing : SkillDestination::Unsafe;
    }
    FindClose(search);
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
        return SkillDestination::Unsafe;
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
        return SkillDestination::Directory;
    return data.dwReserved0 == IO_REPARSE_TAG_SYMLINK
        ? SkillDestination::DirectorySymlink : SkillDestination::Unsafe;
}

bool SkillTreeIsSafe(const std::filesystem::path& path,
    std::string& error)
{
    std::error_code filesystemError;
    if (!std::filesystem::is_directory(path, filesystemError) ||
        filesystemError || ContainsExistingReparsePoint(path))
    {
        error = "the Agent Skill destination is unsafe or is not a directory";
        return false;
    }
    for (std::filesystem::recursive_directory_iterator iterator(path,
             std::filesystem::directory_options::skip_permission_denied,
             filesystemError), end;
         !filesystemError && iterator != end; iterator.increment(filesystemError))
    {
        if (iterator->is_symlink(filesystemError) ||
            IsReparsePoint(iterator->path()))
        {
            error = "the Agent Skill destination contains a link or reparse point";
            return false;
        }
    }
    if (filesystemError)
    {
        error = "cannot inspect the Agent Skill destination";
        return false;
    }
    return true;
}

struct SkillManifest
{
    unsigned int revision;
    bool basicEdition;
};

bool RemoveManagedSkill(const std::filesystem::path& target,
    AgentSkillPackage package, std::string& error);

std::optional<SkillManifest> ReadSkillManifest(
    const std::filesystem::path& directory, std::string& error,
    AgentSkillPackage package)
{
    const auto manifest = directory / L"skill.json";
    if (!IsRegularNonReparseFile(manifest)) return std::nullopt;
    std::ifstream input(manifest, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(input)), {});
    JsonValue root;
    if (!input || !ParseJson(text, root, error) || !root.IsObject())
    {
        if (error.empty()) error = "skill.json must be a JSON object";
        return std::nullopt;
    }
    const auto schema = JsonUnsigned(root, "schemaVersion");
    const auto id = JsonString(root, "id");
    const auto revision = JsonUnsigned(root, "revision");
    const auto expectedId = package == AgentSkillPackage::Control
        ? "snowdesktop-control" : "snowdesktop-lua-widget";
    if (!schema || *schema != 1 || !id || *id != expectedId ||
        !revision || *revision == 0 ||
        *revision > static_cast<std::uint64_t>(UINT_MAX))
    {
        error = "skill.json contains an unsupported identity or revision";
        return std::nullopt;
    }
    return SkillManifest{static_cast<unsigned int>(*revision),
        package == AgentSkillPackage::LuaWidget &&
            JsonString(root, "edition") == "basic"};
}

bool CopyWidgetSkill(const SkillInstallStatus& status,
    const std::filesystem::path& destination, std::string& error)
{
    // Ignore files left behind by incremental builds. Both editions share all
    // authoring and publishing files except the optional design supplements.
    static constexpr std::wstring_view files[] = {
#include "widget_skill_files.inc"
    };
    for (const auto file : files)
    {
        if (status.basicEdition && file.starts_with(L"references/design/")) continue;
        auto source = status.source / file;
        if (file == L"skill.json")
            source = SkillEditionSource(status.source, status.basicEdition) / L"skill.json";
        else if (file == L"bin/snowwidget.exe")
            source = status.cliSource;
        if (ContainsExistingReparsePoint(source) || !IsRegularNonReparseFile(source))
        {
            error = "a bundled widget Skill file is missing or unsafe";
            return false;
        }
        const auto target = destination / file;
        std::error_code ec;
        std::filesystem::create_directories(target.parent_path(), ec);
        if (!ec) std::filesystem::copy_file(source, target, std::filesystem::copy_options::none, ec);
        if (ec)
        {
            error = "cannot copy the bundled widget Skill: " + ec.message();
            return false;
        }
    }
    return true;
}

bool CopyControlSkill(const std::filesystem::path& source,
    const std::filesystem::path& destination, std::string& error)
{
    if (ContainsExistingReparsePoint(source))
    {
        error = "the bundled Skill contains a link or reparse point";
        return false;
    }
    std::error_code filesystemError;
    for (std::filesystem::recursive_directory_iterator iterator(source,
             std::filesystem::directory_options::skip_permission_denied,
             filesystemError), end;
         !filesystemError && iterator != end; iterator.increment(filesystemError))
    {
        if (IsReparsePoint(iterator->path()) || iterator->is_symlink(filesystemError))
        {
            error = "the bundled Skill cannot contain links or reparse points";
            return false;
        }
        const auto relative = std::filesystem::relative(
            iterator->path(), source, filesystemError);
        if (filesystemError || relative.empty()) break;
        const auto target = destination / relative;
        if (iterator->is_directory(filesystemError))
            std::filesystem::create_directories(target, filesystemError);
        else if (iterator->is_regular_file(filesystemError))
        {
            std::filesystem::create_directories(
                target.parent_path(), filesystemError);
            if (!filesystemError)
                std::filesystem::copy_file(iterator->path(), target,
                    std::filesystem::copy_options::none, filesystemError);
        }
        else
        {
            error = "the bundled Skill contains an unsupported file type";
            return false;
        }
        if (filesystemError) break;
    }
    if (filesystemError)
    {
        error = "cannot copy the bundled Skill: " + filesystemError.message();
        return false;
    }
    return true;
}
}

std::vector<AgentSkillTarget> DefaultAgentSkillTargets()
{
    const auto profile = UserProfilePath();
    if (profile.empty()) return {};

    auto codexHome = EnvironmentPath(L"CODEX_HOME");
    if (codexHome.empty()) codexHome = profile / L".codex";
    auto claudeHome = EnvironmentPath(L"CLAUDE_CONFIG_DIR");
    if (claudeHome.empty()) claudeHome = profile / L".claude";

    std::vector<AgentSkillTarget> candidates = {
        { AgentSkillTargetKind::Shared, "shared",
            profile / L".agents" / L"skills" },
        { AgentSkillTargetKind::Codex, "codex", codexHome / L"skills" },
        { AgentSkillTargetKind::ClaudeCode, "claude-code",
            claudeHome / L"skills" },
        { AgentSkillTargetKind::GrokBuild, "cursor",
            profile / L".cursor" / L"skills" },
        { AgentSkillTargetKind::GitHubCopilot, "github-copilot",
            profile / L".copilot" / L"skills" },
        { AgentSkillTargetKind::Antigravity, "gemini-cli",
            profile / L".gemini" / L"config" / L"skills",
            profile / L".gemini" / L"skills" },
    };

    std::vector<AgentSkillTarget> result;
    for (auto& candidate : candidates)
    {
        if (candidate.skillsRoot.empty()) continue;
        const auto comparable = ComparablePath(candidate.skillsRoot);
        const bool duplicate = std::any_of(result.begin(), result.end(),
            [&](const AgentSkillTarget& existing) {
                return ComparablePath(existing.skillsRoot) == comparable;
            });
        if (!duplicate) result.push_back(std::move(candidate));
    }
    return result;
}

SkillInstallStatus InspectAgentSkill(
    const std::filesystem::path& bundledSkill,
    const std::filesystem::path& bundledCli,
    AgentSkillTarget target, std::string& error, AgentSkillPackage package,
    std::optional<bool> basicEdition)
{
    SkillInstallStatus status;
    status.package = package;
    status.agent = std::move(target);
    status.source = bundledSkill;
    status.cliSource = bundledCli;
    status.target = status.agent.skillsRoot / SkillDirectoryName(package);
    error.clear();
    std::error_code filesystemError;
    if (bundledSkill.empty() ||
        status.agent.skillsRoot.empty() ||
        !std::filesystem::is_directory(bundledSkill, filesystemError) ||
        filesystemError || ContainsExistingReparsePoint(bundledSkill) ||
        (package == AgentSkillPackage::LuaWidget &&
            !IsRegularNonReparseFile(bundledCli)) ||
        (package == AgentSkillPackage::Control &&
            (!IsRegularNonReparseFile(bundledSkill / L"scripts" / L"snowdesktop-control.ps1") ||
                !IsRegularNonReparseFile(bundledSkill.parent_path().parent_path() / L"SnowDesktop.exe"))))
    {
        error = "the bundled SnowDesktop Skill or CLI is unavailable";
        return status;
    }
    const bool safeRoot = !ContainsExistingReparsePoint(status.agent.skillsRoot);
    const auto destination = safeRoot ? InspectSkillDestination(status.target)
                                      : SkillDestination::Unsafe;
    std::string installedError;
    const auto installedManifest = destination == SkillDestination::Directory
        ? ReadSkillManifest(status.target, installedError, package) : std::nullopt;
    std::optional<SkillManifest> legacyManifest;
    if (!status.agent.legacySkillsRoot.empty() &&
        !ContainsExistingReparsePoint(status.agent.legacySkillsRoot))
    {
        const auto legacyPath = status.agent.legacySkillsRoot / SkillDirectoryName(package);
        if (InspectSkillDestination(legacyPath) == SkillDestination::Directory)
        {
            installedError.clear();
            legacyManifest = ReadSkillManifest(legacyPath, installedError, package);
            if (legacyManifest) status.legacyTarget = legacyPath;
        }
    }
    const auto& effectiveManifest = installedManifest ? installedManifest : legacyManifest;
    if (effectiveManifest)
    {
        status.installedRevision = effectiveManifest->revision;
        status.installedBasicEdition = effectiveManifest->basicEdition;
    }
    status.basicEdition = package == AgentSkillPackage::LuaWidget &&
        basicEdition.value_or(status.installedBasicEdition);
    const auto editionSource = SkillEditionSource(bundledSkill, status.basicEdition);
    if (ContainsExistingReparsePoint(editionSource) ||
        !IsRegularNonReparseFile(bundledSkill / L"SKILL.md"))
    {
        error = "the bundled Skill edition is unavailable";
        return status;
    }
    const auto bundledManifest = ReadSkillManifest(editionSource, error, package);
    if (!bundledManifest || bundledManifest->basicEdition != status.basicEdition)
    {
        if (error.empty()) error = "the bundled Skill edition manifest is missing or invalid";
        return status;
    }
    status.bundledRevision = bundledManifest->revision;

    if (!safeRoot)
    {
        error = "the Agent Skill root is unavailable or unsafe";
        return status;
    }
    if (legacyManifest && (destination == SkillDestination::DirectorySymlink ||
        (destination == SkillDestination::Directory && !installedManifest)))
    {
        error = "the Antigravity destination already contains an unmanaged Skill";
        return status;
    }
    if (destination == SkillDestination::Missing)
    {
        status.state = legacyManifest ? SkillInstallState::UpdateAvailable
                                      : SkillInstallState::NotInstalled;
        return status;
    }
    if (destination == SkillDestination::DirectorySymlink)
    {
        status.state = SkillInstallState::UpdateAvailable;
        return status;
    }
    if (destination == SkillDestination::Unsafe)
    {
        error = "the Agent Skill destination is unsafe or is not a directory";
        return status;
    }
    status.state = installedManifest &&
        installedManifest->basicEdition == status.basicEdition &&
        installedManifest->revision >= status.bundledRevision
        ? SkillInstallState::Current : SkillInstallState::UpdateAvailable;
    if (status.state == SkillInstallState::Current)
    {
        const auto bindingPath = status.target / L"connection.json";
        std::ifstream input(bindingPath, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(input), {}};
        JsonValue binding;
        std::string detail;
        const auto expected = (bundledSkill.parent_path().parent_path() / L"SnowDesktop.exe").u8string();
        if (!IsRegularNonReparseFile(bindingPath) || !input || !ParseJson(text, binding, detail) ||
            JsonString(binding, "executablePath") != std::string(expected.begin(), expected.end()) ||
            (package == AgentSkillPackage::Control &&
                !IsRegularNonReparseFile(status.target / L"scripts" / L"snowdesktop-control.ps1")))
            status.state = SkillInstallState::UpdateAvailable;
    }
    if (legacyManifest && status.state == SkillInstallState::Current)
    {
        status.currentAtTarget = IsRegularNonReparseFile(status.target / L"SKILL.md") &&
            (package == AgentSkillPackage::Control ||
                IsRegularNonReparseFile(status.target / L"bin" / L"snowwidget.exe"));
        status.state = SkillInstallState::UpdateAvailable;
    }
    return status;
}

bool InstallOrUpdateAgentSkill(const SkillInstallStatus& status,
    std::string& error)
{
    error.clear();
    if (status.state == SkillInstallState::Unavailable ||
        status.source.empty() || status.target.empty() ||
        ComparablePath(status.target.parent_path()) != ComparablePath(status.agent.skillsRoot) ||
        ComparablePath(status.target.filename()) != ComparablePath(SkillDirectoryName(status.package)))
    {
        error = "the SnowDesktop Skill cannot be installed from this build";
        return false;
    }
    const auto skillsRoot = status.target.parent_path();
    std::error_code filesystemError;
    if (!ContainsExistingReparsePoint(skillsRoot))
        std::filesystem::create_directories(skillsRoot, filesystemError);
    if (filesystemError || ContainsExistingReparsePoint(skillsRoot))
    {
        error = "the Agent Skill root is unavailable or unsafe";
        return false;
    }
    const auto destination = InspectSkillDestination(status.target);
    if (destination == SkillDestination::Unsafe)
    {
        error = "the Agent Skill destination is unsafe or is not a directory";
        return false;
    }
    if (!status.legacyTarget.empty() && destination != SkillDestination::Missing)
    {
        const auto currentManifest = destination == SkillDestination::Directory
            ? ReadSkillManifest(status.target, error, status.package) : std::nullopt;
        if (!currentManifest)
        {
            error = "the Antigravity destination already contains an unmanaged Skill";
            return false;
        }
        if (status.currentAtTarget && currentManifest->basicEdition == status.basicEdition &&
            currentManifest->revision >= status.bundledRevision)
        {
            return RemoveManagedSkill(status.legacyTarget, status.package, error);
        }
    }

    const std::wstring suffix = std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64());
    const auto staging = skillsRoot /
        (L"." + std::wstring(SkillDirectoryName(status.package)) + L".install-" + suffix);
    const auto backup = skillsRoot /
        (L"." + std::wstring(SkillDirectoryName(status.package)) + L".backup-" + suffix);
    if (InspectSkillDestination(backup) != SkillDestination::Missing ||
        !std::filesystem::create_directory(staging, filesystemError))
    {
        error = "cannot reserve the temporary Skill installation directory";
        return false;
    }
    const bool copied = status.package == AgentSkillPackage::LuaWidget
        ? CopyWidgetSkill(status, staging, error)
        : CopyControlSkill(status.source, staging, error);
    if (!copied)
    {
        std::filesystem::remove_all(staging, filesystemError);
        return false;
    }
    const auto host = status.source.parent_path().parent_path() / L"SnowDesktop.exe";
    auto binding = JsonValue::Object();
    const auto utf8 = host.u8string();
    binding.object.emplace("executablePath", JsonValue::String(
        std::string(utf8.begin(), utf8.end())));
    std::ofstream output(staging / L"connection.json", std::ios::binary);
    output << WriteJson(binding);
    output.close();
    if (!output)
    {
        std::filesystem::remove_all(staging, filesystemError);
        error = "cannot bind the Agent Skill to this SnowDesktop installation";
        return false;
    }

    if (ContainsExistingReparsePoint(skillsRoot))
    {
        error = "the Agent Skill root changed during installation";
        return false;
    }
    if (InspectSkillDestination(status.target) != destination)
    {
        std::filesystem::remove_all(staging, filesystemError);
        error = "the Agent Skill destination changed during installation";
        return false;
    }
    const bool hadExisting = destination != SkillDestination::Missing;
    if (hadExisting && !MoveFileW(status.target.c_str(), backup.c_str()))
    {
        std::filesystem::remove_all(staging, filesystemError);
        error = "cannot stage the existing Agent Skill for replacement";
        return false;
    }
    if (!MoveFileW(staging.c_str(), status.target.c_str()))
    {
        error = "cannot activate the installed Agent Skill";
        if (hadExisting && !MoveFileW(backup.c_str(), status.target.c_str()))
            error += ". The previous entry remains in the backup directory";
        std::filesystem::remove_all(staging, filesystemError);
        return false;
    }
    if (destination == SkillDestination::DirectorySymlink)
    {
        // Remove only the saved directory link. Its target may be shared by other assistants.
        if (!RemoveDirectoryW(backup.c_str()))
        {
            error = "the Skill was updated, but the previous directory link could not be removed";
            return false;
        }
    }
    else if (hadExisting)
        std::filesystem::remove_all(backup, filesystemError);
    if (!status.legacyTarget.empty() &&
        !RemoveManagedSkill(status.legacyTarget, status.package, error))
    {
        error = "the Antigravity Skill was installed, but the previous Gemini CLI copy could not be removed: " + error;
        return false;
    }
    return true;
}

bool UninstallAgentSkill(const SkillInstallStatus& status,
    std::string& error)
{
    error.clear();
    if (status.target.empty() || status.agent.skillsRoot.empty() ||
        ComparablePath(status.target.parent_path()) !=
            ComparablePath(status.agent.skillsRoot) ||
        ComparablePath(status.target.filename()) !=
            ComparablePath(SkillDirectoryName(status.package)))
    {
        error = "the Agent Skill uninstall target is invalid";
        return false;
    }
    return RemoveManagedSkill(status.target, status.package, error) &&
        (status.legacyTarget.empty() ||
            RemoveManagedSkill(status.legacyTarget, status.package, error));
}

namespace
{
bool RemoveManagedSkill(const std::filesystem::path& target,
    AgentSkillPackage package, std::string& error)
{
    std::error_code filesystemError;
    if (!std::filesystem::exists(target, filesystemError))
    {
        if (filesystemError)
        {
            error = "cannot inspect the Agent Skill destination";
            return false;
        }
        return true;
    }
    if (!SkillTreeIsSafe(target, error)) return false;
    std::string manifestError;
    if (!ReadSkillManifest(target, manifestError, package))
    {
        error = "the Agent Skill destination is not managed by SnowDesktop";
        return false;
    }

    const std::wstring suffix = std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64());
    const auto removing = target.parent_path() /
        (L"." + std::wstring(SkillDirectoryName(package)) + L".remove-" + suffix);
    if (std::filesystem::exists(removing, filesystemError) || filesystemError)
    {
        error = "a conflicting Skill uninstall transaction already exists";
        return false;
    }
    std::filesystem::rename(target, removing, filesystemError);
    if (filesystemError)
    {
        error = "cannot stage the Agent Skill for removal";
        return false;
    }
    std::filesystem::remove_all(removing, filesystemError);
    if (filesystemError)
    {
        std::error_code rollbackError;
        if (std::filesystem::exists(removing, rollbackError))
            std::filesystem::rename(removing, target, rollbackError);
        error = "cannot remove the Agent Skill";
        return false;
    }
    return true;
}
}
}
