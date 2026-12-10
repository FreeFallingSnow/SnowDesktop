#pragma once

#include "common/utils.h"
#include "core/item.h"
#include "layout/item_location.h"

#include <algorithm>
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
        if (!library) return false;
        if (drop_.location.empty() && !PathsEqualInsensitive(library->defaultSavePath, drop_.directory))
            return false;
        return std::ranges::any_of(library->members, [&](const auto& member) {
            return PathsEqualInsensitive(member.path, drop_.directory);
        });
    }

private:
    LibraryLocationDrop drop_;
};

}
