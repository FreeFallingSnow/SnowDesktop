#pragma once

namespace snowdesktop::widget_runtime::rive
{
// Each helper owns exactly one scene and calls Rive on one thread.
bool InitializeRenderer(void* factory, unsigned width, unsigned height);
bool Render(void* board, void* renderer, float width, float height, unsigned char* pixels);
}
