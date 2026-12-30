#pragma once

#include <windows.h>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

struct PersonalizationSettings;
namespace snowdesktop::component_preview { struct Bitmap; }

namespace snowdesktop::choice_dialog
{
enum class Tone { Normal, Destructive, Warning, CommandLinks };

struct Action
{
    int id;
    std::wstring label;
};

struct Details
{
    std::wstring label;
    std::wstring text;
};

// Everything needed after entering a nested message loop is owned by the request.
struct Request
{
    std::wstring title;
    std::wstring content;
    std::vector<Action> actions;
    Tone tone = Tone::Normal;
    int defaultId = IDCANCEL;
    std::optional<POINT> anchor;
    std::wstring caption = L"SnowDesktop";
    std::function<void(HWND)> opened;
    std::vector<std::wstring> options;
    // Emphasis follows keyboard focus by default, but an explicit primary
    // action need not be the safe initial Enter action.
    std::optional<int> primaryId;
    std::optional<Details> details;
    // Only the bar menu's layout target picker opts in. Other confirmations
    // (including disabling Dock) remain cancellation-only for private input.
    bool desktopStyleScope = false;
};

// A snapshot describes the current thread's live dialog. Previews and consent
// workers are independent of the desktop input session.
struct ActiveDialog
{
    std::string id;
    std::wstring title;
    RECT bounds{};
    bool light = false;
    bool highContrast = false;
    bool canDismiss = false;
    unsigned repeatCount = 0;
    std::wstring layout, applyHere, applyAll;
};

std::optional<ActiveDialog> Inspect();
bool Dismiss(const std::string& id);
bool SelectDesktopStyleScope(const std::string& id, bool allMonitors);

// Reentrant requests activate the original dialog and return IDCANCEL.
// Closing, interrupted presentation and creation failure all return IDCANCEL.
// A list requires an explicit selection before IDOK can be returned.
int Show(HWND owner, const PersonalizationSettings& appearance, Request request,
    std::size_t* selected = nullptr);
bool Confirm(HWND owner, const PersonalizationSettings& appearance,
    std::wstring title, std::wstring content, std::wstring accept, std::wstring cancel,
    Tone tone = Tone::Normal, std::optional<POINT> anchor = {});

component_preview::Bitmap Preview(const PersonalizationSettings& appearance,
    Request request, unsigned dpi, bool expandDetails = false);
}
