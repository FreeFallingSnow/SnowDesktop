#include "clipboard_text_file.h"

#include "common/json_string.h"
#include "common/json_value.h"

#include <html2md.h>
#include <stdexcept>

namespace snowdesktop::clipboard_text_file
{
std::string Serialize(Format format, std::string_view text, std::string_view html)
{
    constexpr std::string_view utf8Bom = "\xef\xbb\xbf";
    switch (format)
    {
    case Format::Text:
        if (text.empty()) return {};
        return std::string(utf8Bom).append(text);
    case Format::Markdown:
        if (!html.empty())
        {
            try
            {
                html2md::Options options;
                options.splitLines = false;
                html2md::Converter converter(std::string{html}, &options);
                auto converted = converter.convert();
                if (converter.ok() && !converted.empty()) return converted;
            }
            catch (const std::logic_error&) {} // Malformed markup can still be saved as plain Markdown text.
        }
        return std::string(text);
    case Format::Json:
    {
        if (text.empty()) return {};
        const auto json = text.starts_with(utf8Bom) ? text.substr(utf8Bom.size()) : text;
        JsonValue parsed;
        if (ParseJson(json, parsed)) return std::string(json);
        return '"' + snowdesktop::json::EscapeString(text) + '"';
    }
    case Format::Html:
    {
        if (html.empty() && text.empty()) return {};
        std::string output = "<!doctype html>\n<meta charset=\"utf-8\">\n"
            "<meta http-equiv=\"Content-Security-Policy\" content="
            "\"script-src 'none'; object-src 'none'; frame-src 'none'; base-uri 'none'; form-action 'none'\">\n";
        if (!html.empty()) return output.append(html);
        output += "<pre>\n";
        for (const char ch : text)
        {
            switch (ch)
            {
            case '&': output += "&amp;"; break;
            case '<': output += "&lt;"; break;
            case '>': output += "&gt;"; break;
            default: output += ch; break;
            }
        }
        output += "</pre>\n";
        return output;
    }
    }
    return {};
}
}
