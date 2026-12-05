// SPDX-FileCopyrightText: 2026 SnowDesktop contributors
// SPDX-License-Identifier: MIT

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "steam_app_identity.h"
#include "steam_workshop_core.h"
#include "../../src/theme/theme_preview_parts.h"
#include "component_preview_gallery.h"
#include "publish_lifecycle.h"
#include "workshop_upload_validation.h"
#include "workshop_staging.h"
#include "workshop_project.h"
#include "manager_preview_gallery.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <system_error>
#include <thread>
#include <utility>

#if SNOWDESKTOP_HAS_STEAMWORKS
#include <steam/steam_api.h>
#endif

namespace snowdesktop::steam_bridge
{
namespace
{
std::filesystem::path ExecutableDirectory()
{
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(),
        static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    path.resize(length);
    return std::filesystem::path(path).parent_path();
}

std::string WideToUtf8(std::wstring_view value)
{
    if (value.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr,
        nullptr);
    if (length <= 0) return {};
    std::string result(static_cast<std::size_t>(length), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), result.data(), length, nullptr,
        nullptr) != length)
        return {};
    return result;
}

void SetError(CoreError& error, int exitCode, std::string code,
    std::string message)
{
    error.exitCode = exitCode;
    error.code = std::move(code);
    error.message = std::move(message);
    error.steamInitResult.reset();
}

#if SNOWDESKTOP_HAS_STEAMWORKS
std::string ResultName(EResult result)
{
    switch (result)
    {
    case k_EResultOK: return "ok";
    case k_EResultFail: return "fail";
    case k_EResultNoConnection: return "no_connection";
    case k_EResultInvalidParam: return "invalid_param";
    case k_EResultBusy: return "busy";
    case k_EResultInvalidState: return "invalid_state";
    case k_EResultAccessDenied: return "access_denied";
    case k_EResultTimeout: return "timeout";
    case k_EResultServiceUnavailable: return "service_unavailable";
    case k_EResultNotLoggedOn: return "not_logged_on";
    case k_EResultInsufficientPrivilege: return "insufficient_privilege";
    case k_EResultLimitExceeded: return "limit_exceeded";
    case k_EResultRateLimitExceeded: return "rate_limit_exceeded";
    default:
        return "steam_error_" +
            std::to_string(static_cast<int>(result));
    }
}

template<typename Result, typename Tick>
bool WaitForCall(SteamAPICall_t call, Result& result,
    std::chrono::milliseconds timeout, const bool& sessionInvalid,
    Tick&& tick, std::string& error)
{
    if (call == k_uAPICallInvalid)
    {
        error = "Steam rejected the asynchronous operation";
        return false;
    }
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        SteamAPI_RunCallbacks();
        // The Steam process probe can be false while InitEx, IPC and backend
        // calls all work (for example in a directly launched development build).
        // Observe this initialized session's IPC/shutdown callbacks instead.
        if (sessionInvalid)
        {
            error = "The Steam client connection was lost during the operation";
            return false;
        }
        ISteamUtils* utils = SteamUtils();
        if (!utils)
        {
            error = "The Steam client connection was lost during the operation";
            return false;
        }
        bool failed = false;
        if (utils->IsAPICallCompleted(call, &failed))
        {
            if (failed)
            {
                error = "Steam reported an asynchronous operation failure";
                return false;
            }
            if (!utils->GetAPICallResult(call, &result,
                    sizeof(result), result.k_iCallback, &failed) || failed)
            {
                error = "Steam did not return the expected callback result";
                return false;
            }
            return true;
        }
        tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    error = "Steam operation timed out";
    return false;
}

std::string QueryText(ISteamUGC& ugc, UGCQueryHandle_t query,
    std::uint32_t index,
    bool (ISteamUGC::*getter)(UGCQueryHandle_t, std::uint32_t, char*,
        std::uint32_t))
{
    std::array<char, 8192> buffer{};
    if (!(ugc.*getter)(query, index, buffer.data(),
            static_cast<std::uint32_t>(buffer.size())))
        return {};
    return buffer.data();
}

std::uint64_t QueryStatistic(ISteamUGC& ugc, UGCQueryHandle_t query,
    std::uint32_t index, EItemStatistic statistic)
{
    std::uint64_t value = 0;
    ugc.GetQueryUGCStatistic(query, index, statistic, &value);
    return value;
}

struct QueryGuard
{
    ISteamUGC* ugc = nullptr;
    UGCQueryHandle_t handle = k_UGCQueryHandleInvalid;
    ~QueryGuard()
    {
        if (ugc && handle != k_UGCQueryHandleInvalid)
            ugc->ReleaseQueryUGCRequest(handle);
    }
};

bool RequireLoggedOn(CoreError& error)
{
    ISteamUser* user = SteamUser();
    if (user && user->BLoggedOn()) return true;
    SetError(error, kSteamInitializationFailed, "steam_not_logged_on",
        "Steam is offline or the current user is not logged on");
    return false;
}

using UploadDirectory = WorkshopUploadDirectory;

bool ReadAdditionalPreviews(ISteamUGC& ugc, UGCQueryHandle_t query,
    std::uint32_t itemIndex, PublishedItem& item, CoreError& error)
{
    const auto count = ugc.GetQueryUGCNumAdditionalPreviews(query, itemIndex);
    if (count > 256)
    { SetError(error, kSteamOperationFailed, "preview_query_failed", "Too many additional previews"); return false; }
    for (std::uint32_t index = 0; index < count; ++index)
    {
        std::array<char, 8192> url{};
        std::array<char, 1024> name{};
        EItemPreviewType type{};
        if (!ugc.GetQueryUGCAdditionalPreview(query, itemIndex, index,
                url.data(), static_cast<uint32>(url.size()), name.data(),
                static_cast<uint32>(name.size()), &type))
        { SetError(error, kSteamOperationFailed, "preview_query_failed", "Cannot resolve additional previews"); return false; }
        item.additionalPreviewFilenames.emplace_back(type == k_EItemPreviewType_Image ? name.data() : "");
        item.additionalPreviews.push_back({url.data(), name.data(), static_cast<int>(type)});
    }
    return true;
}
#endif
}

struct SteamWorkshopCore::ConnectionCallbacks
{
    bool sampleRequested = false;
    bool sessionInvalid = false;
#if SNOWDESKTOP_HAS_STEAMWORKS
    void OnConnected(SteamServersConnected_t*) { sampleRequested = true; }
    void OnDisconnected(SteamServersDisconnected_t*) { sampleRequested = true; }
    void OnConnectFailure(SteamServerConnectFailure_t*) { sampleRequested = true; }
    void OnIpcFailure(IPCFailure_t*)
    {
        sessionInvalid = true;
        sampleRequested = true;
    }
    void OnShutdown(SteamShutdown_t*)
    {
        sessionInvalid = true;
        sampleRequested = true;
    }

    CCallback<ConnectionCallbacks, SteamServersConnected_t> connected{
        this, &ConnectionCallbacks::OnConnected};
    CCallback<ConnectionCallbacks, SteamServersDisconnected_t> disconnected{
        this, &ConnectionCallbacks::OnDisconnected};
    CCallback<ConnectionCallbacks, SteamServerConnectFailure_t> connectFailure{
        this, &ConnectionCallbacks::OnConnectFailure};
    CCallback<ConnectionCallbacks, IPCFailure_t> ipcFailure{
        this, &ConnectionCallbacks::OnIpcFailure};
    CCallback<ConnectionCallbacks, SteamShutdown_t> shutdown{
        this, &ConnectionCallbacks::OnShutdown};
#endif
};

SteamWorkshopCore::SteamWorkshopCore(std::filesystem::path stagingRoot)
    : stagingRoot_(stagingRoot.empty()
        ? ExecutableDirectory() / L"data" / L"SteamWorkshop" /
            L"staging" / L"uploads"
        : std::move(stagingRoot))
{
    status_.expectedAppId = kSteamAppId;
#if SNOWDESKTOP_HAS_STEAMWORKS
    status_.compiled = true;
#else
    status_.diagnostic = "external Steamworks SDK was not configured";
    status_.connectionState = ManagerConnectionState::Unavailable;
    status_.connectionProblem = SteamConnectionProblem::SteamworksUnavailable;
#endif
}

SteamWorkshopCore::~SteamWorkshopCore()
{
    ShutdownSession();
}

void SteamWorkshopCore::StoreStatus(SteamStatus status)
{
    std::lock_guard lock(statusMutex_);
    const bool changed = status_.compiled != status.compiled ||
        status_.initialized != status.initialized ||
        status_.loggedOn != status.loggedOn ||
        status_.expectedAppId != status.expectedAppId ||
        status_.appId != status.appId || status_.steamId != status.steamId ||
        status_.diagnostic != status.diagnostic ||
        status_.connectionState != status.connectionState ||
        status_.connectionProblem != status.connectionProblem;
    status.connectionRevision = status_.connectionRevision + (changed ? 1u : 0u);
    status_ = std::move(status);
}

void SteamWorkshopCore::ShutdownSession()
{
    // Unregister before Steam frees its callback and interface state. All API
    // accesses, including this teardown, belong to the same serial worker.
    connectionCallbacks_.reset();
#if SNOWDESKTOP_HAS_STEAMWORKS
    if (sessionInitialized_) SteamAPI_Shutdown();
#endif
    sessionInitialized_ = false;
}

void SteamWorkshopCore::Shutdown()
{
    ShutdownSession();
    connectionSchedule_ = {};
    connectionError_ = {};
    SteamStatus status = Status();
    status.initialized = false;
    status.loggedOn = false;
    status.appId = 0;
    status.steamId.clear();
    status.connectionProblem = status.compiled ? SteamConnectionProblem::None :
        SteamConnectionProblem::SteamworksUnavailable;
    if (status.compiled) status.diagnostic.clear();
    status.connectionState = ResolveManagerConnectionState(status.compiled,
        false, false, status.connectionProblem);
    StoreStatus(std::move(status));
}

bool SteamWorkshopCore::CaptureConnection(CoreError& error)
{
#if SNOWDESKTOP_HAS_STEAMWORKS
    SteamStatus status = Status();
    status.compiled = true;
    status.initialized = sessionInitialized_;
    status.loggedOn = false;
    status.appId = 0;
    status.steamId.clear();
    ISteamUtils* utils = sessionInitialized_ ? SteamUtils() : nullptr;
    ISteamUser* user = sessionInitialized_ ? SteamUser() : nullptr;
    if (!utils || !user || !SteamUGC())
    {
        status.diagnostic = "Steam interfaces are unavailable";
        status.connectionProblem = SteamConnectionProblem::InterfaceUnavailable;
        SetError(error, kSteamInitializationFailed,
            "steam_interface_unavailable", status.diagnostic);
        ShutdownSession();
        status.initialized = false;
    }
    else
    {
        status.appId = utils->GetAppID();
        if (!IsExpectedSteamAppId(status.appId))
        {
            status.diagnostic = SteamAppIdMismatchMessage(status.appId);
            status.connectionProblem = SteamConnectionProblem::AppIdMismatch;
            SetError(error, kSteamInitializationFailed,
                "steam_app_id_mismatch", status.diagnostic);
            ShutdownSession();
            status.initialized = false;
        }
        else
        {
            status.loggedOn = user->BLoggedOn();
            const auto id = user->GetSteamID().ConvertToUint64();
            if (id) status.steamId = std::to_string(id);
            status.connectionProblem = status.loggedOn ?
                SteamConnectionProblem::None : SteamConnectionProblem::Offline;
            status.diagnostic = status.loggedOn ? std::string{} :
                "Steam initialized, but the current user is offline";
        }
    }
    status.connectionState = ResolveManagerConnectionState(status.compiled,
        status.initialized, status.loggedOn, status.connectionProblem);
    const auto now = ManagerConnectionSchedule::Clock::now();
    if (status.initialized)
    {
        connectionError_ = {};
        connectionSchedule_.Initialized(now);
    }
    else
    {
        connectionError_ = error;
        connectionSchedule_.Failed(now, status.connectionProblem);
    }
    const bool initialized = status.initialized;
    StoreStatus(std::move(status));
    return initialized;
#else
    (void)error;
    return false;
#endif
}

bool SteamWorkshopCore::Initialize(CoreError& error)
{
    error = {};
#if SNOWDESKTOP_HAS_STEAMWORKS
    if (sessionInitialized_)
    {
        // Pump without the snapshot mutex: a callback may request a fresh
        // sample or invalidate the session, and UI readers must never block.
        SteamAPI_RunCallbacks();
        if (connectionCallbacks_ &&
            !connectionCallbacks_->sessionInvalid)
        {
            connectionCallbacks_->sampleRequested = false;
            return CaptureConnection(error);
        }
        ShutdownSession();
    }
    SteamStatus status = Status();
    status.compiled = true;
    status.initialized = false;
    status.appId = 0;
    status.loggedOn = false;
    status.steamId.clear();
    status.diagnostic.clear();
    status.connectionProblem = SteamConnectionProblem::None;
    status.connectionState = ManagerConnectionState::Connecting;
    StoreStatus(status);
    SteamErrMsg message{};
    const ESteamAPIInitResult result = SteamAPI_InitEx(&message);
    if (result != k_ESteamAPIInitResult_OK)
    {
        status.diagnostic = message;
        SetError(error, kSteamInitializationFailed,
            "steam_initialization_failed",
            status.diagnostic.empty() ? "SteamAPI_InitEx failed" :
                status.diagnostic);
        error.steamInitResult = static_cast<std::uint32_t>(result);
        status.diagnostic = error.message;
        status.connectionProblem = ClassifySteamConnectionProblem(
            error.code, error.steamInitResult);
        status.connectionState = ResolveManagerConnectionState(true,
            false, false, status.connectionProblem);
        connectionError_ = error;
        connectionSchedule_.Failed(ManagerConnectionSchedule::Clock::now(),
            status.connectionProblem);
        StoreStatus(std::move(status));
        return false;
    }
    sessionInitialized_ = true;
    connectionCallbacks_ = std::make_unique<ConnectionCallbacks>();
    return CaptureConnection(error);
#else
    SetError(error, kSteamworksUnavailable, "steamworks_unavailable",
        "Configure SNOWDESKTOP_STEAMWORKS_SDK_ROOT with an external Steamworks SDK and rebuild");
    connectionError_ = error;
    connectionSchedule_.Failed(ManagerConnectionSchedule::Clock::now(),
        SteamConnectionProblem::SteamworksUnavailable);
    return false;
#endif
}

bool SteamWorkshopCore::PollConnection(CoreError& error, bool retry)
{
    error = {};
#if SNOWDESKTOP_HAS_STEAMWORKS
    if (sessionInitialized_)
    {
        SteamAPI_RunCallbacks();
        if (!connectionCallbacks_ ||
            connectionCallbacks_->sessionInvalid)
        {
            // PollConnection is an idle-only entry point. No outstanding UGC
            // submit is interrupted and no remote operation is retried here.
            ShutdownSession();
            SteamStatus status = Status();
            status.initialized = false;
            status.loggedOn = false;
            status.appId = 0;
            status.steamId.clear();
            status.diagnostic = "The Steam client session is unavailable";
            status.connectionProblem = SteamConnectionProblem::InterfaceUnavailable;
            status.connectionState = ManagerConnectionState::Unavailable;
            SetError(error, kSteamInitializationFailed,
                "steam_interface_unavailable", status.diagnostic);
            connectionError_ = error;
            connectionSchedule_.Failed(ManagerConnectionSchedule::Clock::now(),
                status.connectionProblem);
            StoreStatus(std::move(status));
            return retry ? Initialize(error) : false;
        }
        if (connectionSchedule_.ShouldSample(
                ManagerConnectionSchedule::Clock::now(),
                retry || connectionCallbacks_->sampleRequested))
        {
            connectionCallbacks_->sampleRequested = false;
            return CaptureConnection(error);
        }
        return true;
    }
#endif
    if (connectionSchedule_.ShouldInitialize(
            ManagerConnectionSchedule::Clock::now(), retry))
        return Initialize(error);
    error = connectionError_;
    return false;
}

void SteamWorkshopCore::SampleActiveConnection()
{
#if SNOWDESKTOP_HAS_STEAMWORKS
    if (!sessionInitialized_) return;
    const auto now = ManagerConnectionSchedule::Clock::now();
    const bool invalid = !connectionCallbacks_ ||
        connectionCallbacks_->sessionInvalid;
    if (!connectionSchedule_.ShouldSample(now,
            !connectionCallbacks_ || connectionCallbacks_->sampleRequested))
        return;
    connectionSchedule_.Sampled(now);
    if (connectionCallbacks_) connectionCallbacks_->sampleRequested = false;

    SteamStatus status = Status();
    status.initialized = false;
    status.loggedOn = false;
    status.appId = 0;
    status.steamId.clear();
    status.connectionProblem = SteamConnectionProblem::InterfaceUnavailable;
    status.diagnostic = "The Steam client session is unavailable";
    // A callback may have invalidated all stored Steam state. Do not access
    // those interfaces, or tear them down underneath the active submit.
    if (!invalid)
    {
        ISteamUtils* utils = SteamUtils();
        ISteamUser* user = SteamUser();
        if (utils && user)
        {
            status.appId = utils->GetAppID();
            if (IsExpectedSteamAppId(status.appId))
            {
                status.initialized = true;
                status.loggedOn = user->BLoggedOn();
                const auto id = user->GetSteamID().ConvertToUint64();
                if (id) status.steamId = std::to_string(id);
                status.connectionProblem = status.loggedOn ?
                    SteamConnectionProblem::None : SteamConnectionProblem::Offline;
                status.diagnostic = status.loggedOn ? std::string{} :
                    "Steam initialized, but the current user is offline";
            }
            else
            {
                status.connectionProblem = SteamConnectionProblem::AppIdMismatch;
                status.diagnostic = SteamAppIdMismatchMessage(status.appId);
            }
        }
    }
    if (!status.initialized && connectionCallbacks_)
        connectionCallbacks_->sessionInvalid = true;
    status.connectionState = ResolveManagerConnectionState(status.compiled,
        status.initialized, status.loggedOn, status.connectionProblem);
    StoreStatus(std::move(status));
#endif
}

SteamStatus SteamWorkshopCore::Status() const
{
    std::lock_guard lock(statusMutex_);
    return status_;
}

std::optional<PublishedPage> SteamWorkshopCore::ListPublished(
    std::uint32_t page, CoreError& error)
{
    if (!Initialize(error)) return std::nullopt;
    if (page == 0)
    {
        SetError(error, kInvalidArguments, "invalid_page",
            "page must be at least 1");
        return std::nullopt;
    }
#if SNOWDESKTOP_HAS_STEAMWORKS
    if (!RequireLoggedOn(error)) return std::nullopt;
    ISteamUGC* ugc = SteamUGC();
    ISteamUser* user = SteamUser();
    ISteamUtils* utils = SteamUtils();
    if (!ugc || !user || !utils)
    {
        SetError(error, kSteamInitializationFailed,
            "steam_ugc_unavailable", "Steam UGC interfaces are unavailable");
        return std::nullopt;
    }
    const AppId_t appId = static_cast<AppId_t>(kSteamAppId);
    QueryGuard guard;
    guard.ugc = ugc;
    guard.handle = ugc->CreateQueryUserUGCRequest(
        user->GetSteamID().GetAccountID(), k_EUserUGCList_Published,
        k_EUGCMatchingUGCType_Items_ReadyToUse,
        k_EUserUGCListSortOrder_LastUpdatedDesc, appId, appId, page);
    if (guard.handle == k_UGCQueryHandleInvalid)
    {
        SetError(error, kSteamOperationFailed, "query_create_failed",
            "Steam rejected the published-item query");
        return std::nullopt;
    }
    ugc->SetReturnMetadata(guard.handle, true);
    ugc->SetReturnLongDescription(guard.handle, true);
    ugc->SetReturnAdditionalPreviews(guard.handle, true);
    SteamUGCQueryCompleted_t completed{};
    std::string message;
    if (!WaitForCall(ugc->SendQueryUGCRequest(guard.handle), completed,
            std::chrono::seconds(30), connectionCallbacks_->sessionInvalid,
            [this] { SampleActiveConnection(); }, message))
    {
        SetError(error, kSteamOperationTimedOut, "query_timed_out", message);
        return std::nullopt;
    }
    if (completed.m_eResult != k_EResultOK)
    {
        SetError(error, kSteamOperationFailed, "query_failed",
            ResultName(completed.m_eResult));
        return std::nullopt;
    }
    PublishedPage output;
    output.page = page;
    output.totalResults = completed.m_unTotalMatchingResults;
    output.totalPages = output.totalResults == 0 ? 0 :
        (output.totalResults + 49u) / 50u;
    output.items.reserve(completed.m_unNumResultsReturned);
    for (std::uint32_t index = 0;
         index < completed.m_unNumResultsReturned; ++index)
    {
        SteamUGCDetails_t details{};
        if (!ugc->GetQueryUGCResult(guard.handle, index, &details)) continue;
        PublishedItem item;
        item.publishedFileId = details.m_nPublishedFileId;
        item.ownerSteamId = details.m_ulSteamIDOwner;
        item.creatorAppId = details.m_nCreatorAppID;
        item.consumerAppId = details.m_nConsumerAppID;
        item.createdAt = details.m_rtimeCreated;
        item.updatedAt = details.m_rtimeUpdated;
        item.visibility = static_cast<int>(details.m_eVisibility);
        item.banned = details.m_bBanned;
        item.acceptedForUse = details.m_bAcceptedForUse;
        item.title = details.m_rgchTitle;
        item.description = details.m_rgchDescription;
        item.fileSize = details.m_nFileSize;
        item.score = details.m_flScore;
        item.metadata = QueryText(*ugc, guard.handle, index,
            &ISteamUGC::GetQueryUGCMetadata);
        item.previewUrl = QueryText(*ugc, guard.handle, index,
            &ISteamUGC::GetQueryUGCPreviewURL);
        if (!ReadAdditionalPreviews(*ugc, guard.handle, index, item, error)) return std::nullopt;
        item.subscriptions = QueryStatistic(*ugc, guard.handle, index,
            k_EItemStatistic_NumSubscriptions);
        item.favorites = QueryStatistic(*ugc, guard.handle, index,
            k_EItemStatistic_NumFavorites);
        item.views = QueryStatistic(*ugc, guard.handle, index,
            k_EItemStatistic_NumUniqueWebsiteViews);
        item.comments = QueryStatistic(*ugc, guard.handle, index,
            k_EItemStatistic_NumComments);
        const std::uint32_t tagCount =
            ugc->GetQueryUGCNumTags(guard.handle, index);
        if (tagCount > 0)
        {
            for (std::uint32_t tagIndex = 0; tagIndex < tagCount; ++tagIndex)
            {
                std::array<char, 256> tag{};
                if (ugc->GetQueryUGCTag(guard.handle, index, tagIndex,
                        tag.data(), static_cast<std::uint32_t>(tag.size())))
                    item.tags.emplace_back(tag.data());
            }
        }
        output.items.push_back(std::move(item));
    }
    return output;
#else
    (void)page;
    return std::nullopt;
#endif
}

std::optional<PublishedItem> SteamWorkshopCore::FindItem(std::uint64_t id,
    CoreError& error, WorkshopItemQuery query)
{
    if (!id || !Initialize(error)) return std::nullopt;
#if SNOWDESKTOP_HAS_STEAMWORKS
    if (!RequireLoggedOn(error)) return std::nullopt;
    ISteamUGC* ugc = SteamUGC();
    if (!ugc) { SetError(error, kSteamInitializationFailed, "steam_ugc_unavailable", "ISteamUGC is unavailable"); return std::nullopt; }
    PublishedFileId_t itemId = id; QueryGuard guard; guard.ugc = ugc;
    guard.handle = ugc->CreateQueryUGCDetailsRequest(&itemId, 1);
    if (guard.handle == k_UGCQueryHandleInvalid) { SetError(error, kSteamOperationFailed, "query_failed", "invalid query"); return std::nullopt; }
    ugc->SetReturnMetadata(guard.handle, true);
    if (query == WorkshopItemQuery::Previews)
        ugc->SetReturnAdditionalPreviews(guard.handle, true);
    else
        ugc->SetAllowCachedResponse(guard.handle, 0);
    SteamUGCQueryCompleted_t completed{}; std::string message; SteamUGCDetails_t details{};
    if (!WaitForCall(ugc->SendQueryUGCRequest(guard.handle), completed,
            std::chrono::seconds(30), connectionCallbacks_->sessionInvalid,
            [this] { SampleActiveConnection(); }, message) ||
        completed.m_eResult != k_EResultOK || completed.m_unNumResultsReturned != 1 ||
        !ugc->GetQueryUGCResult(guard.handle, 0, &details) || details.m_eResult != k_EResultOK || details.m_nPublishedFileId != itemId)
    { SetError(error, kSteamOperationFailed, "item_query_failed", message.empty() ? "Requested item is unavailable" : message); return std::nullopt; }
    PublishedItem result; result.publishedFileId = id; result.ownerSteamId = details.m_ulSteamIDOwner;
    result.consumerAppId = details.m_nConsumerAppID; result.creatorAppId = details.m_nCreatorAppID; result.banned = details.m_bBanned;
    result.metadata = QueryText(*ugc, guard.handle, 0, &ISteamUGC::GetQueryUGCMetadata);
    result.previewUrl = QueryText(*ugc, guard.handle, 0, &ISteamUGC::GetQueryUGCPreviewURL);
    if (query == WorkshopItemQuery::Previews)
    {
        if (!ReadAdditionalPreviews(*ugc, guard.handle, 0, result, error)) return std::nullopt;
        return result;
    }
    if (query == WorkshopItemQuery::Identity) return result;
    const auto count = ugc->GetQueryUGCNumTags(guard.handle, 0);
    if (count > kMaxWorkshopTags)
    {
        SetError(error, kSteamOperationFailed, "tag_query_failed", "Too many Workshop tags");
        return std::nullopt;
    }
    for (std::uint32_t index = 0; index < count; ++index)
    {
        std::array<char, kMaxWorkshopTagBytes + 1> tag{};
        if (!ugc->GetQueryUGCTag(guard.handle, 0, index,
                tag.data(), static_cast<std::uint32_t>(tag.size())) || tag.back() != '\0')
        {
            SetError(error, kSteamOperationFailed, "tag_query_failed", "Cannot read all Workshop tags");
            return std::nullopt;
        }
        result.tags.emplace_back(tag.data());
    }
    return result;
#else
    (void)query;
    return std::nullopt;
#endif
}

bool SteamWorkshopCore::UpdatePreviews(const WorkshopPreviewUpdate& request,
    const PublishProgressCallback& progress, CoreError& error)
{
    if (!Initialize(error)) return false;
#if SNOWDESKTOP_HAS_STEAMWORKS
    if (!RequireLoggedOn(error)) return false;
    if (!ValidateManagerPreviewUpdate(request, request.expected,
            SteamUser()->GetSteamID().ConvertToUint64(), kSteamAppId))
    { SetError(error, kInvalidArguments, "invalid_preview_update", "Invalid preview changes or item owner"); return false; }
    WorkshopUploadDirectory staging;
    std::string message;
    if (!PrepareWorkshopStaging(stagingRoot_, message))
    { SetError(error, kSteamOperationFailed, "staging_failed", message); return false; }
    const auto directory = stagingRoot_ / (L"manager-previews-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    if (!std::filesystem::create_directory(directory, ec) || ec)
    { SetError(error, kSteamOperationFailed, "staging_failed", "Cannot stage preview changes"); return false; }
    staging.root = directory;
    WorkshopPreviewUpdate frozen = request;
    const auto freeze = [&](std::filesystem::path& path) {
        if (!ValidateWorkshopUploadFile(path, true, WorkshopContentKind::Widget, error)) return false;
        const auto target = directory / (std::to_wstring(staging.files.size()) + L"-" + path.filename().wstring());
        std::filesystem::copy_file(path, target, std::filesystem::copy_options::none, ec);
        if (ec) { SetError(error, kInvalidArguments, "invalid_preview", "Cannot freeze preview file"); return false; }
        staging.files.push_back(target);
        path = target;
        return ValidateWorkshopUploadFile(path, true, WorkshopContentKind::Widget, error);
    };
    if (frozen.primary && !freeze(*frozen.primary)) return false;
    for (auto& edit : frozen.edits)
        if (!edit.replacement.empty() && !freeze(edit.replacement)) return false;
    for (auto& image : frozen.additions) if (!freeze(image)) return false;
    // Re-query after file preparation; never apply stale indices or another account's draft.
    const auto current = FindItem(request.expected.publishedFileId, error);
    if (!current) return false;
    if (!ValidateManagerPreviewUpdate(request, *current,
            SteamUser()->GetSteamID().ConvertToUint64(), kSteamAppId))
    { SetError(error, kInvalidArguments, "preview_state_changed", "Workshop previews changed; discard changes and refresh before editing again"); return false; }
    auto* ugc = SteamUGC();
    const auto update = ugc->StartItemUpdate(kSteamAppId, current->publishedFileId);
    if (update == k_UGCUpdateHandleInvalid || !ApplyManagerPreviewUpdate(frozen,
            [&](const auto& path) { return ugc->SetItemPreview(update, WideToUtf8(path.wstring()).c_str()); },
            [&](std::uint32_t index, const auto& path) { return ugc->UpdateItemPreviewFile(update, index, WideToUtf8(path.wstring()).c_str()); },
            [&](std::uint32_t index) { return ugc->RemoveItemPreview(update, index); },
            [&](const auto& path) { return ugc->AddItemPreviewFile(update, WideToUtf8(path.wstring()).c_str(), k_EItemPreviewType_Image); }))
    { SetError(error, kSteamOperationFailed, "preview_rejected", "Steam rejected the preview changes"); return false; }
    SubmitItemUpdateResult_t result{};
    const auto call = ugc->SubmitItemUpdate(update, nullptr);
    if (progress) progress({PublishStage::UploadingPreview, current->publishedFileId, 0, 0, 0, true});
    if (!WaitForCall(call, result, std::chrono::minutes(5), connectionCallbacks_->sessionInvalid,
            [this] { SampleActiveConnection(); }, message))
    { SetError(error, kSteamOperationTimedOut, "preview_update_uncertain", "Preview update result is unknown; refresh before retrying: " + message); return false; }
    if (result.m_eResult != k_EResultOK || result.m_bUserNeedsToAcceptWorkshopLegalAgreement)
    { SetError(error, kSteamOperationFailed, "preview_update_failed", result.m_bUserNeedsToAcceptWorkshopLegalAgreement ?
        "Accept the Steam Workshop legal agreement, then refresh the item" : ResultName(result.m_eResult)); return false; }
    return true;
#else
    (void)request;
    (void)progress;
    return false;
#endif
}

std::optional<WorkshopEulaStatus> SteamWorkshopCore::GetEulaStatus(
    CoreError& error)
{
    if (!Initialize(error)) return std::nullopt;
#if SNOWDESKTOP_HAS_STEAMWORKS
    if (!RequireLoggedOn(error)) return std::nullopt;
    ISteamUGC* ugc = SteamUGC();
    if (!ugc)
    {
        SetError(error, kSteamInitializationFailed,
            "steam_ugc_unavailable", "ISteamUGC is unavailable");
        return std::nullopt;
    }
    WorkshopEULAStatus_t result{};
    std::string message;
    if (!WaitForCall(ugc->GetWorkshopEULAStatus(), result,
            std::chrono::seconds(30), connectionCallbacks_->sessionInvalid,
            [this] { SampleActiveConnection(); }, message))
    {
        SetError(error, kSteamOperationTimedOut, "eula_query_failed", message);
        return std::nullopt;
    }
    if (result.m_eResult == k_EResultInvalidParam)
    {
        // GetWorkshopEULAStatus has no caller-supplied parameters. After the
        // App ID has already been validated, InvalidParam means Steam has no
        // app-specific Workshop EULA status available for this application.
        // Publishing callbacks remain authoritative for required agreement
        // actions, so this optional preflight query must not block creators.
        return WorkshopEulaStatus{};
    }
    if (result.m_eResult != k_EResultOK)
    {
        SetError(error, kSteamOperationFailed, "eula_query_failed",
            ResultName(result.m_eResult));
        return std::nullopt;
    }
    return WorkshopEulaStatus{ true, result.m_bAccepted,
        result.m_bNeedsAction, result.m_unVersion, result.m_rtAction };
#else
    return std::nullopt;
#endif
}

bool SteamWorkshopCore::SetSubscribed(std::uint64_t publishedFileId,
    bool subscribed, std::chrono::seconds timeout, CoreError& error,
    std::optional<std::uint32_t> expectedAccountId)
{
    if (publishedFileId == 0)
    {
        SetError(error, kInvalidArguments, "invalid_item",
            "PublishedFileId must be positive");
        return false;
    }
    if (timeout <= std::chrono::seconds::zero())
    {
        SetError(error, kInvalidArguments, "invalid_timeout",
            "timeout must be positive");
        return false;
    }
    if (!Initialize(error)) return false;
#if SNOWDESKTOP_HAS_STEAMWORKS
    if (!RequireLoggedOn(error)) return false;
    ISteamUGC* ugc = SteamUGC();
    if (!ugc)
    {
        SetError(error, kSteamInitializationFailed,
            "steam_ugc_unavailable", "ISteamUGC is unavailable");
        return false;
    }

    std::string message;
    PublishedFileId_t itemId =
        static_cast<PublishedFileId_t>(publishedFileId);
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    auto remaining = [&]()
    {
        const auto value = std::chrono::duration_cast<
            std::chrono::milliseconds>(deadline -
                std::chrono::steady_clock::now());
        return std::max(value, std::chrono::milliseconds::zero());
    };

    QueryGuard guard;
    guard.ugc = ugc;
    guard.handle = ugc->CreateQueryUGCDetailsRequest(&itemId, 1);
    if (guard.handle == k_UGCQueryHandleInvalid)
    {
        SetError(error, kSteamOperationFailed, "item_query_create_failed",
            "Steam rejected the Workshop item identity query");
        return false;
    }
    SteamUGCQueryCompleted_t queryCompleted{};
    if (remaining() == std::chrono::milliseconds::zero() ||
        !WaitForCall(ugc->SendQueryUGCRequest(guard.handle), queryCompleted,
            remaining(), connectionCallbacks_->sessionInvalid,
            [this] { SampleActiveConnection(); }, message))
    {
        SetError(error,
            message == "Steam operation timed out" || message.empty()
                ? kSteamOperationTimedOut : kSteamOperationFailed,
            "item_query_failed", message.empty()
                ? "Steam operation timed out" : message);
        return false;
    }
    SteamUGCDetails_t details{};
    if (queryCompleted.m_eResult != k_EResultOK ||
        queryCompleted.m_unNumResultsReturned != 1 ||
        !ugc->GetQueryUGCResult(guard.handle, 0, &details) ||
        details.m_eResult != k_EResultOK ||
        details.m_nPublishedFileId != itemId)
    {
        SetError(error, kSteamOperationFailed, "item_query_failed",
            queryCompleted.m_eResult == k_EResultOK
                ? "Steam did not return the requested Workshop item"
                : ResultName(queryCompleted.m_eResult));
        return false;
    }
    if (!IsExpectedSteamAppId(details.m_nConsumerAppID))
    {
        SetError(error, kInvalidArguments, "item_app_id_mismatch",
            "Workshop item does not belong to SnowDesktop");
        return false;
    }

    EResult resultCode = k_EResultFail;
    PublishedFileId_t resultItemId = 0;
    bool completed = false;
    if (subscribed)
    {
        RemoteStorageSubscribePublishedFileResult_t result{};
        completed = remaining() != std::chrono::milliseconds::zero() &&
            WaitForCall(ugc->SubscribeItem(itemId), result,
                remaining(), connectionCallbacks_->sessionInvalid,
                [this] { SampleActiveConnection(); }, message);
        resultCode = result.m_eResult;
        resultItemId = result.m_nPublishedFileId;
    }
    else
    {
        if (expectedAccountId)
        {
            auto* user = SteamUser();
            if (connectionCallbacks_->sessionInvalid || !user ||
                !user->BLoggedOn() || user->GetSteamID().GetAccountID() != *expectedAccountId)
            {
                SetError(error, kSteamOperationFailed, "steam_account_changed",
                    "The current Steam account changed before unsubscribe");
                return false;
            }
            // A subscription can be disabled locally and absent from the
            // default subscribed state. Include it in the membership check.
            const auto state = ugc->GetItemState(itemId);
            if (!(state & (k_EItemStateSubscribed | k_EItemStateDisabledLocally)))
            {
                SetError(error, kSteamOperationFailed, "item_not_subscribed_for_account",
                    "The current Steam account is not subscribed to this item");
                return false;
            }
        }
        RemoteStorageUnsubscribePublishedFileResult_t result{};
        completed = remaining() != std::chrono::milliseconds::zero() &&
            WaitForCall(ugc->UnsubscribeItem(itemId), result,
                remaining(), connectionCallbacks_->sessionInvalid,
                [this] { SampleActiveConnection(); }, message);
        resultCode = result.m_eResult;
        resultItemId = result.m_nPublishedFileId;
    }
    const char* operation = subscribed ? "subscribe" : "unsubscribe";
    if (!completed)
    {
        if (message.empty()) message = "Steam operation timed out";
        SetError(error,
            message == "Steam operation timed out" ?
                kSteamOperationTimedOut : kSteamOperationFailed,
            std::string(operation) + "_failed", message);
        return false;
    }
    if (resultCode != k_EResultOK)
    {
        SetError(error, kSteamOperationFailed,
            std::string(operation) + "_failed", ResultName(resultCode));
        return false;
    }
    if (resultItemId != itemId)
    {
        SetError(error, kSteamOperationFailed,
            std::string(operation) + "_failed",
            "Steam returned a result for a different Workshop item");
        return false;
    }
    return true;
#else
    (void)subscribed;
    (void)timeout;
    (void)expectedAccountId;
    return false;
#endif
}

std::optional<PublishResult> SteamWorkshopCore::Publish(
    const PublishRequest& request, const PublishProgressCallback& progress,
    CoreError& error)
{
    if (request.updateContent &&
        !ValidateWorkshopUploadFile(request.package, false, request.contentKind, error))
        return std::nullopt;
    if (request.preview && !ValidateWorkshopUploadFile(*request.preview, true, request.contentKind, error))
        return std::nullopt;
    const bool creating = !request.publishedFileId.has_value();
    PublishLifecycle lifecycle;
    lifecycle.Begin(creating);
    if (creating && !request.updateContent)
    {
        SetError(error, kInvalidArguments, "content_required",
            "creating a Workshop item requires component content");
        return std::nullopt;
    }
    if (creating && request.title.empty())
    {
        SetError(error, kInvalidArguments, "title_required",
            "creating a Workshop item requires an initial title");
        return std::nullopt;
    }
    if (creating && !request.preview)
    {
        SetError(error, kInvalidArguments, "preview_required",
            "creating a Workshop item requires a primary preview");
        return std::nullopt;
    }
    if (request.title.size() >= 129 ||
        (request.description && request.description->size() >= 8000) ||
        (request.metadata && request.metadata->size() >= 5000))
    {
        SetError(error, kInvalidArguments, "metadata_too_large",
            "title, description, or metadata exceeds Steam Workshop limits");
        return std::nullopt;
    }
    if (progress) progress(PublishProgress{ PublishStage::Preparing });
    if (!Initialize(error)) return std::nullopt;
#if SNOWDESKTOP_HAS_STEAMWORKS
    if (!RequireLoggedOn(error)) return std::nullopt;
    std::error_code ec;
    UploadDirectory upload;
    UploadDirectory themePreview;
    std::filesystem::path previewPath = request.preview.value_or(std::filesystem::path{});
    std::vector<std::filesystem::path> additionalPreviews;
    if (request.updateContent)
    {
        std::filesystem::create_directories(stagingRoot_, ec);
        const DWORD stagingAttributes =
            GetFileAttributesW(stagingRoot_.c_str());
        if (ec || stagingRoot_.empty() ||
            stagingAttributes == INVALID_FILE_ATTRIBUTES ||
            (stagingAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
            (stagingAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        {
            SetError(error, kSteamOperationFailed, "staging_failed",
                "cannot prepare the data Workshop upload directory");
            return std::nullopt;
        }
        upload.root = stagingRoot_ /
            (L"upload-" + std::to_wstring(GetCurrentProcessId()) +
             L"-" + std::to_wstring(std::chrono::steady_clock::now()
                 .time_since_epoch().count()));
        std::filesystem::create_directory(upload.root, ec);
        if (ec)
        {
            SetError(error, kSteamOperationFailed, "staging_failed",
                "cannot create the temporary Workshop upload directory");
            return std::nullopt;
        }
        const auto stagedPackage = upload.root / (request.contentKind == WorkshopContentKind::Theme ? L"package.snowtheme" : request.contentKind == WorkshopContentKind::IconPack ? L"package.snowicons" : L"package.snowwidget");
        upload.files.push_back(stagedPackage);
        std::filesystem::copy_file(request.package, stagedPackage,
            std::filesystem::copy_options::none, ec);
        if (ec)
        {
            SetError(error, kSteamOperationFailed, "staging_failed",
                "cannot stage package.snowwidget");
            return std::nullopt;
        }
    }
    if (request.contentKind == WorkshopContentKind::Widget &&
        (request.validateStagedArtifacts || request.syncAdditionalPreviews))
    {
        if (!request.validateStagedArtifacts ||
            (request.syncAdditionalPreviews && (!request.validateStagedPreviews ||
                request.additionalPreviews.size() > 7 || request.expectedPackageId.empty() ||
                request.managedPreviewPrefix != ComponentGalleryPrefix(request.expectedPackageId))))
        { SetError(error, kInvalidArguments, "stalePreparation", "Missing component preview validation"); return std::nullopt; }
        std::filesystem::create_directories(stagingRoot_, ec);
        const DWORD attributes = GetFileAttributesW(stagingRoot_.c_str());
        if (ec || attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        { SetError(error, kInvalidArguments, "staging_failed", "Component preview staging is unavailable"); return std::nullopt; }
        themePreview.root = stagingRoot_ / (L"widget-previews-" + std::to_wstring(GetCurrentProcessId()) +
            L"-" + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()));
        if (!std::filesystem::create_directory(themePreview.root, ec) || ec)
        { SetError(error, kInvalidArguments, "staging_failed", "Cannot stage component previews"); return std::nullopt; }
        if (request.preview)
        {
            previewPath = themePreview.root / request.preview->filename();
            themePreview.files.push_back(previewPath);
            std::filesystem::copy_file(*request.preview, previewPath, std::filesystem::copy_options::none, ec);
            if (ec) { SetError(error, kInvalidArguments, "stalePreparation", "Cannot freeze component cover"); return std::nullopt; }
        }
        for (const auto& image : request.additionalPreviews)
        {
            if (!request.syncAdditionalPreviews || !ComponentManagedGalleryFilename(
                    WideToUtf8(image.filename().wstring()), request.managedPreviewPrefix))
            { SetError(error, kInvalidArguments, "stalePreparation", "Invalid component gallery name"); return std::nullopt; }
            const auto staged = themePreview.root / image.filename();
            themePreview.files.push_back(staged);
            std::filesystem::copy_file(image, staged, std::filesystem::copy_options::none, ec);
            if (ec) { SetError(error, kInvalidArguments, "stalePreparation", "Cannot freeze component gallery"); return std::nullopt; }
            additionalPreviews.push_back(staged);
        }
        const auto stagedPackage = request.updateContent ?
            upload.root / L"package.snowwidget" : std::filesystem::path{};
        if (!request.validateStagedArtifacts(stagedPackage, previewPath) ||
            (request.syncAdditionalPreviews && !request.validateStagedPreviews(additionalPreviews)))
        { SetError(error, kInvalidArguments, "stalePreparation", "Component package or preview images changed before upload"); return std::nullopt; }
    }
    if (request.contentKind == WorkshopContentKind::Theme)
    {
        themePreview.root = upload.root; themePreview.root += L"-preview";
        if (!request.preview || !request.validateStagedArtifacts || !std::filesystem::create_directory(themePreview.root, ec) || ec)
        { SetError(error, kInvalidArguments, "stalePreparation", "Cannot freeze theme artifacts"); return std::nullopt; }
        previewPath = themePreview.root / L"cover.png";
        themePreview.files.push_back(previewPath);
        std::filesystem::copy_file(*request.preview, previewPath, std::filesystem::copy_options::none, ec);
        if (ec || !request.validateStagedArtifacts(upload.root / L"package.snowtheme", previewPath))
        { SetError(error, kInvalidArguments, "stalePreparation", "Theme artifacts changed before upload"); return std::nullopt; }
        if (request.additionalPreviews.empty() || request.additionalPreviews.size() > 7 || !request.validateStagedPreviews)
        { SetError(error, kInvalidArguments, "stalePreparation", "Missing theme gallery"); return std::nullopt; }
        for (const auto& image : request.additionalPreviews)
        {
            if (!themes::preview::ManagedGalleryFilename(WideToUtf8(image.filename().wstring()), request.managedPreviewPrefix))
            { SetError(error, kInvalidArguments, "stalePreparation", "Invalid theme gallery name"); return std::nullopt; }
            const auto staged = themePreview.root / image.filename();
            themePreview.files.push_back(staged);
            std::filesystem::copy_file(image, staged, std::filesystem::copy_options::none, ec);
            if (ec) { SetError(error, kInvalidArguments, "stalePreparation", "Cannot freeze theme gallery"); return std::nullopt; }
            additionalPreviews.push_back(staged);
        }
        if (!request.validateStagedPreviews(additionalPreviews))
        { SetError(error, kInvalidArguments, "stalePreparation", "Theme gallery changed before upload"); return std::nullopt; }
    }
    if(request.contentKind==WorkshopContentKind::IconPack)
    {
        themePreview.root=upload.root;themePreview.root+=L"-preview";
        if(!request.preview||!request.validateStagedArtifacts||!std::filesystem::create_directory(themePreview.root,ec)||ec)
        {SetError(error,kInvalidArguments,"stalePreparation","Cannot freeze icon pack artifacts");return std::nullopt;}
        previewPath=themePreview.root/L"cover.png";themePreview.files.push_back(previewPath);
        std::filesystem::copy_file(*request.preview,previewPath,std::filesystem::copy_options::none,ec);
        if(ec||!request.validateStagedArtifacts(upload.root/L"package.snowicons",previewPath))
        {SetError(error,kInvalidArguments,"stalePreparation","Icon pack artifacts changed");return std::nullopt;}
    }
    ISteamUGC* ugc = SteamUGC();
    ISteamUtils* utils = SteamUtils();
    if (!ugc || !utils)
    {
        SetError(error, kSteamInitializationFailed,
            "steam_ugc_unavailable", "Steam UGC interfaces are unavailable");
        return std::nullopt;
    }
    const AppId_t appId = static_cast<AppId_t>(kSteamAppId);
    PublishedFileId_t itemId = request.publishedFileId.value_or(0);
    bool needsAgreement = false;
    std::string message;
    if (creating)
    {
        if (request.prepareCreateItem && !request.prepareCreateItem())
        {
            SetError(error, kSteamOperationFailed, "writeFailed",
                "cannot persist the Workshop creation journal");
            return std::nullopt;
        }
        CreateItemResult_t created{};
        if (!WaitForCall(ugc->CreateItem(appId, k_EWorkshopFileTypeCommunity),
                created, std::chrono::seconds(60), connectionCallbacks_->sessionInvalid,
                [this] { SampleActiveConnection(); }, message))
        {
            SetError(error, kSteamOperationFailed, "create_item_failed", message);
            return std::nullopt;
        }
        if (created.m_eResult != k_EResultOK)
        {
            SetError(error, kSteamOperationFailed, "create_item_failed",
                ResultName(created.m_eResult));
            return std::nullopt;
        }
        itemId = created.m_nPublishedFileId;
        lifecycle.ItemCreated(static_cast<std::uint64_t>(itemId));
        if (request.persistCreatedItem && !request.persistCreatedItem(static_cast<std::uint64_t>(itemId)))
        {
            SetError(error, kSteamOperationFailed, "created_item_persistence_failed",
                "The created Workshop ID " + std::to_string(itemId) + " could not be saved; upload was stopped");
            return std::nullopt;
        }
        needsAgreement = created.m_bUserNeedsToAcceptWorkshopLegalAgreement;
        if (progress)
            progress(PublishProgress{ PublishStage::Created,
                static_cast<std::uint64_t>(itemId) });
    }
    else lifecycle.BindExisting(static_cast<std::uint64_t>(itemId));
    if (request.contentKind != WorkshopContentKind::Widget && needsAgreement)
        return PublishResult{creating, static_cast<std::uint64_t>(itemId), true, CommunityItemUrl(itemId)};
    std::vector<std::string> previousPreviews;
    if (!creating && request.contentKind == WorkshopContentKind::Widget && !request.expectedPackageId.empty())
    {
        const auto item = FindItem(itemId, error, request.expectedOwnerSteamId ?
            WorkshopItemQuery::Identity : WorkshopItemQuery::Previews);
        WorkshopProject project; project.packageId = request.expectedPackageId;
        std::string detail;
        if (!item && request.expectedOwnerSteamId) return std::nullopt;
        if (!item || item->banned || !CanBindWorkshopItem(project, item->metadata, item->ownerSteamId,
            SteamUser()->GetSteamID().ConvertToUint64(), item->consumerAppId, appId, detail))
        { SetError(error, kInvalidArguments, "project_item_mismatch", detail.empty() ? "Workshop item identity changed before upload" : detail); return std::nullopt; }
        if (request.syncAdditionalPreviews) previousPreviews = item->additionalPreviewFilenames;
    }
    if (!creating && (request.contentKind == WorkshopContentKind::Theme || request.contentKind == WorkshopContentKind::IconPack))
    {
        const auto item = FindItem(itemId, error);
        if (!item || item->ownerSteamId != SteamUser()->GetSteamID().ConvertToUint64() || item->consumerAppId != appId || item->banned)
        { SetError(error, kSteamOperationFailed, "authorMismatch", "Theme gallery owner changed"); return std::nullopt; }
        if(request.contentKind==WorkshopContentKind::Theme)previousPreviews = item->additionalPreviewFilenames;
    }
    if (request.expectedOwnerSteamId &&
        SteamUser()->GetSteamID().ConvertToUint64() != *request.expectedOwnerSteamId)
    {
        SetError(error, kSteamOperationFailed, "authorMismatch", "The active Steam account changed");
        return std::nullopt;
    }
    const UGCUpdateHandle_t update = ugc->StartItemUpdate(appId, itemId);
    if (update == k_UGCUpdateHandleInvalid)
    {
        SetError(error, kSteamOperationFailed, "update_start_failed",
            "Steam returned an invalid Workshop update handle");
        return std::nullopt;
    }
    if (request.updateContent)
    {
        const std::string contentPath = WideToUtf8(upload.root.wstring());
        if (!ugc->SetItemContent(update, contentPath.c_str()))
        {
            SetError(error, kSteamOperationFailed, "content_rejected",
                "Steam rejected the Workshop content directory");
            return std::nullopt;
        }
    }
    if (request.preview)
    {
        const std::string path = WideToUtf8(previewPath.wstring());
        if (!ugc->SetItemPreview(update, path.c_str()))
        {
            SetError(error, kSteamOperationFailed, "preview_rejected",
                "Steam rejected the Workshop preview file");
            return std::nullopt;
        }
    }
    for (std::size_t index = previousPreviews.size(); index > 0; --index)
        if ((request.contentKind == WorkshopContentKind::Widget ?
                ComponentManagedGalleryFilename(previousPreviews[index - 1], request.managedPreviewPrefix) :
                themes::preview::ReplaceableGalleryFilename(previousPreviews[index - 1],
                    request.managedPreviewPrefix, request.previousManagedPreviewPrefix)) &&
            !ugc->RemoveItemPreview(update, static_cast<uint32>(index - 1)))
        { SetError(error, kSteamOperationFailed, "preview_rejected", "Cannot replace generated preview gallery"); return std::nullopt; }
    for (const auto& image : additionalPreviews)
        if (!ugc->AddItemPreviewFile(update, WideToUtf8(image.wstring()).c_str(), k_EItemPreviewType_Image))
        { SetError(error, kSteamOperationFailed, "preview_rejected", "Steam rejected a gallery image"); return std::nullopt; }
    if (request.language && !ugc->SetItemUpdateLanguage(update,
            request.language->c_str()))
    {
        SetError(error, kSteamOperationFailed, "language_rejected",
            "Steam rejected the Workshop language");
        return std::nullopt;
    }
    if (!request.title.empty() &&
        !ugc->SetItemTitle(update, request.title.c_str()))
    {
        SetError(error, kSteamOperationFailed, "title_rejected",
            "Steam rejected the Workshop title");
        return std::nullopt;
    }
    if (request.description && !ugc->SetItemDescription(update,
            request.description->c_str()))
    {
        SetError(error, kSteamOperationFailed, "description_rejected",
            "Steam rejected the Workshop description");
        return std::nullopt;
    }
    if (request.metadata && !ugc->SetItemMetadata(update,
            request.metadata->c_str()))
    {
        SetError(error, kSteamOperationFailed, "metadata_rejected",
            "Steam rejected the Workshop metadata");
        return std::nullopt;
    }
    const auto visibility = ResolveWorkshopVisibility(creating, request.visibility);
    if (visibility && !ugc->SetItemVisibility(update,
            static_cast<ERemoteStoragePublishedFileVisibility>(
                *visibility)))
    {
        SetError(error, kSteamOperationFailed, "visibility_rejected",
            "Steam rejected the Workshop visibility");
        return std::nullopt;
    }
    if (request.tags)
    {
        if (request.tags->size() > kMaxWorkshopTags)
        {
            SetError(error, kInvalidArguments, "invalid_tags",
                "at most 100 Workshop tags are allowed");
            return std::nullopt;
        }
        for (const auto& tag : *request.tags)
        {
            if (tag.empty() || tag.size() > kMaxWorkshopTagBytes)
            {
                SetError(error, kInvalidArguments, "invalid_tags",
                    "Workshop tags must contain 1 to 255 UTF-8 bytes");
                return std::nullopt;
            }
        }
        std::vector<const char*> pointers;
        for (const auto& tag : *request.tags) pointers.push_back(tag.c_str());
        SteamParamStringArray_t values{ pointers.data(),
            static_cast<std::int32_t>(pointers.size()) };
        if (!ugc->SetItemTags(update, &values))
        {
            SetError(error, kSteamOperationFailed, "tags_rejected",
                "Steam rejected the Workshop tags");
            return std::nullopt;
        }
    }
    SubmitItemUpdateResult_t submitted{};
    auto nextProgress = std::chrono::steady_clock::now();
    const auto call = ugc->SubmitItemUpdate(update,
        request.changeNote.empty() ? nullptr : request.changeNote.c_str());
    lifecycle.SubmitStarted();
    if (progress)
        progress(PublishProgress{ PublishStage::Preparing,
            static_cast<std::uint64_t>(itemId), 0, 0, 0, true });
    const bool completed = WaitForCall(call, submitted, request.timeout,
        connectionCallbacks_->sessionInvalid, [&]
    {
        SampleActiveConnection();
        if (!progress || std::chrono::steady_clock::now() < nextProgress) return;
        std::uint64_t processed = 0;
        std::uint64_t total = 0;
        const EItemUpdateStatus status = ugc->GetItemUpdateProgress(
            update, &processed, &total);
        PublishStage stage = PublishStage::Preparing;
        if (status == k_EItemUpdateStatusPreparingConfig)
            stage = PublishStage::PreparingConfig;
        else if (status == k_EItemUpdateStatusPreparingContent)
            stage = PublishStage::PreparingContent;
        else if (status == k_EItemUpdateStatusUploadingContent)
            stage = PublishStage::UploadingContent;
        else if (status == k_EItemUpdateStatusUploadingPreviewFile)
            stage = PublishStage::UploadingPreview;
        else if (status == k_EItemUpdateStatusCommittingChanges)
            stage = PublishStage::CommittingChanges;
        progress(PublishProgress{ stage, static_cast<std::uint64_t>(itemId),
            processed, total, static_cast<int>(status), true });
        nextProgress = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(250);
    }, message);
    if (!completed)
    {
        SetError(error, kSteamOperationTimedOut, "publish_timed_out", message);
        return std::nullopt;
    }
    if (submitted.m_eResult != k_EResultOK)
    {
        SetError(error, kSteamOperationFailed, "publish_failed",
            ResultName(submitted.m_eResult));
        return std::nullopt;
    }
    needsAgreement = needsAgreement ||
        submitted.m_bUserNeedsToAcceptWorkshopLegalAgreement;
    PublishResult result;
    result.created = creating;
    result.publishedFileId = itemId;
    result.needsLegalAgreement = needsAgreement;
    result.communityUrl = CommunityItemUrl(itemId);
    lifecycle.Succeed();
    if (progress)
        progress(PublishProgress{ PublishStage::Completed,
            result.publishedFileId, 0, 0, 0, true });
    return result;
#else
    (void)progress;
    return std::nullopt;
#endif
}

std::string PublishStageName(PublishStage stage)
{
    switch (stage)
    {
    case PublishStage::Preparing: return "preparing";
    case PublishStage::PreparingConfig: return "preparing";
    case PublishStage::PreparingContent: return "preparing";
    case PublishStage::Created: return "created";
    case PublishStage::UploadingContent: return "uploading-content";
    case PublishStage::UploadingPreview: return "uploading-preview";
    case PublishStage::CommittingChanges: return "committing-changes";
    case PublishStage::Completed: return "completed";
    }
    return "unknown";
}

std::string CommunityItemUrl(std::uint64_t publishedFileId)
{
    return "https://steamcommunity.com/sharedfiles/filedetails/?id=" +
        std::to_string(publishedFileId);
}

}
