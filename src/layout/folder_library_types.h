#pragma once

#include <string>
#include <vector>

namespace snowdesktop::item_location
{

struct LibraryMember
{
    std::wstring path;
    std::wstring displayName;
    bool available = false;

    bool operator==(const LibraryMember&) const = default;
};

struct LibraryLocations
{
    std::vector<LibraryMember> members;
    std::vector<LibraryMember> subfolders;
    std::wstring displayName;
    std::wstring definitionPath;

    bool operator==(const LibraryLocations&) const = default;
};

}
