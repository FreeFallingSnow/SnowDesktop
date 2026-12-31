#pragma once

#include <optional>
#include <string_view>

namespace snowdesktop::widget_authoring
{
// Interpret the same grid option in snowwidget and the out-of-process renderer.
struct PreviewCellRatio
{
    int width;
    int height;
};

constexpr std::optional<PreviewCellRatio> ParsePreviewCellRatio(std::wstring_view value)
{
    const auto separator = value.find(L':');
    if (separator == value.npos) return std::nullopt;
    const auto part = [](std::wstring_view digits) {
        int number = 0;
        for (const wchar_t digit : digits)
        {
            if (digit < L'0' || digit > L'9') return 0;
            number = number * 10 + (digit - L'0');
            if (number > 8192) return 0;
        }
        return number;
    };
    const int width = part(value.substr(0, separator));
    const int height = part(value.substr(separator + 1));
    if (!width || !height || width > 4 * height || height > 4 * width)
        return std::nullopt;
    return PreviewCellRatio{width, height};
}
} // namespace snowdesktop::widget_authoring
