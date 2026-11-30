#pragma once

#include "drag_drop/clipboard_text_file.h"
#include "drag_drop/external_drop_content.h"

#include <array>
#include <optional>
#include <windows.h>

namespace snowdesktop::clipboard_menu_actions
{
using clipboard_text_file::Format;

struct SaveAction
{
    UINT command;
    std::optional<Format> textFormat;
    const wchar_t* glyph;
    bool recognizeImage = false;

    constexpr std::wstring_view Extension() const
    {
        return textFormat ? clipboard_text_file::Extension(*textFormat) : L".png";
    }
};

inline constexpr std::array kSaveActions{
    SaveAction{41076, Format::Text, L"\uE557"},      // document_text_20_regular
    SaveAction{41077, Format::Markdown, L"\uF378"}, // document_20_regular
    SaveAction{41078, Format::Json, L"\uF2EF"},      // code_20_regular
    SaveAction{41079, Format::Html, L"\uF45A"},      // globe_20_regular
    SaveAction{41081, Format::Text, L"\uE557", true}, // document_text_20_regular
    SaveAction{41080, std::nullopt, L"\uF488"},      // image_20_regular
};

inline const SaveAction* Find(UINT command)
{
    for (const auto& action : kSaveActions)
        if (action.command == command) return &action;
    return nullptr;
}

inline bool AcceptsContent(const SaveAction& action,
    const external_drop_content::ClipboardContentFormats& content)
{
    if (content.image) return action.recognizeImage || !action.textFormat;
    if (action.recognizeImage) return false;
    const auto format = action.textFormat;
    return format && (content.text || (content.html && clipboard_text_file::SupportsRichText(*format)));
}
}
