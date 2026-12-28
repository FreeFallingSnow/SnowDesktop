#pragma once

#include <windows.h>
#include <memory>

namespace snowdesktop
{
// Scoped to the Shell batch. Overlay windows have no input or lifetime
// dependency on Explorer's thread.
class DesktopContentMigrationMask final
{
public:
    void Show(HINSTANCE instance, HWND desktop, bool light, bool storing, int total);
    void Update(bool storing, int finished);
    void Hide();
    static int VisibleCount();

private:
    struct Progress;
    static thread_local std::weak_ptr<Progress> current_;
    std::shared_ptr<Progress> progress_;
};
}
