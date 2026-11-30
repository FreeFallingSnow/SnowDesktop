#pragma once

#include <string>
#include <string_view>

namespace snowdesktop::clipboard_text_file
{
enum class Format { Text, Markdown, Json, Html };

constexpr std::wstring_view Extension(Format format)
{
    switch (format)
    {
    case Format::Text: return L".txt";
    case Format::Markdown: return L".md";
    case Format::Json: return L".json";
    case Format::Html: return L".html";
    }
    return {};
}

constexpr bool SupportsRichText(Format format)
{
    return format == Format::Markdown || format == Format::Html;
}

std::string Serialize(Format format, std::string_view text, std::string_view html);
}
