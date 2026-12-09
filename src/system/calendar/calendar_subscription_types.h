#pragma once

#include <cstdint>
#include <string>

namespace snowdesktop::calendar
{

inline constexpr char SubscriptionEventIdPrefix[] = "ics-";

enum class SubscriptionStatus : std::uint8_t { Pending, Current, Failed };
enum class SubscriptionAction : std::uint8_t { Add, Refresh, Remove, Edit };
enum class SubscriptionProtocol : std::uint8_t { Ics, CalDav };
enum class SubscriptionResult : std::uint8_t
{
    Applied, Unavailable, InvalidLink, InvalidName, Duplicate, Limit, NotFound, SaveFailed,
    InvalidManagementLink, InvalidCalDavUrl, InvalidCredentials
};

struct SubscriptionInfo
{
    std::string id;
    std::wstring name;
    SubscriptionStatus status = SubscriptionStatus::Pending;
    bool hasCache = false;
    SubscriptionProtocol protocol = SubscriptionProtocol::Ics;
    bool operator==(const SubscriptionInfo&) const = default;
};

struct SubscriptionDetails
{
    std::wstring name;
    std::wstring url;
    std::wstring managementUrl;
    std::wstring username{};
};

struct SubscriptionCommand
{
    SubscriptionAction action = SubscriptionAction::Add;
    std::string id;
    std::wstring name;
    std::wstring url;
    std::wstring managementUrl{};
    SubscriptionProtocol protocol = SubscriptionProtocol::Ics;
    std::wstring username{};
    std::wstring password{};
};

} // namespace snowdesktop::calendar
