#pragma once

#include "widget/runtime/widget_rive_native.h"

struct IWICImagingFactory;
struct ID2D1RenderTarget;

namespace snowdesktop::widget_runtime::rive::images
{
void Initialize(IWICImagingFactory* wic, ID2D1RenderTarget* target);
bool Failed();
void Decode(native::Handle image, native::Id id, const native::Byte* data, size_t size);
void DropImage(native::Id id);
void UpdateIndices(native::Id id, std::uint16_t* data, size_t count);
void UpdateVertices(native::Id id, native::Point* data, size_t count);
void DropIndices(native::Id id);
void DropVertices(native::Id id);
void DrawImage(native::Handle, native::Id id, native::Byte blend, float opacity);
void DrawMesh(native::Handle, native::Id image, native::Id vertices, native::Id uvs,
    native::Id indices, unsigned vertexCount, unsigned indexCount, native::Byte blend, float opacity);
}
