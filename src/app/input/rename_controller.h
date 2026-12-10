#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <windows.h>

inline int RenameInitialSelectionEnd(
    std::wstring_view name,
    std::wstring_view filePath,
    bool isDirectory)
{
    if (isDirectory || name.empty())
        return -1;

    // Shell display names can already hide an extension (notably .lnk/.url).
    // Only exclude a suffix when the editor contains the actual full filename;
    // a dot in the remaining display name is part of the editable basename.
    const std::size_t separator = filePath.find_last_of(L"\\/");
    const auto fileName = separator == std::wstring_view::npos
        ? filePath : filePath.substr(separator + 1);
    if (fileName.size() != name.size() ||
        CompareStringOrdinal(name.data(), static_cast<int>(name.size()),
            fileName.data(), static_cast<int>(fileName.size()), TRUE) != CSTR_EQUAL)
        return -1;

    const std::size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring_view::npos || dot == 0 ||
        dot + 1 >= name.size())
        return -1;
    return static_cast<int>(dot);
}

enum class RenameTargetKind
{
    None,
    DesktopItem,
    Widget,
    FolderEntry,
    DockFolderEntry,
    SearchResult,
    LibraryTab,
};

/** Keeps rename targets mutually exclusive across every application surface. */
class RenameController
{
public:
    static constexpr std::size_t InvalidIndex =
        static_cast<std::size_t>(-1);

    void BeginDesktopItem(std::size_t itemIndex)
    {
        Begin(RenameTargetKind::DesktopItem,
            itemIndex, InvalidIndex);
    }

    void BeginWidget(std::size_t widgetIndex)
    {
        Begin(RenameTargetKind::Widget,
            widgetIndex, InvalidIndex);
    }

    void BeginFolderEntry(
        std::size_t widgetIndex,
        std::size_t entryIndex)
    {
        Begin(RenameTargetKind::FolderEntry,
            entryIndex, widgetIndex);
    }

    void BeginDockFolderEntry(std::size_t entryIndex)
    {
        Begin(RenameTargetKind::DockFolderEntry,
            entryIndex, InvalidIndex);
    }

    void BeginSearchResult(const std::wstring& path)
    {
        Begin(RenameTargetKind::SearchResult, InvalidIndex, InvalidIndex);
        path_ = path;
    }

    bool IsSearchResult() const { return kind_ == RenameTargetKind::SearchResult; }
    const std::wstring& Path() const { return path_; }
    void BeginLibraryTab(const std::wstring& address, const std::wstring& path)
    {
        Begin(RenameTargetKind::LibraryTab, InvalidIndex, InvalidIndex);
        libraryAddress_ = address;
        path_ = path;
    }
    bool IsLibraryTab() const { return kind_ == RenameTargetKind::LibraryTab; }
    const std::wstring& LibraryAddress() const { return libraryAddress_; }

    void SetQuickNavigationPresentation(bool value)
    {
        quickNavigationPresentation_ =
            value && kind_ != RenameTargetKind::None;
    }

    void Reset()
    {
        path_.clear();
        libraryAddress_.clear();
        kind_ = RenameTargetKind::None;
        index_ = InvalidIndex;
        ownerIndex_ = InvalidIndex;
        quickNavigationPresentation_ = false;
    }

    RenameTargetKind Kind() const { return kind_; }
    std::size_t Index() const { return index_; }
    std::size_t OwnerIndex() const { return ownerIndex_; }
    std::size_t SessionId() const { return sessionId_; }
    bool MatchesSession(std::size_t sessionId) const
    {
        return IsActive() && sessionId != 0 &&
            sessionId == sessionId_;
    }
    bool IsActive() const
    {
        return kind_ != RenameTargetKind::None;
    }
    bool IsDesktopItem() const
    {
        return kind_ == RenameTargetKind::DesktopItem;
    }
    bool IsWidget() const
    {
        return kind_ == RenameTargetKind::Widget;
    }
    bool IsFolderEntry() const
    {
        return kind_ == RenameTargetKind::FolderEntry ||
            kind_ == RenameTargetKind::DockFolderEntry || IsSearchResult();
    }
    bool IsDockFolderEntry() const
    {
        return kind_ == RenameTargetKind::DockFolderEntry;
    }
    bool IsQuickNavigationPresentation() const
    {
        return quickNavigationPresentation_;
    }
    bool BlocksScrolling() const
    {
        return IsActive();
    }

private:
    void Begin(
        RenameTargetKind kind,
        std::size_t index,
        std::size_t ownerIndex)
    {
        ++sessionId_;
        if (sessionId_ == 0)
            ++sessionId_;
        path_.clear();
        libraryAddress_.clear();
        kind_ = kind;
        index_ = index;
        ownerIndex_ = ownerIndex;
        quickNavigationPresentation_ = false;
    }

    RenameTargetKind kind_ = RenameTargetKind::None;
    // Reset retires the target without reusing its queued focus-loss messages.
    std::size_t sessionId_ = 0;
    std::size_t index_ = InvalidIndex;
    std::size_t ownerIndex_ = InvalidIndex;
    std::wstring path_;
    std::wstring libraryAddress_;
    bool quickNavigationPresentation_ = false;
};
