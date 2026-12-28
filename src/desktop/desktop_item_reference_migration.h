#pragma once

#include "common/types.h"

#include <algorithm>
#include <string>
#include <vector>

namespace snowdesktop::desktop_item_reference_migration
{

struct MigrationResult
{
    size_t widgetReferences = 0;
    size_t dockReferences = 0;

    [[nodiscard]] bool Changed() const
    {
        return widgetReferences != 0 || dockReferences != 0;
    }
};

inline bool KeysEqual(
    const std::wstring& left, const std::wstring& right)
{
    return CompareStringOrdinal(
        left.c_str(), static_cast<int>(left.size()),
        right.c_str(), static_cast<int>(right.size()),
        TRUE) == CSTR_EQUAL;
}

inline bool ReplaceMatchingKey(
    std::wstring& value,
    const std::wstring& oldKey,
    const std::wstring& newKey)
{
    if (!KeysEqual(value, oldKey))
        return false;
    value = newKey;
    return true;
}

inline bool MigrateDirectoryPath(std::wstring& value,
    const std::wstring& source, const std::wstring& destination)
{
    if (value.empty()) return false;
    auto normalize = [](std::wstring path) {
        std::replace(path.begin(), path.end(), L'/', L'\\');
        while (!path.empty() && path.back() == L'\\') path.pop_back();
        return path;
    };
    const auto oldRoot = normalize(source);
    const auto path = normalize(value);
    if (oldRoot.empty() || path.size() < oldRoot.size() ||
        !KeysEqual(path.substr(0, oldRoot.size()), oldRoot) ||
        (path.size() > oldRoot.size() && path[oldRoot.size()] != L'\\'))
        return false;
    const auto replacement = normalize(destination) + path.substr(oldRoot.size());
    if (replacement == value) return false;
    value = replacement;
    return true;
}

inline bool MigrateFolderMappingSource(DesktopWidget& widget,
    const std::wstring& source, const std::wstring& destination)
{
    if (widget.type != DesktopWidgetType::FolderMapping) return false;
    // Popup copies are not part of MigrateReferences. A shortcut may move
    // without its target, or the target may be a descendant of a moved root.
    bool changed = MigrateDirectoryPath(widget.sourceDesktopItemKey, source, destination);
    changed |= MigrateDirectoryPath(widget.sourceLibraryAddress, source, destination);
    changed |= MigrateDirectoryPath(widget.activeLibraryLocation, source, destination);
    if (widget.libraryLocations)
    {
        auto locations = *widget.libraryLocations;
        bool moved = MigrateDirectoryPath(locations.definitionPath, source, destination);
        for (auto& member : locations.members)
            moved |= MigrateDirectoryPath(member.path, source, destination);
        if (moved)
        {
            widget.libraryLocations = std::make_shared<const item_location::LibraryLocations>(std::move(locations));
            changed = true;
        }
    }
    decltype(widget.inactiveLibraryFolders) movedFolders;
    for (auto it = widget.inactiveLibraryFolders.begin(); it != widget.inactiveLibraryFolders.end();)
    {
        auto path = it->first;
        if (!MigrateDirectoryPath(path, source, destination)) { ++it; continue; }
        CharUpperBuffW(path.data(), static_cast<DWORD>(path.size()));
        auto node = widget.inactiveLibraryFolders.extract(it++);
        node.key() = std::move(path);
        for (auto& entry : node.mapped().entries)
            MigrateDirectoryPath(entry.fullPath, source, destination);
        for (auto& key : node.mapped().itemKeys)
            MigrateDirectoryPath(key, source, destination);
        movedFolders.insert(std::move(node));
        changed = true;
    }
    widget.inactiveLibraryFolders.merge(movedFolders);
    if (!MigrateDirectoryPath(widget.sourceFolderPath, source, destination)) return changed;
    for (auto& entry : widget.folderEntries)
        MigrateDirectoryPath(entry.fullPath, source, destination);
    for (auto& key : widget.itemKeys)
        MigrateDirectoryPath(key, source, destination);
    for (auto& missing : widget.missingItems)
        MigrateDirectoryPath(missing.key, source, destination);
    return true;
}

inline MigrationResult MigrateReferences(
    std::vector<DesktopWidget>& widgets,
    std::vector<DockEntry>& dockEntries,
    const std::wstring& oldKey,
    const std::wstring& newKey)
{
    MigrationResult result;
    if (oldKey.empty() || newKey.empty())
        return result;

    for (DesktopWidget& widget : widgets)
    {
        if (widget.type == DesktopWidgetType::FolderMapping &&
            ReplaceMatchingKey(widget.sourceDesktopItemKey, oldKey, newKey))
            ++result.widgetReferences;
        for (std::wstring& key : widget.itemKeys)
        {
            if (ReplaceMatchingKey(key, oldKey, newKey))
                ++result.widgetReferences;
        }
        for (auto& item : widget.missingItems)
            if (ReplaceMatchingKey(item.key, oldKey, newKey))
                ++result.widgetReferences;
    }

    for (DockEntry& entry : dockEntries)
    {
        if (entry.type == DockEntryType::DesktopItem &&
            ReplaceMatchingKey(
                entry.reference, oldKey, newKey))
        {
            ++result.dockReferences;
            for (auto& key : entry.folderItemKeys)
                MigrateDirectoryPath(key, oldKey, newKey);
        }
    }
    return result;
}

inline bool IsDockMapping(const DockEntry& entry)
{
    return entry.type == DockEntryType::DesktopItem &&
        entry.keepOnDesktop;
}

inline bool RemoveDockMappingAt(
    std::vector<DockEntry>& dockEntries, size_t index)
{
    if (index >= dockEntries.size() ||
        !IsDockMapping(dockEntries[index]))
    {
        return false;
    }
    dockEntries.erase(
        dockEntries.begin() +
        static_cast<std::ptrdiff_t>(index));
    return true;
}

} // namespace snowdesktop::desktop_item_reference_migration
