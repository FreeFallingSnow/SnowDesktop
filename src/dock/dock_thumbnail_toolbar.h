#pragma once
#include "taskbar_hook/thumbnail_toolbar_protocol.h"
#include <memory>
#include <vector>

namespace snowdesktop::thumbnail_toolbar
{
Target Capture(HWND window);
// Worker-only, read-only query for an exact HWND in Explorer's taskbar.
// An empty result means the native task list was unavailable.
std::optional<bool> QueryTaskbarMembership(const Target& shell, const Target& target);
struct Click { Target target; std::uint64_t identity = 0; DWORD button = 0; };
struct Update
{
    std::vector<Snapshot> snapshots;
    std::vector<Target> dismiss;
};
// Prepare symbols before hover and cache per-window snapshots across opens.
// Native queries stay off the UI thread; no targets means no sampling.
class Client
{
public:
    Client();
    ~Client();
    Client(const Client&) = delete;
    void SetTargets(const std::vector<HWND>& windows);
    void SetNotification(HWND window, UINT message);
    void Invoke(Click click);
    Update Take();
private:
    struct State;
    std::unique_ptr<State> state_;
};
DWORD QueryNative(HWND taskband, HMODULE entry, const Adapter& adapter, const Target& target,
    Snapshot& snapshot, const Click* click = nullptr, bool* dismiss = nullptr, Action action = Action::Toolbar);
}
