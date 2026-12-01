#include "widget_shared_work.h"

#include <algorithm>
#include <utility>

namespace snowdesktop::widget_runtime
{
namespace
{
constexpr std::size_t MaxTopicsPerOwner = 16;
constexpr std::size_t MaxMembersPerEntry = 32;
constexpr std::size_t MaxMembers = 1024;
constexpr std::size_t MaxEntriesPerScope = 64;
constexpr std::size_t MaxEntries = 256;
constexpr std::size_t MaxBytesPerScope = 8 * 1024 * 1024;
constexpr std::size_t MaxBytes = 32 * 1024 * 1024;
constexpr auto DormantRetention = std::chrono::minutes(10);

bool ValidName(std::string_view name, std::size_t maxLength)
{
    return !name.empty() && name.size() <= maxLength &&
        name.find('\0') == std::string_view::npos;
}
}

WidgetSharedWork::Id WidgetSharedWork::NextId()
{
    return ++nextId_;
}

WidgetSharedWork::Id WidgetSharedWork::Subscribe(Id owner,
    const std::string& scope, std::string topic, std::string key, bool visible)
{
    if (!owner || scope.empty() || !ValidName(topic, 128) || !ValidName(key, 512))
        return 0;

    Prune(Clock::now());
    Address address{ scope, std::move(topic), std::move(key) };
    auto entry = entries_.find(address);
    if (entry != entries_.end())
    {
        for (const Id subscription : entry->second.members)
            if (members_.at(subscription).owner == owner)
                return subscription;
        if (entry->second.members.size() >= MaxMembersPerEntry) return 0;
    }
    const auto ownerCount = std::count_if(members_.begin(), members_.end(),
        [owner](const auto& item) { return item.second.owner == owner; });
    if (members_.size() >= MaxMembers ||
        static_cast<std::size_t>(ownerCount) >= MaxTopicsPerOwner)
        return 0;
    if (entry == entries_.end())
    {
        if (!MakeRoomForEntry(scope)) return 0;
        entry = entries_.try_emplace(std::move(address)).first;
    }

    const Id subscription = NextId();
    members_.emplace(subscription, Member{ entry, owner, visible });
    Entry& state = entry->second;
    state.members.push_back(subscription);
    if (state.payload || state.requested)
        changes_.insert_or_assign(subscription, Event{ EventKind::Change,
            owner, subscription, 0, state.revision });
    Reconcile(state);
    return subscription;
}

bool WidgetSharedWork::Request(Id owner, Id subscription, unsigned maxAgeMs)
{
    const auto member = members_.find(subscription);
    if (member == members_.end() || member->second.owner != owner || maxAgeMs > MaxAgeMs)
        return false;

    Entry& entry = member->second.entry->second;
    if (entry.requested) return true;
    if (maxAgeMs && entry.completedAt &&
        Clock::now() - *entry.completedAt < std::chrono::milliseconds(maxAgeMs))
        return true;

    entry.requested = true;
    MarkChanged(entry);
    Reconcile(entry);
    return true;
}

std::optional<WidgetSharedWork::Value> WidgetSharedWork::Read(
    Id owner, Id subscription) const
{
    const auto member = members_.find(subscription);
    if (member == members_.end() || member->second.owner != owner) return std::nullopt;
    const Entry& entry = member->second.entry->second;
    return Value{ entry.payload, entry.revision, entry.requested };
}

bool WidgetSharedWork::OwnsRun(Id owner, Id subscription, Id run) const
{
    const auto member = members_.find(subscription);
    if (member == members_.end() || member->second.owner != owner || !run)
        return false;
    const Entry& entry = member->second.entry->second;
    return entry.run == run && entry.producer == subscription;
}

bool WidgetSharedWork::Publish(Id owner, Id subscription, Id run,
    std::optional<std::string> payload, bool complete)
{
    const auto member = members_.find(subscription);
    if (member == members_.end() || member->second.owner != owner || !run ||
        (!payload && !complete))
        return false;

    const auto position = member->second.entry;
    Entry& entry = position->second;
    if (entry.run != run || entry.producer != subscription) return false;
    if (payload)
    {
        if (payload->size() > MaxPayloadBytes ||
            !MakeRoomForPayload(position, payload->size()))
            return false;
        entry.payload = std::make_shared<const std::string>(std::move(*payload));
        entry.completedAt.reset();
        if (complete) entry.completedAt = Clock::now();
    }
    if (complete)
    {
        Revoke(entry, false);
        entry.requested = false;
    }
    MarkChanged(entry);
    return true;
}

bool WidgetSharedWork::Unsubscribe(Id owner, Id subscription)
{
    const auto member = members_.find(subscription);
    if (member == members_.end() || member->second.owner != owner) return false;
    Drop(subscription, true);
    return true;
}

void WidgetSharedWork::SetVisible(Id owner, bool visible)
{
    for (auto& [subscription, member] : members_)
    {
        if (member.owner != owner || member.visible == visible) continue;
        member.visible = visible;
        Entry& entry = member.entry->second;
        if (!visible && entry.producer == subscription) Revoke(entry, true);
        Reconcile(entry);
    }
}

void WidgetSharedWork::RemoveOwner(Id owner)
{
    for (auto member = members_.begin(); member != members_.end();)
    {
        const auto current = member++;
        if (current->second.owner == owner) Drop(current->first, false);
    }
    std::erase_if(cancellations_, [owner](const Event& event) {
        return event.owner == owner;
    });
}

void WidgetSharedWork::MarkChanged(Entry& entry)
{
    ++entry.revision;
    for (const Id subscription : entry.members)
        changes_.insert_or_assign(subscription, Event{ EventKind::Change,
            members_.at(subscription).owner, subscription, 0, entry.revision });
}

void WidgetSharedWork::Reconcile(Entry& entry)
{
    if (!entry.requested || entry.producer) return;
    for (const Id subscription : entry.members)
    {
        const Member& member = members_.at(subscription);
        if (!member.visible) continue;
        entry.run = NextId();
        entry.producer = subscription;
        runs_.insert_or_assign(subscription,
            Event{ EventKind::Run, member.owner, subscription, entry.run });
        return;
    }
}

void WidgetSharedWork::Revoke(Entry& entry, bool notify)
{
    if (!entry.producer) return;
    if (notify && entry.runTaken)
        cancellations_.push_back(Event{ EventKind::Cancel,
            members_.at(entry.producer).owner, entry.producer, entry.run });
    runs_.erase(entry.producer);
    entry.run = 0;
    entry.producer = 0;
    entry.runTaken = false;
}

void WidgetSharedWork::Drop(Id subscription, bool notify)
{
    const auto member = members_.find(subscription);
    const auto position = member->second.entry;
    Entry& entry = position->second;
    if (entry.producer == subscription) Revoke(entry, notify);
    std::erase(entry.members, subscription);
    changes_.erase(subscription);
    members_.erase(member);
    if (!entry.members.empty())
    {
        Reconcile(entry);
        return;
    }
    if (!entry.payload)
    {
        entries_.erase(position);
        return;
    }
    if (std::exchange(entry.requested, false)) ++entry.revision;
    entry.dormantSince = Clock::now();
}

bool WidgetSharedWork::HasEvents() const noexcept
{
    return !runs_.empty() || !changes_.empty() || !cancellations_.empty();
}

std::vector<WidgetSharedWork::Event> WidgetSharedWork::TakeEvents()
{
    auto events = std::exchange(cancellations_, {});
    events.reserve(events.size() + runs_.size() + changes_.size());
    for (const auto& [subscription, event] : runs_)
    {
        if (!IsCurrent(event)) continue;
        members_.at(subscription).entry->second.runTaken = true;
        events.push_back(event);
    }
    runs_.clear();
    for (const auto& item : changes_)
        if (IsCurrent(item.second)) events.push_back(item.second);
    changes_.clear();
    return events;
}

bool WidgetSharedWork::IsCurrent(const Event& event) const
{
    if (event.subscription <= clearedThroughId_) return false;
    if (event.kind == EventKind::Cancel) return true;

    const auto member = members_.find(event.subscription);
    if (member == members_.end() || member->second.owner != event.owner) return false;
    const Entry& entry = member->second.entry->second;
    if (event.kind == EventKind::Run)
        return member->second.visible && entry.producer == event.subscription &&
            entry.run == event.run;
    return entry.revision == event.revision;
}

void WidgetSharedWork::Clear()
{
    cancellations_.clear();
    changes_.clear();
    runs_.clear();
    members_.clear();
    entries_.clear();
    clearedThroughId_ = nextId_;
}

void WidgetSharedWork::Prune(Clock::time_point now)
{
    std::erase_if(entries_, [now](const auto& item) {
        return item.second.members.empty() &&
            now - item.second.dormantSince >= DormantRetention;
    });
}

WidgetSharedWork::Entries::iterator WidgetSharedWork::OldestDormant(
    std::string_view scope)
{
    auto oldest = entries_.end();
    for (auto item = entries_.begin(); item != entries_.end(); ++item)
    {
        if (!item->second.members.empty() || (!scope.empty() && item->first.scope != scope))
            continue;
        if (oldest == entries_.end() ||
            item->second.dormantSince < oldest->second.dormantSince)
            oldest = item;
    }
    return oldest;
}

bool WidgetSharedWork::MakeRoomForEntry(std::string_view scope)
{
    const auto scopeCount = std::count_if(entries_.begin(), entries_.end(),
        [scope](const auto& item) { return item.first.scope == scope; });
    if (static_cast<std::size_t>(scopeCount) >= MaxEntriesPerScope)
    {
        const auto oldest = OldestDormant(scope);
        if (oldest == entries_.end()) return false;
        entries_.erase(oldest);
    }
    if (entries_.size() >= MaxEntries)
    {
        const auto oldest = OldestDormant();
        if (oldest == entries_.end()) return false;
        entries_.erase(oldest);
    }
    return true;
}

bool WidgetSharedWork::MakeRoomForPayload(Entries::iterator entry, std::size_t bytes)
{
    std::size_t scopeTotal = bytes;
    std::size_t total = bytes;
    std::size_t scopeActive = bytes;
    std::size_t active = bytes;
    const std::string& scope = entry->first.scope;
    for (auto item = entries_.begin(); item != entries_.end(); ++item)
    {
        if (item == entry || !item->second.payload) continue;
        const std::size_t size = item->second.payload->size();
        total += size;
        if (item->first.scope == scope) scopeTotal += size;
        if (item->second.members.empty()) continue;
        active += size;
        if (item->first.scope == scope) scopeActive += size;
    }
    if (scopeActive > MaxBytesPerScope || active > MaxBytes) return false;

    while (scopeTotal > MaxBytesPerScope)
    {
        const auto oldest = OldestDormant(scope);
        const std::size_t size = oldest->second.payload->size();
        scopeTotal -= size;
        total -= size;
        entries_.erase(oldest);
    }
    while (total > MaxBytes)
    {
        const auto oldest = OldestDormant();
        total -= oldest->second.payload->size();
        entries_.erase(oldest);
    }
    return true;
}
}
