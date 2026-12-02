#include "app/app.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "layout/logical_slot_picker_rules.h"
#include "ui/input/private_pointer.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "widget/runtime/widget_engine.h"

#include <shlobj.h>
#include <wrl/client.h>
#include <algorithm>

namespace
{
using snowdesktop::widget_runtime::LogicalSlotItem;
constexpr UINT kAdd = 1, kReorder = 2, kExport = 3, kContext = 4;
constexpr UINT kFirstMember = 100;

bool ExportCollectionReference(HWND owner, const LogicalSlotItem& item)
{
    if (snowdesktop::private_pointer::Active() ||
        !(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) return false;
    auto target = Utf8ToWide(item.target);
    if (item.kind == "app.reference")
        target = snowdesktop::logical_slot_picker_rules::NormalizeApplicationLaunchTarget(target);
    Microsoft::WRL::ComPtr<IShellItem> shellItem;
    Microsoft::WRL::ComPtr<IShellItemArray> items;
    Microsoft::WRL::ComPtr<IDataObject> data;
    if (target.empty() || FAILED(SHCreateItemFromParsingName(target.c_str(), nullptr, IID_PPV_ARGS(&shellItem))) ||
        FAILED(SHCreateShellItemArrayFromShellItem(shellItem.Get(), IID_PPV_ARGS(&items))) ||
        FAILED(items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)))) return false;
    DWORD effect = DROPEFFECT_NONE;
    const DWORD allowed = item.kind == "app.reference" ? DROPEFFECT_LINK : (DROPEFFECT_COPY | DROPEFFECT_LINK);
    const HRESULT result = SHDoDragDrop(owner, data.Get(), nullptr, allowed, &effect);
    return SUCCEEDED(result);
}

std::wstring LiteralMenuLabel(const std::string& title)
{
    std::wstring label;
    for (wchar_t character : Utf8ToWide(title))
    {
        if (character == L'&') label.push_back(L'&');
        label.push_back(character < L' ' ? L' ' : character);
    }
    return label;
}
}

void DesktopApp::ShowLogicalCollectionPopup(const LogicalSlotPickerRequest& request, POINT anchor)
{
    using snowdesktop::widget_runtime::LogicalSlotKind;
    const auto snapshot = [&] {
        return widgetEngine_->RuntimeLogicalSlotSnapshot(request.widgetId, request.ownerToken,
            request.slotId, LogicalSlotKind::Collection);
    };
    while (widgetEngine_ && !exitRequested_)
    {
        const auto members = snapshot();
        if (!members) return;
        PrepareMenuIconsForPoint(anchor);
        HMENU menu = CreatePopupMenu();
        if (!menu) { ClearMenuIcons(); return; }
        AppendMenuW(menu, MF_STRING | (members->items.size() >= members->capacity ? MF_GRAYED : 0),
            kAdd, _LW("app.settings.add"));
        SetMenuItemIcon(menu, kAdd, snowdesktop::menu_fluent_glyphs::kNewItem, MenuIconFont::FluentRegular);
        if (!members->items.empty()) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        for (size_t index = 0; index < members->items.size(); ++index)
        {
            const auto& member = members->items[index];
            const UINT command = kFirstMember + static_cast<UINT>(index);
            AppendMenuW(menu, MF_STRING, command, LiteralMenuLabel(member.title).c_str());
            SetMenuItemIcon(menu, command, member.kind == "app.reference" ? L"\uF122" :
                member.type == "folder" ? snowdesktop::menu_fluent_glyphs::kDesktopFiles : L"\uF399",
                MenuIconFont::FluentRegular);
        }
        UINT source = 0, destination = 0;
        const auto isMember = [&](UINT command) {
            return command >= kFirstMember && command - kFirstMember < members->items.size();
        };
        const UINT selected = ShowModernMenu(menu, anchor, hwnd_, [&](auto& options) {
            options.requirePrimaryPress = true;
            options.canDragRow = isMember;
            options.rowDropCommand = [&](UINT from, UINT to) {
                source = from;
                destination = to;
                return to ? kReorder : kExport;
            };
            options.secondaryCommand = [&](UINT row, RECT) -> UINT {
                if (!isMember(row)) return 0;
                source = row;
                return kContext;
            };
        });
        DestroyMenu(menu);
        ClearMenuIcons();
        if (!selected || exitRequested_ || !widgetEngine_) return;
        const auto current = snapshot();
        if (!current) return;
        if (selected == kAdd)
        {
            auto picker = request;
            picker.showCollection = false;
            picker.targetIndex = current->items.size();
            if (picker.targetIndex < current->capacity) OpenLuaLogicalSlotPicker(picker);
            return;
        }
        // The modal menu pumps host work. Re-resolve both ends by identity.
        const auto resolve = [&](UINT row) {
            return isMember(row) ? std::ranges::find(current->items,
                members->items[row - kFirstMember].id, &LogicalSlotItem::id) : current->items.end();
        };
        const auto item = resolve(isMember(selected) ? selected : source);
        if (item == current->items.end()) continue;
        if (selected == kReorder)
        {
            const auto target = resolve(destination);
            if (target == current->items.end() || item == target) continue;
            snowdesktop::widget_runtime::LogicalSlotChange change;
            std::string error;
            if (!widgetEngine_->RuntimeMoveHostLogicalSlotItem(request.widgetId, request.slotId, item->id,
                    static_cast<size_t>(target - current->items.begin()), change, error, "host.pointer"))
                MessageBeep(MB_ICONWARNING);
            continue;
        }
        if (selected == kContext)
        {
            POINT pointer = anchor;
            snowdesktop::private_pointer::CursorPosition(&pointer);
            ShowLuaLogicalSlotItemContextMenu(pointer, request.widgetId, request.slotId, item->id,
                true, static_cast<size_t>(item - current->items.begin()), current->items.size(), true);
            return;
        }
        if (!item->available || !(selected == kExport ? ExportCollectionReference(hwnd_, *item) :
                widgetEngine_->ActivateHostCollectionItem(request.widgetId, request.ownerToken, *item)))
            MessageBeep(MB_ICONWARNING);
        return;
    }
}
