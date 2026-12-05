/**
 * @file steam_workshop_sync.h
 * @brief Pure subscription reconciliation model shared by Steam source/runtime.
 */

#pragma once

#include "steam_workshop_subscription_history.h"
#include "widget/packages/widget_package_catalog_snapshot.h"
#include "widget/packages/widget_package_source.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace snowdesktop::widget
{
struct SteamWorkshopInstallFailure
{
    std::string packageId;
    std::string externalItemId;
    PackageManifest manifest;
    std::string error;
};

struct SteamWorkshopPackageMetadata
{
    enum class SyncIssue { None, Partial, Failed };

    std::unordered_map<std::string, std::string> packageAssociations;
    std::unordered_map<std::string, std::vector<std::string>> subscriberAccountIds;
    SyncIssue syncIssue = SyncIssue::None;
    std::vector<std::string> unverifiedPublishedFileIds;
    std::string syncDiagnostic;
    bool cacheIssue = false;
    bool packageValidationFailed = false;
};

struct SteamWorkshopUnsubscribeResult
{
    bool succeeded = false;
    bool keepComponent = true;
    std::string error;
    std::string errorCode;
};

struct SteamWorkshopSubscriptionSnapshot
{
    bool authoritative = false;
    bool partial = false;
    // Only explicit unsubscribe operations accepted by Steam can populate
    // this list. Missing identities in a partial scan are never confirmation.
    std::vector<std::string> confirmedUnsubscribedPublishedFileIds;
    std::string activeSteamAccountId;
    std::vector<std::string> subscribedPublishedFileIds;
    std::unordered_map<std::string, std::vector<std::string>> subscriberAccountIds;
    SteamLibrarySubscriptions librarySubscriptions;
    std::vector<std::string> locallyUnsubscribedPublishedFileIds;
    std::vector<std::string> unverifiedPublishedFileIds;
    std::vector<std::string> explicitlyUnsubscribedPublishedFileIds;
    std::vector<std::string> onlineRestorePublishedFileIds;
    std::vector<PackageDetails> installable;
    // Query workers resolve and validate these paths off the UI thread. Before
    // reconciliation, packages that need applying are copied into the local
    // package staging area so the UI thread never touches a slow/offline Steam
    // library or starts SteamAPI merely to install an already-detected item.
    std::unordered_map<std::string, std::filesystem::path> localArtifacts;
    std::unordered_map<std::string, std::string> archiveDigests;
    std::unordered_map<std::string, std::filesystem::path> preparedArtifacts;
    std::vector<std::string> preparationErrors;
    std::vector<SteamWorkshopInstallFailure> discoveryFailures;
    bool packageValidationFailed = false;
    std::string warning;
    std::string error;
    // Host-local correlation only; never persisted or sent to Steam.
    std::uint64_t diagnosticQueryId = 0;

    bool CanSynchronize() const
    {
        return authoritative || partial ||
            !confirmedUnsubscribedPublishedFileIds.empty();
    }
};

enum class SteamWorkshopSyncActionKind
{
    Install,
    Update,
    Uninstall,
};

struct SteamWorkshopSyncAction
{
    SteamWorkshopSyncActionKind kind =
        SteamWorkshopSyncActionKind::Install;
    std::string packageId;
    std::string externalItemId;
    std::string version;
    PackageManifest expectedManifest;
};

struct SteamWorkshopSyncPlan
{
    std::vector<SteamWorkshopSyncAction> actions;
    std::vector<std::string> conflicts;
};

struct SteamWorkshopSyncResult
{
    int installed = 0;
    int updated = 0;
    int uninstalled = 0;
    std::vector<std::string> warnings;
    std::vector<std::string> errors;
    std::vector<SteamWorkshopInstallFailure> installFailures;

    bool Changed() const
    {
        return installed != 0 || updated != 0 || uninstalled != 0;
    }
};

std::unordered_map<std::string, std::string>
BuildSteamWorkshopPackageAssociations(
    const SteamWorkshopSubscriptionSnapshot& snapshot);
void ResolveSteamWorkshopSubscriptionRemovals(
    SteamWorkshopSubscriptionSnapshot& snapshot,
    const SteamWorkshopSubscriptionHistory& history,
    const std::vector<InstalledPackage>& installed = {},
    const SteamLibrarySubscriptionHistory& libraryHistory = {});
std::vector<std::string> BuildSteamWorkshopSubscriptionHistory(
    const SteamWorkshopSubscriptionSnapshot& snapshot,
    const SteamWorkshopSubscriptionHistory& history);
SteamLibrarySubscriptions BuildSteamWorkshopLibraryHistory(
    const SteamWorkshopSubscriptionSnapshot& snapshot,
    const SteamLibrarySubscriptionHistory& history,
    const std::vector<InstalledPackage>& remainingInstalled = {});
SteamWorkshopSyncPlan BuildSteamWorkshopSyncPlan(
    const std::vector<InstalledPackage>& installed,
    const SteamWorkshopSubscriptionSnapshot& snapshot,
    const SteamWorkshopOfflineUninstalls& offlineUninstalls = {});
}
