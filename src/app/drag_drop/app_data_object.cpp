#include "app/app.h"
#include "app/drag_drop/ole_drag_drop_adapter.h"
#include "common/utils.h"
#include "desktop/folder_mapping_visibility_rules.h"
#include "desktop/desktop_membership_recovery.h"
#include "drag_drop/desktop_landings.h"
#include "icons/icon_hbitmap_pixels.h"
#include "layout/page_mapping.h"
#include "layout/selected_desktop_move.h"
#include "desktop_request.h"

#include <algorithm>
#include <cstdint>
#include <shlobj.h>
#include <wrl/implements.h>

// OLE data-object construction and desktop landing bookkeeping.

namespace
{
void SetShellItemDragImage(IShellItem* item, IDataObject* data, int iconSize)
{
    ComPtr<IDragSourceHelper> helper;
    if (FAILED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&helper))))
        return;

    ComPtr<IShellItemImageFactory> imageFactory;
    HBITMAP icon = nullptr;
    if (SUCCEEDED(item->QueryInterface(IID_PPV_ARGS(&imageFactory))))
        (void)imageFactory->GetImage({iconSize, iconSize}, SIIGBF_ICONONLY | SIIGBF_MEMORYONLY, &icon);
    if (!icon)
    {
        SIZE size{};
        icon = CreateAlphaBitmapFromIcon(LoadIconW(nullptr, IDI_APPLICATION), iconSize, iconSize, size);
    }
    if (!icon)
        return;

    snowdesktop::icon_bitmap_pixels::Buffer source;
    const bool readIcon = snowdesktop::icon_bitmap_pixels::ReadHBitmap(icon, source);
    DeleteObject(icon);
    if (!readIcon)
        return;

    void* bits = nullptr;
    HBITMAP bitmap = CreateTopDown32BppDib(nullptr, source.width, source.height, &bits);
    if (!bitmap || !bits)
    {
        if (bitmap)
            DeleteObject(bitmap);
        return;
    }

    // The Shell premultiplies the submitted image. Give it straight-alpha pixels.
    auto* pixels = static_cast<std::uint32_t*>(bits);
    for (const std::uint32_t pixel : source.pixels)
    {
        const std::uint32_t alpha = pixel >> 24;
        const auto channel = [&](int shift) {
            const std::uint32_t value = (pixel >> shift) & 0xff;
            return alpha ? std::min(255u, (value * 255 + alpha / 2) / alpha) : 0u;
        };
        *pixels++ = (alpha << 24) | (channel(16) << 16) | (channel(8) << 8) | channel(0);
    }

    SHDRAGIMAGE image{};
    image.sizeDragImage = {source.width, source.height};
    image.ptOffset = {source.width / 2, source.height / 2};
    image.hbmpDragImage = bitmap;
    image.crColorKey = CLR_NONE;
    // InitializeFromBitmap owns the bitmap after a successful transfer.
    if (FAILED(helper->InitializeFromBitmap(&image, data)))
        DeleteObject(bitmap);
}

std::wstring EncodeWidgetTextDrag(std::wstring text)
{
    if (text.find_first_of(L"\r\n") == std::wstring::npos)
        return text;
    std::wstring encoded;
    encoded.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i)
    {
        const wchar_t character = text[i];
        if (character == L'\r' || character == L'\n')
        {
            // CF_UNICODETEXT requires CRLF. Treat an existing pair as one
            // break and leave the source editor's contents unchanged.
            encoded.append(L"\r\n");
            if (character == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n')
                ++i;
        }
        else
            encoded.push_back(character);
    }
    return encoded;
}

// Text dragged from an editor is a plain data object. A Shell item data
// object can advertise file formats even when given an empty item list.
class WidgetTextDataObject final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IDataObject>
{
public:
    explicit WidgetTextDataObject(std::wstring text) : text_(std::move(text)) {}

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override
    {
        if (!medium) return E_POINTER;
        *medium = {};
        const HRESULT supported = QueryGetData(format);
        if (FAILED(supported)) return supported;
        const size_t bytes = (text_.size() + 1) * sizeof(wchar_t);
        const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!memory) return E_OUTOFMEMORY;
        void* target = GlobalLock(memory);
        if (!target)
        {
            GlobalFree(memory);
            return E_OUTOFMEMORY;
        }
        memcpy(target, text_.c_str(), bytes);
        GlobalUnlock(memory);
        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = memory;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override
    {
        if (!format) return E_POINTER;
        if (format->cfFormat != CF_UNICODETEXT) return DV_E_FORMATETC;
        if (!(format->tymed & TYMED_HGLOBAL)) return DV_E_TYMED;
        if (format->dwAspect != DVASPECT_CONTENT) return DV_E_DVASPECT;
        if (format->lindex != -1) return DV_E_LINDEX;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** formats) override
    {
        if (!formats) return E_POINTER;
        *formats = nullptr;
        if (direction != DATADIR_GET) return E_NOTIMPL;
        FORMATETC format{CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        return SHCreateStdEnumFmtEtc(1, &format, formats);
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC* in, FORMATETC* out) override
    {
        if (!in || !out) return E_POINTER;
        *out = *in;
        out->ptd = nullptr;
        return DATA_S_SAMEFORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override
    { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override
    { return OLE_E_ADVISENOTSUPPORTED; }

private:
    std::wstring text_;
};
}

void DesktopApp::RunWidgetTextDrag(WidgetTextDragSource dragSource)
{
    std::wstring text(dragSource.selection.SelectedText());
    if (text.empty() || text.find(L'\0') != std::wstring::npos) return;
    auto data = Microsoft::WRL::Make<WidgetTextDataObject>(
        EncodeWidgetTextDrag(std::move(text)));
    auto* adapter = EnsureOleDragDropAdapter();
    if (!data || !adapter) return;
    ComPtr<IDropSource> source(static_cast<IDropSource*>(adapter));
    widgetTextDragSource_ = std::move(dragSource);
    DWORD effect = DROPEFFECT_NONE;
    // The source offers a copy to other applications. A drop back into the
    // same field moves the selection locally in the target editor's undo unit.
    DoDragDrop(data.Get(), source.Get(), DROPEFFECT_COPY, &effect);
    widgetTextDragSource_.reset();
    externalWidgetTextAvailable_ = false;
    if (dragDropController_.IsExternalDragActive())
        HandleExternalOleDragLeave(false);
    else if (ClearWidgetTextDropPreview())
        PresentOleDragInteractionFrame();
}

void DesktopApp::RunWidgetImageDrag(IDataObject* data)
{
    auto* adapter = EnsureOleDragDropAdapter();
    if (!adapter) return;
    ComPtr<IDropSource> source(static_cast<IDropSource*>(adapter));
    widgetImageDragActive_ = true;
    DWORD effect = DROPEFFECT_NONE;
    DoDragDrop(data, source.Get(), DROPEFFECT_COPY, &effect);
    widgetImageDragActive_ = false;
    if (dragDropController_.IsExternalDragActive())
        HandleExternalOleDragLeave(false);
}

POINT DesktopApp::GetDragTargetPoint(POINT current) const
{
    return snowdesktop::desktop_request::TargetPoint(dragSession_,
        {dragGroupOriginX_, dragGroupOriginY_}, mouseDownPoint_, current);
}

GridCell DesktopApp::ResolveDesktopRequestCell(
    const DragSourceList& sourceList, POINT current) const
{
    return snowdesktop::desktop_request::Resolve(gridPages_, sourceList, dragSession_,
        {dragGroupOriginX_, dragGroupOriginY_}, mouseDownPoint_, current, GetFirstPageGridPage());
}

void DesktopApp::RefreshDragPresentationAnchor()
{
    if (!dragSession_.IsActive())
    {
        dragSession_.ClearPresentationAnchor();
        return;
    }

    Container* target = dragSession_.TargetContainer();
    const HitRegion region = dragSession_.TargetRegion();
    const DragSourceList& sourceList = dragSession_.SourceList();
    if (target != GetDesktopGrid() ||
        region == HitRegion::None ||
        region == HitRegion::Handoff ||
        region == HitRegion::Blocked ||
        CanAutoArrangeDesktopArrival(sourceList, dragSession_.Action()))
    {
        dragSession_.ClearPresentationAnchor();
        return;
    }

    const POINT current = dragSession_.CurrentPoint();
    dragSession_.UpdatePresentationAnchor(
        ResolveDesktopRequestCell(sourceList, current));
}

/**
 * @brief 为选中的桌面项创建 IDataObject（用于拖拽/剪贴板）。
 * @return COM 数据对象，失败返回 nullptr。
 */
ComPtr<IDataObject> DesktopApp::CreateSelectedDataObject() const
{
    std::vector<PCUITEMID_CHILD> pidls;
    for (const auto& item : items_)
    {
        if (item.selected)
            pidls.push_back(reinterpret_cast<PCUITEMID_CHILD>(item.childPidl.get()));
    }
    if (pidls.empty()) return nullptr;

    ComPtr<IDataObject> dataObject;
    HRESULT hr = desktopFolder_->GetUIObjectOf(
        hwnd_, static_cast<UINT>(pidls.size()), pidls.data(),
        IID_IDataObject, nullptr,
        reinterpret_cast<void**>(dataObject.GetAddressOf()));
    if (FAILED(hr)) return nullptr;
    return dataObject;
}

/**
 * @brief 为指定文件路径列表创建文件拖拽数据对象。
 * @param paths 文件路径列表。
 * @return COM 数据对象，失败返回 nullptr。
 */
ComPtr<IDataObject> DesktopApp::CreateFileDropDataObject(const std::vector<std::wstring>& paths)
{
    if (paths.empty()) return nullptr;

    std::vector<PIDLIST_ABSOLUTE> pidls;
    pidls.reserve(paths.size());
    for (const auto& path : paths)
    {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) && pidl)
            pidls.push_back(pidl);
    }

    if (pidls.empty()) return nullptr;

    auto freePidls = [&]() {
        for (auto* pidl : pidls)
            ILFree(pidl);
    };

    std::vector<PCIDLIST_ABSOLUTE> absolute(pidls.begin(), pidls.end());
    ComPtr<IShellItemArray> items;
    const HRESULT hr = SHCreateShellItemArrayFromIDLists(static_cast<UINT>(absolute.size()),
        absolute.data(), &items);
    freePidls();
    ComPtr<IDataObject> dataObject;
    if (FAILED(hr) || FAILED(items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&dataObject)))) return nullptr;
    return dataObject;
}

ComPtr<IDataObject> DesktopApp::CreateShellItemDragData(
    const std::wstring& path, PCIDLIST_ABSOLUTE shellId, int dragIconSize)
{
    ComPtr<IShellItem> item;
    ComPtr<IShellItemArray> items;
    ComPtr<IDataObject> data;
    if (shellId)
        (void)SHCreateItemFromIDList(shellId, IID_PPV_ARGS(&item));
    if (!item && !path.empty())
        (void)SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    if (!item ||
        FAILED(SHCreateShellItemArrayFromShellItem(item.Get(), IID_PPV_ARGS(&items))) ||
        FAILED(items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data))))
        return nullptr;
    if (data && dragIconSize > 0)
        SetShellItemDragImage(item.Get(), data.Get(), dragIconSize);
    return data;
}

/**
 * @brief 根据源项目列表创建数据对象（桌面图标优先，否则用文件路径）。
 * @param sourceItems 源项目列表。
 * @return COM 数据对象，失败返回 nullptr。
 */
ComPtr<IDataObject> DesktopApp::CreateDataObjectForItems(
    const std::vector<Item*>& sourceItems) const
{
    DropPayload payload = DropPayload::From(sourceItems);
    if (payload.hasDesktopIcons && (payload.filePaths.empty() || CanPinExistingDesktopPaths(payload.filePaths)))
    {
        if (ComPtr<IDataObject> desktopObject = CreateSelectedDataObject())
            return desktopObject;
    }
    return CreateFileDropDataObject(payload.filePaths);
}

/**
 * @brief 根据布局键查找项目索引。
 * @param key 项目布局键。
 * @return 项目索引，未找到返回 -1。
 */
size_t DesktopApp::FindItemIndexByKey(const std::wstring& key) const
{
    std::wstring normalized = ToUpperInvariant(key);
    auto it = itemIndexByKeyCache_.find(normalized);
    if (it != itemIndexByKeyCache_.end() && it->second < items_.size())
        return it->second;
    return static_cast<size_t>(-1);
}

void DesktopApp::RefreshDesktopItemIndexCache()
{
    itemIndexByKeyCache_.clear();
    itemIndexByKeyCache_.reserve(items_.size());
    for (size_t i = 0; i < items_.size(); ++i)
    {
        if (!items_[i].layoutKey.empty())
            itemIndexByKeyCache_.emplace(ToUpperInvariant(items_[i].layoutKey), i);
    }
}

void DesktopApp::RefreshCollectedKeysCache()
{
    collectedKeysCache_.clear();
    for (const auto& widget : widgets_)
    {
        if (widget.type == DesktopWidgetType::FolderMapping) continue;
        for (const auto& key : widget.itemKeys)
            if (!key.empty())
                collectedKeysCache_.insert(ToUpperInvariant(key));
    }
    for (const auto& entry : dockEntries_)
    {
        if (entry.type == DockEntryType::DesktopItem && !entry.keepOnDesktop &&
            !entry.reference.empty())
            collectedKeysCache_.insert(ToUpperInvariant(entry.reference));
    }
    snowdesktop::folder_mapping_visibility::HideMappedSources(
        items_, widgets_, collectedKeysCache_,
        [](const std::wstring& key) { return ToUpperInvariant(key); });
    if (generalSettings_.dockContentStorageEnabled && !dockContentMigrationInFlight_ &&
        nextDesktopContentCheck_ == UINT64_MAX)
        nextDesktopContentCheck_ = 0;
}

/**
 * @brief 从所有组件中移除指定桌面键。
 * @param keys 要移除的布局键列表。
 */
void DesktopApp::RemoveDesktopKeysFromWidgets(const std::vector<std::wstring>& keys)
{
    if (keys.empty()) return;

    for (auto& widget : widgets_)
        snowdesktop::desktop_membership_recovery::Forget(widget, keys);
    RefreshCollectedKeysCache();
}

/**
 * @brief 快照当前所有桌面项的布局键。
 * @return 布局键的集合。
 */
std::unordered_set<std::wstring> DesktopApp::SnapshotDesktopKeys() const
{
    std::unordered_set<std::wstring> keys;
    for (const auto& item : items_)
        if (!item.layoutKey.empty())
            keys.insert(ToUpperInvariant(item.layoutKey));
    return keys;
}

/**
 * @brief 构建桌面放置列表，为拖拽源中的每个条目分配网格位置。
 * @param sourceList 拖拽源列表。
 * @param targetCell 目标网格单元格。
 * @param internalMove 是否为内部移动。
 * @return 放置操作列表。
 */
std::vector<DropLanding> DesktopApp::BuildDesktopLandings(
    const DragSourceList& sourceList, GridCell targetCell, bool internalMove) const
{
    std::vector<DropLanding> landings;
    if (sourceList.Empty()) return landings;

    if (targetCell.pageId.empty())
    {
        const GridPage* firstPage = GetFirstPageGridPage();
        if (firstPage) targetCell.pageId = firstPage->id;
    }
    const GridPage* page = FindGridPage(gridPages_, targetCell.pageId);
    GridPage hiddenPage;
    // A delayed Shell read expands the batch after release. The target can
    // still exist even though the monitor now displays a different page.
    if (!page && !internalMove && std::ranges::find(savedPageIds_, targetCell.pageId) != savedPageIds_.end())
    {
        const auto size = SavedOrDefaultPageGridDimensions(targetCell.pageId);
        hiddenPage.id = targetCell.pageId;
        hiddenPage.columns = size.columns;
        hiddenPage.rows = size.rows;
        page = &hiddenPage;
    }
    if (!page) return landings;

    bool desktopToDesktopMove = internalMove &&
        (sourceList.hasDesktopIcons || sourceList.HasDesktopWidgetIcons()) &&
        !containers_.empty() && sourceList.origin == containers_.front().get();
    if (desktopToDesktopMove)
    {
        return snowdesktop::selected_desktop_move::Landings({items_, widgets_, gridPages_}, sourceList,
            BuildSelectedMove(targetCell, &sourceList));
    }

    snowdesktop::desktop_landings::Services services;
    services.grouped = [this](const auto& widget) { return IsGroupedWidget(widget); };
    services.owned = [this](const auto& item) { return IsItemInAnyWidget(item); };
    services.normalize = ToUpperInvariant;
    services.findFree = [this](auto span, auto& used, auto& cell, const auto& preferred, int slot) {
        return TryFindFreeCell(span, used, cell, preferred, slot);
    };
    services.generateId = [this](const auto& reserved) {
        auto ids = savedPageIds_;
        ids.insert(ids.end(), reserved.begin(), reserved.end());
        return snowdesktop::page_mapping::GenerateId(ids);
    };
    return snowdesktop::desktop_landings::Build(sourceList, std::move(targetCell), internalMove, *page,
        widgets_, items_, savedPageColumns_, savedPageRows_, services, pendingLandingCaches_);
}

/**
 * @brief 根据源项目和所属容器构建拖拽源列表。
 * @param sourceItems 源项目指针列表。
 * @param origin 来源容器。
 * @return 拖拽源列表。
 */
