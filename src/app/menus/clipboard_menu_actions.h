#pragma once

#include "drag_drop/clipboard_text_file.h"
#include "drag_drop/external_drop_content.h"
#include "ui/menu/menu_fluent_glyphs.h"

#include <array>
#include <optional>
#include <windows.h>

namespace snowdesktop::clipboard_menu_actions
{
using clipboard_text_file::Format;

enum class OcrOutput { None, Clipboard, TextFile };

struct Action
{
    UINT command;
    std::optional<Format> textFormat;
    const wchar_t* glyph;
    OcrOutput ocrOutput = OcrOutput::None;

    constexpr bool UsesOcr() const { return ocrOutput != OcrOutput::None; }

    constexpr std::wstring_view Extension() const
    {
        return textFormat ? clipboard_text_file::Extension(*textFormat) : L".png";
    }
};

inline constexpr std::array kActions{
    Action{41076, Format::Text, L"\uE557"},      // document_text_20_regular
    Action{41077, Format::Markdown, L"\uF378"}, // document_20_regular
    Action{41078, Format::Json, L"\uF2EF"},      // code_20_regular
    Action{41079, Format::Html, L"\uF45A"},      // globe_20_regular
    Action{41082, std::nullopt, menu_fluent_glyphs::kCopy, OcrOutput::Clipboard},
    Action{41081, Format::Text, L"\uE557", OcrOutput::TextFile}, // document_text_20_regular
    Action{41080, std::nullopt, L"\uF488"},      // image_20_regular
};

inline const Action* Find(UINT command)
{
    for (const auto& action : kActions)
        if (action.command == command) return &action;
    return nullptr;
}

inline bool AcceptsContent(const Action& action,
    const external_drop_content::ClipboardContentFormats& content)
{
    if (content.image) return action.UsesOcr() || !action.textFormat;
    if (action.UsesOcr()) return false;
    const auto format = action.textFormat;
    return format && (content.text || (content.html && clipboard_text_file::SupportsRichText(*format)));
}
}
