#pragma once

#include "common/types.h"
#include <string>

namespace snowdesktop::widget_layout_codec
{
// JSON tokens are ASCII. Decode aliases identically in document validation
// (UTF-8) and in the host's wide-string restore path, including legacy defaults.
template<class Char>
inline DesktopWidgetType TypeFromName(const std::basic_string<Char>& type)
{
    std::string n;
    n.reserve(type.size());
    for (auto ch : type)
    {
        if (static_cast<unsigned>(ch) > 127) return DesktopWidgetType::Collection;
        n.push_back(static_cast<char>(ch >= 'a' && ch <= 'z' ? ch - 'a' + 'A' : ch));
    }
    if (n == "FILECATEGORIES" || n == "FILE_CATEGORIES") return DesktopWidgetType::FileCategories;
    if (n == "FOLDERMAPPING" || n == "FOLDER_MAPPING") return DesktopWidgetType::FolderMapping;
    if (n == "COLLECTIONGROUP" || n == "COLLECTION_GROUP") return DesktopWidgetType::CollectionGroup;
    if (n == "FILEGROUP" || n == "FILE_GROUP") return DesktopWidgetType::FileGroup;
    if (n == "LUA" || n == "LUASCRIPT" || n == "LUA_SCRIPT") return DesktopWidgetType::LuaScript;
    if (n == "LUASTACK" || n == "LUA_STACK") return DesktopWidgetType::LuaStack;
    if (n == "GUIDE") return DesktopWidgetType::Guide;
    if (n == "COLLECTION") return DesktopWidgetType::Collection;
    return DesktopWidgetType::Collection;
}

// Capabilities of the saved instance, independent of its current size, active
// child or visible surface. The decoder and writer must agree on ownership.
struct Fields
{
    using Type = DesktopWidgetType;
    Type type;
    constexpr bool Storage() const { return SupportsStorageRenderer(type); }
    constexpr bool Collection() const { return type == Type::Collection; }
    constexpr bool Folder() const { return type == Type::FolderMapping; }
    constexpr bool DesktopFiles() const { return type == Type::FileCategories; }
    constexpr bool Group() const { return type == Type::CollectionGroup || type == Type::FileGroup; }
    constexpr bool Lua() const { return type == Type::LuaScript; }
    constexpr bool Stack() const { return type == Type::LuaStack; }
    constexpr bool CanPlaceOnBar() const { return Lua() || Stack(); }
    constexpr bool OwnsItems() const { return Collection() || DesktopFiles(); }
    constexpr bool HasItemOrder() const { return OwnsItems() || Folder(); }
    constexpr bool HasChildren() const { return Group() || Stack(); }
    constexpr bool HasCategories() const { return DesktopFiles() || Folder(); }
    constexpr bool HasFileView() const { return HasCategories() || type == Type::FileGroup; }
    constexpr bool HasTabs() const { return Group() || HasCategories(); }
    constexpr bool HasActiveMember() const { return HasTabs() || Stack(); }
    constexpr bool HasFanPopup() const { return Collection() || Folder(); }
};
}
