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
    void PaintCard(HWND window, HDC dc) const;
    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wp, LPARAM lp);

    HINSTANCE instance_;
    HWND controller_;
    UINT restoreMessage_;
    const Presentation& presentation_;
    std::vector<HWND> windows_;
};
}
