#pragma once
#include "taskbar_autohide_adapter.h"
#include <initializer_list>

namespace snowdesktop::taskbar_hook
{
// Optional, read-only Explorer supplement. All addresses come from the PDB
// matching the installed image; layouts are accepted only when the named
// methods still demonstrate the expected ABI. No Windows-build RVA table.
enum class ModernTraySymbol : std::size_t
{ CopyData, Notify, GetRect, Identity, SendOwner, Icon, Tooltip, StringBuffer, Promoted, Overflow, VectorSize, VectorAt, Count };
struct ModernTrayLayout
{
    DWORD model = 0, manager = 0;
    DWORD window = 0, id = 0, guid = 0, callback = 0, version = 0, icon = 0, tip = 0;
    DWORD promoted = 0, overflow = 0, vectorAdjustment = 0, vectorBegin = 0, vectorEnd = 0;
    bool softwareBitmap = false;
    friend bool operator==(const ModernTrayLayout&, const ModernTrayLayout&) = default;
};
struct ModernTrayAdapter
{
    AutoHideImageIdentity image;
    DWORD root = 0, itemVtable = 0;
    std::array<AutoHideFunction, static_cast<std::size_t>(ModernTraySymbol::Count)> functions{};
    ModernTrayLayout layout;
    const AutoHideFunction& Get(ModernTraySymbol symbol) const { return functions[static_cast<std::size_t>(symbol)]; }
};
inline std::optional<std::size_t> FindTrayInstruction(std::span<const BYTE> code, std::initializer_list<int> pattern)
{
    std::optional<std::size_t> found;
    if (code.size() < pattern.size()) return {};
    for (std::size_t i = 0; i <= code.size() - pattern.size(); ++i)
    {
        bool match = true; std::size_t j = 0;
        for (int byte : pattern) { if (byte >= 0 && code[i + j] != byte) match = false; ++j; }
        if (match) { if (found) return {}; found = i; }
    }
    return found;
}
inline std::optional<ModernTrayLayout> DecodeModernTrayLayout(std::span<const BYTE> image,
    const ModernTrayAdapter& adapter, bool softwareBitmap)
{
    const AutoHideImageView view(image);
    if (view.Identity() != std::optional(adapter.image) || !adapter.root || !adapter.itemVtable ||
        adapter.root > image.size() || 8 > image.size() - adapter.root ||
        adapter.itemVtable > image.size() || 8 > image.size() - adapter.itemVtable ||
        view.Executable(adapter.root, adapter.root + 8) || view.Executable(adapter.itemVtable, adapter.itemVtable + 8)) return {};
    for (std::size_t i = 0; i < adapter.functions.size(); ++i)
    {
        const auto& function = adapter.functions[i];
        if (i == static_cast<std::size_t>(ModernTraySymbol::StringBuffer))
        {
            std::array<BYTE, 16> entry{};
            if (!view.Executable(function.begin, function.end) || function.end - function.begin != 21 ||
                !view.Read(function.begin, entry) || entry != function.entry) return {};
            continue;
        }
        const auto actual = view.Function(function.begin);
        if (!actual || actual->end != function.end || actual->entry != function.entry) return {};
    }
    const auto code = [&](ModernTraySymbol symbol) {
        const auto& f = adapter.Get(symbol); return image.subspan(f.begin, f.end - f.begin);
    };
    const auto displacement = [&](ModernTraySymbol symbol, std::initializer_list<int> pattern,
        std::size_t at, bool byte = false) -> std::optional<DWORD> {
        const auto bytes = code(symbol); const auto match = FindTrayInstruction(bytes, pattern);
        DWORD value = 0;
        if (!match || *match + at > bytes.size() || (byte ? 1u : 4u) > bytes.size() - *match - at) return {};
        if (byte) value = bytes[*match + at]; else std::memcpy(&value, bytes.data() + *match + at, 4);
        if (!value || value > 0x1000) return {}; return value;
    };
    using S = ModernTraySymbol;
    ModernTrayLayout result;
    result.softwareBitmap = softwareBitmap;
    // CopyData obtains the taskbar model, then its shared notification manager.
    const auto copy = code(S::CopyData);
    std::size_t notifyCall = 0;
    const auto copyManager = FindTrayInstruction(copy, {0x48,0x8d,0x4d,0xe0,0xe8,-1,-1,-1,-1,0x90,
        0x49,0x8b,0xd0,0x48,0x8b,0x4d,0xe0,0xe8,-1,-1,-1,-1,0x0f,0xb6,0xc0});
    if (copyManager && *copyManager >= 19)
    {
        const auto start = *copyManager - 19;
        if (!FindTrayInstruction(copy.subspan(start, 19), {0x48,0x8b,0x97,-1,-1,-1,-1,
            0x48,0x85,0xd2,0x74,-1,0x48,0x81,0xc2,-1,-1,-1,-1})) return {};
        std::memcpy(&result.model, copy.data() + start + 3, 4);
        std::memcpy(&result.manager, copy.data() + start + 15, 4);
        notifyCall = *copyManager + 17;
    }
    else if (softwareBitmap)
    {
        // This variant inlines the shared_ptr copy before passing its manager
        // to the same named ShellNotifyIcon method.
        const auto model = FindTrayInstruction(copy, {0x4c,0x8b,0x87,-1,-1,-1,-1,0x4d,0x85,0xc0,0x75,0x05,
            0x4c,0x21,0x06,0xeb,-1,0x49,0x8b,0x80,-1,-1,-1,-1,0x48,0x85,0xc0,0x74,0x04,0xf0,0xff,0x40,0x08,
            0x49,0x8b,0x88,-1,-1,-1,-1,0x48,0x89,0x4d,0xe0,0x49,0x8b,0x98,-1,-1,-1,-1,
            0x48,0x89,0x5d,0xe8,0xe8,-1,-1,-1,-1,0x0f,0xb6,0xc0});
        if (!model) return {};
        DWORD firstControl = 0, secondControl = 0;
        std::memcpy(&result.model, copy.data() + *model + 3, 4);
        std::memcpy(&firstControl, copy.data() + *model + 20, 4);
        std::memcpy(&result.manager, copy.data() + *model + 36, 4);
        std::memcpy(&secondControl, copy.data() + *model + 47, 4);
        if (firstControl != secondControl || firstControl != result.manager + 8) return {};
        notifyCall = *model + 55;
    }
    else return {};
    std::int32_t relative = 0; std::memcpy(&relative, copy.data() + notifyCall + 1, 4);
    if (static_cast<std::int64_t>(adapter.Get(S::CopyData).begin) + static_cast<std::int64_t>(notifyCall) + 5 + relative != adapter.Get(S::Notify).begin) return {};
    // The manager owns a bounded vector of implementation pointers, not a map.
    if (!FindTrayInstruction(code(S::GetRect), {0x4c,0x8b,0x43,0x08,0x48,0x8b,0x13})) return {};
    auto window = softwareBitmap
        ? displacement(S::Identity, {0x48,0x8b,0x41,-1,0x4c,0x8d,0x79,0x70,0x48,0x89,0x02}, 3, true)
        : displacement(S::Identity, {0x48,0x8b,0x41,-1,0x48,0x8b,0xda,0x48,0x89,0x02}, 3, true);
    auto id = softwareBitmap
        ? displacement(S::Identity, {0x8b,0x41,-1,0x48,0x8b,0xda,0x89,0x42,0x08}, 2, true)
        : displacement(S::Identity, {0x8b,0x41,-1,0x89,0x42,0x08}, 2, true);
    auto guid = softwareBitmap
        ? displacement(S::Identity, {0x0f,0x10,0x41,-1,0x8d,0x4f,0x07,0x48,0x89,0x54,0x24,0x30,0xf3,0x0f,0x7f,0x42,0x0c}, 3, true)
        : displacement(S::Identity, {0x0f,0x10,0x41,-1,0xf3,0x0f,0x7f,0x42,0x0c}, 3, true);
    if (!window && !id && !guid)
    {
        // Identity can return a copy of the embedded record through an
        // out-of-line constructor. Verify its fields in the call target.
        const auto identity = code(S::Identity);
        const auto constructor = FindTrayInstruction(identity, {0x48,0x8b,0xda,0x48,0x8d,0x51,-1,
            0x48,0x8b,0xcb,0xe8,-1,-1,-1,-1,0x48,0x8b,0xc3});
        if (!constructor) return {};
        const auto offset = identity[*constructor + 6];
        if (!offset || offset >= 0x80) return {};
        std::int32_t targetDelta = 0;
        std::memcpy(&targetDelta, identity.data() + *constructor + 11, sizeof(targetDelta));
        const auto target = static_cast<std::int64_t>(adapter.Get(S::Identity).begin) +
            static_cast<std::int64_t>(*constructor) + 15 + targetDelta;
        if (target <= 0 || target > MAXDWORD) return {};
        const auto function = view.Function(static_cast<DWORD>(target));
        if (!function || !FindTrayInstruction(image.subspan(function->begin, function->end - function->begin),
            {0x48,0x8b,0x02,0x48,0x8b,0xd9,0x48,0x89,0x01,0x8b,0x42,0x08,0x89,0x41,0x08,
                0x0f,0x10,0x42,0x0c,0x48,0x83,0xc2,0x20,0xf3,0x0f,0x7f,0x41,0x0c})) return {};
        window = offset; id = offset + 8; guid = offset + 12;
    }
    const auto callback = displacement(S::SendOwner, {0x8b,0x93,-1,-1,-1,-1,0x85,0xd2}, 2);
    const auto version = displacement(S::SendOwner, {0x83,0xbb,-1,-1,-1,-1,0x04}, 2);
    auto icon = softwareBitmap
        ? displacement(S::Icon, {0x48,0x8b,0x87,-1,-1,-1,-1,0x48,0x8b,0xcb,0x48,0x89,0x03,0xe8}, 3)
        : displacement(S::Icon, {0x48,0x8d,0x9e,-1,-1,-1,-1,0x48,0x39,0x3b,0x0f,0x84}, 3);
    auto tip = softwareBitmap
        ? displacement(S::Tooltip, {0x48,0x8b,0xb6,-1,-1,-1,-1,0x48,0x85,0xf6,0x0f,0x85,-1,-1,-1,-1,0x48,0x8d,0x35}, 3)
        : displacement(S::Tooltip, {0x49,0x8d,0x8e,-1,-1,-1,-1,0x48,0x8d,0x44,0x24,0x20}, 3);
    if (softwareBitmap)
    {
        if (!icon) icon = displacement(S::Icon, {0x48,0x8b,0x8f,-1,-1,-1,-1,0x48,0x89,0x0b,
            0x48,0x85,0xc9,0x74,-1,0x48,0x8b,0x01,0x48,0x8b,0x40,0x08}, 3);
        if (!tip) tip = displacement(S::Tooltip, {0x48,0x8b,0xbf,-1,-1,-1,-1,0x48,0x85,0xff,
            0x75,-1,0x48,0x8d,0x3d}, 3);
    }
    const auto visibleVector = [&](S symbol) {
        const auto offset = displacement(symbol, {0x48,0x8b,0x41,-1,0x48,0x8b,0xda,0x48,0x8b,0xca,0x48,0x89,0x02}, 3, true);
        if (offset) return offset;
        return displacement(symbol, {0x48,0x8b,0x49,-1,0x48,0x8b,0xda,0x48,0x89,0x0a,
            0x48,0x85,0xc9,0x74,-1,0x48,0x8b,0x01,0x48,0x8b,0x40,0x08}, 3, true);
    };
    const auto promoted = visibleVector(S::Promoted);
    const auto overflow = visibleVector(S::Overflow);
    auto adjustment = displacement(S::VectorSize, {0x48,0x8d,0x41,-1,0x48,0xf7,0xd9}, 3, true);
    if (!adjustment) adjustment = displacement(S::VectorSize, {0x4c,0x8d,0x41,-1,0x48,0x8b,0xc1,
        0x48,0xf7,0xd8,0x4d,0x1b,0xc9,0x4d,0x23,0xc8}, 3, true);
    const auto begin = displacement(S::VectorSize, {0x48,0x2b,0x50,-1,0x48,0xc1,0xfa,0x03}, 3, true);
    const auto end = displacement(S::VectorSize, {0x48,0x8b,0x51,-1,0x49,0xf7,0xd8}, 3, true);
    if (!window || !id || !guid || !callback || !version || !icon || !tip || !promoted || !overflow ||
        !adjustment || !begin || !end || *end != *begin + 8 || *adjustment < 0x80) return {};
    const auto stringBuffer = code(S::StringBuffer);
    if (!FindTrayInstruction(stringBuffer, {0x48,0x8b,0x01,0x48,0x85,0xc0,0x74,0x05,0x48,0x8b,0x40,0x10,0xc3}) &&
        !FindTrayInstruction(stringBuffer, {0x48,0x8b,0x01,0x48,0x85,0xc0,0x75,0x08,0x48,0x8d,0x05,-1,-1,-1,-1,
            0xc3,0x48,0x8b,0x40,0x10,0xc3})) return {};
    result.window = *window; result.id = *id; result.guid = *guid; result.callback = *callback;
    result.version = *version; result.icon = *icon; result.tip = *tip;
    result.promoted = *promoted; result.overflow = *overflow;
    result.vectorAdjustment = 256 - *adjustment; result.vectorBegin = *begin; result.vectorEnd = *end;
    if (result.model > 0x1000 || result.manager > 0x1000 || !result.model || !result.manager ||
        result.id != result.window + 8 || result.guid != result.id + 4 ||
        result.callback != result.version + 4 || result.vectorAdjustment > result.vectorBegin) return {};
    if (!FindTrayInstruction(code(S::SendOwner), {0x48,0x8b,0x4b,static_cast<int>(result.window),0xff,0x15}) ||
        !FindTrayInstruction(code(S::SendOwner), {0x44,0x8b,0x43,static_cast<int>(result.id),0x4c,0x8b,0xce})) return {};
    const auto getAt = code(S::VectorAt);
    const auto vectorOffset = static_cast<int>(*adjustment);
    if (!FindTrayInstruction(getAt, {0x48,0x8d,0x42,vectorOffset,0x48,0xf7,0xda}) &&
        !FindTrayInstruction(getAt, {0x4c,0x8d,0x49,vectorOffset,0x48,0x8b,0xc1,0x48,0xf7,0xd8,
            0x48,0x1b,0xd2,0x49,0x85,0xd1})) return {};
    return result;
}
}
