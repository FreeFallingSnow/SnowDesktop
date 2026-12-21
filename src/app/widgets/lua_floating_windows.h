#pragma once

#include <windows.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct ID2D1Device;
struct ID2D1DeviceContext;
class WidgetEngine;
namespace snowdesktop::widget_runtime { struct FloatingWindow; }

class LuaFloatingWindows
{
public:
    struct Services
    {
        std::function<ID2D1Device*()> device;
        std::function<bool()> modal, suppressed;
        std::function<bool(const std::wstring&)> pageHidden;
        std::function<void()> outside;
        std::function<void(const std::wstring&, POINT, POINT, std::string_view)> menu;
        std::function<HWND(POINT, HWND)> dropWindow;
        std::function<std::optional<POINT>(const std::wstring&, POINT, HWND)> desktopDrop;
        std::function<std::optional<POINT>(const std::wstring&)> desktopCenter;
        std::function<float()> blur;
        std::function<void(ID2D1DeviceContext*, RECT, RECT, UINT,
            const snowdesktop::widget_runtime::FloatingWindow&)> chrome;
    };
    LuaFloatingWindows(WidgetEngine& engine, Services services);
    ~LuaFloatingWindows();
    void Refresh(const std::wstring& id = {}, std::string_view surface = {});
    bool HasInput() const;
    struct InputSurface
    {
        HWND window;
        std::wstring id;
        std::string surface;
        RECT bounds;
        bool draggable;
    };
    bool Owns(HWND window) const;
    HWND WindowAt(POINT screen) const;
    std::vector<InputSurface> InputSurfaces() const;
    using Icon = std::function<void(HMENU, UINT_PTR, const wchar_t*)>;
    std::function<bool(UINT)> AppendLayerMenu(HMENU menu, const std::wstring& id, const Icon& icon);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
