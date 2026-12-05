#pragma once

#include "steam/steam_workshop_sync.h"
#include "winui/widgets_page_backend.h"
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

struct SteamWorkshopSubscriptionPollState {
    struct ReadyQuery
    {
        std::uint64_t queryId = 0;
        snowdesktop::widget::SteamWorkshopSubscriptionSnapshot snapshot;
        snowdesktop::widget::InstalledPackageCatalog catalog;
        snowdesktop::widget::SteamWorkshopSyncPlan plan;
    };
    struct SettingsCompletion
    {
        std::uint64_t queryId = 0;
        snowdesktop::winui::WidgetsPageBackendOptions::AsyncCompletion done;
    };
    std::atomic<bool> queryInFlight{ false };
    std::atomic<bool> refreshPending{ false };
    std::mutex mutex;
    std::optional<ReadyQuery> ready;
    std::vector<SettingsCompletion> settingsCompletions;
    std::uint64_t nextQueryId = 1;
    std::uint64_t activeQueryId = 0;
};
