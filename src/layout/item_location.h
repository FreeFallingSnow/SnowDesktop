#pragma once

#include "folder_library_types.h"

#include <windows.h>

#include <optional>
#include <string>
#include <string_view>

struct IShellItem;

namespace snowdesktop::item_location
{

enum class FolderTargetKind
{
    None,
    Directory,
    Shortcut,
    Library,
};

struct FolderTarget
{
    std::wstring path;
    FolderTargetKind kind = FolderTargetKind::None;
    bool available = false;

    explicit operator bool() const noexcept
    {
        return available && !path.empty();
    }
};

struct LibraryIdentity
{
    std::wstring address;
    std::wstring displayName;
};

// A cheap candidate test for pointer and menu routes. Only the Shell can
// validate a library definition or a Shell namespace address.
bool IsLibraryAddress(std::wstring_view address) noexcept;
bool IsStoredLibraryShortcut(const std::wstring& path);
std::optional<LibraryIdentity> IdentifyLibrary(IShellItem& item);
std::optional<LibraryLocations> ReadLibraryLocations(const std::wstring& address);

// Returns the path Explorer should reveal. A .lnk resolves to its target when
// that target has a file-system path; other paths are returned unchanged.
std::wstring ResolveRevealPath(const std::wstring& path);

// Reads a .lnk file on a worker and returns its expanded stored path without
// resolving the target with the Shell.
std::wstring ReadStoredShortcutPath(const std::wstring& path);

// Resolves a real file-system directory or a .lnk whose target is one.
// Unavailable shortcut targets retain their resolved path and kind with
// available=false. A direct unavailable path or existing non-directory target
// returns an empty result because its original type cannot be proven safely.
FolderTarget ResolveFolderTarget(const std::wstring& path);

// Checks the directory status of a file-system path already obtained from a link.
FolderTarget ProbeFolderTarget(const std::wstring& path, FolderTargetKind kind);

// True when ResolveRevealPath produces an existing file-system item.
bool CanReveal(const std::wstring& path);

// Opens Explorer with the resolved item selected.
bool Reveal(HWND owner, const std::wstring& path);

} // namespace snowdesktop::item_location
