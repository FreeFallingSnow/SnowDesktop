#pragma once

#include <algorithm>
#include <string_view>

namespace snowdesktop::steamgriddb
{
inline constexpr std::wstring_view ArtworkOrigin = L"https://cdn2.steamgriddb.com/";

inline bool IsArtworkPath(std::string_view path)
{
    const auto slash = path.find('/');
    const auto directory = path.substr(0, slash);
    if (directory != "grid" && directory != "thumb") return false;
    if (slash == path.npos) return false;
    path.remove_prefix(slash + 1);
    const auto dot = path.find('.');
    if (dot != 32) return false;
    const auto extension = path.substr(dot);
    return (extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".webp") &&
        std::ranges::all_of(path.substr(0, dot), [](char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
        });
}
}
