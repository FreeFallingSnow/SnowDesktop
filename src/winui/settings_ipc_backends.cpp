#include "settings/settings_snapshot.h"
#include "settings/settings_controller_interface.h"
#include "settings_ipc_backends.h"
#include "settings/settings_ipc_typed.h"
#include <thread>
#include "settings_ipc_values.h"
#include "settings/settings_ipc_services.h"
#include "settings/icon_library_ipc_paging.h"
#include "common/l10n.h"
#include "widget/runtime/widget_engine.h"

#include <shellapi.h>
#include <tuple>
#include <unordered_map>

namespace snowdesktop::settings_ipc
{
using namespace winui;
namespace
{
using Path = std::optional<std::filesystem::path>;
using Token = std::uint64_t;
using WidgetSettingsStatusReply = std::tuple<std::wstring,
    widget_runtime::WidgetHostStateKind, widget_runtime::PackageImageQuota>;

template<class T> class Completions
{
public:
    Token Add(std::function<void(T)> completion)
    {
        if (callbacks_.size() >= 32) throw ProtocolError("too many pending settings dialogs");
        callbacks_.emplace(++next_, std::move(completion));
        return next_;
    }
    void Complete(Token token, T result)
    {
        auto found = callbacks_.find(token);
        if (found == callbacks_.end()) return;
        auto callback = std::move(found->second);
        callbacks_.erase(found);
        if (callback) callback(std::move(result));
    }
    void Cancel()
    {
        auto callbacks = std::move(callbacks_);
        callbacks_.clear();
        for (auto& [token, callback] : callbacks)
        {
            (void)token;
            try { if (callback) callback(T{}); } catch (...) {}
        }
    }
private:
    Token next_ = 0;
    std::unordered_map<Token, std::function<void(T)>> callbacks_;
};

struct WidgetProxyState
{
    WidgetsPageBackendOptions options;
    std::shared_ptr<const WidgetsPageSnapshot> snapshot;
    bool active = false;
    bool closed = false;
    Token generation = 0;
};

class WidgetsProxy final : public IWidgetsPageBackend
{
public:
    WidgetsProxy(Channel& channel, WidgetsPageBackendOptions options)
        : channel_(channel), state_(std::make_shared<WidgetProxyState>())
    {
        state_->options = std::move(options);
        std::weak_ptr<WidgetProxyState> weak = state_;
        TypedChannel{channel_}.Bind<void, std::shared_ptr<const WidgetsPageSnapshot>>("widgets.changed",
            [weak](auto snapshot) {
                auto state = weak.lock();
                if (!state || state->closed || !snapshot) return;
                if (state->snapshot && state->snapshot->generation == snapshot->generation &&
                    state->snapshot->revision > snapshot->revision) return;
                state->snapshot = snapshot;
                if (state->options.snapshotChanged) state->options.snapshotChanged(std::move(snapshot));
            });
        TypedChannel{channel_}.Bind<void, Token, Token>("widgets.pick", [weak, &channel](Token id, Token generation) {
            const auto state = weak.lock();
            if (!state || state->closed || !state->options.pickPackage)
            { TypedChannel{channel}.Notify("widgets.picked", id, Path{}); return; }
            state->options.pickPackage(generation, [weak, &channel, id](Path selected) {
                if (auto live = weak.lock(); live && !live->closed && channel.Connected())
                    TypedChannel{channel}.Notify("widgets.picked", id, selected);
            });
        });
        TypedChannel{channel_}.Bind<void, Token, Token, std::filesystem::path, std::string, std::string>("widgets.export",
            [weak, &channel](Token id, Token generation, std::filesystem::path projectRoot,
                std::string packageId, std::string version) {
                const auto state = weak.lock();
                if (!state || state->closed || !state->options.exportDevelopmentPackage)
                { TypedChannel{channel}.Notify("widgets.exported", id, std::optional<WidgetsPageHostOperationResult>{}); return; }
                state->options.exportDevelopmentPackage(generation, std::move(projectRoot),
                    std::move(packageId), std::move(version),
                    [weak, &channel, id](std::optional<WidgetsPageHostOperationResult> result) {
                        if (auto live = weak.lock(); live && !live->closed && channel.Connected())
                            TypedChannel{channel}.Notify("widgets.exported", id, result);
                    });
            });
        TypedChannel{channel_}.Bind<void, Token, Token, WidgetInstallConfirmationRequest>("widgets.confirm",
            [weak, &channel](Token id, Token generation, WidgetInstallConfirmationRequest request) {
                const auto state = weak.lock();
                if (!state || state->closed || !state->options.confirmInstall)
                { TypedChannel{channel}.Notify("widgets.confirmed", id, false); return; }
                state->options.confirmInstall(generation, std::move(request), [weak, &channel, id](bool answer) {
                    if (auto live = weak.lock(); live && !live->closed && channel.Connected())
                        TypedChannel{channel}.Notify("widgets.confirmed", id, answer);
                });
            });
        TypedChannel{channel_}.Call<void>("widgets.create");
    }
    ~WidgetsProxy() override { Close(); }
    void SetSnapshotChangedCallback(WidgetsPageBackendOptions::SnapshotChangedCallback callback) override
    { state_->options.snapshotChanged = std::move(callback); }
    bool Activate(Token generation, bool discoverSources) override
    {
        state_->generation = generation;
        state_->active = true;
        try { state_->active = TypedChannel{channel_}.Call<bool>("widgets.Activate", generation, discoverSources); }
        catch (...) { state_->active = false; }
        return state_->active;
    }
    void Deactivate() noexcept override
    {
        state_->active = false;
        try { TypedChannel{channel_}.Call<void>("widgets.Deactivate"); } catch (...) {}
    }
    bool Refresh() override
    {
        try { return TypedChannel{channel_}.Call<bool>("widgets.Refresh"); } catch (...) { return false; }
    }
    bool Invoke(Token generation, WidgetsPageRequest request) override
    {
        try { return TypedChannel{channel_}.Call<bool>("widgets.Invoke", generation, request); } catch (...) { return false; }
    }
    std::shared_ptr<const WidgetsPageSnapshot> Snapshot() const noexcept override { return state_->snapshot; }
    Token Generation() const noexcept override { return state_->generation; }
    bool IsGenerationCurrent(Token generation) const noexcept override
    { return !state_->closed && state_->active && generation == state_->generation; }
    void Close() noexcept override
    {
        if (state_->closed) return;
        state_->closed = true;
        try { TypedChannel{channel_}.Call<void>("widgets.Close"); } catch (...) {}
        state_->snapshot.reset();
        state_->options = {};
    }
private:
    Channel& channel_;
    std::shared_ptr<WidgetProxyState> state_;
};

struct BackupProxyState
{
    BackupDataPageBackendOptions options;
    IBackupDataPageBackend::SnapshotChangedCallback changed;
    BackupDataPageSnapshot snapshot;
    Completions<bool> confirmations;
    Completions<Path> pickers;
    bool closed = false;
};

class BackupProxy final : public IBackupDataPageBackend
{
public:
    BackupProxy(Channel& channel, BackupDataPageBackendOptions options)
        : channel_(channel), state_(std::make_shared<BackupProxyState>())
    {
        state_->options = std::move(options);
        std::weak_ptr<BackupProxyState> weak = state_;
        TypedChannel{channel_}.Bind<void, BackupDataPageSnapshot>("backup.changed", [weak](BackupDataPageSnapshot snapshot) {
            const auto state = weak.lock();
            if (!state || state->closed) return;
            if (snapshot.generation == state->snapshot.generation &&
                snapshot.revision < state->snapshot.revision) return;
            state->snapshot = std::move(snapshot);
            if (state->changed) state->changed(state->snapshot);
        });
        TypedChannel{channel_}.Bind<void, Token, bool>("backup.confirmed", [weak](Token id, bool answer) {
            if (auto state = weak.lock(); state && !state->closed) state->confirmations.Complete(id, answer);
        });
        TypedChannel{channel_}.Bind<void, Token, Path>("backup.picked", [weak](Token id, Path selected) {
            if (auto state = weak.lock(); state && !state->closed) state->pickers.Complete(id, std::move(selected));
        });
        TypedChannel{channel_}.Bind<void, Token, BackupDataConfirmationRequest>("backup.dialog",
            [weak, &channel](Token id, BackupDataConfirmationRequest request) {
                const auto state = weak.lock();
                if (!state || state->closed || !state->options.confirm)
                { TypedChannel{channel}.Notify("backup.dialog.result", id, false); return; }
                state->options.confirm(state->options.ownerWindow(), std::move(request),
                    [weak, &channel, id](bool answer) {
                        if (auto live = weak.lock(); live && !live->closed && channel.Connected())
                            TypedChannel{channel}.Notify("backup.dialog.result", id, answer);
                    });
            });
        TypedChannel{channel_}.Bind<void, Token, BackupDataPickerRequest>("backup.picker",
            [weak, &channel](Token id, BackupDataPickerRequest request) {
                const auto state = weak.lock();
                if (!state || state->closed || !state->options.pickPath)
                { TypedChannel{channel}.Notify("backup.picker.result", id, Path{}); return; }
                state->options.pickPath(state->options.ownerWindow(), std::move(request),
                    [weak, &channel, id](Path selected) {
                        if (auto live = weak.lock(); live && !live->closed && channel.Connected())
                            TypedChannel{channel}.Notify("backup.picker.result", id, selected);
                    });
            });
        TypedChannel{channel_}.Call<void>("backup.create");
    }
    ~BackupProxy() override { Close(); }
    BackupDataPageActions Actions() override
    {
        BackupDataPageActions actions;
        std::weak_ptr<BackupProxyState> weak = state_;
        auto* channel = &channel_;
        actions.invoke = [weak, channel](Token generation, Token revision, BackupDataActionRequest request) {
            if (auto state = weak.lock(); state && !state->closed)
                TypedChannel{*channel}.Notify("backup.invoke", generation, revision, request);
        };
        actions.cancel = [weak, channel](Token generation, Token revision, Token id) {
            if (auto state = weak.lock(); state && !state->closed)
                TypedChannel{*channel}.Notify("backup.cancel", generation, revision, id);
        };
        actions.confirm = [weak, channel](Token generation, Token revision,
            BackupDataConfirmationRequest request, auto done) {
            if (auto state = weak.lock(); state && !state->closed)
            {
                const auto id = state->confirmations.Add(std::move(done));
                TypedChannel{*channel}.Notify("backup.confirm", id, generation, revision, request);
            }
            else if (done) done(false);
        };
        actions.pickPath = [weak, channel](Token generation, Token revision,
            BackupDataPickerRequest request, auto done) {
            if (auto state = weak.lock(); state && !state->closed)
            {
                const auto id = state->pickers.Add(std::move(done));
                TypedChannel{*channel}.Notify("backup.pick", id, generation, revision, request);
            }
            else if (done) done(std::nullopt);
        };
        return actions;
    }
    void SetSnapshotChangedCallback(SnapshotChangedCallback callback) override
    {
        state_->changed = std::move(callback);
        if (state_->changed) state_->changed(state_->snapshot);
    }
    BackupDataPageSnapshot CurrentSnapshot() const override { return state_->snapshot; }
    void Activate(Token generation) override
    { try { TypedChannel{channel_}.Call<void>("backup.Activate", generation); } catch (...) {} }
    void Deactivate() noexcept override
    { try { TypedChannel{channel_}.Call<void>("backup.Deactivate"); } catch (...) {} }
    void Refresh() override
    { try { TypedChannel{channel_}.Call<void>("backup.Refresh"); } catch (...) {} }
    void Close() noexcept override
    {
        if (state_->closed) return;
        state_->closed = true;
        // This acknowledgement must precede controller.CloseSession: a backup
        // may already have committed external replacement while we were open.
        try { TypedChannel{channel_}.Call<void>("backup.Close"); } catch (...) {}
        state_->confirmations.Cancel();
        state_->pickers.Cancel();
        state_->snapshot = {};
        state_->options = {};
        state_->changed = {};
    }
private:
    Channel& channel_;
    std::shared_ptr<BackupProxyState> state_;
};
}

struct BackendServer::Impl
{
    Channel& channel;
    ISettingsController& controller;
    WidgetEngine* engine;
    SettingsWindowHostOptions options;
    std::unique_ptr<WidgetsPageBackend> widgets;
    std::unique_ptr<BackupDataPageBackend> backup;
    Completions<bool> confirmations;
    Completions<Path> pickers;
    Completions<std::optional<WidgetsPageHostOperationResult>> exports;

    template<class... A> void Notify(const char* name, const A&... args) noexcept
    { try { if (channel.Connected()) TypedChannel{channel}.Notify(name, args...); } catch (...) {} }

    Impl(Channel& channelValue, ISettingsController& controllerValue,
        WidgetEngine* engineValue, SettingsWindowHostOptions configured)
        : channel(channelValue), controller(controllerValue), engine(engineValue), options(std::move(configured))
    {
        BindContextMenuInspection(channel, {options.contextMenu, options.contextMenuClosed});
#define SD_OPTION(Name, Return) \
        TypedChannel{channel}.Bind<Return>("options." #Name, [this] { return options.Name ? options.Name() : Return{}; });
        SD_OPTION(searchInput, SettingsSearchIndexInput)
        SD_OPTION(startupConflict, GeneralStartupConflict)
        SD_OPTION(windowSupportStatus, window_support::SupportStatus)
        TypedChannel{channel}.Bind<ThermalProbeResult, bool, bool>("options.thermalReadings", [this](bool start, bool changed) {
            return options.thermalReadings ? options.thermalReadings(start, changed) : ThermalProbeResult{};
        });
        SD_OPTION(appliedFont, app_fonts::Selection)
        SD_OPTION(advancedFeatureStatus, GeneralAdvancedFeatureStatus)
        SD_OPTION(diagnosticLogPath, std::wstring)
        SD_OPTION(debugVisible, bool)
#undef SD_OPTION
        using Languages = std::vector<std::pair<std::string, std::wstring>>;
        TypedChannel{channel}.Bind<Languages>("options.languageCatalog", [this] {
            return options.languageCatalog ? options.languageCatalog() : Languages{};
        });
        TypedChannel{channel}.Bind<std::string>("options.locale", [this] {
            return options.widgetsPage.locale ? options.widgetsPage.locale() : std::string("en-US");
        });
        TypedChannel{channel}.Bind<std::wstring>("options.title", [this] { return options.windowTitle; });
        TypedChannel{channel}.Bind<bool>("options.workshopAvailable", [this] {
            const auto& widgets = options.widgetsPage;
            return widgets.workshopAvailable && widgets.workshopAvailable() && widgets.openWorkshop;
        });
        TypedChannel{channel}.Bind<std::pair<bool, std::wstring>>("options.openGuideWorkshop", [this] {
            const auto& widgets = options.widgetsPage;
            // Availability can change while a guide row remains displayed.
            if (!widgets.workshopAvailable || !widgets.workshopAvailable() || !widgets.openWorkshop)
                return std::pair{false, options.localize
                    ? options.localize("app.settings.widgets_error_workshop_unavailable") : std::wstring{}};
            const auto result = widgets.openWorkshop("steam-workshop");
            return std::pair{result.succeeded, result.message};
        });
        TypedChannel{channel}.Bind<settings::HomeAboutStatusPatch, Token, Token>("options.homeAboutStatus", [this](Token generation, Token revision) {
            return options.homeAboutStatus ? options.homeAboutStatus(generation, revision) : settings::HomeAboutStatusPatch{};
        });
        TypedChannel{channel}.Bind<SettingsWindowHostOptions::ModPages>("options.modPages", [this] {
            return options.modPages ? options.modPages() : SettingsWindowHostOptions::ModPages{};
        });
        TypedChannel{channel}.Bind<std::pair<std::wstring, std::wstring>, std::wstring, std::string>(
            "options.widgetLocation", [this](std::wstring id, std::string surface) {
                return options.widgetLocation ? options.widgetLocation(std::move(id), std::move(surface)) : std::pair<std::wstring, std::wstring>{};
            });
        TypedChannel{channel}.Bind<bool, std::wstring>("options.ensureWidget", [this](std::wstring id) {
            return options.ensureWidgetSettingsInstance && options.ensureWidgetSettingsInstance(id);
        });
        TypedChannel{channel}.Bind<std::optional<WidgetSettingsStatusReply>, std::wstring>(
            "options.widgetSettingsRuntimeStatus", [this](std::wstring id)
                -> std::optional<WidgetSettingsStatusReply> {
                if (options.widgetSettingsRuntimeStatus)
                {
                    if (auto status = options.widgetSettingsRuntimeStatus(id))
                        return WidgetSettingsStatusReply{std::move(status->name), status->kind, status->imageQuota};
                }
                return std::nullopt;
            });
        TypedChannel{channel}.Bind<bool, std::wstring, widget_runtime::WidgetHostAction>(
            "options.recoverWidgetSettingsInstance", [this](std::wstring id, auto action) {
                return options.recoverWidgetSettingsInstance &&
                    options.recoverWidgetSettingsInstance(id, action);
            });
        channel.BindDeferredRaw("options.runtimeModulesStatus", [](auto arguments, Channel::Completion reply) {
            if (!arguments.empty() && !Unpack<bool>(arguments))
            {
                reply(Pack(runtime_modules::Inspect(false)), {});
                return;
            }
            std::thread([reply = std::move(reply)]() mutable {
                try { reply(Pack(runtime_modules::Inspect()), {}); }
                catch (...) { reply({}, std::current_exception()); }
            }).detach();
        });
        channel.BindDeferredRaw("options.refreshExternalState", [this](auto arguments, Channel::Completion reply) {
            Reader(arguments).Finish();
            auto complete = [reply = std::move(reply)]() { reply({}, {}); };
            if (options.refreshExternalStateAsync)
                options.refreshExternalStateAsync(std::move(complete));
            else
            {
                if (options.refreshExternalState) options.refreshExternalState();
                complete();
            }
        });
        TypedChannel{channel}.Bind<void>("options.registerAdvancedFeatures", [this] {
            if (options.registerAdvancedFeatures) options.registerAdvancedFeatures();
        });
        TypedChannel{channel}.Bind<steam_room::Status, steam_room::Command>("options.steamRoom", [this](steam_room::Command command) {
            return options.steamRoom ? options.steamRoom(command) : steam_room::Status{};
        });
        TypedChannel{channel}.Bind<void, bool, std::uint64_t>("options.configureWindowSupport", [this](bool enabled, std::uint64_t handle) {
            const auto owner = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(handle));
            if (!channel.OwnsPeerWindow(owner))
                throw ProtocolError("window support owner does not belong to the settings connection");
            if (options.configureWindowSupport) options.configureWindowSupport(enabled, owner);
        });
        TypedChannel{channel}.Bind<bool>("options.resetAdvancedFeatures", [this] {
            return options.resetAdvancedFeatures && options.resetAdvancedFeatures();
        });
        TypedChannel{channel}.Bind<std::optional<std::vector<calendar::CalendarEvent>>, Token>("calendar.events", [this](Token generation) -> std::optional<std::vector<calendar::CalendarEvent>> {
            const auto current = controller.Snapshot();
            if (!engine || !current || !current->sessionActive || current->generation != generation || current->route.page != SettingsPage::Calendar) return std::nullopt;
            return engine->RuntimeCalendarSingleEvents();
        });
        TypedChannel{channel}.Bind<calendar::MutationResult, Token, calendar::CalendarEvent, bool>("calendar.mutate", [this](Token generation, calendar::CalendarEvent event, bool remove) -> calendar::MutationResult {
            const auto current = controller.Snapshot();
            if (!engine || !current || !current->sessionActive || current->generation != generation || current->route.page != SettingsPage::Calendar) return {false, {}, 0, "unavailable"};
            if (remove)
            {
                const auto found = engine->RuntimeCalendarEventById(event.id);
                if (!found) return {false, event.id, 0, "not_found"};
                if (found->revision != event.revision) return {false, event.id, found->revision, "conflict"};
                return engine->RuntimeCalendarRemove(event.id, event.revision);
            }
            if (event.id.empty()) return engine->RuntimeCalendarCreate(std::move(event));
            return engine->RuntimeCalendarUpdate(event.id, event.revision, event);
        });
        TypedChannel{channel}.Bind<std::optional<std::vector<calendar::CalendarSeries>>, Token>("calendar.series", [this](Token generation) -> std::optional<std::vector<calendar::CalendarSeries>> {
            const auto current = controller.Snapshot();
            if (!engine || !current || !current->sessionActive || current->generation != generation || current->route.page != SettingsPage::Calendar) return std::nullopt;
            return engine->RuntimeCalendarSeries();
        });
        TypedChannel{channel}.Bind<std::optional<calendar::CalendarEvent>, Token, std::string>("calendar.occurrence", [this](Token generation, std::string id) -> std::optional<calendar::CalendarEvent> {
            const auto current = controller.Snapshot();
            if (!engine || !current || !current->sessionActive || current->generation != generation || current->route.page != SettingsPage::Calendar) return std::nullopt;
            return engine->RuntimeCalendarEventById(id);
        });
        TypedChannel{channel}.Bind<calendar::MutationResult, Token, calendar::CalendarSeries, bool>("calendar.series.mutate", [this](Token generation, calendar::CalendarSeries series, bool remove) -> calendar::MutationResult {
            const auto current = controller.Snapshot();
            if (!engine || !current || !current->sessionActive || current->generation != generation || current->route.page != SettingsPage::Calendar) return {false, {}, 0, "unavailable"};
            if (remove) return engine->RuntimeCalendarSeriesRemove(series.id, series.revision);
            if (series.id.empty()) return engine->RuntimeCalendarSeriesCreate(std::move(series));
            const auto id = series.id;
            const auto revision = series.revision;
            return engine->RuntimeCalendarSeriesUpdate(id, revision, std::move(series));
        });
        TypedChannel{channel}.Bind<std::optional<std::vector<calendar::SubscriptionInfo>>, Token>("calendar.subscriptions",
            [this](Token generation) -> std::optional<std::vector<calendar::SubscriptionInfo>> {
                const auto current = controller.Snapshot();
                if (!engine || !current || !current->sessionActive || current->generation != generation ||
                    current->route.page != SettingsPage::Calendar) return std::nullopt;
                return engine->RuntimeCalendarSubscriptions();
            });
        TypedChannel{channel}.Bind<std::optional<calendar::SubscriptionDetails>, Token, std::string>("calendar.subscriptionDetails",
            [this](Token generation, std::string id) -> std::optional<calendar::SubscriptionDetails> {
                const auto current = controller.Snapshot();
                if (!engine || !current || !current->sessionActive || current->generation != generation ||
                    current->route.page != SettingsPage::Calendar) return std::nullopt;
                return engine->RuntimeCalendarSubscriptionDetails(id);
            });
        TypedChannel{channel}.Bind<calendar::SubscriptionResult, Token, calendar::SubscriptionCommand>("calendar.subscription",
            [this](Token generation, calendar::SubscriptionCommand command) {
                const auto current = controller.Snapshot();
                if (!engine || !current || !current->sessionActive || current->generation != generation ||
                    current->route.page != SettingsPage::Calendar) return calendar::SubscriptionResult::Unavailable;
                return engine->RuntimeCalendarSubscription(std::move(command));
            });
        TypedChannel{channel}.Bind<std::optional<calendar::FeishuSnapshot>, Token, std::uint64_t>("calendar.feishuState",
            [this](Token generation, std::uint64_t previous) -> std::optional<calendar::FeishuSnapshot> {
                const auto current = controller.Snapshot();
                if (!engine || !current || !current->sessionActive || current->generation != generation ||
                    current->route.page != SettingsPage::Calendar) return std::nullopt;
                return engine->RuntimeFeishuCalendar(previous);
            });
        TypedChannel{channel}.Bind<calendar::FeishuResult, Token, calendar::FeishuCommand>("calendar.feishuCommand",
            [this](Token generation, calendar::FeishuCommand command) {
                const auto current = controller.Snapshot();
                if (!engine || !current || !current->sessionActive || current->generation != generation ||
                    current->route.page != SettingsPage::Calendar) return calendar::FeishuResult::Unavailable;
                return engine->RuntimeApplyFeishuCalendar(std::move(command));
            });
        TypedChannel{channel}.Bind<PageLayoutSnapshot>("pages.capture", [this] {
            return options.pageLayoutPage.capture ? options.pageLayoutPage.capture() : PageLayoutSnapshot{};
        });
        TypedChannel{channel}.Bind<PageRemovalImpact, std::wstring>("pages.removal.analyze", [this](auto id) {
            return options.pageLayoutPage.analyzeRemoval ? options.pageLayoutPage.analyzeRemoval(id) : PageRemovalImpact{};
        });
        TypedChannel{channel}.Bind<PageLayoutOperationResult, Token, std::wstring, std::wstring>("pages.rename", [this](Token revision, auto id, auto name) {
            return options.pageLayoutPage.renamePage ? options.pageLayoutPage.renamePage(revision, id, name) : PageLayoutOperationResult{};
        });
        TypedChannel{channel}.Bind<PageLayoutOperationResult, Token, std::wstring>("pages.remove", [this](Token revision, auto id) {
            return options.pageLayoutPage.removePage ? options.pageLayoutPage.removePage(revision, id) : PageLayoutOperationResult{};
        });
        TypedChannel{channel}.Bind<LargeIconSettingsSnapshot, LargeIconSettingsRequest>("largeIcon.edit", [this](auto request) {
            return options.largeIconSettings ? options.largeIconSettings(std::move(request)) : LargeIconSettingsSnapshot{};
        });
        TypedChannel{channel}.Bind<IconAppearanceSnapshot, IconAppearanceRequest>("iconAppearance.edit", [this](auto request) {
            return options.iconAppearance ? options.iconAppearance(std::move(request)) : IconAppearanceSnapshot{};
        });
        BindIconLibraryPages(channel, [this](auto request) {
            return options.iconLibrary ? options.iconLibrary(std::move(request)) : IconLibrarySnapshot{};
        });
        TypedChannel{channel}.Bind<PageGridChangeImpact, std::wstring, int, int>("pages.analyze", [this](std::wstring id, int columns, int rows) {
            return options.pageLayoutPage.analyzeGrid ? options.pageLayoutPage.analyzeGrid(id, columns, rows) : PageGridChangeImpact{};
        });
        TypedChannel{channel}.Bind<PageLayoutOperationResult, Token, std::vector<std::wstring>>("pages.order", [this](Token revision, auto ids) {
            return options.pageLayoutPage.applyOrder ? options.pageLayoutPage.applyOrder(revision, std::move(ids)) : PageLayoutOperationResult{};
        });
        TypedChannel{channel}.Bind<PageLayoutOperationResult, Token, std::wstring, int, int>("pages.grid", [this](Token revision, auto id, int columns, int rows) {
            return options.pageLayoutPage.applyGrid ? options.pageLayoutPage.applyGrid(revision, id, columns, rows) : PageLayoutOperationResult{};
        });
        TypedChannel{channel}.Bind<PageLayoutOperationResult, Token>("pages.add", [this](Token revision) {
            return options.pageLayoutPage.addPage ? options.pageLayoutPage.addPage(revision) : PageLayoutOperationResult{};
        });

        TypedChannel{channel}.Bind<void>("widgets.create", [this] { CreateWidgets(); });
        TypedChannel{channel}.Bind<bool, Token, bool>("widgets.Activate", [this](Token generation, bool discover) {
            return widgets && widgets->Activate(generation, discover);
        });
        TypedChannel{channel}.Bind<void>("widgets.Deactivate", [this] { if (widgets) widgets->Deactivate(); });
        TypedChannel{channel}.Bind<bool>("widgets.Refresh", [this] { return widgets && widgets->Refresh(); });
        TypedChannel{channel}.Bind<bool, Token, WidgetsPageRequest>("widgets.Invoke", [this](Token generation, auto request) {
            return widgets && widgets->Invoke(generation, std::move(request));
        });
        TypedChannel{channel}.Bind<void>("widgets.Close", [this] { if (widgets) widgets->Close(); widgets.reset(); });
        TypedChannel{channel}.Bind<void, Token, std::optional<WidgetsPageHostOperationResult>>("widgets.exported",
            [this](Token id, auto result) { exports.Complete(id, std::move(result)); });
        TypedChannel{channel}.Bind<void, Token, Path>("widgets.picked", [this](Token id, Path path) { pickers.Complete(id, std::move(path)); });
        TypedChannel{channel}.Bind<void, Token, bool>("widgets.confirmed", [this](Token id, bool answer) { confirmations.Complete(id, answer); });

        TypedChannel{channel}.Bind<void>("backup.create", [this] { CreateBackup(); });
        TypedChannel{channel}.Bind<void, Token>("backup.Activate", [this](Token generation) { if (backup) backup->Activate(generation); });
        TypedChannel{channel}.Bind<void>("backup.Deactivate", [this] { if (backup) backup->Deactivate(); });
        TypedChannel{channel}.Bind<void>("backup.Refresh", [this] { if (backup) backup->Refresh(); });
        TypedChannel{channel}.Bind<void>("backup.Close", [this] { if (backup) backup->Close(); backup.reset(); });
        TypedChannel{channel}.Bind<void, Token, Token, BackupDataActionRequest>("backup.invoke", [this](Token generation, Token revision, auto request) {
            if (backup) backup->Actions().invoke(generation, revision, std::move(request));
        });
        TypedChannel{channel}.Bind<void, Token, Token, Token>("backup.cancel", [this](Token generation, Token revision, Token id) {
            if (backup) backup->Actions().cancel(generation, revision, id);
        });
        TypedChannel{channel}.Bind<void, Token, Token, Token, BackupDataConfirmationRequest>("backup.confirm", [this](Token id, Token generation, Token revision, auto request) {
            if (backup) backup->Actions().confirm(generation, revision, std::move(request),
                [this, id](bool answer) { Notify("backup.confirmed", id, answer); });
            else Notify("backup.confirmed", id, false);
        });
        TypedChannel{channel}.Bind<void, Token, Token, Token, BackupDataPickerRequest>("backup.pick", [this](Token id, Token generation, Token revision, auto request) {
            if (backup) backup->Actions().pickPath(generation, revision, std::move(request),
                [this, id](Path path) { Notify("backup.picked", id, path); });
            else Notify("backup.picked", id, Path{});
        });
        TypedChannel{channel}.Bind<void, Token, bool>("backup.dialog.result", [this](Token id, bool answer) { confirmations.Complete(id, answer); });
        TypedChannel{channel}.Bind<void, Token, Path>("backup.picker.result", [this](Token id, Path path) { pickers.Complete(id, std::move(path)); });
    }
    void CreateWidgets()
    {
        if (widgets) widgets->Close();
        if (!engine) throw ProtocolError("settings widget engine unavailable");
        auto configured = options.widgetsPage;
        configured.localize = options.localize;
        configured.dispatchToOwner = channel.Poster();
        configured.diagnosticsVisible = [this] {
            const auto current = controller.Snapshot();
            return current && current->sessionActive &&
                (current->route.page == SettingsPage::DeveloperTools ||
                 (current->route.page == SettingsPage::Debug && options.debugVisible && options.debugVisible()));
        };
        configured.snapshotChanged = [this](auto snapshot) { Notify("widgets.changed", snapshot); };
        configured.pickPackage = [this](Token generation, auto done) {
            const auto id = pickers.Add(std::move(done)); Notify("widgets.pick", id, generation);
        };
        configured.exportDevelopmentPackage = [this](Token generation, std::filesystem::path projectRoot,
            std::string packageId, std::string version, auto done) {
            const auto id = exports.Add(std::move(done));
            Notify("widgets.export", id, generation, projectRoot, packageId, version);
        };
        configured.confirmInstall = [this](Token generation, auto request, auto done) {
            const auto id = confirmations.Add(std::move(done)); Notify("widgets.confirm", id, generation, request);
        };
        widgets = std::make_unique<WidgetsPageBackend>(*engine, std::move(configured));
    }
    void CreateBackup()
    {
        if (backup) backup->Close();
        auto configured = options.backupDataPage;
        configured.ownerWindow = channel.WindowProvider();
        configured.postToUi = channel.Poster();
        configured.localize = options.localize;
        configured.confirm = [this](HWND, auto request, auto done) {
            const auto id = confirmations.Add(std::move(done)); Notify("backup.dialog", id, request);
        };
        configured.pickPath = [this](HWND, auto request, auto done) {
            const auto id = pickers.Add(std::move(done)); Notify("backup.picker", id, request);
        };
        backup = std::make_unique<BackupDataPageBackend>(controller, std::move(configured));
        backup->SetSnapshotChangedCallback([this](const auto& snapshot) { Notify("backup.changed", snapshot); });
    }
    void ClosePages() noexcept
    {
        if (widgets) widgets->Close();
        if (backup) backup->Close();
        widgets.reset();
        backup.reset();
        confirmations.Cancel();
        pickers.Cancel();
        exports.Cancel();
    }
};

BackendServer::BackendServer(Channel& channel, ISettingsController& controller,
    WidgetEngine* engine, SettingsWindowHostOptions options)
    : impl_(std::make_unique<Impl>(channel, controller, engine, std::move(options))) {}
BackendServer::~BackendServer()
{
    impl_->ClosePages();
    try { if (impl_->options.steamRoom) (void)impl_->options.steamRoom(steam_room::Command::StopListening); }
    catch (...) {}
}
void BackendServer::ClosePages() noexcept { impl_->ClosePages(); }

SettingsWindowHostOptions CreateRemoteHostOptions(Channel& channel)
{
    SettingsWindowHostOptions options;
    auto menu = CreateContextMenuInspectionProxy(channel);
    options.contextMenu = std::move(menu.inspect);
    options.contextMenuClosed = std::move(menu.closed);
    options.runtimeModulesStatus = [&channel](RuntimeModulesQueryScope scope, auto completed) {
        const auto arguments = scope == RuntimeModulesQueryScope::StatusAndResidency ? Pack() : Pack(false);
        channel.RequestAsync("options.runtimeModulesStatus", arguments, [completed = std::move(completed)](Bytes bytes, std::exception_ptr error) {
            if (error) { completed({}); return; }
            try { completed(Unpack<runtime_modules::Snapshot>(bytes)); } catch (...) { completed({}); }
        });
    };
    options.windowTitle = TypedChannel{channel}.Call<std::wstring>("options.title");
    options.localize = [](std::string_view key) { return std::wstring(Locale::Instance().TrW(std::string(key).c_str())); };
    options.languageCatalog = [&channel] { return TypedChannel{channel}.Call<std::vector<std::pair<std::string, std::wstring>>>("options.languageCatalog"); };
#define SD_REMOTE_OPTION(Name, Return) \
    options.Name = [&channel] { return TypedChannel{channel}.Call<Return>("options." #Name); };
    SD_REMOTE_OPTION(searchInput, SettingsSearchIndexInput)
    SD_REMOTE_OPTION(startupConflict, GeneralStartupConflict)
    SD_REMOTE_OPTION(windowSupportStatus, window_support::SupportStatus)
    options.thermalReadings = [&channel](bool start, bool changed) {
        return TypedChannel{channel}.Call<ThermalProbeResult>("options.thermalReadings", start, changed);
    };
    SD_REMOTE_OPTION(appliedFont, app_fonts::Selection)
    SD_REMOTE_OPTION(advancedFeatureStatus, GeneralAdvancedFeatureStatus)
    SD_REMOTE_OPTION(diagnosticLogPath, std::wstring)
    SD_REMOTE_OPTION(debugVisible, bool)
#undef SD_REMOTE_OPTION
    options.homeAboutStatus = [&channel](Token generation, Token revision) { return TypedChannel{channel}.Call<settings::HomeAboutStatusPatch>("options.homeAboutStatus", generation, revision); };
    options.modPages = [&channel] { return TypedChannel{channel}.Call<SettingsWindowHostOptions::ModPages>("options.modPages"); };
    options.widgetLocation = [&channel](std::wstring id, std::string surface) {
        return TypedChannel{channel}.Call<std::pair<std::wstring, std::wstring>>("options.widgetLocation", std::move(id), std::move(surface));
    };
    options.ensureWidgetSettingsInstance = [&channel](std::wstring_view id) { return TypedChannel{channel}.Call<bool>("options.ensureWidget", std::wstring(id)); };
    options.widgetSettingsRuntimeStatus = [&channel](std::wstring_view id)
        -> std::optional<WidgetSettingsRuntimeStatus> {
        auto reply = TypedChannel{channel}.Call<std::optional<WidgetSettingsStatusReply>>(
            "options.widgetSettingsRuntimeStatus", std::wstring(id));
        if (!reply) return std::nullopt;
        auto& [name, kind, quota] = *reply;
        return WidgetSettingsRuntimeStatus{std::move(name), kind, quota};
    };
    options.recoverWidgetSettingsInstance = [&channel](std::wstring_view id, widget_runtime::WidgetHostAction action) {
        if (action == widget_runtime::WidgetHostAction::RequestPermission)
            AllowSetForegroundWindow(channel.PeerProcessId());
        return TypedChannel{channel}.Call<bool>(
            "options.recoverWidgetSettingsInstance", std::wstring(id), action);
    };
    options.refreshExternalState = [&channel] { TypedChannel{channel}.Call<void>("options.refreshExternalState"); };
    options.registerAdvancedFeatures = [&channel] { TypedChannel{channel}.Call<void>("options.registerAdvancedFeatures"); };
    options.steamRoom = [&channel](steam_room::Command command) {
        if (command == steam_room::Command::Invite) AllowSetForegroundWindow(channel.PeerProcessId());
        return TypedChannel{channel}.Call<steam_room::Status>("options.steamRoom", command);
    };
    options.configureWindowSupport = [&channel](bool enabled, HWND owner) {
        // The user clicked in this foreground settings process. Transfer the
        // foreground permission to the actual host before its worker invokes UAC.
        AllowSetForegroundWindow(channel.PeerProcessId());
        TypedChannel{channel}.Call<void>("options.configureWindowSupport", enabled, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(owner)));
    };
    options.resetAdvancedFeatures = [&channel] { return TypedChannel{channel}.Call<bool>("options.resetAdvancedFeatures"); };
    options.widgetsPage.workshopAvailable = [&channel] { return TypedChannel{channel}.Call<bool>("options.workshopAvailable"); };
    options.widgetsPage.openWorkshop = [&channel](std::string_view) {
        const auto [succeeded, message] = TypedChannel{channel}.Call<std::pair<bool, std::wstring>>("options.openGuideWorkshop");
        return winui::WidgetsPageHostOperationResult{succeeded, false, message};
    };
    options.calendarPage.events = [&channel](Token generation) { return TypedChannel{channel}.Call<std::optional<std::vector<calendar::CalendarEvent>>>("calendar.events", generation); };
    options.calendarPage.mutate = [&channel](Token generation, calendar::CalendarEvent event, bool remove) { return TypedChannel{channel}.Call<calendar::MutationResult>("calendar.mutate", generation, event, remove); };
    options.calendarPage.series = [&channel](Token generation) { return TypedChannel{channel}.Call<std::optional<std::vector<calendar::CalendarSeries>>>("calendar.series", generation); };
    options.calendarPage.occurrence = [&channel](Token generation, std::string id) { return TypedChannel{channel}.Call<std::optional<calendar::CalendarEvent>>("calendar.occurrence", generation, id); };
    options.calendarPage.mutateSeries = [&channel](Token generation, calendar::CalendarSeries series, bool remove) { return TypedChannel{channel}.Call<calendar::MutationResult>("calendar.series.mutate", generation, series, remove); };
    options.calendarPage.subscriptions = [&channel](Token generation) {
        return TypedChannel{channel}.Call<std::optional<std::vector<calendar::SubscriptionInfo>>>("calendar.subscriptions", generation);
    };
    options.calendarPage.subscriptionDetails = [&channel](Token generation, std::string id) {
        return TypedChannel{channel}.Call<std::optional<calendar::SubscriptionDetails>>("calendar.subscriptionDetails", generation, id);
    };
    options.calendarPage.subscription = [&channel](Token generation, calendar::SubscriptionCommand command) {
        return TypedChannel{channel}.Call<calendar::SubscriptionResult>("calendar.subscription", generation, std::move(command));
    };
    options.calendarPage.feishuState = [&channel](Token generation, std::uint64_t previous) {
        return TypedChannel{channel}.Call<std::optional<calendar::FeishuSnapshot>>("calendar.feishuState", generation, previous);
    };
    options.calendarPage.feishuCommand = [&channel](Token generation, calendar::FeishuCommand command) {
        return TypedChannel{channel}.Call<calendar::FeishuResult>("calendar.feishuCommand", generation, std::move(command));
    };
    options.pageLayoutPage.capture = [&channel] { return TypedChannel{channel}.Call<PageLayoutSnapshot>("pages.capture"); };
    options.pageLayoutPage.analyzeRemoval = [&channel](const std::wstring& id) { return TypedChannel{channel}.Call<PageRemovalImpact>("pages.removal.analyze", id); };
    options.pageLayoutPage.renamePage = [&channel](Token revision, const std::wstring& id, const std::wstring& name) { return TypedChannel{channel}.Call<PageLayoutOperationResult>("pages.rename", revision, id, name); };
    options.pageLayoutPage.removePage = [&channel](Token revision, const std::wstring& id) { return TypedChannel{channel}.Call<PageLayoutOperationResult>("pages.remove", revision, id); };
    options.largeIconSettings = [&channel](LargeIconSettingsRequest request) {
        return TypedChannel{channel}.Call<LargeIconSettingsSnapshot>("largeIcon.edit", request);
    };
    options.iconAppearance = [&channel](IconAppearanceRequest request) {
        return TypedChannel{channel}.Call<IconAppearanceSnapshot>("iconAppearance.edit", request);
    };
    options.iconLibrary = [&channel](IconLibraryRequest request) {
        return CallIconLibraryPages(channel, request);
    };
    options.pageLayoutPage.analyzeGrid = [&channel](std::wstring_view id, int columns, int rows) { return TypedChannel{channel}.Call<PageGridChangeImpact>("pages.analyze", std::wstring(id), columns, rows); };
    options.pageLayoutPage.applyOrder = [&channel](Token revision, const std::vector<std::wstring>& ids) { return TypedChannel{channel}.Call<PageLayoutOperationResult>("pages.order", revision, ids); };
    options.pageLayoutPage.applyGrid = [&channel](Token revision, std::wstring_view id, int columns, int rows) { return TypedChannel{channel}.Call<PageLayoutOperationResult>("pages.grid", revision, std::wstring(id), columns, rows); };
    options.pageLayoutPage.addPage = [&channel](Token revision) { return TypedChannel{channel}.Call<PageLayoutOperationResult>("pages.add", revision); };
    options.createWidgetsBackend = [&channel](WidgetsPageBackendOptions configured) { return std::make_unique<WidgetsProxy>(channel, std::move(configured)); };
    options.createBackupBackend = [&channel](BackupDataPageBackendOptions configured) { return std::make_unique<BackupProxy>(channel, std::move(configured)); };
    return options;
}
} // namespace snowdesktop::settings_ipc
