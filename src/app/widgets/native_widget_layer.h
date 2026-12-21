#pragma once

#include "layout/native_widget_layout.h"
#include <functional>
#include <memory>
#include <optional>
#include <vector>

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
    struct Services
    {
        std::function<ID2D1Device*()> device;
        std::function<HWND()> desktop;
        std::function<bool(HWND)> dock;
        std::function<bool()> enabled, modal;
        std::function<std::vector<Item>()> collect;
        std::function<void(std::span<const Item>)> save;
        std::function<void(const Item&, ID2D1DeviceContext*, const Display&, POINT)> draw;
        std::function<Hit(const Item&, POINT)> hit;
        std::function<bool(const Item&, POINT, POINT)> placeholder;
        std::function<void(const std::wstring&, POINT, POINT)> menu;
        std::function<float()> radius, blur;
    };
    NativeWidgetLayer(WidgetEngine& engine, Services services);
    ~NativeWidgetLayer();
    void Refresh();
    void Invalidate(const std::wstring& id, const std::optional<RECT>& dirty);
    bool Add(DesktopWidget& widget, POINT point);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
