#pragma once

#include "ui/menu/modern_menu.h"
#include "ui/menu/submenu_entrance.h"
#include "ui/render/ui_animation_scheduler.h"
#include "widget/preview/widget_preview_stage.h"
#include "widget/runtime/widget_bar_placement.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace snowdesktop::component_preview
{

namespace detail
{

/** Pixel-center coverage for the antialiased rounded-rectangle rasterizer. */
float RoundedRectangleCoverage(float sampleX, float sampleY,
    float left, float top, float right, float bottom, float radius);

std::uint32_t ComposeSurfacePixel(std::uint32_t rgb, COLORREF background,
    float controlCoverage, unsigned materialAlpha, unsigned contentAlpha,
    float panelCoverage);

} // namespace detail

struct Bitmap
{
    int width = 0;
    int height = 0;
    /// Premultiplied BGRA pixels, stored top-down.
    std::vector<std::uint32_t> pixels;
    // The menu paints its pointer outside the cached component bitmap.
    RECT barTarget{};
    bool verticalBar = false;
};

struct WallpaperBackdropCaptureResult
{
    widget_preview::Wallpaper wallpaper;
    RECT desktopBounds{};
};

using WallpaperBackdropCaptureHandler = std::function<
    WallpaperBackdropCaptureResult(const RECT&, DWORD,
        const std::atomic_bool*)>;

enum class ApplyKind
{
    None,
    Collection,
    CollectionGroup,
    FileGroup,
    FileCategories,
    FolderMapping,
    LuaScript,
};

/** Settings represented by one preview page and applied by its explicit button. */
struct ApplySettings
{
    ApplyKind kind = ApplyKind::None;
    std::wstring packageId;
    int columns = 1;
    int rows = 1;
    bool listMode = false;
    bool scrollContainerMode = false;
    bool singleCellIconMode = false;
    bool largeFolderTitleless = false;
    bool dateHeaders = false;
    bool showFileCategories = false;
    bool showSearchBox = false;
    /// Offline render fixture only; never applied when creating a widget.
    bool previewPrivacyMode = false;
    /// Registered ordinary settings to validate again before creating a Lua instance.
    std::string creationPresetId;
    std::string barChoice;
    int barVisibility = kAllBarMonitorRoles;
    /// Keeps the selected authored size so adding can resolve the current page again.
    std::string sizeVariantId;
    WidgetBarPosition barPosition = WidgetBarPosition::Desktop;
};

enum class OptionSetting
{
    ListMode,
    ScrollContainerMode,
    LargeFolderTitleless,
    DateHeaders,
    ShowFileCategories,
    ShowSearchBox,
    BarSide,
};

/** A same-size setting rendered as a two-choice control under the preview. */
struct Option
{
    OptionSetting setting = OptionSetting::ListMode;
    std::wstring label;
    std::wstring offLabel;
    std::wstring onLabel;
};

/** Location of the component viewport within the complete preview card stage. */
struct StagePlacement
{
    int canvasWidth = 0;
    int canvasHeight = 0;
    int offsetX = 0;
    int offsetY = 0;
    bool lightTheme = false;
    const widget_preview::Wallpaper* wallpaper = nullptr;
    bool transparent = false;
};

struct Card
{
    std::wstring title;
    std::wstring description;
    std::wstring sizeLabel;
    int columns = 2;
    int rows = 2;
    /// Exact physical pixel size of the component frame on the target grid.
    int previewWidth = 0;
    int previewHeight = 0;
    bool lightStage = false;
    /// Optional fixed stage shared by the full card and component crop.
    std::shared_ptr<const widget_preview::Wallpaper> stageWallpaper;
    /// Use the current Windows wallpaper for the card or the bar material.
    bool useDesktopWallpaperStage = false;
    /// Screen coordinates of the source bar sample, when the card previews a bar.
    std::optional<RECT> barBackdropBounds;
    /// Includes component/mode/DPI/menu theme/personalization identity.
    std::wstring cacheKey;
    /// Called only after the exact final card viewport is known.
    std::function<Bitmap(int width, int height, UINT dpi,
        const StagePlacement& stage,
        const ApplySettings& settings, bool hovered)> render;
    ApplySettings applySettings;
    std::vector<Option> options;
    std::wstring applyLabel;
};

struct Model
{
    std::wstring title;
    std::wstring introduction;
    std::wstring resizeHint;
    std::wstring applyLabel;
    std::vector<Card> cards;
    /// Page selected when a newly identified preview model is first shown.
    std::size_t initialCard = 0;

    bool Empty() const { return title.empty() || cards.empty(); }
};

/** Non-activating companion window shown next to the component menu. */
class Window
{
public:
    using ApplyHandler = std::function<void(const ApplySettings&)>;

    explicit Window(WallpaperBackdropCaptureHandler captureHandler = {},
        UiAnimationScheduler* animationScheduler = nullptr);
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    /** Start the menu-scoped Wallpaper Engine capture before a preview opens. */
    void PrefetchDesktopWallpaperBackdrop(HWND owner, POINT screenPoint);
    bool Show(const Model& model, const modern_menu::HoverInfo& anchor,
        HWND owner, UINT dpi, bool lightTheme, ApplyHandler onApply,
        modern_menu::Appearance appearance =
            modern_menu::Appearance::FollowSystem,
        modern_menu::SubmenuEntranceSettings entrance = {});
    /** Switch an open preview after the same dwell delay as a submenu. */
    void ScheduleShow(const Model& model, const modern_menu::HoverInfo& anchor);
    /** Cancel a pending preview switch. */
    void CancelScheduledShow();
    void Hide();
    void Close();
    bool IsOpen() const;
    HWND Handle() const { return hwnd_; }
    const std::vector<POINT>& CommittedPositionsForTesting() const
    {
        return committedPositions_;
    }
    RECT OptionBoundsForTesting(
        OptionSetting setting, bool value) const;
    RECT ApplyBoundsForTesting() const { return applyRect_; }
    RECT CardBoundsForTesting() const { return cardRect_; }
    RECT PreviewBoundsForTesting() const { return previewRect_; }
    RECT MetadataBoundsForTesting() const { return metadataRect_; }
    RECT CloseBoundsForTesting() const { return closeRect_; }
    RECT PreviousBoundsForTesting() const { return previousButton_; }
    RECT PreviousGlyphBoundsForTesting() const
    {
        return previousGlyphRect_;
    }
    RECT NextBoundsForTesting() const { return nextButton_; }
    RECT NextGlyphBoundsForTesting() const { return nextGlyphRect_; }
    bool BlurEnabledForTesting() const { return blurEnabled_; }
    bool HasWallpaperEngineCacheForTesting() const
    {
        return wallpaperEngineCache_ &&
            !wallpaperEngineCache_->pixels.empty();
    }
    bool WaitingForWallpaperEngineFrameForTesting() const
    {
        return waitingForWallpaperEngineFrame_;
    }
    std::size_t CardFrameCacheBytesForTesting() const
    {
        return cardFrameCacheBytes_;
    }
    void SetPaintObserverForTesting(std::function<void(const std::uint32_t*, int, int)> observer)
    {
        paintObserverForTesting_ = std::move(observer);
    }

private:
    enum class WallpaperBackdropLoadResult
    {
        Ready,
        WaitingForCapture,
    };

    bool EnsureCreated(HWND owner);
    bool ShowModel(Model model, const modern_menu::HoverInfo& anchor);
    bool ShowCurrent();
    bool RenderCurrent(bool playEntrance = false);
    bool PresentEntrance(double remaining);
    bool AdvanceEntrance();
    void FinishEntrance();
    void CancelEntrance();
    WallpaperBackdropLoadResult LoadDesktopWallpaperBackdrop();
    void StartWallpaperEngineBackdropCapture(const RECT& monitorBounds);
    void FinishWallpaperEngineBackdropCapture(UINT_PTR generation);
    void CancelWallpaperEngineBackdropCapture();
    void SelectRelative(int delta);
    void SetOption(OptionSetting setting, bool value);
    void ApplyCurrent();
    void StartHoverTimer(UINT delay);
    std::wstring ModelIdentity(const Model& model) const;
    void ApplyWindowAppearance();
    POINT ResolvePosition(const RECT& menuBounds, UINT dpi, int placementHeight) const;
    static LRESULT CALLBACK WindowProc(
        HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

    HWND hwnd_ = nullptr;
    std::function<void(const std::uint32_t*, int, int)> paintObserverForTesting_;
    int width_ = 0;
    int height_ = 0;
    Model model_;
    size_t currentCard_ = 0;
    std::wstring modelIdentity_;
    modern_menu::HoverInfo anchor_;
    RECT previousButton_{};
    RECT nextButton_{};
    RECT pagerRect_{};
    RECT cardRect_{};
    RECT previewRect_{};
    RECT metadataRect_{};
    RECT applyRect_{};
    RECT closeRect_{};
    RECT previousGlyphRect_{};
    RECT nextGlyphRect_{};
    struct OptionHit
    {
        RECT bounds{};
        OptionSetting setting = OptionSetting::ListMode;
        bool value = false;
    };
    std::vector<OptionHit> optionHits_;
    UINT dpi_ = USER_DEFAULT_SCREEN_DPI;
    bool lightTheme_ = true;
    bool blurEnabled_ = true;
    struct OpeningFrame;
    std::unique_ptr<OpeningFrame> opening_;
    UiAnimationScheduler* animationScheduler_ = nullptr;
    UiScheduleToken entranceFrame_ = 0;
    modern_menu::SubmenuEntranceSettings entranceSettings_;
    int menuPanelPaddingDip_ = modern_menu::kSubmenuPanelPaddingDip;
    int panelRadiusDip_ = 10;
    bool pointerTracking_ = false;
    bool componentHovered_ = false;
    ApplyHandler onApply_;
    Model pendingModel_;
    modern_menu::HoverInfo pendingAnchor_;
    UINT_PTR hoverTimer_ = 0;
    UINT_PTR nextHoverTimerId_ = 0;
    struct CachedCardFrame
    {
        Bitmap bitmap;
        std::uint64_t lastUse = 0;
    };
    std::unordered_map<std::wstring, CachedCardFrame> cardFrameCache_;
    std::size_t cardFrameCacheBytes_ = 0;
    std::uint64_t cardFrameUseSerial_ = 0;
    widget_preview::Wallpaper desktopWallpaper_;
    RECT desktopWallpaperBounds_{};
    struct WallpaperEngineCaptureState
    {
        std::uint64_t policyRevision = 0;
        std::atomic_bool cancelled = false;
        std::mutex mutex;
        widget_preview::Wallpaper wallpaper;
        RECT requestedBounds{};
        RECT desktopBounds{};
        ULONGLONG deadline = 0;
        UINT_PTR generation = 0;
        bool completed = false;
    };
    std::shared_ptr<WallpaperEngineCaptureState>
        wallpaperEngineCaptureState_;
    WallpaperBackdropCaptureHandler wallpaperBackdropCaptureHandler_;
    std::shared_ptr<const widget_preview::Wallpaper>
        wallpaperEngineCache_;
    RECT wallpaperEngineCacheBounds_{};
    std::shared_ptr<const widget_preview::Wallpaper>
        desktopWallpaperEngineFrame_;
    bool waitingForWallpaperEngineFrame_ = false;
    std::vector<POINT> committedPositions_;
};

} // namespace snowdesktop::component_preview
