#pragma once

#include <charconv>
#include <cstddef>
#include <optional>
#include <string_view>

namespace snowdesktop::clipboard_html
{
// CF_HTML offsets count UTF-8 bytes from the start of the clipboard buffer.
inline std::optional<std::string_view> ExtractFragment(std::string_view data)
{
    std::optional<std::size_t> start;
    std::optional<std::size_t> end;
    std::size_t cursor = 0;
    while (cursor < data.size() && (!start || !end))
    {
        const auto lineEnd = data.find_first_of("\r\n", cursor);
        if (lineEnd == std::string_view::npos || data[cursor] == '<') break;
        const auto line = data.substr(cursor, lineEnd - cursor);
        cursor = data.find_first_not_of("\r\n", lineEnd);
        if (cursor == std::string_view::npos) cursor = data.size();

        constexpr std::string_view startKey = "StartFragment:";
        constexpr std::string_view endKey = "EndFragment:";
        const bool isStart = line.starts_with(startKey);
        if (!isStart && !line.starts_with(endKey)) continue;
        const auto digits = line.substr(isStart ? startKey.size() : endKey.size());
        const auto first = digits.find_first_not_of(" \t");
        const auto last = digits.find_last_not_of(" \t");
        if (first == std::string_view::npos) return std::nullopt;
        const auto* limit = digits.data() + last + 1;
        std::size_t offset = 0;
        const auto parsed = std::from_chars(digits.data() + first, limit, offset);
        if (parsed.ec != std::errc{} || parsed.ptr != limit) return std::nullopt;
        (isStart ? start : end) = offset;
    }
    if (!start || !end || *start < cursor || *end < *start || *end > data.size())
        return std::nullopt;
    return data.substr(*start, *end - *start);
}
}
