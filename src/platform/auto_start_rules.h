#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace snowdesktop
{

// Retained after Explorer takes over a login launch, without delegating again.
inline constexpr wchar_t kAutoStartBackgroundArgument[] = L"--snowdesktop-autostart";
inline constexpr wchar_t kAutoStartSteamArgument[] = L"--snowdesktop-autostart-owner=steam";

// Windows Task Scheduler values, in settings display order.
inline constexpr std::array<int, 3> kAutoStartPriorityChoices{7, 1, 0};
inline constexpr int kUnavailableAutoStartPriority = -1;

inline constexpr bool IsAutoStartPriorityChoice(int priority) noexcept
{
    for (const int choice : kAutoStartPriorityChoices)
        if (priority == choice) return true;
    return false;
}

enum class UnifiedAutoStartOwner : std::uint8_t
{
    None,
    Portable,
    Packaged,
    Steam,
    Unknown,
};

enum class UnifiedAutoStartTaskState : std::uint8_t
{
    Missing,
    Disabled,
    Enabled,
    Foreign,
    Unavailable,
};

enum class AutoStartOwnershipNotice : std::uint8_t
{
    None,
    OtherVersion,
    InstalledVersion,
};

[[nodiscard]] constexpr AutoStartOwnershipNotice
ClassifyAutoStartOwnershipNotice(
    bool stateKnown,
    UnifiedAutoStartTaskState taskState,
    bool taskOwnedByCurrentDeployment,
    UnifiedAutoStartOwner taskOwner) noexcept
{
    if (!stateKnown || taskState != UnifiedAutoStartTaskState::Enabled ||
        taskOwnedByCurrentDeployment)
    {
        return AutoStartOwnershipNotice::None;
    }

    if (taskOwner == UnifiedAutoStartOwner::Packaged)
        return AutoStartOwnershipNotice::InstalledVersion;
    if (taskOwner == UnifiedAutoStartOwner::Portable ||
        taskOwner == UnifiedAutoStartOwner::Steam)
    {
        return AutoStartOwnershipNotice::OtherVersion;
    }
    return AutoStartOwnershipNotice::None;
}

enum class LegacyAutoStartState : std::uint8_t
{
    Missing,
    Disabled,
    Enabled,
    Unavailable,
};

struct AutoStartMigrationDecision
{
    bool canMigrate = false;
    bool enableUnifiedTask = false;
    UnifiedAutoStartOwner owner = UnifiedAutoStartOwner::None;
};

[[nodiscard]] constexpr AutoStartMigrationDecision
SelectAutoStartMigration(
    UnifiedAutoStartOwner currentDeployment,
    LegacyAutoStartState portable,
    LegacyAutoStartState packaged) noexcept
{
    if (portable == LegacyAutoStartState::Unavailable ||
        packaged == LegacyAutoStartState::Unavailable ||
        (currentDeployment != UnifiedAutoStartOwner::Portable &&
            currentDeployment != UnifiedAutoStartOwner::Packaged &&
            currentDeployment != UnifiedAutoStartOwner::Steam))
    {
        return {};
    }

    const bool portableEnabled = portable == LegacyAutoStartState::Enabled;
    const bool packagedEnabled = packaged == LegacyAutoStartState::Enabled;
    if (!portableEnabled && !packagedEnabled)
        return {true, false, currentDeployment};
    if (portableEnabled && packagedEnabled)
        return {true, true, currentDeployment};
    return {true, true, portableEnabled
        ? UnifiedAutoStartOwner::Portable
        : UnifiedAutoStartOwner::Packaged};
}

enum class PortableAutoStartApprovalState : std::uint8_t
{
    Missing,
    Enabled,
    Disabled,
    Error,
};

enum class PortableAutoStartRegistrationOwner : std::uint8_t
{
    Missing,
    CurrentExecutable,
    OtherExecutable,
    Error,
};

[[nodiscard]] constexpr PortableAutoStartApprovalState
DecodePortableAutoStartApprovalState(std::uint8_t marker) noexcept
{
    switch (marker)
    {
    case 0x00:
        // Task Manager can leave a zeroed 12-byte approval value after a
        // classic desktop startup app is disabled. The Run registration is
        // retained, but Windows does not launch it.
    case 0x01:
        // Current Windows builds may write 0x01 plus a FILETIME after a
        // classic desktop startup app is disabled in Windows Settings.
    case 0x03:
        return PortableAutoStartApprovalState::Disabled;
    case 0x02:
        return PortableAutoStartApprovalState::Enabled;
    default:
        return PortableAutoStartApprovalState::Error;
    }
}

inline constexpr std::size_t kPortableAutoStartApprovalPayloadSize = 12;

[[nodiscard]] constexpr std::array<std::uint8_t,
    kPortableAutoStartApprovalPayloadSize>
BuildPortableAutoStartApprovalPayload(
    bool enabled, std::uint64_t disabledAtFileTime = 0) noexcept
{
    std::array<std::uint8_t, kPortableAutoStartApprovalPayloadSize> payload{};
    payload[0] = enabled ? 0x02 : 0x03;
    if (!enabled)
    {
        for (std::size_t index = 0; index < sizeof(disabledAtFileTime);
             ++index)
        {
            payload[4 + index] = static_cast<std::uint8_t>(
                disabledAtFileTime >> (index * 8));
        }
    }
    return payload;
}

[[nodiscard]] constexpr bool IsPortableAutoStartApprovalActive(
    PortableAutoStartApprovalState state) noexcept
{
    return state == PortableAutoStartApprovalState::Missing ||
        state == PortableAutoStartApprovalState::Enabled;
}

[[nodiscard]] constexpr bool HasActivePortableAutoStart(
    PortableAutoStartRegistrationOwner owner,
    PortableAutoStartApprovalState approval) noexcept
{
    const bool registrationExists =
        owner == PortableAutoStartRegistrationOwner::CurrentExecutable ||
        owner == PortableAutoStartRegistrationOwner::OtherExecutable;
    return registrationExists &&
        IsPortableAutoStartApprovalActive(approval);
}

} // namespace snowdesktop
