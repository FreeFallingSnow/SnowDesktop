#pragma once

#include "widget_author_profile.h"
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>

namespace snowdesktop::widget_authoring
{

struct PreviewRenderRequest
{
    std::filesystem::path sourceDirectory;
    std::filesystem::path outputPng;
    int columns = 1;
    int rows = 1;
    unsigned dpi = 96;
    std::string locale = "en-US";
    std::string theme = "dark";
    std::string appearance = "dark";
    std::string dataState = "ready";
    std::string surface = "desktop";
    int barThickness = 0;
    std::filesystem::path backgroundImage;
    int canvasSize = 0;
    int padding = 0;
    bool contentOnly = false;
    // Private host preview input in component-local pixels; -1 disables hover.
    int hoverX = -1;
    int hoverY = -1;
    std::unordered_map<std::string, std::string> storage;
    std::optional<PreviewProfileOptions> profile;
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
    int barThickness = 0;
    std::filesystem::path backgroundImage;
    bool contentOnly = false;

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
