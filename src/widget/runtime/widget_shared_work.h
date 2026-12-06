#pragma once

#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace snowdesktop::widget_runtime
{
// The widget engine owns this broker and calls it on the Lua/UI thread.
// Scope and owner are supplied by the host. A run belongs to one VM at a time.
class WidgetSharedWork
{
public:
    using Id = std::uint64_t;
    static constexpr unsigned MaxAgeMs = 600'000;
    static constexpr unsigned MaxRecentEntries = 32;
    static constexpr std::size_t MaxPayloadBytes = 1024 * 1024;

    WidgetSharedWork() = default;
    WidgetSharedWork(const WidgetSharedWork&) = delete;
    WidgetSharedWork& operator=(const WidgetSharedWork&) = delete;

    enum class EventKind { Run, Change, Cancel };
    struct Event
    {
        EventKind kind;
        Id owner;
        Id subscription;
        Id run = 0;
        Id revision = 0;
    };

    struct Value
    {
        std::shared_ptr<const std::string> payload;
        Id revision;
        bool running;
        bool usesRecentCache;
        bool retained;
    };

    Id Subscribe(Id owner, const std::string& scope, std::string topic,
        std::string key, bool visible, unsigned recentEntries = 0);
    bool CachePolicyMatches(const std::string& scope, std::string_view topic,
        unsigned recentEntries) const;
    bool UsesRecentCache(Id owner, Id subscription) const;
    bool Request(Id owner, Id subscription, unsigned maxAgeMs);
    std::optional<Value> Read(Id owner, Id subscription);
    bool OwnsRun(Id owner, Id subscription, Id run) const;
    bool Publish(Id owner, Id subscription, Id run,
        std::optional<std::string> payload, bool complete, bool retain = false);
    bool Unsubscribe(Id owner, Id subscription);
    void SetVisible(Id owner, bool visible);
    void RemoveOwner(Id owner);
    bool HasEvents() const noexcept;
    std::vector<Event> TakeEvents();
    bool IsCurrent(const Event& event) const;
    void Clear();

private:
    using Clock = std::chrono::steady_clock;

    struct Address
    {
        std::string scope;
        std::string topic;
        std::string key;
        auto operator<=>(const Address&) const = default;
    };

    struct Entry
    {
        struct Recent
        {
            std::shared_ptr<const std::string> payload;
            Clock::time_point completedAt;
            Id lastAccess;
        };

        std::vector<Id> members;
        std::shared_ptr<const std::string> payload;
        std::optional<Clock::time_point> completedAt;
        std::optional<Recent> recent;
        Clock::time_point dormantSince;
        unsigned recentEntries = 0;
        Id revision = 0;
        Id producer = 0;
        Id run = 0;
        bool requested = false;
        bool runTaken = false;
    };

    using Entries = std::map<Address, Entry>;
    struct Member
    {
        Entries::iterator entry;
        Id owner;
        bool visible;
    };

    void MarkChanged(Entry& entry);
    void Reconcile(Entry& entry);
    void Revoke(Entry& entry, bool notify);
    void Drop(Id subscription, bool notify);
    bool TouchRecent(Entry& entry);
    static bool DormantExpired(const Entry& entry, Clock::time_point now);
    void Prune(Clock::time_point now);
    Entries::iterator OldestDormant(std::string_view scope = {});
    bool MakeRoomForEntry(std::string_view scope);
    Entries::iterator RecentVictim(Entries::iterator entry);
    static std::size_t SnapshotBytes(const Entry& entry, bool dropRecent = false);
    bool MakeRoomForPayload(Entries::iterator entry, std::size_t bytes, bool retain);
    Id NextId();

    Entries entries_;
    std::map<Id, Member> members_;
    std::map<Id, Event> runs_;
    std::map<Id, Event> changes_;
    std::vector<Event> cancellations_;
    Id nextId_ = 0;
    Id clearedThroughId_ = 0;
    Id recentAccess_ = 0;
};
}
