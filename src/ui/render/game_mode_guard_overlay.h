#pragma once

#include <windows.h>
#include <vector>

namespace snowdesktop::game_mode_guard
{
struct Presentation;

class Overlay final
{
public:
    Overlay(HINSTANCE instance, HWND controller, UINT restoreMessage,
        const Presentation& presentation);
    ~Overlay();
    Overlay(const Overlay&) = delete;
    Overlay& operator=(const Overlay&) = delete;

    bool Prepare();
    void Show();
    void Clear();

private:
    bool Render(HWND window, int width, int height, UINT dpi) const;
    void PaintCard(HDC dc, int width, int height) const;
    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wp, LPARAM lp);

    HINSTANCE instance_;
    HWND controller_;
    UINT restoreMessage_;
    const Presentation& presentation_;
    HWND desktop_ = nullptr;
    std::vector<HWND> windows_;
};
}
