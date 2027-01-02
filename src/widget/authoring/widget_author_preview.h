#pragma once

#include "widget_author_profile.h"
#include "widget_preview_grid.h"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace snowdesktop::widget_authoring
{

struct PreviewRenderRequest
{
    std::filesystem::path sourceDirectory;
    std::filesystem::path outputPng;
    int columns = 1;
    int rows = 1;
    unsigned dpi = 96;
    std::optional<PreviewCellRatio> cellRatio;
    std::string locale = "en-US";
    std::string theme = "dark";
    std::string appearance = "dark";
    std::string dataState = "ready";
    std::string surface = "desktop";
    std::string floatingId;
    std::string barChoice;
    std::string variant;
    int barThickness = 0;
    bool merged = false;
    std::optional<bool> singleIsland;
    bool panelOnly = false;
    std::optional<int> panelCornerRadius;
    int panelWidth = 0;
    int panelHeight = 0;
    std::filesystem::path backgroundImage;
    int canvasSize = 0;
    int padding = 0;
    bool contentOnly = false;
    // Component-local pixels; -1 disables hover.
    int hoverX = -1;
    int hoverY = -1;
    bool pressed = false;
    std::string historyJson;
    std::string scrollKey;
    int scrollOffset = 0;
    std::optional<std::int64_t> timeMs;
    std::optional<int> elapsedMs;
    std::unordered_map<std::string, std::string> storage;
    std::optional<PreviewProfileOptions> profile;
};

struct PreviewTooltip
{
    std::string key;
    std::wstring title;
    std::wstring text;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

struct PreviewOpener
{
    std::string surface;
    int x, y, width, height;
};

struct PreviewImage
{
    std::filesystem::path output;
    std::string surface;
    int width = 0, height = 0;
    int placementX = 0, placementY = 0;
    int componentWidth = 0, componentHeight = 0;
    std::optional<PreviewCellRatio> ratio;
    int cellWidth = 0, cellHeight = 0;
    int barThickness = 0;
    bool merged = false;
    std::optional<bool> singleIsland;
    std::optional<PreviewOpener> opener;
};

struct PreviewPanelLayout
{
    bool showHeader;
    int x, y, width, height;
};

struct PreviewRenderResult
{
    bool ok = false;
    std::string stage;
    std::string error;
    std::filesystem::path outputPng;
    int width = 0;
    int height = 0;
    int componentWidth = 0;
    int componentHeight = 0;
    int canvasSize = 0;
    int padding = 0;
    int placementX = 0;
    int placementY = 0;
    int placementWidth = 0;
    int placementHeight = 0;
    int cornerRadius = 0;
    std::optional<int> requestedCornerRadius;
    int columns = 0;
    int rows = 0;
    unsigned dpi = 0;
    std::string locale;
    std::string theme;
    std::string appearance;
    int contentTheme = -1;
    std::string foregroundTheme;
    std::string dataState;
    std::string surface = "desktop";
    std::string floatingId;
    std::string barChoice;
    std::string variant;
    int barThickness = 0;
    bool merged = false;
    std::optional<bool> singleIsland;
    std::filesystem::path backgroundImage;
    bool contentOnly = false;

    std::vector<PreviewImage> variants;
    std::optional<PreviewOpener> opener;
    std::optional<PreviewPanelLayout> panelLayout;
    std::optional<PreviewTooltip> tooltip;
    struct ScrollState
    {
        std::string key;
        int offset = 0;
        int maximum = 0;
        bool horizontal = false;
    };
    std::vector<ScrollState> scrolls;
    std::string pointerState;
    std::string pointerTarget;
    std::optional<std::int64_t> timeMs;
    std::optional<int> elapsedMs;
    std::optional<PreviewProfileResult> performance;
    std::string ToJson() const;
};

/** Render one validated development package through WidgetEngine API v2. */
PreviewRenderResult RenderWidgetPreview(
    const PreviewRenderRequest& request);

/**
 * Handle SnowDesktop's private out-of-process authoring render command.
 * Returns the command exit code and sets handled only when the switch exists.
 */
int TryRunWidgetAuthorPreviewHostCommand(bool& handled);
std::optional<int> TryRunWidgetAuthorInstallCommand();
bool CheckWidgetArchiveInstallation(const std::filesystem::path& archive,
    std::string& error);

} // namespace snowdesktop::widget_authoring
