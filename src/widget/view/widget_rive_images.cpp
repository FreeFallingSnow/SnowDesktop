#include "widget_rive_images.h"
#include "widget/packages/widget_rive_format.h"

#include <windows.h>
#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

namespace snowdesktop::widget_runtime::rive::images
{
using namespace native;
using Microsoft::WRL::ComPtr;
using Matrix = D2D1::Matrix3x2F;
namespace limits = widget::rive_format;
namespace
{
// One file, factory and single-threaded render target per worker. Rive owns the
// buffer IDs and sends updated positions independently of static UVs/indices.
struct Resources
{
    ComPtr<IWICImagingFactory> wic;
    ComPtr<ID2D1RenderTarget> target;
    std::unordered_map<Id, ComPtr<ID2D1Bitmap>> images;
    std::unordered_map<Id, std::vector<Point>> vertices;
    std::unordered_map<Id, std::vector<std::uint16_t>> indices;
    bool failed = false;
    unsigned pixels = 0;
};
Resources resources;

ID2D1Bitmap* Bitmap(Id id, Byte blend, float opacity)
{
    auto& r = resources;
    if (r.failed || opacity <= 0) return nullptr;
    const auto it = r.images.find(id);
    if (blend != 3 || !std::isfinite(opacity) || it == r.images.end())
    {
        r.failed = true;
        return nullptr;
    }
    return it->second.Get();
}
}

void Initialize(IWICImagingFactory* wic, ID2D1RenderTarget* target)
{
    resources.wic = wic;
    resources.target = target;
}

bool Failed() { return resources.failed; }

void Decode(Handle image, Id id, const Byte* data, size_t size)
{
    auto& r = resources;
    if (r.failed) return;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    ComPtr<ID2D1Bitmap> bitmap;
    UINT w = 0, h = 0;
    const auto props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    // Only the system PNG decoder. Fully copy the pixels while Rive owns data.
    if (!data || !size || size > 2 * 1024 * 1024 || r.images.size() >= limits::MaxImages ||
        FAILED(r.wic->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(const_cast<Byte*>(data), static_cast<DWORD>(size))) ||
        FAILED(CoCreateInstance(CLSID_WICPngDecoder, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&decoder))) ||
        FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h)) ||
        !w || !h || w > limits::MaxImageSide || h > limits::MaxImageSide ||
        (r.pixels += w * h) > limits::MaxPixels ||
        FAILED(r.wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(r.target->CreateBitmapFromWicBitmap(converter.Get(), &props, &bitmap)))
    {
        r.failed = true;
        return;
    }
    r.images[id] = std::move(bitmap);
    renderImageSetSize(image, w, h);
}

void DropImage(Id id) { resources.images.erase(id); }
void DropIndices(Id id) { resources.indices.erase(id); }
void DropVertices(Id id) { resources.vertices.erase(id); }

void UpdateIndices(Id id, std::uint16_t* data, size_t count)
{
    if (!data || !count || count > limits::MaxIndices || count % 3)
    {
        resources.failed = true;
        return;
    }
    resources.indices[id].assign(data, data + count);
}

void UpdateVertices(Id id, Point* data, size_t count)
{
    if (!data || !count || count > 16384 ||
        !std::all_of(data, data + count, [](Point p) { return std::isfinite(p.x) && std::isfinite(p.y); }))
    {
        resources.failed = true;
        return;
    }
    resources.vertices[id].assign(data, data + count);
}

void DrawImage(Handle, Id id, Byte blend, float opacity)
{
    if (auto* bitmap = Bitmap(id, blend, opacity))
        resources.target->DrawBitmap(bitmap, nullptr, std::min(1.f, opacity));
}

void DrawMesh(Handle, Id image, Id vertices, Id uvs, Id indices, unsigned vertexCount,
    unsigned indexCount, Byte blend, float opacity)
{
    auto* bitmap = Bitmap(image, blend, opacity);
    if (!bitmap) return;
    auto& r = resources;
    const auto v = r.vertices.find(vertices), uv = r.vertices.find(uvs);
    const auto list = r.indices.find(indices);
    ComPtr<ID2D1BitmapBrush> brush;
    if (v == r.vertices.end() || uv == r.vertices.end() || list == r.indices.end() ||
        !vertexCount || v->second.size() != vertexCount || uv->second.size() != vertexCount ||
        list->second.size() != indexCount || FAILED(r.target->CreateBitmapBrush(bitmap, &brush)))
    {
        r.failed = true;
        return;
    }
    brush->SetOpacity(std::min(1.f, opacity));
    const auto size = bitmap->GetSize();
    const auto previous = r.target->GetAntialiasMode();
    // FillMesh requires aliased coverage. Neighbouring triangles share one
    // sample per pixel at the edge; the bitmap itself remains bilinear.
    r.target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    for (unsigned i = 0; i < indexCount; i += 3)
    {
        const auto* ix = list->second.data() + i;
        if (ix[0] >= vertexCount || ix[1] >= vertexCount || ix[2] >= vertexCount)
        {
            r.failed = true;
            break;
        }
        const auto a = uv->second[ix[0]], b = uv->second[ix[1]], c = uv->second[ix[2]];
        Matrix source((b.x - a.x) * size.width, (b.y - a.y) * size.height,
            (c.x - a.x) * size.width, (c.y - a.y) * size.height, a.x * size.width, a.y * size.height);
        if (!source.Invert()) continue;
        const auto p = v->second[ix[0]], q = v->second[ix[1]], s = v->second[ix[2]];
        const Matrix destination(q.x - p.x, q.y - p.y, s.x - p.x, s.y - p.y, p.x, p.y);
        brush->SetTransform(source * destination);
        const D2D1_TRIANGLE triangle = { {p.x, p.y}, {q.x, q.y}, {s.x, s.y} };
        ComPtr<ID2D1Mesh> mesh;
        ComPtr<ID2D1TessellationSink> sink;
        if (FAILED(r.target->CreateMesh(&mesh)) || FAILED(mesh->Open(&sink)))
        {
            r.failed = true;
            break;
        }
        sink->AddTriangles(&triangle, 1);
        if (FAILED(sink->Close())) { r.failed = true; break; }
        r.target->FillMesh(mesh.Get(), brush.Get());
    }
    r.target->SetAntialiasMode(previous);
}
}
