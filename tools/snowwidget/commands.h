#pragma once

#include <string_view>

namespace snowdesktop::authoring
{
// One syntax source for --help, command discovery and individual docs entries.
struct Command
{
    std::string_view name;
    std::string_view arguments;
};

inline constexpr Command commands[] = {
    {"docs", "[--list [kind [prefix]] | --search words... | name... | --all [kind] | --check]"},
    {"locales", "[--host SnowDesktop.exe]"},
    {"api-contract", ""},
    {"system-contract", ""},
    {"view-contract", ""},
    {"inspect", "<package-directory>"},
    {"lint", "<package-directory>"},
    {"quality", "<package-directory>"},
    {"test", "<package-directory>"},
    {"profile", "<package-directory> <new-output-directory> [--seconds 1..60]"
        " [--warmup-seconds 0..30]"
        " [--workload idle|redraw]"
        " [--interval-ms 8..1000]"
        " [--modules lua,render,...]"
        " [--input-sample-every 1..1000]"
        " [--scope-cpu]"
        " [--offline]"
        " [preview options]"},
    {"preview", "<package-directory> <output.png> [--columns N]"
        " [--rows N]"
        " [--single] [--panel-only] [--dock-layout multi-island|single-island]"
        " [--cell-ratio default|W:H]"
        " [--dpi N]"
        " [--canvas-size N]"
        " [--padding N]"
        " [--locale CODE]"
        " [--appearance dark|light|glass-dark|glass-light|glass-transparent|acrylic-dark|acrylic-light]"
        " [--theme dark|light]"
        " [--data-state ready|empty|loading|error|stale|permission-denied]"
        " [--background image-file]"
        " [--content-only]"
        " [--surface desktop|panel|dialog|popover|status-bar|status-panel|dock|dock-horizontal|dock-vertical|dock-panel|dock-panel-vertical|floating]"
        " [--floating-id ID]"
        " [--corner-radius PX]"
        " [--bar-thickness 16..192]"
        " [--merged]"
        " [--hover-x PX --hover-y PX [--pressed]] [--scroll KEY=PX|end] [--bar-choice ID] [--variant ID] [--history JSON]"
        " [--panel-width PX]"
        " [--panel-height PX]"
        " [--time-ms UNIX_MS] [--elapsed-ms 0..3600000]"
        " [--storage key=value]"
        " [--host SnowDesktop.exe]"},
    {"permissions", "<package-directory>"},
    {"preview-native", "<collection|collection-group|file-group|file-categories|folder-mapping|calendar-panel|control-panel|tray-panel|resource-panel|status-bar|all> <output-directory>"
        " [--dpi N]"
        " [--locale CODE]"
        " [--appearance dark|light|glass-dark|glass-light|glass-transparent|acrylic-dark|acrylic-light]"
        " [--background image-file]"
        " [--transparent]"
        " [--content-only]"
        " [--icon-preset none|default|transparent-glass|dark-glass|light-glass]"
        " [--icon-only]"
        " [--canvas-width N]"
        " [--canvas-height N]"
        " [--padding N]"
        " [--host SnowDesktop.exe]"},
    {"gpu-diagnostics", "<new-output.jsonl> [--samples 2..120]"
        " [--interval-ms 250..5000]"},
    {"validate", "<package-directory>"},
    {"pack", "<package-directory> <output.snowwidget> [--host SnowDesktop.exe]"
        " [--previous-package <archive.snowwidget>]"},
    {"verify-install", "<archive.snowwidget> [--host SnowDesktop.exe]"
        " [--previous-package <archive.snowwidget>]"},
    {"publish-local", "<package-directory> <catalog-directory>"},
};
}
