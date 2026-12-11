#pragma once

#include <algorithm>
#include <array>
#include <cwctype>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace snowdesktop::modern_menu
{
inline constexpr std::wstring_view KeyTipCharacters = L"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

struct KeyTipCandidate
{
    size_t rowIndex = 0;
    std::wstring_view label;
    wchar_t accessKey = 0;
};

struct KeyTip
{
    size_t rowIndex = 0;
    std::wstring keys;
};

inline std::vector<KeyTip> BuildKeyTips(std::span<const KeyTipCandidate> candidates,
    std::wstring_view reservedInitials = {})
{
    const auto keyIndex = [](wchar_t character) {
        return KeyTipCharacters.find(static_cast<wchar_t>(std::towupper(character)));
    };
    std::array<size_t, KeyTipCharacters.size()> counts{};
    constexpr size_t reserved = std::numeric_limits<size_t>::max();
    for (const auto initial : reservedInitials)
    {
        const auto index = keyIndex(initial);
        if (index != std::wstring_view::npos) counts[index] = reserved;
    }
    std::vector<size_t> initials;
    initials.reserve(candidates.size());
    for (const auto& candidate : candidates)
    {
        size_t index = keyIndex(candidate.accessKey);
        if (index != std::wstring_view::npos && counts[index] == reserved)
            index = std::wstring_view::npos;
        initials.push_back(index);
        if (index != std::wstring_view::npos) ++counts[index];
    }

    for (size_t i = 0; i < candidates.size(); ++i)
    {
        auto& index = initials[i];
        if (index != std::wstring_view::npos) continue;
        const auto label = candidates[i].label.substr(0, candidates[i].label.find(L'\t'));
        for (const wchar_t character : label)
        {
            const auto letter = keyIndex(character);
            if (letter == std::wstring_view::npos || counts[letter]) continue;
            index = letter;
            break;
        }
        if (index == std::wstring_view::npos)
            index = static_cast<size_t>(std::min_element(counts.begin(), counts.end()) - counts.begin());
        if (counts[index] == reserved)
        {
            index = std::wstring_view::npos;
            continue;
        }
        ++counts[index];
    }

    std::array<size_t, KeyTipCharacters.size()> ordinals{};
    std::vector<KeyTip> tips;
    tips.reserve(candidates.size());
    for (size_t i = 0; i < candidates.size(); ++i)
    {
        const auto index = initials[i];
        if (index == std::wstring_view::npos) continue;
        std::wstring keys(1, KeyTipCharacters[index]);
        if (counts[index] > 1)
        {
            const auto number = std::to_wstring(++ordinals[index]);
            // All continuations in a group have the same length, including
            // groups that reach 10 entries. A shorter sequence never fires early.
            keys.append(std::to_wstring(counts[index]).size() - number.size(), L'0');
            keys += number;
        }
        tips.push_back({candidates[i].rowIndex, std::move(keys)});
    }
    return tips;
}

inline std::optional<std::pair<size_t, size_t>> InlineAccessKeySuffix(std::wstring_view label, wchar_t accessKey)
{
    if (!accessKey) return {};
    const size_t tab = label.find(L'\t');
    const size_t nameLength = std::min(tab, label.size());
    size_t end = nameLength;
    while (end && label[end - 1] == L' ') --end;
    if (end < 3 || std::towupper(label[end - 2]) != std::towupper(accessKey)) return {};
    size_t start = end - 3;
    if (label[start] == L'&' && start) --start;
    if (!((label[start] == L'(' && label[end - 1] == L')') ||
        (label[start] == L'（' && label[end - 1] == L'）'))) return {};
    while (start && label[start - 1] == L' ') --start;
    return std::pair{start, nameLength - start};
}
} // namespace snowdesktop::modern_menu
