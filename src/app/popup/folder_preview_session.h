#pragma once

#include "common/types.h"
#include "core/widget.h"
#include "data/folder_preview_view_state.h"
#include "layout/collection_popup_types.h"
#include "app/popup/popup_resize_transition.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/background_work.h"

namespace snowdesktop
{
namespace item_location { struct FolderTarget; }
}

namespace snowdesktop::folder_preview
{
struct NavigationRow;

// Owned by the presentation thread. A physical read is reusable while its
// preview and Dock launch completions retain their separate lifetimes.
class TargetReads
{
public:
    using Completion = std::function<void(const item_location::FolderTarget&)>;
    struct ReadLane
    {
        BackgroundWork& worker;
        bool network;
    };
    using SelectLane = std::function<ReadLane(const std::wstring&, bool)>;

    bool Submit(SelectLane selectLane, std::wstring path, const std::wstring& stamp,
        bool dockLaunch, Completion complete, HWND window, UINT message);
    void CancelPreview();
    void Drain() { shortcutReads_.Drain(); }
    void Stop() { shortcutReads_.Stop(); }

private:
    struct Pending
    {
        BackgroundWork* worker = nullptr;
        Completion preview;
        Completion dockLaunch;
        std::uint64_t dockRevision = 0;
    };
    void ReadShortcutTarget(const std::wstring& sourceKey, const std::wstring& path,
        std::wstring storedPath, const SelectLane& selectLane, HWND window, UINT message);
    bool QueueRead(BackgroundWork& worker, const std::wstring& key, std::wstring path,
        bool storedTarget, HWND window, UINT message);
    void Complete(const std::wstring& key, const item_location::FolderTarget& result);

    std::unordered_map<std::wstring, Pending> pending_;
    std::wstring previewKey_;
    std::uint64_t previewRevision_ = 0;
    BackgroundWork shortcutReads_{2};
};

inline bool Supports(DesktopWidgetType type)
{
    return type == DesktopWidgetType::FileCategories || type == DesktopWidgetType::FolderMapping;
}

inline void ConfigureDirectoryView(DesktopWidget& view)
{
    view.fanPopup = false;
    view.showSearchBox = false;
    view.showFileCategories = false;
}

enum class HeaderControl { Back, Home, Breadcrumb, Search };

struct DragDwell
{
    std::wstring path;
    std::wstring libraryViewId;
    std::optional<HeaderControl> navigation;
    POINT point{};
    DWORD started = 0;
    std::uint64_t request = 0;
    bool timerArmed = false;
    bool requested = false;
};

struct FolderPopupHome
{
    DesktopWidget data;
    std::unique_ptr<FolderMapping> view;
    std::wstring dockSourceId;
    std::wstring mappingId;
    size_t knownCount = 0;
    bool available = false;
    bool loading = false;
};

struct Breadcrumb
{
    RECT bounds;
    std::wstring path;
    std::wstring label;
    std::vector<std::wstring> hiddenParents;
};

struct HeaderTarget
{
    HeaderControl control;
    size_t breadcrumb = 0;

    bool operator==(const HeaderTarget&) const = default;
};

struct Session
{
    std::wstring viewKey;
    std::wstring sourceWidgetId;
    std::wstring hostWidgetId;
    std::uint64_t inlineIconGeneration = 0;
    std::vector<ViewPage> pages;
    std::optional<RECT> inlineBounds;
    RECT inlineCollapseButton{};
    RECT inlineResizeHandle{};
    RECT inlineTitleBar{};
    RECT inlineTitle{};
    RECT inlineExplorerButton{};
    LONG inlineRowTop = 0;
    LONG inlineContentBottom = 0;
    float inlineScale = 1.0f;
    bool inlineTopTitleBar = false;
    bool keyboardFocused = true;
    std::optional<HeaderTarget> headerFocus;
    bool selectFirstItemOnLoad = false;
    bool searchOpen = false;
    bool inlineListMode = false;
    bool inlineDateHeaders = false;
    std::optional<FolderPopupHome> folderHome;
    std::optional<popup_resize_transition::Geometry> pendingPopupResize;
    RECT homeBounds{};
    int homeScroll = 0;
    collection_popup_layout::FanScrollState homeFanScroll;
    bool homeFanShowAll = false;
    bool homeFanActionFocused = false;
    std::vector<std::wstring> selectedDesktopKeys;
    std::vector<std::pair<std::wstring, std::wstring>> selectedFolderPaths;

    bool IsTemporary() const { return viewKey.empty(); }

    void SetInlineGeometry(const WidgetContainer& host)
    {
        inlineBounds = host.GetFrameRect();
        inlineScale = host.GetCellScale();
        inlineCollapseButton = host.GetCollapseButtonRect();
        inlineResizeHandle = host.GetResizeHandleRect();
        inlineTitleBar = host.GetMoveHandleRect();
        inlineTitle = host.GetTitleRect();
        inlineTopTitleBar = host.UsesTopTitleBar();
        inlineRowTop = inlineTopTitleBar ? inlineTitleBar.bottom : inlineBounds->top;
        if (inlineTopTitleBar)
        {
            const RECT content = host.GetContentViewportRect();
            const LONG bottom = content.right > content.left ? content.bottom : host.GetScrollContentBottom();
            inlineContentBottom = std::clamp(bottom, inlineBounds->top, inlineBounds->bottom);
        }
        else
        {
            inlineContentBottom = inlineTitleBar.top;
            if (!IsRectEmpty(&inlineResizeHandle))
                inlineContentBottom = std::min(inlineContentBottom, inlineResizeHandle.top);
        }
        inlineExplorerButton = {};
        for (const auto& control : host.GetControlRegions())
            if (control.hit == WidgetHit::OpenFolderBtn)
            {
                inlineExplorerButton = control.bounds;
                break;
            }
    }
};

// Inline views keep their own directory model while another surface owns input.
// The native FolderMapping is bound to the projected popup model when drawn.
struct InlinePreview
{
    std::optional<Session> session;
    FolderPopupHome model;
    std::wstring pageId;
    RECT bounds{};
    int scroll = 0;
    bool open = false;
};
}
