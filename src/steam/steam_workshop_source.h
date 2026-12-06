/**
 * @file steam_workshop_source.h
 * @brief Process-boundary package source for subscribed Steam Workshop items.
 */

#pragma once

#include "steam_workshop_sync.h"
#include "steam_workshop_diagnostics.h"
#include "widget/packages/widget_package_paths.h"
#include "widget/packages/widget_package_source.h"

#include <chrono>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace snowdesktop::widget
{
class SteamWorkshopSource final : public IWidgetPackageSource
{
public:
    SteamWorkshopSource();
    explicit SteamWorkshopSource(std::filesystem::path bridgeExecutable);

    std::string ProviderId() const override;
    ProviderCapabilities Capabilities() const override;
    ProviderStatus Status() override;
    SteamWorkshopSubscriptionSnapshot QuerySubscriptions(
        const PackageQuery& query, std::string& error,
        SteamWorkshopDiagnosticSink diagnostic = {}, bool manualSynchronization = false);
    SteamWorkshopSubscriptionSnapshot QuerySubscriptionsOnline(
        const PackageQuery& query, std::string& error);
    std::vector<std::string> FindOnlineRestores(
        const SteamWorkshopSubscriptionSnapshot& snapshot,
        const SteamWorkshopOfflineUninstalls& offlineUninstalls) const;
    SteamWorkshopUnsubscribeResult Unsubscribe(const std::string& externalItemId,
        const std::string& expectedAccountId) const;
    std::vector<PackageDetails> Query(const PackageQuery& query,
        std::string& error) override;
    std::optional<PackageDetails> GetDetails(
        const std::string& externalItemId, std::string& error) override;
    std::optional<PackageArtifact> Materialize(
        const std::string& externalItemId, const std::string& version,
        const std::filesystem::path& destination, std::string& error) override;
    std::vector<PackageUpdate> CheckUpdates(
        const std::vector<PackageVersionRef>& installed,
        std::string& error) override;

private:
    struct BridgeResult;
    struct ResolvedItem
    {
        PackageDetails details;
        std::filesystem::path artifact;
        std::string digest;
    };

    bool RunBridge(const std::vector<std::wstring>& arguments,
        int timeoutSeconds, BridgeResult& result, std::string& error) const;
    std::optional<ResolvedItem> ResolveCurrent(
        const std::string& externalItemId, bool verifyOwner,
        std::string& error) const;
    static std::optional<ResolvedItem> ResolveInstalledFolder(
        const std::string& publishedFileId, const std::string& ownerSteamId,
        const std::filesystem::path& folder, std::string& error,
        PackageManifest* detectedManifest, const PackagePaths& validationPaths,
        const std::string& locale,
        bool reuseValidatedArchive = false);

    std::filesystem::path bridgeExecutable_;
    PackagePaths validationPaths_;
    std::mutex statusMutex_;
    ProviderStatus cachedStatus_;
    std::chrono::steady_clock::time_point statusCheckedAt_{};
    mutable std::optional<ResolvedItem> resolvedCache_;
    mutable std::chrono::steady_clock::time_point resolvedCacheCheckedAt_{};
};
}
