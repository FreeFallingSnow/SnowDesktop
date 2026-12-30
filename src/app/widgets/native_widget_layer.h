#pragma once

#include "layout/native_widget_layout.h"
#include "layout/native_widget_grid.h"
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace snowdesktop::widget_runtime { struct WidgetSurfacePaint; }
class WidgetEngine;
struct ID2D1Device;
struct ID2D1DeviceContext;
struct DesktopWidget;

class NativeWidgetLayer
{
public:
    using Item = snowdesktop::native_widgets::Item;
    using Display = snowdesktop::native_widgets::Display;
    enum class Hit { Content, Move, Resize };
    // The last preview owns the drop decision. A rejected transfer must
    // never fall through to saving the previous whole-card position.
    struct DropPreview
    {
        enum class Kind { Place, Restore, Storage, Bar, Stack, Detach };
        Kind kind = Kind::Place;
        std::wstring memberId, remainingMember, target;
        bool Transferring() const { return kind != Kind::Place && kind != Kind::Restore; }
    };
    struct Services
    {
        std::function<ID2D1Device*()> device;
        std::function<HWND()> desktop;
        std::function<bool(HWND)> dock;
        std::function<bool()> enabled, modal;
        std::function<std::vector<Item>()> collect;
        std::function<void(std::span<const Item>)> save;
        std::function<void(std::span<const Item>)> projectStorage;
        std::function<void(const Item&)> moveStorage;
        std::function<void(Item&)> resolveStorage;
        std::function<bool(const Item&, bool)> reveal;
        std::function<bool()> dragging;
        std::function<bool(const Item&)> changesOnDrag;
        std::function<LONG(const Item&)> visibleHeight;
        std::function<bool(const Item&)> usesFoldedFrame, expandOnHover;
        std::function<bool(POINT)> desktopAt;
        std::function<void(POINT)> expansionPointer;
        std::function<LRESULT(HWND, const std::wstring&, UINT, WPARAM, LPARAM, POINT)> storageInput;
        std::function<void(const Item&, ID2D1DeviceContext*, const Display&, POINT,
            snowdesktop::widget_runtime::WidgetSurfacePaint*)> draw;
        std::function<Hit(const Item&, POINT, bool)> hit;
        std::function<bool(const Item&, POINT, POINT)> placeholder;
        std::function<void(const std::wstring&, POINT, POINT)> menu;
        std::function<float()> zoom;
        std::function<std::vector<Display>()> displays;
        std::function<void(POINT)> hover;
        std::function<void()> syncTooltip, layoutChanged;
        std::function<bool(HWND)> registerDrop;
        std::function<std::function<void()>(const std::wstring&)> takeDrag;
        std::function<void()> beginMove;
        std::function<DropPreview(const Item&, POINT, bool)> dragHint;
        std::function<void()> focusInput;
        std::function<unsigned(const std::wstring&, bool)> press;
        std::function<void(const std::wstring&)> selectStorage;
        std::function<void(unsigned)> release;
        std::function<bool(const Item&, POINT, bool, const DropPreview&)> drop;
        std::function<void(const std::wstring&, int)> scroll;
    };
    NativeWidgetLayer(WidgetEngine& engine, Services services);
    ~NativeWidgetLayer();
    void Refresh();
    void UpdateGridLimits(const DesktopWidget& widget);
    void RefreshInteraction();
    HWND PrivateDesktopTarget() const;
    void MarkStorageDragPaint(const std::wstring& owner);
    void InvalidateStorageDragPaint();
    struct Presentation
    {
        bool contentVisible, occluded, dragging;
        bool hovered;
        LONG visibleHeight;
        std::wstring contentId;
    };
    std::optional<Presentation> Inspect(const std::wstring& owner) const;
    struct OrderState
    {
        unsigned sequence = 0, passes = 0, withAnimation = 0, deferred = 0, failures = 0;
        bool protecting = false;
        unsigned shown = 0, topmost = 0, unpaired = 0;
    };
    OrderState InspectOrder() const;
    void SyncStorageViews();
    void CheckOrder();
    bool HasPresentedWindows() const;
    void BeginShowDesktopProtection(DWORD action);
    void ProtectShowDesktopOrder(DWORD action);
    void ReleaseShowDesktopTransitionProtection();
    void EndShowDesktopProtection(DWORD action = 0);
    void ReconcileShowDesktopProtection(DWORD currentAction);
    void SyncDesktopOrder();
    HWND CoverageRoot() const;
    void SetCoverage(std::span<const RECT> screenRects);
    void CancelInput();
    bool Hovered(const std::wstring& owner) const;
    bool Owns(HWND window) const;
    HWND WindowAt(POINT screen) const;
    HWND WindowFor(const std::wstring& id) const;
    std::wstring PresentedContentId(const std::wstring& owner) const;
    bool ContentAt(HWND hit, POINT screen, std::wstring& id, RECT& frame) const;
    std::optional<float> ScaleFor(const std::wstring& id) const;
    std::optional<RECT> Bounds(const std::wstring& id) const;
    std::wstring TargetAt(POINT screen, const std::wstring& except) const;
    void Invalidate(const std::wstring& id, const std::optional<RECT>& dirty);
    std::vector<Display> PageDisplays() const;
    snowdesktop::native_widgets::SizeGrid GridFor(HMONITOR monitor) const;
    struct OverflowItem
    {
        std::wstring id, contentId;
        unsigned page;
        bool canMove;
    };
    std::vector<OverflowItem> Overflow() const;
    bool MoveOverflowToPrimary(DesktopWidget& widget);
    bool Add(DesktopWidget& widget, POINT point, bool automatic = true, RECT* preview = nullptr);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
