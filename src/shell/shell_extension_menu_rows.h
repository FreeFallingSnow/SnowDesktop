#pragma once
#include "common/l10n.h"
#include "shell_extension_menu.h"
#include "ui/menu/menu_builtin_icon.h"
#include "ui/menu/menu_label.h"
#include <algorithm>
#include <iterator>
#include <tuple>

namespace snowdesktop::shell_extensions::presentation_detail
{
enum class BuiltinFilePosition
{
    StartPin,
    QuickAccessOrFavorites,
    Compress,
    Extract,
    Other,
};

inline BuiltinFilePosition BuiltinFilePositionForVerb(std::string_view verb)
{
    const auto key = StateCommandLower(verb);
    if (const auto* pair = StatePairForVerb(key))
    {
        if (pair->id == "state:start-pin") return BuiltinFilePosition::StartPin;
        if (pair->id == "state:home-pin" || pair->id == "state:file-favorite")
            return BuiltinFilePosition::QuickAccessOrFavorites;
    }
    if (key == StartPinCommand) return BuiltinFilePosition::StartPin;
    if (key == CompressToCommand || key == "windows.compressto") return BuiltinFilePosition::Compress;
    if (IsBuiltinFileExtractKey(key)) return BuiltinFilePosition::Extract;
    return BuiltinFilePosition::Other;
}

inline const wchar_t* BuiltinFileGlyph(std::string_view verb)
{
    const auto key = StateCommandLower(verb);
    if (key == "pintostartscreen" || key == "pintohome") return L"\uF601"; // pin
    if (key == "unpinfromstartscreen" || key == "unpinfromhome") return L"\uF603"; // pin_off
    if (key == "pintohomefile") return L"\uF70F"; // star
    if (key == "unpinfromhomefile") return L"\uEBA5"; // star_dismiss
    if (key == CompressToCommand || key == "windows.compressto") return L"\uF435"; // folder_zip
    if (IsBuiltinFileExtractKey(key)) return L"\uE651"; // folder_arrow_up
    if (key == CompressZipCommand || key == Compress7zCommand || key == CompressTarCommand)
        return L"\uF139"; // archive
    if (key == CompressOptionsCommand) return L"\uF587"; // options
    return nullptr;
}

inline menu_icon::BuiltinIcon BuiltinFileIcon(std::string_view verb)
{
    const auto key = StateCommandLower(verb);
    if (key == "pintostartscreen" || key == "pintohome") return menu_icon::BuiltinIcon::WindowsFilePin;
    if (key == "pintohomefile") return menu_icon::BuiltinIcon::WindowsFileFavorite;
    return menu_icon::BuiltinIcon::None;
}

inline MenuLabel BuiltinFileLabel(std::string_view verb)
{
    const auto key = StateCommandLower(verb);
    constexpr struct
    {
        std::string_view verb;
        const char* translation;
        wchar_t accessKey;
    } captions[] = {
        {"pintostartscreen", "settings.contextMenu.pinToStart", L'P'},
        {StartPinCommand, "settings.contextMenu.pinToStart", L'P'},
        {"unpinfromstartscreen", "app.menu.unpinFromStart", L'N'},
        {"pintohome", "app.menu.pinToQuickAccess", L'Q'},
        {"unpinfromhome", "app.menu.unpinFromQuickAccess", L'U'},
        {"pintohomefile", "app.menu.addToFavorites", L'F'},
        {"unpinfromhomefile", "app.menu.removeFromFavorites", L'F'},
        {"extract", "app.menu.archive.extractAll", L'T'},
        {"windows.compressedfile.extract", "app.menu.archive.extractAll", L'T'},
        {CompressToCommand, "app.menu.archive.compressTo", 0},
        {"windows.compressto", "app.menu.archive.compressTo", 0},
        {CompressOptionsCommand, "app.menu.archive.otherOptions", 0},
    };
    for (const auto& caption : captions)
    {
        if (key != caption.verb) continue;
        MenuLabel result{_LW(caption.translation), caption.accessKey};
        if (caption.accessKey)
        {
            result.text += L" (";
            result.text += caption.accessKey;
            result.text += L')';
        }
        return result;
    }
    if (key == CompressZipCommand) return {_LFW("app.menu.archive.formatFile", L"ZIP"), 0};
    if (key == Compress7zCommand) return {_LFW("app.menu.archive.formatFile", L"7z"), 0};
    if (key == CompressTarCommand) return {_LFW("app.menu.archive.formatFile", L"TAR"), 0};
    return {};
}

inline const wchar_t* CommandGlyph(std::string_view verb)
{
    if (StatePairForVerb(verb)) return L"\uF601";
    const auto key = StateCommandLower(verb);
    if (key == "link" || key == "open" || key == "openwith") return L"\uF582";
    if (key == "sendto") return L"\uF699";
    if (key == "includeinlibrary") return L"\uF418";
    if (key == "cut") return L"\uF33A";
    if (key == "copy") return L"\uF32B";
    if (key == "paste" || key == "pastelink") return L"\uF2D5";
    if (key == "delete") return L"\uF34C";
    if (key == "rename") return L"\uF669";
    if (key == "properties") return L"\uF6A9";
    return nullptr;
}
template<class Item>
inline void RemoveEmptySeparators(std::vector<Item>& items)
{
    auto output = items.begin();
    for (auto input = items.begin(); input != items.end(); ++input)
    {
        if (input->separator && (output == items.begin() || std::prev(output)->separator)) continue;
        if (output != input) *output = std::move(*input);
        ++output;
    }
    if (output != items.begin() && std::prev(output)->separator) --output;
    items.erase(output, items.end());
}
// Display reconciliation may accept ownership metadata arriving later. This
// comparison must never replace ResolveCommand's exact execution reference.
template<class Left, class Right>
inline bool SameDisplayReference(const Left& left, const Right& right)
{
    return std::get<0>(left) == std::get<0>(right) &&
        std::get<1>(left) == std::get<1>(right) &&
        std::get<2>(left) == std::get<2>(right) &&
        std::get<3>(left) == std::get<3>(right) &&
        (std::get<4>(left).empty() || std::get<4>(right).empty() ||
         std::get<4>(left) == std::get<4>(right));
}
inline bool SameDisplayEntry(const Entry& left, const Entry& right)
{
    return !left.separator && !right.separator && SameDisplayReference(
        std::tie(left.provider, left.key, left.label, left.native, left.registration),
        std::tie(right.provider, right.key, right.label, right.native, right.registration));
}
inline bool RootBefore(const Entry& left, const Entry& right)
{
    // Ownership is filled asynchronously and must not change display order.
    // Apply the same ordering to previews, source payloads and cached aggregates.
    const int title = CompareStringOrdinal(left.label.c_str(), -1, right.label.c_str(), -1, TRUE);
    if (title == CSTR_LESS_THAN) return true;
    if (title == CSTR_GREATER_THAN) return false;
    return std::tie(left.provider, left.key, left.label, left.native) <
        std::tie(right.provider, right.key, right.label, right.native);
}
inline bool SameEntry(const Entry& left, const Entry& right)
{
    return std::tie(left.provider, left.key, left.registration, left.label, left.enabled,
               left.checked, left.separator, left.native, left.width, left.height,
               left.pixels, left.accessKey, left.imageLogicalSize) ==
        std::tie(right.provider, right.key, right.registration, right.label, right.enabled,
               right.checked, right.separator, right.native, right.width, right.height,
               right.pixels, right.accessKey, right.imageLogicalSize) &&
        left.children.size() == right.children.size() &&
        std::equal(left.children.begin(), left.children.end(), right.children.begin(), SameEntry);
}
inline Entry MergeEntry(const Entry& previous, Entry next, bool wasPending)
{
    if (next.pixels.empty())
    {
        next.width = previous.width;
        next.height = previous.height;
        next.pixels = previous.pixels;
        next.imageLogicalSize = previous.imageLogicalSize;
    }
    if (wasPending || next.native) return next;

    // Preserve already displayed children and their order while supplementing
    // the aggregate/source tree. Multiplicity is counted within each payload.
    auto children = previous.children;
    std::vector<bool> used(children.size(), false);
    bool divider = false;
    for (auto& child : next.children)
    {
        if (child.separator) { divider = true; continue; }
        size_t match = 0;
        while (match < children.size() &&
               (used[match] || !SameDisplayEntry(children[match], child))) ++match;
        if (match < children.size())
        {
            children[match] = MergeEntry(children[match], std::move(child), false);
            used[match] = true;
        }
        else
        {
            if (divider && !children.empty() && !children.back().separator)
            {
                Entry separator; separator.separator = true;
                children.push_back(std::move(separator)); used.push_back(true);
            }
            children.push_back(std::move(child)); used.push_back(true);
        }
        divider = false;
    }
    next.children = std::move(children);
    return next;
}
} // namespace snowdesktop::shell_extensions::presentation_detail
