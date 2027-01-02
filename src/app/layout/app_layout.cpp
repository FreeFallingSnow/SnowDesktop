#include "app/app.h"
#include "platform/application_version.h"
#include "app/lifecycle/startup_diagnostics.h"
#include "widgets/lua_stack.h"
#include "diagnostics/debug_profile.h"
#include "app/navigation/quick_navigation_state.h"
#include "layout/page_management_rules.h"
#include "layout/item_layout_rules.h"
#include "common/l10n.h"
#include "diagnostics/diagnostic_log.h"
#include "widget/runtime/widget_engine.h"
#include "widget/runtime/widget_manifest_read_scope.h"
#include "common/utils.h"
#include "dock/dock_folder_rules.h"
#include "dock/dock_settings.h"
#include "settings/bar_settings_rules.h"
#include "shell/shell_item_visibility.h"
#include "data/data_paths.h"
#include "app/widgets/widget_package_source_capture.h"
#include "steam/steam_app_identity.h"
#include "desktop/folder_mapping_visibility_rules.h"
#include "desktop/desktop_content_directory.h"
#include "desktop/desktop_membership_recovery.h"
#include "layout/layout_scroll_save_rules.h"
#include "layout/list_detail_rules.h"
#include "layout/desktop_item_sort_rules.h"
#include "interactive_layout_save.h"
#include "icons/large_icon_backup.h"
#include "icons/icon_appearance_codec.h"
#include "platform/operation_recovery_dialog.h"
#include <optional>
#include <set>
#include <unordered_set>
#include <string_view>
#include "layout/collection_titleless_rules.h"
#include "ui/render/font_cu_rules.h"
#include "widgets/collection_group_rules.h"

#include "data/layout_storage.h"
#include "data/widget_layout_codec.h"
#include "data/layout_geometry_codec.h"
#include "data/dock_layout_codec.h"
#include "data/full_data_backup.h"

// ── 布局持久化 ──────────────────────────────────────────────

/**
 * @brief 获取布局文件的完整路径（exe\data 下的 SnowDesktop.layout.json）。
 * @return 布局文件路径。
 */
std::wstring DesktopApp::GetLayoutPath() const
{
    if (!initializationExperimentDirectory_.empty())
        return (initializationExperimentDirectory_ / L"SnowDesktop.layout.json").wstring();
    return GetDataFilePath(L"SnowDesktop.layout.json");
}

std::wstring DesktopApp::GetActiveWidgetStoragePath() const
{
    if (!initializationExperimentDirectory_.empty())
        return (initializationExperimentDirectory_ / L"SnowDesktop.storage.json").wstring();
    return GetDataFilePath(L"SnowDesktop.storage.json");
}

/**
 * @brief 记录页面 ID 到已保存页面列表（去重）。
 * @param pageId 页面 ID。
 */
void DesktopApp::RememberSavedPageId(const std::wstring& pageId)
{
    if (pageId.empty() || pageId == kDockPageId) return;
    if (std::find(savedPageIds_.begin(), savedPageIds_.end(), pageId) == savedPageIds_.end())
        savedPageIds_.push_back(pageId);
}

void DesktopApp::ReloadLayoutStateFromDisk()
{
    LoadLayoutSlots();
    RecreateItemTextFormat();
    RecreateComponentListTextFormat();
    RecreateFanTitleTextFormat();
    // Preserve the page dimensions just restored from disk rather than the
    // pre-reload runtime grid. Both asynchronous read paths use this boundary.
    UpdateLayoutWorkArea(false);
    if (widgetEngine_)
    {
        widgetEngine_->ReloadStorage();
        for (const auto& widget : widgets_) WidgetEngine::RememberBuiltinUse(widget.packageId);
        QueueBarWidgetMenuCatalogueUpdate(true);
    }
}

/**
 * @brief 从布局 JSON 文件加载所有页面、组件和项目的网格位置信息。
 *
 * 解析内容包括：首选监视器、页面 ID/行列数、每个项目的网格位置及组件定义。
 */
void DesktopApp::LoadLayoutSlots()
{
    CancelDeferredLayoutSave();
    FlushQueuedLayoutSave();
    initializeGridFromWindows_ = false;
    extern inline int SlotFromCell(const std::vector<GridPage>& pages, const GridCell& cell);
    snowdesktop::layout_storage::Document document;
    const auto loadResult = snowdesktop::startup_diagnostics::Call(L"Layout.ReadDocument", [&] {
        return snowdesktop::layout_storage::LoadDocument(GetLayoutPath(), document);
    });
    readoutLayoutOwned_ = document.readoutLayoutVersion.value_or(0) >= 1 || startupInitializationComplete_;
    layoutReload_.SetDockMigrationPending(false);
    if (loadResult.status ==
        snowdesktop::layout_storage::LoadStatus::Missing)
    {
        desktopAutoArrangeMode_.reset();
        desktopAutoArrangeAscending_ = true;
        initializeGridFromWindows_ = true;
        return;
    }
    if (loadResult.status ==
        snowdesktop::layout_storage::LoadStatus::Invalid)
    {
        const std::wstring message = L"Layout load rejected: " +
            Utf8ToWide(loadResult.error);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Layout, message.c_str(), DiagnosticLogLevel::Error);
        snowdesktop::operation_feedback::Report({"app.operation.layoutLoadFailed", message});
        return;
    }
    if (loadResult.status ==
        snowdesktop::layout_storage::LoadStatus::RecoveredBackup)
    {
        const std::wstring message = L"Layout recovered from last-good backup: " +
            Utf8ToWide(loadResult.error);
        snowdesktop::operation_feedback::Report({"app.operation.layoutRecovered", message, 0, true});
    }

    InvalidateDockShellMetadata();
    struct PreservedFolderEntries
    {
        std::wstring sourceFolderPath;
        std::vector<FolderEntry> entries;
    };
    std::unordered_map<std::wstring, PreservedFolderEntries> preservedFolderEntries;
    for (auto& widget : widgets_)
    {
        if (widget.type != DesktopWidgetType::FolderMapping || widget.id.empty())
            continue;
        PreservedFolderEntries preserved;
        preserved.sourceFolderPath = widget.sourceFolderPath;
        preserved.entries = std::move(widget.folderEntries);
        preservedFolderEntries.emplace(ToUpperInvariant(widget.id), std::move(preserved));
    }
    auto releasePreservedEntries = [this, &preservedFolderEntries]()
    {
        for (auto& [id, preserved] : preservedFolderEntries)
        {
            for (auto& entry : preserved.entries)
            {
                if (entry.iconBitmap)
                    EraseD2DIconCacheForBitmap(entry.iconBitmap);
            }
        }
        preservedFolderEntries.clear();
    };

    // A clear-layout document intentionally has no page or placement records.
    // Existing layouts (including last-good recovery) remain authoritative.
    initializeGridFromWindows_ = snowdesktop::layout_storage::NeedsGridInitialization(document);
    desktopAutoArrangeMode_ = document.desktopAutoArrangeMode;
    if (desktopAutoArrangeMode_ && (*desktopAutoArrangeMode_ < snowdesktop::folder_sort_rules::kName ||
            *desktopAutoArrangeMode_ > snowdesktop::desktop_item_sort_rules::kFillGapsVertical))
        desktopAutoArrangeMode_.reset();
    desktopAutoArrangeAscending_ = document.desktopAutoArrangeAscending.value_or(true);
    desktopItemsReady_ = false;
    layoutRecords_.clear();
    widgets_.clear();
    dockEntries_.clear();
    desktopContentManagedDirectory_ = Utf8ToWide(document.desktopContentRoot.value_or(""));
    if (!PathsEqualInsensitive(desktopContentManagedDirectory_,
            snowdesktop::desktop_content_directory::Directory(generalSettings_.dockContentStorageDirectory)) ||
        !snowdesktop::desktop_content_directory::ValidDirectory(desktopContentManagedDirectory_))
        desktopContentManagedDirectory_.clear();
    nativeDesktopDrops_.clear();
    desktopContentFileIdentities_.clear();
    for (const auto& [key, identity] : document.desktopContentFileIdentities)
        desktopContentFileIdentities_.try_emplace(ToUpperInvariant(Utf8ToWide(key)), identity);
    nativePageGrids_.clear();
    for (const auto& page : document.nativeWidgetGrids)
    {
        const auto id = Utf8ToWide(page.id);
        if (snowdesktop::native_widgets::PageNumber(id) && page.columns.value_or(0) > 0 && page.rows.value_or(0) > 0)
            nativePageGrids_[id] = {*page.columns, *page.rows};
    }
    savedPageIds_.clear();
    pageIdentities_.clear();
    savedPageNames_.clear();
    savedPageColumns_.clear();
    savedPageRows_.clear();

    const int widgetTitleSchemaVersion =
        document.widgetTitleSchemaVersion.value_or(0);
    const bool hasTrustedWidgetTitleMode = widgetTitleSchemaVersion >= 1;
    const bool hasTrustedWidgetContentOptions =
        document.widgetContentOptionsSchemaVersion.value_or(0) >= 1;
    const bool hasTrustedDetailColumns =
        document.widgetContentOptionsSchemaVersion.value_or(0) >= 3;
    const bool hasTrustedDetailPositions =
        document.widgetContentOptionsSchemaVersion.value_or(0) >= 4;

    if (document.firstPageMonitor)
        firstPageMonitorId_ = Utf8ToWide(*document.firstPageMonitor);

    if (document.lastPageMonitor)
        lastPageMonitorId_ = Utf8ToWide(*document.lastPageMonitor);

    iconAppearancePreview_.Clear(); iconAppearanceTarget_.clear(); ++iconAppearanceSession_;
    iconAppearanceOverrides_.clear();
    for (const auto& record : document.iconBeautifyOverrides)
        iconAppearanceOverrides_[record.target] = record;
    ++iconAppearanceRevision_;
    iconOverrides_.clear();
    for (const auto& [target, asset] : document.iconOverrides)
        iconOverrides_[Utf8ToWide(target)] = asset;
    missingIconTargets_.clear();
    for (const auto& record : document.missingIconTargets)
        missingIconTargets_[Utf8ToWide(record.target)] = record.missingSince;
    ++iconCustomizationRevision_;
    shellModelWork_.Cancel(L"icon-customization-cleanup");
    nextIconCustomizationProbe_ = 0;
    iconAppearanceReferencesDirty_ = true;

    if (document.dockEnabled)
        generalSettings_.dockEnabled = *document.dockEnabled;
    if (document.dockLayout)
        static_cast<DockLayoutSettings&>(dockSettings_) = *document.dockLayout;
    if (document.dockMonitorVisibility)
        dockSettings_.monitorVisibility = *document.dockMonitorVisibility;
    if (document.mergedDockReservationVersion.value_or(0) < 1 && generalSettings_.dockEnabled)
        layoutReload_.SetDockMigrationPending(snowdesktop::MigrateMergedDockReservation(
            dockSettings_, generalSettings_.statusBar, GetSystemMetrics(SM_CMONITORS)));

    const std::optional<float> savedItemFontSizeCu =
        snowdesktop::font_cu_rules::ResolveStoredSize(
            document.itemFontSizeCu, document.itemFontSize);
    itemFontSizeCu_ = savedItemFontSizeCu.value_or(
        kDefaultItemFontSizeCu);

    const std::optional<float> savedListFontSizeCu =
        snowdesktop::font_cu_rules::ResolveStoredSize(
            document.listItemFontSizeCu, document.listItemFontSize);
    listItemFontSizeCu_ = savedListFontSizeCu.value_or(
        itemFontSizeCu_);

    fanTitleFontSizeCu_ = snowdesktop::font_cu_rules::ResolveStoredSize(
        document.fanTitleFontSizeCu, std::nullopt).value_or(itemFontSizeCu_);

    if (document.desktopTitleLines) desktopTitleLines_ = std::clamp(*document.desktopTitleLines, 1, 2);
    if (document.largeFolderTitleLines) largeFolderTitleLines_ = std::clamp(*document.largeFolderTitleLines, 1, 2);
    if (document.scrollingTitleLines) scrollingTitleLines_ = std::clamp(*document.scrollingTitleLines, 1, 2);
    if (document.titleEllipsis) titleEllipsis_ = *document.titleEllipsis;
    if (document.itemFontWeight &&
        *document.itemFontWeight >= 100 &&
        *document.itemFontWeight <= 950)
        itemFontWeight_ = static_cast<DWRITE_FONT_WEIGHT>(
            static_cast<int>(*document.itemFontWeight));

    iconSpacingScale_ = snowdesktop::layout_spacing_rules::ResolveStoredScale(
        document.iconSpacing, document.componentSpacing,
        iconSpacingScale_);
    // Only row gaps inherit legacy global spacing; scrolling columns retain
    // their fixed baseline geometry.
    scrollingIconSpacingYScale_ = snowdesktop::layout_spacing_rules::ResolveStoredRowSpacing(
        document.scrollingIconSpacingY, iconSpacingScale_);
    listRowSpacingScale_ = snowdesktop::layout_spacing_rules::ResolveStoredRowSpacing(
        document.listRowSpacing, iconSpacingScale_);
    itemIconSizeScale_ = snowdesktop::item_layout_rules::ResolveStoredIconSizeScale(
        document.iconSizePercent, document.iconSizeScale, initializeGridFromWindows_);
    desktopIconOpacity_ = std::clamp(document.desktopIconOpacity.value_or(1.0f), 0.1f, 1.0f);
    exposedWidgetIconOpacity_ = std::clamp(document.exposedWidgetIconOpacity.value_or(1.0f), 0.1f, 1.0f);
    itemTitleRenderer_.desktopEffects.opacity = std::clamp(document.titleOpacity.value_or(1.0f), 0.1f, 1.0f);
    itemTitleRenderer_.desktopEffects.shadowStrength = std::clamp(document.titleShadowStrength.value_or(1.0f), 0.0f, 1.0f);
    itemTitleRenderer_.widgetEffects.opacity = std::clamp(document.exposedWidgetTitleOpacity.value_or(1.0f), 0.1f, 1.0f);
    itemTitleRenderer_.widgetEffects.shadowStrength = std::clamp(document.exposedWidgetTitleShadowStrength.value_or(1.0f), 0.0f, 1.0f);

    if (document.shortcutArrowMode)
        shortcutArrowMode_ = std::clamp(
            *document.shortcutArrowMode, 0, 2);
    groupComponentBadges_ = document.groupComponentBadges.value_or(true);
    beautifyFileThumbnails_ = document.beautifyFileThumbnails.value_or(false);
    const snowdesktop::IconShadowSettings shadowDefaults;
    const auto shadowStrength = [&](std::optional<int> value) {
        if (!value) return snowdesktop::kDefaultIconShadowStrength;
        return document.iconShadowStrengthsAreRelative.value_or(false)
            ? *value : snowdesktop::RelativeIconShadowStrength(*value);
    };
    iconShadows_ = {
        document.iconShadowFan.value_or(shadowDefaults.fan),
        document.iconShadowDock.value_or(shadowDefaults.dock),
        document.iconShadowExposedWidget.value_or(shadowDefaults.exposedWidget),
        document.iconShadowDesktop.value_or(shadowDefaults.desktop),
        document.iconShadowPopup.value_or(shadowDefaults.popup),
        document.iconShadowQuickNavigation.value_or(shadowDefaults.quickNavigation),
        document.iconShadowSubject.value_or(shadowDefaults.subject),
        shadowStrength(document.iconShadowFanStrength),
        shadowStrength(document.iconShadowDockStrength),
        shadowStrength(document.iconShadowExposedWidgetStrength),
        shadowStrength(document.iconShadowDesktopStrength),
        shadowStrength(document.iconShadowPopupStrength),
        shadowStrength(document.iconShadowQuickNavigationStrength),
        shadowStrength(document.iconShadowSubjectStrength),
        document.iconShadowDockThumbnailBadge.value_or(shadowDefaults.dockThumbnailBadge),
        document.iconShadowDockThumbnailBadgeStrength.value_or(shadowDefaults.dockThumbnailBadgeStrength),
    };
    iconShadows_.Normalize();

    // Missing beautification fields are the compatibility path for old layouts.
    iconBeautifySettings_ = document.iconBeautifyPreset
        ? snowdesktop::icon_beautify::MakePreset(
            static_cast<snowdesktop::IconBeautifyPreset>(*document.iconBeautifyPreset))
        : snowdesktop::IconBeautifySettings{};
    if (document.iconBeautifyEnabled)
        iconBeautifySettings_.enabled = *document.iconBeautifyEnabled;
    if (document.iconBeautifyPreset)
        iconBeautifySettings_.preset = static_cast<snowdesktop::IconBeautifyPreset>(
            *document.iconBeautifyPreset);

    if (document.iconBeautifyGlassEnabled)
        iconBeautifySettings_.glassEnabled = *document.iconBeautifyGlassEnabled;
    if (document.iconBeautifyGlassBlurRadius)
        iconBeautifySettings_.glassBlurRadius = *document.iconBeautifyGlassBlurRadius;
    if (document.iconBeautifyEdgeHighlightEnabled)
        iconBeautifySettings_.edgeHighlightEnabled = *document.iconBeautifyEdgeHighlightEnabled;
    if (document.iconBeautifyEdgeHighlightWidth)
        iconBeautifySettings_.edgeHighlightWidth = *document.iconBeautifyEdgeHighlightWidth;
    if (document.iconBeautifyEdgeHighlightStrength)
        iconBeautifySettings_.edgeHighlightStrength = *document.iconBeautifyEdgeHighlightStrength;
    if (document.iconBeautifyMode)
        iconBeautifySettings_.mode = *document.iconBeautifyMode;

    if (document.iconBeautifyBgOpacity)
        iconBeautifySettings_.backgroundOpacity = *document.iconBeautifyBgOpacity;
    if (document.iconBeautifyGradientEnabled)
        iconBeautifySettings_.gradientEnabled =
            *document.iconBeautifyGradientEnabled;
    if (document.iconBeautifyGradientDirection)
        iconBeautifySettings_.gradientDirection =
            *document.iconBeautifyGradientDirection;
    if (document.iconBeautifyBgStartR)
        iconBeautifySettings_.backgroundStartR = *document.iconBeautifyBgStartR;
    if (document.iconBeautifyBgStartG)
        iconBeautifySettings_.backgroundStartG = *document.iconBeautifyBgStartG;
    if (document.iconBeautifyBgStartB)
        iconBeautifySettings_.backgroundStartB = *document.iconBeautifyBgStartB;
    if (document.iconBeautifyBgEndR)
        iconBeautifySettings_.backgroundEndR = *document.iconBeautifyBgEndR;
    if (document.iconBeautifyBgEndG)
        iconBeautifySettings_.backgroundEndG = *document.iconBeautifyBgEndG;
    if (document.iconBeautifyBgEndB)
        iconBeautifySettings_.backgroundEndB = *document.iconBeautifyBgEndB;
    if (document.iconBeautifyShape)
        iconBeautifySettings_.shape = static_cast<snowdesktop::IconBeautifyShape>(
            *document.iconBeautifyShape);
    if (document.iconBeautifyContentScale)
        iconBeautifySettings_.contentScale = *document.iconBeautifyContentScale;
    if (document.iconBeautifyFinish)
        snowdesktop::icon_beautify::ApplyLegacyFinish(
            iconBeautifySettings_, static_cast<snowdesktop::IconBeautifyFinish>(
                *document.iconBeautifyFinish));
    if (document.iconBeautifyTextureHighlightStrength)
        iconBeautifySettings_.textureHighlightStrength =
            *document.iconBeautifyTextureHighlightStrength;
    if (document.iconBeautifyTextureHighlightSize)
        iconBeautifySettings_.textureHighlightSize =
            *document.iconBeautifyTextureHighlightSize;
    if (document.iconBeautifyTextureHighlightAngle)
        iconBeautifySettings_.textureHighlightAngle =
            *document.iconBeautifyTextureHighlightAngle;
    if (document.iconBeautifyTextureShadeStrength)
        iconBeautifySettings_.textureShadeStrength =
            *document.iconBeautifyTextureShadeStrength;
    if (document.iconBeautifyTextureEdgeHighlight)
        iconBeautifySettings_.textureEdgeHighlight =
            *document.iconBeautifyTextureEdgeHighlight;
    if (document.iconBeautifyFilterEnabled)
        iconBeautifySettings_.filterEnabled =
            *document.iconBeautifyFilterEnabled;
    if (document.iconBeautifyFilterStrength)
        iconBeautifySettings_.filterStrength =
            *document.iconBeautifyFilterStrength;
    if (document.iconBeautifyFilterTintR)
        iconBeautifySettings_.filterTintR = *document.iconBeautifyFilterTintR;
    if (document.iconBeautifyFilterTintG)
        iconBeautifySettings_.filterTintG = *document.iconBeautifyFilterTintG;
    if (document.iconBeautifyFilterTintB)
        iconBeautifySettings_.filterTintB = *document.iconBeautifyFilterTintB;
    if (document.iconBeautifyOutlineEnabled)
        iconBeautifySettings_.outlineEnabled =
            *document.iconBeautifyOutlineEnabled;
    else if (document.iconBeautifyOutlineMode)
    {
        // Only the former custom mode represented an explicit user outline.
        // The removed automatic mode migrates to the new disabled state.
        iconBeautifySettings_.outlineEnabled =
            *document.iconBeautifyOutlineMode == 2;
    }
    if (document.iconBeautifyOutlineWidth)
        iconBeautifySettings_.outlineWidth = *document.iconBeautifyOutlineWidth;
    if (document.iconBeautifyOutlineOpacity)
        iconBeautifySettings_.outlineOpacity = *document.iconBeautifyOutlineOpacity;
    if (document.iconBeautifyOutlineR)
        iconBeautifySettings_.outlineR = *document.iconBeautifyOutlineR;
    if (document.iconBeautifyOutlineG)
        iconBeautifySettings_.outlineG = *document.iconBeautifyOutlineG;
    if (document.iconBeautifyOutlineB)
        iconBeautifySettings_.outlineB = *document.iconBeautifyOutlineB;
    if (document.iconBeautifyShadowStrength)
        iconBeautifySettings_.shadowStrength = *document.iconBeautifyShadowStrength;
    if (document.iconBeautifyEdgeLight) iconBeautifySettings_.edgeLight = *document.iconBeautifyEdgeLight;
    if (document.iconBeautifyBackgroundGradient) iconBeautifySettings_.backgroundGradient = *document.iconBeautifyBackgroundGradient;
    if (document.iconBeautifyBackgroundSource) iconBeautifySettings_.backgroundSource = *document.iconBeautifyBackgroundSource;
    if (document.iconBeautifyFilterMode) iconBeautifySettings_.filterMode = *document.iconBeautifyFilterMode;
    iconBeautifySettings_ = snowdesktop::icon_beautify::ResolvePersistedSettings(
        iconBeautifySettings_, document.iconBeautifyPreset.has_value());
    iconBeautifySettings_ = snowdesktop::icon_beautify::NormalizeGlobal(iconBeautifySettings_);

    for (const auto& page : document.pages)
    {
        const std::wstring pageId = Utf8ToWide(page.id);
        if (pageId == kDockPageId) continue;
        RememberSavedPageId(pageId);
        if (page.name)
        {
            const auto name = snowdesktop::page_management::NormalizeName(Utf8ToWide(*page.name));
            if (name && !name->empty()) savedPageNames_[pageId] = *name;
        }
        if (page.columns && *page.columns > 0)
            savedPageColumns_[pageId] = *page.columns;
        if (page.rows && *page.rows > 0)
            savedPageRows_[pageId] = *page.rows;
    }

    for (const auto& item : document.items)
    {
        if (snowdesktop::debug_profile::Enabled() &&
            snowdesktop::debug_profile::Current().configuration.pendingDesktopChange &&
            std::filesystem::path(Utf8ToWide(item.key)).is_absolute() &&
            (!item.page || Utf8ToWide(*item.page) != kDockPageId)) continue;

        const auto record = snowdesktop::layout_geometry_codec::RestoreItem(item, Utf8ToWide,
            [&](const GridCell& cell) { return SlotFromCell(gridPages_, cell); });
        if (record.hasGrid) RememberSavedPageId(record.cell.pageId);
        layoutRecords_[ToUpperInvariant(Utf8ToWide(item.key))] = record;
    }

    // Load widgets
    snowdesktop::startup_diagnostics::Scope restoreWidgets(L"Layout.RestoreWidgets");
    std::optional<snowdesktop::widget_runtime::WidgetManifestReadScope> widgetManifests;
    if (desktopStartupPresentationPending_ && initialShellReadPending_ && !document.widgets.empty())
        widgetManifests.emplace();
    // A missing package must not break a user's binding. Collect the owner
    // links first, independently of the order in which instances were saved.
    std::unordered_set<std::string_view> boundRenderers;
    for (const auto& owner : document.widgets)
        if (!owner.collectionRendererId.empty()) boundRenderers.insert(owner.collectionRendererId);

    for (const auto& saved : document.widgets)
    {
        const std::string titleUtf8 = saved.title.value_or("");
        const bool hasCustomTitle = saved.customTitle.has_value();
        const std::string customTitleUtf8 =
            saved.customTitle.value_or("");
        const bool hasTitleMode = saved.titleMode.has_value();
        const std::string titleModeUtf8 = saved.titleMode.value_or("");
        const bool hasUserRenamed = saved.userRenamed.has_value();
        const bool userRenamed = saved.userRenamed.value_or(false);
        DesktopWidget widget;
        widget.id = Utf8ToWide(saved.id);
        widget.type = WidgetTypeFromJson(Utf8ToWide(saved.type));
        const snowdesktop::widget_layout_codec::Fields fields{widget.type};
        if (fields.Lua())
        {
            widget.packageId = Utf8ToWide(saved.packageId);
            const auto manifest = widget.packageId.empty() ? LuaWidgetManifest{} : WidgetEngine::GetWidgetManifest(widget.packageId);
            widget.collectionRenderer = manifest.extendsCollection ||
                (!manifest.hasManifest && boundRenderers.contains(saved.id));
            widget.acceptsStorageSources = manifest.acceptsStorageSources;
            widget.packageSourceProvider = Utf8ToWide(saved.packageSourceProvider);
            widget.packageSourceExternalItemId = Utf8ToWide(saved.packageSourceExternalItemId);
            widget.packageSourceUrl = Utf8ToWide(saved.packageSourceUrl);
            CaptureWidgetPackageSource(widget);
        }
        if (fields.Storage())
        {
            widget.dockIconAssetId = saved.dockIconAssetId;
            widget.collectionRendererId = Utf8ToWide(saved.collectionRendererId);
        }
        if (fields.Folder())
        {
            widget.sourceFolderPath = Utf8ToWide(saved.sourceFolderPath);
            widget.sourceDesktopItemKey = Utf8ToWide(saved.sourceDesktopItemKey);
        }

        if (titleUtf8.empty())
        {
            if (widget.type == DesktopWidgetType::LuaScript)
            {
                widget.title =
                    WidgetEngine::GetWidgetDisplayName(widget.packageId);
                if (widget.title.empty())
                    widget.title = widget.packageId;
            }
            else if (widget.type == DesktopWidgetType::Guide)
                widget.title = _LW("app.guide.title");
            else if (fields.Stack())
                widget.title.clear();
            else if (widget.type == DesktopWidgetType::CollectionGroup)
                widget.title = _LW("widget.collection_group");
            else if (widget.type == DesktopWidgetType::FileGroup)
                widget.title = _LW("widget.file_group");
            else
                widget.title =
                    widget.type == DesktopWidgetType::FileCategories
                        ? _LW("widget.desktop_files")
                    : widget.type == DesktopWidgetType::FolderMapping
                        ? _LW("widget.folder_mapping")
                        : _LW("widget.collection");
        }
        else
        {
            widget.title = Utf8ToWide(titleUtf8);
        }

        snowdesktop::widget_layout_codec::RestorePlacement(saved, widget, Utf8ToWide);
        widget.showOnHoverOnly = saved.showOnHoverOnly;
        widget.positionLocked = saved.positionLocked;
        widget.keepWhenDesktopHidden = saved.keepWhenDesktopHidden;
        if (fields.Storage())
        {
            widget.showTitle = saved.showTitle.value_or(true);
            widget.privacyMode = saved.privacyMode;
            widget.singleCellIconMode = saved.singleCellIconMode;
            widget.titleBarCollapsed = saved.titleBarCollapsed;
            widget.titleBarExpandOnHover = saved.titleBarExpandOnHover;
            widget.scrollOffset = std::max(0, saved.scrollOffset);
            if (fields.HasTabs()) widget.tabScrollOffset = std::max(0, saved.tabScrollOffset);
            if (fields.Group()) widget.dissolveWhenSingle = saved.dissolveWhenSingle;
            if (fields.Collection())
            {
                widget.demoIconCategory = Utf8ToWide(saved.demoIconCategory);
                widget.scrollContainerMode = saved.scrollContainerMode;
                widget.largeFolderTitleless = snowdesktop::collection_titleless_rules::ResolveStoredMode(
                    document.collectionLargeFolderTitleless, saved.largeFolderTitleless);
                widget.bottomBarHover = saved.bottomBarHover.value_or(true);
            }
            if (fields.DesktopFiles())
            {
                widget.autoCollect = saved.autoCollect;
                for (const auto& category : saved.autoCollectCategoryIds)
                    widget.autoCollectCategoryIds.push_back(Utf8ToWide(category));
            }
            if (fields.HasCategories())
                for (const auto& id : saved.categoryTabOrder)
                    widget.categoryTabOrder.push_back(Utf8ToWide(id));
            snowdesktop::widget_layout_codec::RestoreSort(saved, widget);
            widget.listMode = saved.listMode;
            widget.listColumns = std::clamp(saved.listColumns, 1, 4);
            if (fields.HasFanPopup()) widget.fanPopup = saved.fanPopup;
            if (hasTrustedDetailColumns)
            {
                widget.detailShowModified = saved.detailShowModified;
                widget.detailShowType = saved.detailShowType;
                widget.detailShowSize = saved.detailShowSize;
            }
            else if (saved.showDetails)
            {
                widget.detailShowModified = true;
                widget.detailShowType = true;
                widget.detailShowSize = true;
            }
            snowdesktop::list_detail_rules::DividerPositions positions;
            if (hasTrustedDetailPositions)
            {
                positions.modified = saved.detailModifiedPosition.value_or(
                    snowdesktop::list_detail_rules::
                        kDefaultModifiedPosition);
                positions.type = saved.detailTypePosition.value_or(
                    snowdesktop::list_detail_rules::kDefaultTypePosition);
                positions.size = saved.detailSizePosition.value_or(
                    snowdesktop::list_detail_rules::kDefaultSizePosition);
            }
            else
            {
                positions = snowdesktop::list_detail_rules::
                    LegacyWidthsToPositions(
                        saved.detailModifiedWidth.value_or(160.0f),
                        saved.detailTypeWidth.value_or(120.0f),
                        saved.detailSizeWidth.value_or(90.0f));
            }
            positions = snowdesktop::list_detail_rules::NormalizePositions(
                widget.detailShowModified,
                widget.detailShowType,
                widget.detailShowSize,
                positions);
            widget.detailModifiedPosition = positions.modified;
            widget.detailTypePosition = positions.type;
            widget.detailSizePosition = positions.size;
            widget.showDetails = snowdesktop::list_detail_rules::
                HasMetadataColumns(
                    widget.detailShowModified,
                    widget.detailShowType,
                    widget.detailShowSize);
            widget.listColumns = snowdesktop::list_detail_rules::ListColumns(widget);
            if (fields.HasFileView()) widget.dateHeaders = saved.dateHeaders;
            if (widget.type == DesktopWidgetType::FileCategories &&
                !hasTrustedWidgetContentOptions)
            {
                // These fields existed in legacy files but were ignored by the
                // standalone desktop-files component and were therefore always
                // saved as false.  Preserve the old visible UI on first upgrade.
                widget.showFileCategories = true;
                widget.showSearchBox = true;
            }
            else
            {
                if (fields.HasFileView()) widget.showFileCategories = saved.showFileCategories;
                if (fields.HasTabs()) widget.showSearchBox = saved.showSearchBox;
            }
        }

        if (hasTrustedWidgetTitleMode && hasTitleMode)
        {
            if (titleModeUtf8 == "custom")
            {
                widget.customTitle = Utf8ToWide(
                    hasCustomTitle ? customTitleUtf8 : titleUtf8);
                widget.title = widget.customTitle;
            }
            else
            {
                widget.customTitle.clear();
            }
        }
        else if (hasUserRenamed && userRenamed)
        {
            // Legacy layouts only set this flag reliably when it is true.
            widget.customTitle = Utf8ToWide(
                hasCustomTitle ? customTitleUtf8 : titleUtf8);
            widget.title = widget.customTitle;
        }
        else if (!titleUtf8.empty())
        {
            bool usesDefaultTitle = false;
            switch (widget.type)
            {
            case DesktopWidgetType::Collection:
                usesDefaultTitle = Locale::Instance().IsTranslationValue(
                    L10N_KEY("widget.collection"), widget.title);
                break;
            case DesktopWidgetType::CollectionGroup:
                usesDefaultTitle = Locale::Instance().IsTranslationValue(
                    L10N_KEY("widget.collection_group"), widget.title);
                break;
            case DesktopWidgetType::FileGroup:
                usesDefaultTitle = Locale::Instance().IsTranslationValue(
                    L10N_KEY("widget.file_group"), widget.title);
                break;
            case DesktopWidgetType::FileCategories:
                usesDefaultTitle = Locale::Instance().IsTranslationValue(
                    L10N_KEY("widget.desktop_files"), widget.title);
                break;
            case DesktopWidgetType::Guide:
                usesDefaultTitle = Locale::Instance().IsTranslationValue(
                    L10N_KEY("app.guide.title"), widget.title);
                break;
            case DesktopWidgetType::LuaScript:
                usesDefaultTitle = WidgetEngine::IsWidgetDefaultName(
                    widget.packageId, widget.title);
                break;
            case DesktopWidgetType::FolderMapping:
            default:
                break;
            }
            if (!usesDefaultTitle)
                widget.customTitle = widget.title;
            else if (fields.Lua())
                widget.title = WidgetEngine::GetWidgetDisplayName(widget.packageId);
        }
        widget.userRenamed = !widget.customTitle.empty();
        snowdesktop::widget_layout_codec::RestoreMembers(saved, widget, Utf8ToWide, ToUpperInvariant);
        if (fields.HasItemOrder())
        {
            std::unordered_set<std::wstring> seen;
            std::vector<std::wstring> unique;
            for (auto& key : widget.itemKeys)
            {
                key = ToUpperInvariant(key);
                if (!key.empty() && seen.insert(key).second)
                    unique.push_back(key);
            }
            widget.itemKeys = std::move(unique);
        }

        widgets_.push_back(std::move(widget));
        if (widgets_.back().type == DesktopWidgetType::FolderMapping &&
            !widgets_.back().sourceFolderPath.empty())
        {
            auto preservedIt = preservedFolderEntries.find(
                ToUpperInvariant(widgets_.back().id));
            if (preservedIt != preservedFolderEntries.end() &&
                _wcsicmp(preservedIt->second.sourceFolderPath.c_str(),
                    widgets_.back().sourceFolderPath.c_str()) == 0)
            {
                widgets_.back().folderEntries =
                    std::move(preservedIt->second.entries);
                preservedFolderEntries.erase(preservedIt);
            }
            if (!initialShellReadPending_)
                EnumerateFolderMappingEntries(widgets_.back());
        }
    }

    // Normalize grouped-widget membership after every referenced widget is loaded.
    {
        std::unordered_set<std::wstring> claimedCollections;
        std::unordered_set<std::wstring> claimedFileSources;
        for (auto& group : widgets_)
        {
            if (group.type == DesktopWidgetType::CollectionGroup)
            {
                std::vector<std::wstring> validChildren;
                for (const auto& childId : group.childWidgetIds)
                {
                    const size_t childIndex = FindWidgetIndexById(childId);
                    if (childIndex >= widgets_.size() ||
                        widgets_[childIndex].type != DesktopWidgetType::Collection ||
                        !claimedCollections.insert(childId).second)
                        continue;
                    validChildren.push_back(childId);
                }
                group.childWidgetIds = std::move(validChildren);
                group.activeCategoryId =
                    snowdesktop::collection_group_rules::ResolveActiveItem(
                        group.childWidgetIds, group.activeCategoryId);
                continue;
            }
            if (group.type == DesktopWidgetType::FileGroup)
            {
                std::vector<std::wstring> validChildren;
                for (const auto& childId : group.childWidgetIds)
                {
                    const size_t childIndex = FindWidgetIndexById(childId);
                    if (childIndex >= widgets_.size())
                        continue;
                    const DesktopWidgetType type =
                        widgets_[childIndex].type;
                    if ((type != DesktopWidgetType::FileCategories &&
                         type != DesktopWidgetType::FolderMapping) ||
                        !claimedFileSources.insert(childId).second)
                        continue;
                    validChildren.push_back(childId);
                }
                group.childWidgetIds = std::move(validChildren);
                group.activeCategoryId =
                    snowdesktop::collection_group_rules::ResolveActiveItem(
                        group.childWidgetIds, group.activeCategoryId);
                continue;
            }
            if (group.type != DesktopWidgetType::LuaStack) group.childWidgetIds.clear();
        }
    }

    snowdesktop::lua_stack::Normalize(widgets_);
    snowdesktop::lua_stack::Dissolve(widgets_);
    for (auto& widget : widgets_) ConfigureWidgetGridLimits(widget);
    widgetManifests.reset();
    restoreWidgets.Finish();

    // Ensure widget-owned items have layout records (they're not in the JSON items array)
    extern inline int SlotFromCell(const std::vector<GridPage>& pages, const GridCell& cell);
    for (auto& w : widgets_)
    {
        for (auto& key : w.itemKeys)
        {
            auto upper = ToUpperInvariant(key);
            if (layoutRecords_.count(upper) == 0)
            {
                LayoutRecord rec;
                rec.cell = w.gridCell;
                rec.span = {1, 1};
                rec.hasGrid = true;
                rec.legacySlot = SlotFromCell(gridPages_, w.gridCell);
                layoutRecords_[upper] = rec;
            }
        }
    }

    // Load Dock references. "ref" intentionally differs from desktop item
    // "key" in the serialized document.
    for (const auto& saved : document.dockEntries)
    {
        DockEntry entry = snowdesktop::dock_layout_codec::Restore(saved, widgets_, Utf8ToWide, ToUpperInvariant);
        if (!entry.reference.empty() &&
            !(entry.type == DockEntryType::DesktopItem &&
                snowdesktop::shell_item_visibility::IsAlwaysHidden(
                    entry.reference)))
        {
            dockEntries_.push_back(std::move(entry));
        }
    }

    std::erase_if(dockEntries_, [&](const DockEntry& entry) {
        if (!IsWidgetDockEntryType(entry.type))
            return false;
        const size_t widgetIndex =
            FindWidgetIndexById(entry.reference);
        if (widgetIndex >= widgets_.size())
            return true;
        if (entry.type == DockEntryType::Collection || entry.type == DockEntryType::FolderMapping ||
            entry.type == DockEntryType::DesktopFiles)
        {
            for (auto& group : widgets_)
            {
                if (group.type != (entry.type == DockEntryType::Collection
                        ? DesktopWidgetType::CollectionGroup : DesktopWidgetType::FileGroup))
                    continue;
                std::erase(
                    group.childWidgetIds,
                    entry.reference);
                group.activeCategoryId =
                    snowdesktop::
                        collection_group_rules::
                            ResolveActiveItem(
                                group.childWidgetIds,
                                group.activeCategoryId);
            }
            return false;
        }
        return IsGroupedWidget(
            widgets_[widgetIndex]);
    });

    // A Desktop Files member cannot own the storage directory or the folder
    // that contains it. Drop stale references before the first file read.
    namespace contentDirectory = snowdesktop::desktop_content_directory;
    const std::filesystem::path storage = contentDirectory::Directory(
        generalSettings_.dockContentStorageDirectory);
    if (!storage.empty())
    {
        // Layouts from before the managed root was recorded can establish
        // ownership through an existing binding into the configured directory.
        if (desktopContentManagedDirectory_.empty() && !generalSettings_.UsesContentStorage() &&
            contentDirectory::ValidDirectory(storage.wstring()))
        {
            const auto isStored = [&](const std::wstring& key) {
                return contentDirectory::IsTopLevelFile(storage, key);
            };
            const bool hasStoredReference = std::ranges::any_of(dockEntries_, [&](const DockEntry& entry) {
                return entry.type == DockEntryType::DesktopItem && isStored(entry.reference);
            }) || std::ranges::any_of(widgets_, [&](const DesktopWidget& widget) {
                return (widget.type == DesktopWidgetType::Collection || widget.type == DesktopWidgetType::FileCategories) &&
                    std::ranges::any_of(widget.itemKeys, isStored);
            });
            if (hasStoredReference) desktopContentManagedDirectory_ = storage.wstring();
        }
        const auto isStorageContainer = [&](const std::wstring& key) {
            const std::filesystem::path path(key);
            return path.is_absolute() && snowdesktop::desktop_content_directory::Contains(
                path.lexically_normal(), storage.lexically_normal());
        };
        for (auto& widget : widgets_)
        {
            if (widget.type != DesktopWidgetType::FileCategories ||
                (!generalSettings_.nativeStorageWidgetsEnabled && !IsDockContentWidget(widget))) continue;
            std::vector<std::wstring> invalid;
            for (const auto& key : widget.itemKeys)
                if (isStorageContainer(key)) invalid.push_back(key);
            for (const auto& missing : widget.missingItems)
                if (isStorageContainer(missing.key)) invalid.push_back(missing.key);
            snowdesktop::desktop_membership_recovery::Forget(widget, invalid);
        }
    }
    NormalizeDockRecycleBinPosition();

    std::unordered_set<std::wstring> storedKeys;
    for (const auto& widget : widgets_)
    {
        if (!snowdesktop::widget_layout_codec::Fields{widget.type}.OwnsItems()) continue;
        for (const auto& key : widget.itemKeys)
            storedKeys.insert(ToUpperInvariant(key));
        for (const auto& missing : widget.missingItems)
            if (snowdesktop::IsStandardDesktopIconClsid(missing.key))
                storedKeys.insert(ToUpperInvariant(missing.key));
    }

    // Dock coordinates are not desktop pages. Migrate both current Dock
    // entries and layouts previously polluted by a normalized Dock pseudo-page.
    std::unordered_set<std::wstring> legacyDockPageCandidates;
    for (auto& entry : dockEntries_)
    {
        if (IsWidgetDockEntryType(entry.type))
        {
            entry.keepOnDesktop = false;
            size_t widgetIndex = FindWidgetIndexById(entry.reference);
            if (widgetIndex >= widgets_.size()) continue;
            DesktopWidget& widget = widgets_[widgetIndex];
            if (!widget.gridCell.pageId.empty() && widget.gridCell.pageId != kDockPageId)
                legacyDockPageCandidates.insert(widget.gridCell.pageId);
            widget.gridCell = { kDockPageId, 0, 0 };
            // The mapping moves to the Dock while its directory entries keep their own placements.
            if (widget.type == DesktopWidgetType::FolderMapping) continue;
            for (const auto& key : widget.itemKeys)
            {
                auto record = layoutRecords_.find(ToUpperInvariant(key));
                if (record == layoutRecords_.end()) continue;
                if (!record->second.cell.pageId.empty() &&
                    record->second.cell.pageId != kDockPageId)
                    legacyDockPageCandidates.insert(record->second.cell.pageId);
                record->second.cell = { kDockPageId, 0, 0 };
                record->second.span = { 1, 1 };
                record->second.hasGrid = true;
            }
            continue;
        }

        if (entry.type != DockEntryType::DesktopItem || entry.keepOnDesktop) continue;
        const auto key = ToUpperInvariant(entry.reference);
        storedKeys.insert(key);
        auto record = layoutRecords_.find(key);
        if (record == layoutRecords_.end()) continue;
        if (!record->second.cell.pageId.empty() &&
            record->second.cell.pageId != kDockPageId)
            legacyDockPageCandidates.insert(record->second.cell.pageId);
        record->second.cell = { kDockPageId, 0, 0 };
        record->second.span = { 1, 1 };
        record->second.hasGrid = true;
    }

    // Recover placements previously saved in the Dock page without an owner.
    for (auto& [key, record] : layoutRecords_)
    {
        if (record.cell.pageId != kDockPageId || storedKeys.contains(key)) continue;
        record.cell = {};
        record.legacySlot = -1;
    }

    for (const auto& candidate : legacyDockPageCandidates)
    {
        if (candidate.empty() || candidate == kDockPageId) continue;
        bool hasDesktopContent = std::any_of(widgets_.begin(), widgets_.end(),
            [&](const DesktopWidget& widget) {
                return widget.gridCell.pageId == candidate;
            });
        if (!hasDesktopContent)
        {
            hasDesktopContent = std::any_of(layoutRecords_.begin(), layoutRecords_.end(),
                [&](const auto& pair) {
                    return !storedKeys.contains(pair.first) &&
                        pair.second.hasGrid && pair.second.cell.pageId == candidate;
                });
        }
        if (hasDesktopContent || savedPageNames_.contains(candidate)) continue;
        std::erase(savedPageIds_, candidate);
        savedPageColumns_.erase(candidate);
        savedPageRows_.erase(candidate);
    }

    quickNavigation_->tabOrder.clear();
    quickNavigation_->tabOrder.reserve(document.navTabOrder.size());
    for (const auto& id : document.navTabOrder)
        quickNavigation_->tabOrder.push_back(Utf8ToWide(id));
    EnsureNavTabOrder();
    NormalizePageIds();
    releasePreservedEntries();
}

/**
 * @brief 将所有项目、组件和页面的网格布局信息持久化到 JSON 文件。
 *
 * 写入内容包括：首选监视器、页面列表、桌面项（排除组件所属项）以及所有组件的完整定义。
 */
void DesktopApp::CancelDeferredLayoutSave()
{
    if (controlHwnd_) KillTimer(controlHwnd_, kLayoutScrollSaveTimerId);
    layoutScrollSave_.Clear();
}

void DesktopApp::DeferScrollLayoutSave()
{
    if (layoutReload_.Pending() || !desktopItemsReady_ || gridPages_.empty())
        return;
    ++layoutSaveRevision_;
    layoutSavePending_ = true;
    const auto now = snowdesktop::LayoutScrollSave::Clock::now();
    const bool alreadyDue = layoutScrollSave_.Due(now);
    const unsigned delay = layoutScrollSave_.Request(now);
    // Once due, leave its timer queued. Repeated scroll/commit requests must
    // not continually reset it just before dispatch.
    if (alreadyDue) return;
    if (!controlHwnd_ || !SetTimer(controlHwnd_, kLayoutScrollSaveTimerId,
            delay, nullptr))
    {
        // Preserve pending state during a drag if a timer cannot be armed;
        // the normal commit/backup/exit boundary will retry the current model.
        if (!snowdesktop::CanFlushScrollLayout(
                reloading_, dragSession_.HasContext(),
                dragDropController_.IsTransportActive(),
                widgetAction_ != WidgetAction::None))
        {
            CancelDeferredLayoutSave();
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Layout, L"Scroll layout save timer unavailable; layout remains pending",
                DiagnosticLogLevel::Warning);
        }
        else
            SaveLayoutSlots(true, true);
    }
}

void DesktopApp::RequestLayoutSave()
{
    DeferScrollLayoutSave();
}

bool DesktopApp::FinishLayoutSave(const snowdesktop::LayoutSaveQueue::Result& result,
    std::uint64_t revision, bool notifyFailure, std::wstring* failureDetail)
{
    // A flush can run inside a newer save. Record the receipt here and
    // let the normal idle delivery path resume migration outside the writer.
    if (desktopContentCheckpoint_.complete && desktopContentCheckpoint_.revision == revision)
        desktopContentCheckpoint_.outcome = result.saved ?
            DesktopContentCheckpoint::Outcome::Saved : DesktopContentCheckpoint::Outcome::Failed;
    const bool current = revision == layoutSaveRevision_;
    if (!current && !failureDetail) return result.saved;
    if (result.saved)
    {
        if (current)
        {
            layoutSavePending_ = false;
            layoutSaveFailureNoticeRevision_.reset();
        }
        return true;
    }
    const auto detail = L"Layout save failed: " + Utf8ToWide(result.error);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Layout, detail.c_str(), DiagnosticLogLevel::Error);
    if (failureDetail) *failureDetail = detail;
    if (!current) return false;
    layoutSavePending_ = true;
    if (notifyFailure && !layoutSaveFailureNoticeRevision_)
    {
        using namespace snowdesktop::operation_feedback;
        layoutSaveFailureNoticeRevision_ = revision;
        Report({
            .messageKey = "app.operation.layoutUnsaved",
            .detail = detail,
            .stillRelevant = [this, revision] {
                return layoutSavePending_ && layoutSaveFailureNoticeRevision_ == revision;
            },
            .presentation = Presentation::Notification,
            .deduplicate = false,
        });
    }
    return false;
}

bool DesktopApp::ConfirmLayoutSaveForExit()
{
    if (exitRequested_ || layoutExitSaveInProgress_) return false;
    layoutExitSaveInProgress_ = true;
    struct ResetFlag
    {
        bool& flag;
        ~ResetFlag() { flag = false; }
    } reset{layoutExitSaveInProgress_};

    while (!layoutReload_.Pending() && desktopItemsReady_ && !gridPages_.empty())
    {
        std::wstring detail;
        if (SaveLayoutSlots(false, false, &detail)) return true;
        // Canceling the upgrade-backup prompt aborts this exit request too.
        if (detail.empty()) return false;

        using namespace snowdesktop::operation_feedback;
        const auto choice = ChooseRecovery(ShellDialogOwnerHwnd(), collectionPopupAppearance_,
            {"app.operation.layoutUnsaved", std::move(detail), 0, true},
            _LW("app.operation.continueWithoutSaving"));
        if (choice != RecoveryChoice::Retry) return choice == RecoveryChoice::Continue;
    }
    return true;
}

void DesktopApp::FlushQueuedLayoutSave()
{
    if (const auto result = layoutSaveQueue_.Flush())
        FinishLayoutSave(*result, queuedLayoutSaveRevision_, false);
}

bool DesktopApp::SaveLayoutSlots(bool notifyFailure, bool background, std::wstring* failureDetail)
{
    // The final save or the decision to proceed without it precedes teardown.
    if (exitRequested_) return false;
    // Only the explicitly scoped gesture setter may defer its next save.
    // Exit and Windows session shutdown (notifyFailure=false) require a synchronous result.
    if (!background && notifyFailure && desktopItemsReady_ &&
        !gridPages_.empty() && !layoutReload_.Pending() &&
        snowdesktop::InteractiveLayoutSave::Consume(this))
    {
        RequestLayoutSave();
        return true;
    }
    CancelDeferredLayoutSave();
    const auto revision = ++layoutSaveRevision_;
    // A backup may already be on disk while Shell still shows the old model.
    // Exit and unrelated settings commits must not overwrite that document.
    if (layoutReload_.Pending())
        return false;
    // Do not replace a loaded layout with incomplete startup/enumeration state.
    if (!desktopItemsReady_ || gridPages_.empty())
        return false;

    if (layoutReload_.DockMigrationPending())
    {
        // The layout owns the base switch, the Dock file owns Last and Other.
        // Repeating this write after an interrupted upgrade is idempotent.
        if (!SaveDockSettings(GetDockSettingsPath().c_str(), dockSettings_))
            return FinishLayoutSave({false, "Could not save merged Dock monitor preferences"},
                revision, notifyFailure, failureDetail);
        layoutReload_.SetDockMigrationPending(false);
    }

    snowdesktop::desktop_membership_recovery::PruneExpired(
        widgets_, snowdesktop::desktop_membership_recovery::NowSeconds());
    // Fence background observations made before this layout transaction.
    ++iconCustomizationRevision_;
    shellModelWork_.Cancel(L"icon-customization-cleanup");
    nextIconCustomizationProbe_ = 0;
    const auto previousAppearanceCount = iconAppearanceOverrides_.size();
    snowdesktop::icon_customization::PruneExpired(iconOverrides_, iconAppearanceOverrides_,
        missingIconTargets_, snowdesktop::icon_customization::NowSeconds());
    iconAppearanceReferencesDirty_ |= previousAppearanceCount != iconAppearanceOverrides_.size();

    if (dockFolderPopupOpen_)
    {
        const auto source = FindWidgetIndexById(dockFolderPopupMappingWidgetId_);
        if (source < widgets_.size())
        {
            if (DockPopupSharesFolderState(widgets_[source]))
                widgets_[source].categoryTabOrder = dockFolderPopupWidget_.categoryTabOrder;
        }
        else
            for (auto& entry : dockEntries_)
            {
                const auto id = std::to_wstring(static_cast<int>(entry.type)) + L":" + ToUpperInvariant(entry.reference);
                if (id == dockFolderPopupSourceId_) entry.categoryTabOrder = dockFolderPopupWidget_.categoryTabOrder;
            }
    }

    layoutSavePending_ = true;
    // Container membership is committed before this persistence boundary.
    // Storage uses ordinary geometry while retaining the desktop appearance.
    // Rendering a temporary drag target never changes this membership.
    RefreshCollectedKeysCache();
    for (auto& item : items_)
        if (item.largeIcon && (snowdesktop::folder_mapping_visibility::HasExplicitOwner(
                item, widgets_, dockEntries_) || item.gridCell.pageId == kDockPageId))
        {
            item.gridSpan = {1, 1};
            if (largeIconEdit_.key == item.layoutKey) largeIconEdit_ = {};
        }
    // Separate from rotating layout snapshots and normal full-backup retention.
    // The on-disk layout still describes the pre-upgrade state at this point.
    if (std::any_of(items_.begin(), items_.end(), [](const auto& item) { return item.largeIcon.has_value(); }))
    {
        const std::filesystem::path data = GetDataDirectoryPath();
        auto state = std::filesystem::path(GetDataStateRootPath());
        if (state.empty()) state = data.parent_path();
        // The user may skip this additional upgrade backup. The actual layout
        // save below still validates and atomically persists the document.
        // Remember that choice only for this data directory and session.
        static std::set<std::filesystem::path> skippedBackups;
        const auto ensureBackup = [&](int generation) {
            const auto identity = data;
            if (skippedBackups.contains(identity)) return true;
            const auto key = std::make_tuple(state, data, generation);
            if (largeIconUpgradeBackups_.contains(key)) return true;
            // A first-time full backup must not copy the live layout while an
            // earlier accepted snapshot is replacing that same file.
            FlushQueuedLayoutSave();
            for (;;)
            {
                const auto backup = snowdesktop::EnsureLargeIconUpgradeBackup(
                    state, data, snowdesktop::ApplicationVersion(), generation);
                if (backup.ok)
                {
                    largeIconUpgradeBackups_.insert(key);
                    return true;
                }
                using snowdesktop::operation_feedback::RecoveryChoice;
                const auto choice = snowdesktop::operation_feedback::ChooseRecovery(
                    ShellDialogOwnerHwnd(), collectionPopupAppearance_,
                    {"app.operation.upgradeBackupFailed", Utf8ToWide(backup.error), 0, true},
                    _LW("app.operation.saveAnyway"));
                if (choice == RecoveryChoice::Retry) continue;
                if (choice == RecoveryChoice::Continue)
                {
                    skippedBackups.insert(identity);
                    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Layout, L"User chose to save without the additional layout upgrade backup",
                        DiagnosticLogLevel::Warning);
                    return true;
                }
                return false;
            }
        };
        if (!ensureBackup(2)) return false;
        if (std::any_of(items_.begin(), items_.end(), [](const auto& item) {
            return item.largeIcon && item.largeIcon->backgroundStyle <= -4;
        }))
        {
            if (!ensureBackup(3)) return false;
        }
    }
    demoCollectionIdentityCache_.clear();
    extern inline const GridPage* FindGridPage(const std::vector<GridPage>& pages, const std::wstring& pageId);
    // A hidden system icon has no live DesktopItem. Keep its last geometry
    // across saves without occupying a cell or resurrecting a removed page.
    std::erase_if(layoutRecords_, [this](const auto& pair) {
        const auto& [key, record] = pair;
        return !record.hasGrid || !key.starts_with(L'{') ||
            !snowdesktop::IsStandardDesktopIconClsid(key) || FindItemIndexByKey(key) < items_.size() ||
            (record.cell.pageId != kDockPageId && std::ranges::find(savedPageIds_, record.cell.pageId) == savedPageIds_.end());
    });
    std::vector<DesktopItem> hiddenSystemIcons;
    for (const auto& [key, record] : layoutRecords_)
    {
        auto& saved = hiddenSystemIcons.emplace_back();
        saved.layoutKey = key;
        saved.gridCell = record.cell;
        saved.gridSpan = record.span;
        saved.largeIcon = record.largeIcon;
        saved.slot = record.legacySlot;
    }
    for (const auto& item : items_)
    {
        if (!item.parsingName.empty())
        {
            // Hidden collection/Dock members keep their return-position record,
            // but must not recreate a page that the visible layout reclaimed.
            if (!item.name.empty() && !IsItemInAnyWidget(item))
                RememberSavedPageId(item.gridCell.pageId);
            LayoutRecord record;
            record.cell = item.gridCell;
            record.span = item.gridSpan;
            record.largeIcon = item.largeIcon;
            record.hasGrid = true;
            record.legacySlot = item.slot;
            layoutRecords_[item.layoutKey] = record;
        }
    }

    std::vector<const DesktopItem*> sorted;
    for (const auto& item : items_) sorted.push_back(&item);
    for (const auto& item : hiddenSystemIcons) sorted.push_back(&item);
    std::sort(sorted.begin(), sorted.end(), [](const DesktopItem* a, const DesktopItem* b) {
        if (a->gridCell.pageId != b->gridCell.pageId) return a->gridCell.pageId < b->gridCell.pageId;
        if (a->gridCell.column != b->gridCell.column) return a->gridCell.column < b->gridCell.column;
        return a->gridCell.row < b->gridCell.row;
    });

    for (const auto& page : gridPages_)
    {
        savedPageColumns_[page.id] = page.columns;
        savedPageRows_[page.id] = page.rows;
    }

    std::unordered_set<std::wstring> unusedDragPages;
    if (!temporaryDragPageGuides_.empty())
        for (const auto& widget : widgets_)
            if (temporaryDragPageGuides_.contains(widget.id) &&
                !savedPageNames_.contains(widget.gridCell.pageId) && !PageHasContent(widget.gridCell.pageId, false))
                unusedDragPages.insert(widget.gridCell.pageId);
    std::vector<std::wstring> pagesToWrite;
    pagesToWrite.reserve(savedPageIds_.size());
    for (const auto& pageId : savedPageIds_)
        if (!pageId.empty() && pageId != kDockPageId && !unusedDragPages.contains(pageId))
            pagesToWrite.push_back(pageId);
    if (pagesToWrite.empty() && !gridPages_.empty())
    {
        const GridPage* firstPage = GetFirstPageGridPage();
        if (firstPage) pagesToWrite.push_back(firstPage->id);
    }

    std::ostringstream overrides;
    overrides << "[";
    bool firstOverride = true;
    for (const auto& [target, asset] : iconOverrides_)
    {
        if (!firstOverride) overrides << ",";
        firstOverride = false;
        overrides << "{\"target\":\"" << JsonEscapeUtf8(target)
            << "\",\"asset\":\"" << asset << "\"}";
    }
    overrides << "]";
    std::ostringstream appearances; appearances << "[";
    bool firstAppearance = true;
    for (const auto& [target, record] : iconAppearanceOverrides_)
    {
        if (!firstAppearance) appearances << ",";
        firstAppearance = false;
        appearances << "{\"target\":\"" << JsonEscapeUtf8(target)
            << "\",\"name\":\"" << JsonEscapeUtf8(record.name)
            << "\",\"themeId\":\"" << JsonEscapeUtf8(Utf8ToWide(record.themeId))
            << "\",\"followGlobalTheme\":" << (record.followGlobalTheme ? "true" : "false")
            << ",\"style\":" << snowdesktop::icon_appearance::EncodeStyle(record.settings) << "}";
    }
    appearances << "]";
    std::vector<snowdesktop::layout_storage::MissingIconTargetRecord> missingIcons;
    for (const auto& [target, since] : missingIconTargets_)
        missingIcons.push_back({WideToUtf8(target), since});
    std::ostringstream file;

    file << "{\n  \"layoutSchemaVersion\": 1"
         << ",\n  \"mergedDockReservationVersion\": 1"
         << ",\n  \"widgetTitleSchemaVersion\": 1"
         << ",\n  \"widgetContentOptionsSchemaVersion\": 4";
    if (readoutLayoutOwned_ || !generalSettings_.statusBar.pendingReadoutMigration)
        file << ",\n  \"readoutLayoutVersion\": 1";
    if (desktopAutoArrangeMode_)
        file << ",\n  \"desktopAutoArrangeMode\": " << *desktopAutoArrangeMode_
             << ",\n  \"desktopAutoArrangeAscending\": " << (desktopAutoArrangeAscending_ ? "true" : "false");
    file << ",\n  \"firstPageMonitor\": \"" << JsonEscapeUtf8(firstPageMonitorId_)
         << "\",\n  \"lastPageMonitor\": \""  << JsonEscapeUtf8(lastPageMonitorId_)
         << "\",\n  \"dockEnabled\": " << (generalSettings_.dockEnabled ? "true" : "false")
         << ",\n  \"dockLayout\": " << snowdesktop::layout_storage::SerializeDockLayout(dockSettings_, dockSettings_.monitorVisibility)
         << ",\n  \"iconOverrides\": " << overrides.str()
         << ",\n  \"iconBeautifyOverrides\": " << appearances.str()
         << ",\n  \"missingIconTargets\": " << snowdesktop::layout_storage::SerializeMissingIconTargets(missingIcons)
         << ",\n  \"itemFontSizeCu\": " << itemFontSizeCu_
         << ",\n  \"listItemFontSizeCu\": " << listItemFontSizeCu_
         << ",\n  \"fanTitleFontSizeCu\": " << fanTitleFontSizeCu_
         << ",\n  \"itemFontWeight\": " << static_cast<int>(itemFontWeight_)
         << ",\n  \"desktopTitleLines\": " << desktopTitleLines_
         << ",\n  \"largeFolderTitleLines\": " << largeFolderTitleLines_
         << ",\n  \"scrollingTitleLines\": " << scrollingTitleLines_
         << ",\n  \"titleEllipsis\": " << (titleEllipsis_ ? "true" : "false")
         << ",\n  \"iconSpacing\": " << iconSpacingScale_
         << ",\n  \"scrollingIconSpacingY\": " << scrollingIconSpacingYScale_
         << ",\n  \"listRowSpacing\": " << listRowSpacingScale_
         << ",\n  \"iconSizePercent\": " << snowdesktop::item_layout_rules::IconSizePercent(itemIconSizeScale_)
         << ",\n  \"desktopIconOpacity\": " << desktopIconOpacity_
         << ",\n  \"exposedWidgetIconOpacity\": " << exposedWidgetIconOpacity_
         << ",\n  \"titleOpacity\": " << itemTitleRenderer_.desktopEffects.opacity
         << ",\n  \"titleShadowStrength\": " << itemTitleRenderer_.desktopEffects.shadowStrength
         << ",\n  \"exposedWidgetTitleOpacity\": " << itemTitleRenderer_.widgetEffects.opacity
         << ",\n  \"exposedWidgetTitleShadowStrength\": " << itemTitleRenderer_.widgetEffects.shadowStrength
         << ",\n  \"shortcutArrowMode\": " << shortcutArrowMode_
         << ",\n  \"groupComponentBadges\": " << (groupComponentBadges_ ? "true" : "false")
         << ",\n  \"iconBeautifyEnabled\": " << (iconBeautifySettings_.enabled ? "true" : "false")
         << ",\n  \"beautifyFileThumbnails\": " << (beautifyFileThumbnails_ ? "true" : "false")
         << ",\n  \"iconShadowFan\": " << (iconShadows_.fan ? "true" : "false")
         << ",\n  \"iconShadowDock\": " << (iconShadows_.dock ? "true" : "false")
         << ",\n  \"iconShadowDockThumbnailBadge\": " << (iconShadows_.dockThumbnailBadge ? "true" : "false")
         << ",\n  \"iconShadowExposedWidget\": " << (iconShadows_.exposedWidget ? "true" : "false")
         << ",\n  \"iconShadowDesktop\": " << (iconShadows_.desktop ? "true" : "false")
         << ",\n  \"iconShadowPopup\": " << (iconShadows_.popup ? "true" : "false")
         << ",\n  \"iconShadowQuickNavigation\": " << (iconShadows_.quickNavigation ? "true" : "false")
         << ",\n  \"iconShadowSubject\": " << (iconShadows_.subject ? "true" : "false")
         << ",\n  \"iconShadowStrengthsAreRelative\": true"
         << ",\n  \"iconShadowFanStrength\": " << iconShadows_.fanStrength
         << ",\n  \"iconShadowDockStrength\": " << iconShadows_.dockStrength
         << ",\n  \"iconShadowDockThumbnailBadgeStrength\": " << iconShadows_.dockThumbnailBadgeStrength
         << ",\n  \"iconShadowExposedWidgetStrength\": " << iconShadows_.exposedWidgetStrength
         << ",\n  \"iconShadowDesktopStrength\": " << iconShadows_.desktopStrength
         << ",\n  \"iconShadowPopupStrength\": " << iconShadows_.popupStrength
         << ",\n  \"iconShadowQuickNavigationStrength\": " << iconShadows_.quickNavigationStrength
         << ",\n  \"iconShadowSubjectStrength\": " << iconShadows_.subjectStrength
         << ",\n  \"iconBeautifyPreset\": " << static_cast<int>(iconBeautifySettings_.preset)
         << ",\n  \"iconBeautifyGlassEnabled\": " << (iconBeautifySettings_.glassEnabled ? "true" : "false")
         << ",\n  \"iconBeautifyGlassBlurRadius\": " << iconBeautifySettings_.glassBlurRadius
         << ",\n  \"iconBeautifyEdgeHighlightEnabled\": " << (iconBeautifySettings_.edgeHighlightEnabled ? "true" : "false")
         << ",\n  \"iconBeautifyEdgeHighlightWidth\": " << iconBeautifySettings_.edgeHighlightWidth
         << ",\n  \"iconBeautifyEdgeHighlightStrength\": " << iconBeautifySettings_.edgeHighlightStrength
         << ",\n  \"iconBeautifyEdgeLight\": " << snowdesktop::EncodeEdgeLight(iconBeautifySettings_.edgeLight)
         << ",\n  \"iconBeautifyMode\": " << iconBeautifySettings_.mode
         << ",\n  \"iconBeautifyBackgroundSource\": " << iconBeautifySettings_.backgroundSource
         << ",\n  \"iconBeautifyBackgroundGradient\": " << snowdesktop::EncodePanelGradient(iconBeautifySettings_.backgroundGradient)
         << ",\n  \"iconBeautifyFilterMode\": " << iconBeautifySettings_.filterMode
         << ",\n  \"iconBeautifyBgOpacity\": " << iconBeautifySettings_.backgroundOpacity
         << ",\n  \"iconBeautifyGradientEnabled\": " << (iconBeautifySettings_.gradientEnabled ? "true" : "false")
         << ",\n  \"iconBeautifyGradientDirection\": " << iconBeautifySettings_.gradientDirection
         << ",\n  \"iconBeautifyBgStartR\": " << iconBeautifySettings_.backgroundStartR
         << ",\n  \"iconBeautifyBgStartG\": " << iconBeautifySettings_.backgroundStartG
         << ",\n  \"iconBeautifyBgStartB\": " << iconBeautifySettings_.backgroundStartB
         << ",\n  \"iconBeautifyBgEndR\": " << iconBeautifySettings_.backgroundEndR
         << ",\n  \"iconBeautifyBgEndG\": " << iconBeautifySettings_.backgroundEndG
         << ",\n  \"iconBeautifyBgEndB\": " << iconBeautifySettings_.backgroundEndB
         << ",\n  \"iconBeautifyShape\": " << static_cast<int>(iconBeautifySettings_.shape)
         << ",\n  \"iconBeautifyContentScale\": " << iconBeautifySettings_.contentScale
         << ",\n  \"iconBeautifyTextureHighlightStrength\": " << iconBeautifySettings_.textureHighlightStrength
         << ",\n  \"iconBeautifyTextureHighlightSize\": " << iconBeautifySettings_.textureHighlightSize
         << ",\n  \"iconBeautifyTextureHighlightAngle\": " << iconBeautifySettings_.textureHighlightAngle
         << ",\n  \"iconBeautifyTextureShadeStrength\": " << iconBeautifySettings_.textureShadeStrength
         << ",\n  \"iconBeautifyTextureEdgeHighlight\": " << iconBeautifySettings_.textureEdgeHighlight
         << ",\n  \"iconBeautifyFilterEnabled\": " << (iconBeautifySettings_.filterEnabled ? "true" : "false")
         << ",\n  \"iconBeautifyFilterStrength\": " << iconBeautifySettings_.filterStrength
         << ",\n  \"iconBeautifyFilterTintR\": " << iconBeautifySettings_.filterTintR
         << ",\n  \"iconBeautifyFilterTintG\": " << iconBeautifySettings_.filterTintG
         << ",\n  \"iconBeautifyFilterTintB\": " << iconBeautifySettings_.filterTintB
         << ",\n  \"iconBeautifyOutlineEnabled\": " << (iconBeautifySettings_.outlineEnabled ? "true" : "false")
         << ",\n  \"iconBeautifyOutlineWidth\": " << iconBeautifySettings_.outlineWidth
         << ",\n  \"iconBeautifyOutlineOpacity\": " << iconBeautifySettings_.outlineOpacity
         << ",\n  \"iconBeautifyOutlineR\": " << iconBeautifySettings_.outlineR
         << ",\n  \"iconBeautifyOutlineG\": " << iconBeautifySettings_.outlineG
         << ",\n  \"iconBeautifyOutlineB\": " << iconBeautifySettings_.outlineB
         << ",\n  \"iconBeautifyShadowStrength\": " << iconBeautifySettings_.shadowStrength
         << ",\n  \"pages\": [\n";
    for (size_t i = 0; i < pagesToWrite.size(); ++i)
    {
        const GridPage* page = FindGridPage(gridPages_, pagesToWrite[i]);
        int columns = page != nullptr ? page->columns : 0;
        int rows = page != nullptr ? page->rows : 0;
        if (page == nullptr)
        {
            auto colIt = savedPageColumns_.find(pagesToWrite[i]);
            auto rowIt = savedPageRows_.find(pagesToWrite[i]);
            if (colIt != savedPageColumns_.end()) columns = colIt->second;
            if (rowIt != savedPageRows_.end()) rows = rowIt->second;
        }
        const auto name = savedPageNames_.find(pagesToWrite[i]);
        snowdesktop::layout_geometry_codec::WritePage(file, pagesToWrite[i], page ? page->monitorId : L"",
            columns, rows, name == savedPageNames_.end() ? nullptr : &name->second, JsonEscapeUtf8);
        file << (i + 1 == pagesToWrite.size() ? "\n" : ",\n");
    }
    file << "  ],\n  \"items\": [\n";
    // Widget lists own membership. Keep an item record when it also carries
    // desktop appearance intent, so a stored member survives disk reload with
    // its complete large-icon configuration and return geometry.
    std::unordered_set<std::wstring> widgetOwnedKeys;
    for (auto& w : widgets_)
    {
        if (!snowdesktop::widget_layout_codec::Fields{w.type}.OwnsItems()) continue;
        for (auto& k : w.itemKeys)
            if (!k.empty())
                widgetOwnedKeys.insert(ToUpperInvariant(k));
    }

    bool firstItem = true;
    for (size_t i = 0; i < sorted.size(); ++i)
    {
        const auto* it = sorted[i];
        if (widgetOwnedKeys.count(ToUpperInvariant(it->layoutKey)) && !it->largeIcon) continue;
        if (!firstItem) file << ",\n";
        firstItem = false;
        snowdesktop::layout_geometry_codec::WriteItem(file, *it, JsonEscapeUtf8);
    }
    if (!firstItem) file << "\n";
    file << "  ],\n  \"widgets\": [\n";
    snowdesktop::widget_source_capture::CaptureForSave(widgets_,
        WidgetEngine::ListWidgetPackages, WideToUtf8, Utf8ToWide,
        snowdesktop::SnowDesktopSteamCommunityItemUrl);
    bool firstWidget = true;
    for (const auto& widget : widgets_)
    {
        if (temporaryDragPageGuides_.contains(widget.id)) continue;
        if (!firstWidget) file << ",\n";
        firstWidget = false;
        snowdesktop::widget_layout_codec::Write(file, widget, JsonEscapeUtf8, WideToUtf8);
    }
    if (!firstWidget) file << "\n";
    file << "  ],\n  \"dockEntries\": [\n";
    auto orderedDockEntries = snowdesktop::dock_folder_rules::EntriesInUserOrder(dockEntries_);
    if (dragSession_.DockOrderPreview() == DragSession::DockFreeOrderPreview::AddedQuickSearch)
        std::erase_if(orderedDockEntries, [](const auto* entry) { return entry->type == DockEntryType::QuickSearch; });
    for (size_t i = 0; i < orderedDockEntries.size(); ++i)
    {
        const DockEntry& entry = *orderedDockEntries[i];
        snowdesktop::dock_layout_codec::Write(file, entry, JsonEscapeUtf8);
        file << (i + 1 == orderedDockEntries.size() ? "\n" : ",\n");
    }
    file << "  ],\n";
    if (!desktopContentManagedDirectory_.empty())
        file << "  \"desktopContentRoot\": \""
             << JsonEscapeUtf8(desktopContentManagedDirectory_) << "\",\n";
    if (!nativePageGrids_.empty())
    {
        file << "  \"nativeWidgetGrids\": [\n";
        size_t written = 0;
        for (const auto& [id, dimensions] : nativePageGrids_)
        {
            snowdesktop::layout_geometry_codec::WritePage(file, id, L"", dimensions.columns,
                dimensions.rows, nullptr, JsonEscapeUtf8);
            file << (++written == nativePageGrids_.size() ? "\n" : ",\n");
        }
        file << "  ],\n";
    }
    if (!desktopContentFileIdentities_.empty())
    {
        file << "  \"desktopContentFileIdentities\": {";
        bool firstIdentity = true;
        for (const auto& [key, identity] : desktopContentFileIdentities_)
        {
            if (!firstIdentity) file << ", ";
            firstIdentity = false;
            file << "\"" << JsonEscapeUtf8(key) << "\": \"" << identity << "\"";
        }
        file << "},\n";
    }
    file << "  \"navTabOrder\": [";
    for (size_t i = 0; i < quickNavigation_->tabOrder.size(); ++i)
    {
        file << "\"" << JsonEscapeUtf8(quickNavigation_->tabOrder[i]) << "\"";
        if (i + 1 != quickNavigation_->tabOrder.size()) file << ", ";
    }
    file << "]\n}\n";
    const bool changedDesktop = snowdesktop::debug_profile::Enabled() &&
        snowdesktop::debug_profile::Current().configuration.pendingDesktopChange;
    // Only copied paths and serialized data cross the worker boundary. Model
    // access, rollback-sensitive callers and recovery prompts stay on the UI.
    auto write = [path = std::filesystem::path(GetLayoutPath()), contents = file.str(), changedDesktop] {
        snowdesktop::LayoutSaveQueue::Result result;
        result.saved = changedDesktop
            ? snowdesktop::layout_storage::SaveReboundDocument(path, contents, &result.error)
            : snowdesktop::layout_storage::SaveDocument(path, contents, &result.error);
        return result;
    };
    if (background && !changedDesktop)
    {
        queuedLayoutSaveRevision_ = revision;
        if (layoutSaveQueue_.Submit(write, [this, revision, notifyFailure](auto result) {
                FinishLayoutSave(result, revision, notifyFailure);
            }, controlHwnd_ ? controlHwnd_ : hwnd_, kBackgroundShellReadyMessage))
            return true; // Accepted snapshot; pending clears only on completion.
    }
    auto result = layoutSaveQueue_.SaveNow(std::move(write));
    if (result.saved)
        result.saved = snowdesktop::debug_profile::AcknowledgeDesktopChange(result.error);
    return FinishLayoutSave(result, revision, notifyFailure, failureDetail);
}

/**
 * @brief 将 JSON 字符串转换为组件类型枚举。
 * @param type 类型字符串（不区分大小写）。
 * @return 对应的 DesktopWidgetType 枚举值。
 */
DesktopWidgetType DesktopApp::WidgetTypeFromJson(const std::wstring& type) const
{
    return snowdesktop::widget_layout_codec::TypeFromName(type);
}

/**
 * @brief 将组件类型枚举转换为 JSON 字符串。
 * @param type 组件类型。
 * @return 对应的字符串表示。
 */
std::wstring DesktopApp::WidgetTypeToJson(DesktopWidgetType type) const
{
    return snowdesktop::widget_layout_codec::TypeName(type);
}
