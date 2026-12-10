#pragma once

#include "common/utils.h"
#include "core/item.h"
#include "layout/item_location.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>

namespace snowdesktop
{

struct LibraryLocationDrop
{
    std::wstring viewId;
    std::wstring address;
    std::wstring location;
    std::wstring directory;
};

class LibraryLocationDropItem final : public ExternalFileItem
{
public:
    explicit LibraryLocationDropItem(LibraryLocationDrop drop)
        : ExternalFileItem(drop.directory), drop_(std::move(drop)) {}

    const LibraryLocationDrop& Drop() const { return drop_; }

    // Called only when accepting a drop. Pointer motion uses the current folder snapshot.
    bool IsCurrent() const
    {
        const auto library = item_location::ReadLibraryLocations(drop_.address);
        if (!library || !PathsEqualInsensitive(drop_.location, drop_.directory)) return false;
        const DWORD attributes = GetFileAttributesW(drop_.directory.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
        const auto parent = std::filesystem::path(drop_.directory).parent_path().wstring();
        return std::ranges::any_of(library->members, [&](const auto& member) {
            return PathsEqualInsensitive(member.path, parent);
        });
    }

private:
    LibraryLocationDrop drop_;
};

}
