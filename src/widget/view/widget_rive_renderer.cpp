#include "widget_rive_renderer.h"
#include "widget/runtime/widget_rive_native.h"

#include <windows.h>
#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace snowdesktop::widget_runtime::rive
{
namespace
{
using namespace native;
using Microsoft::WRL::ComPtr;
using Matrix = D2D1::Matrix3x2F;

struct Paint
{
    bool stroke = false;
    unsigned color = 0xff000000;
    float thickness = 1;
    Byte join = 0, cap = 0;
    ComPtr<ID2D1Brush> gradient;
};

struct State
{
    Matrix matrix = Matrix::Identity();
    size_t clips = 0;
};

struct Canvas
{
    unsigned width = 0, height = 0;
    ComPtr<ID2D1Factory> factory;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1RenderTarget> target;
    std::unordered_map<Id, ComPtr<ID2D1PathGeometry>> paths;
    std::unordered_map<Id, Paint> paints;
    std::vector<State> stack;
    std::vector<ComPtr<ID2D1Layer>> clips;
    bool failed = false;

    void popClips(size_t depth)
    {
        while (clips.size() > depth)
        {
            target->PopLayer();
            clips.pop_back();
        }
    }
};
Canvas canvas;

void UpdatePath(Id id, Point* points, Byte* verbs, size_t count, Byte rule)
{
    auto& c = canvas;
    if (c.failed) return;
    if (count > 65536 || c.paths.size() > 16384) { c.failed = true; return; }
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(c.factory->CreatePathGeometry(&path)) || FAILED(path->Open(&sink)))
    {
        c.failed = true;
        return;
    }
    sink->SetFillMode(rule == 1 ? D2D1_FILL_MODE_ALTERNATE : D2D1_FILL_MODE_WINDING);
    bool open = false;
    const auto next = [&]() {
        const auto point = *points++;
        if (!std::isfinite(point.x) || !std::isfinite(point.y)) c.failed = true;
        return D2D1::Point2F(point.x, point.y);
    };
    for (size_t i = 0; i < count && !c.failed; ++i)
    {
        switch (verbs[i])
        {
        case 0:
            if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->BeginFigure(next(), D2D1_FIGURE_BEGIN_FILLED);
            open = true;
            break;
        case 1: sink->AddLine(next()); break;
        case 2: sink->AddQuadraticBezier(D2D1_QUADRATIC_BEZIER_SEGMENT{ next(), next() }); break;
        case 4: sink->AddBezier(D2D1_BEZIER_SEGMENT{ next(), next(), next() }); break;
        case 5:
            if (open) sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            open = false;
            break;
        default: c.failed = true; break;
        }
    }
    if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) c.failed = true;
    c.paths[id] = std::move(path);
}

D2D1_COLOR_F Color(unsigned argb)
{
    return D2D1::ColorF(argb & 0xffffffu, static_cast<float>(argb >> 24) / 255.f);
}

// The binding sends incremental paint changes. Fields are packed, unaligned,
// and emitted in flag order. Each gradient carries all its stops.
void UpdatePaint(Id id, Byte* bytes, size_t size)
{
    auto& c = canvas;
    if (c.failed) return;
    if (c.paints.size() > 16384) { c.failed = true; return; }
    auto& paint = c.paints[id];
    const auto read = [&](auto& value) {
        if (size < sizeof(value)) { c.failed = true; return; }
        std::memcpy(&value, bytes, sizeof(value));
        size -= sizeof(value);
        bytes += sizeof(value);
    };
    std::uint16_t flags = 0;
    read(flags);
    Byte code = 0;
    if (flags & 1) { read(code); paint.stroke = code == 0; }
    if (flags & 2) read(paint.color);
    if (flags & 4) read(paint.thickness);
    if (flags & 8) read(paint.join);
    if (flags & 16) read(paint.cap);
    if (flags & 32) { read(code); if (code != 3) c.failed = true; }
    if (flags & (64 | 128))
    {
        unsigned count = 0;
        read(count);
        if (!count || count > 256) { c.failed = true; return; }
        std::vector<D2D1_GRADIENT_STOP> stops(count);
        for (auto& stop : stops)
        {
            unsigned color = 0;
            read(stop.position);
            read(color);
            stop.color = Color(color);
        }
        ComPtr<ID2D1GradientStopCollection> collection;
        if (FAILED(c.target->CreateGradientStopCollection(stops.data(), count, &collection)))
        {
            c.failed = true;
            return;
        }
        D2D1_POINT_2F start{}, end{};
        read(start);
        if (flags & 128)
        {
            float radius = 0;
            read(radius);
            ComPtr<ID2D1RadialGradientBrush> brush;
            if (FAILED(c.target->CreateRadialGradientBrush(
                D2D1::RadialGradientBrushProperties(start, {}, radius, radius), collection.Get(), &brush)))
                c.failed = true;
            paint.gradient = brush;
        }
        else
        {
            read(end);
            ComPtr<ID2D1LinearGradientBrush> brush;
            if (FAILED(c.target->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(start, end), collection.Get(), &brush)))
                c.failed = true;
            paint.gradient = brush;
        }
    }
    else if (flags & 256) paint.gradient.Reset();
    if (size || !std::isfinite(paint.thickness)) c.failed = true;
}

void Draw(Handle, Id path, Id paintId, float opacity)
{
    auto& c = canvas;
    if (c.failed || opacity <= 0) return;
    auto geometry = c.paths.find(path);
    if (geometry == c.paths.end()) { c.failed = true; return; }
    const auto& paint = c.paints[paintId];
    ComPtr<ID2D1Brush> brush = paint.gradient;
    if (!brush)
    {
        ComPtr<ID2D1SolidColorBrush> solid;
        if (FAILED(c.target->CreateSolidColorBrush(Color(paint.color), &solid)))
        { c.failed = true; return; }
        brush = solid;
    }
    brush->SetOpacity(std::clamp(opacity, 0.f, 1.f));
    if (!paint.stroke)
        c.target->FillGeometry(geometry->second.Get(), brush.Get());
    else
    {
        const auto cap = paint.cap == 1 ? D2D1_CAP_STYLE_ROUND :
            paint.cap == 2 ? D2D1_CAP_STYLE_SQUARE : D2D1_CAP_STYLE_FLAT;
        const auto join = paint.join == 1 ? D2D1_LINE_JOIN_ROUND :
            paint.join == 2 ? D2D1_LINE_JOIN_BEVEL : D2D1_LINE_JOIN_MITER;
        ComPtr<ID2D1StrokeStyle> style;
        if (FAILED(c.factory->CreateStrokeStyle(
            D2D1::StrokeStyleProperties(cap, cap, cap, join), nullptr, 0, &style)))
        { c.failed = true; return; }
        c.target->DrawGeometry(geometry->second.Get(), brush.Get(), paint.thickness, style.Get());
    }
}

void Clip(Handle, Id id)
{
    auto& c = canvas;
    if (c.failed) return;
    ComPtr<ID2D1Layer> layer;
    auto path = c.paths.find(id);
    if (path == c.paths.end() || c.clips.size() >= 32 ||
        FAILED(c.target->CreateLayer(nullptr, &layer))) { c.failed = true; return; }
    c.target->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), path->second.Get()), layer.Get());
    c.clips.push_back(std::move(layer));
}

void Save(Handle)
{
    auto& c = canvas;
    if (c.stack.size() >= 256) { c.failed = true; return; }
    State state;
    c.target->GetTransform(&state.matrix);
    state.clips = c.clips.size();
    c.stack.push_back(state);
}

void Restore(Handle)
{
    auto& c = canvas;
    if (c.stack.empty()) { c.failed = true; return; }
    const auto state = c.stack.back();
    c.stack.pop_back();
    c.popClips(state.clips);
    c.target->SetTransform(state.matrix);
}

void Transform(Handle, float xx, float xy, float yx, float yy, float tx, float ty)
{
    Matrix previous;
    canvas.target->GetTransform(&previous);
    canvas.target->SetTransform(Matrix(xx, xy, yx, yy, tx, ty) * previous);
}
}

bool InitializeRenderer(void* factory, unsigned width, unsigned height)
{
    auto& c = canvas;
    c.width = width;
    c.height = height;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA,
            WICBitmapCacheOnLoad, &c.bitmap)) ||
        FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, c.factory.GetAddressOf())) ||
        FAILED(c.factory->CreateWicBitmapRenderTarget(c.bitmap.Get(),
            D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96),
            &c.target))) return false;
    const auto drop = [](Id) {};
    initFactoryCallbacks(factory,
        [](Handle, Id, const Byte*, size_t) { canvas.failed = true; }, drop, Draw,
        [](Handle, Id, Byte, float) { canvas.failed = true; },
        [](Handle, Id, Id, Id, Id, unsigned, unsigned, Byte, float) { canvas.failed = true; },
        UpdatePath, Clip, Save, Restore, Transform, UpdatePaint,
        [](Id, std::uint16_t*, size_t) {}, [](Id, Point*, size_t) {},
        [](Id id) { canvas.paths.erase(id); }, [](Id id) { canvas.paints.erase(id); },
        drop, drop, [](Handle) {});
    return true;
}

bool Render(void* board, void* renderer, float width, float height, unsigned char* pixels)
{
    auto& c = canvas;
    const float w = static_cast<float>(c.width), h = static_cast<float>(c.height);
    const float scale = std::min(w / width, h / height);
    c.target->BeginDraw();
    c.target->Clear(D2D1::ColorF(0u, 0.f));
    c.target->SetTransform(Matrix::Scale(scale, scale) *
        Matrix::Translation((w - width * scale) * .5f, (h - height * scale) * .5f));
    artboardDraw(board, renderer);
    c.popClips(0);
    if (FAILED(c.target->EndDraw()) || c.failed || !c.stack.empty()) return false;
    return SUCCEEDED(c.bitmap->CopyPixels(nullptr, c.width * 4, c.width * c.height * 4, pixels));
}
}
