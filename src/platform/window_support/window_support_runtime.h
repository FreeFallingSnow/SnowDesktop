#pragma once

#include "window_capabilities.h"
#include "window_support_protocol.h"
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace snowdesktop::window_support
{
enum class WindowAction { Pin, Unpin, Minimize, Restore, Close, ConfigureSupport, RevokeSupport };
void NotifyWindowActionFailure(WindowAction action, DWORD error,
    protocol::WindowIdentity target = {});

class ShowDesktopCompletion final
{
public:
    ~ShowDesktopCompletion();
    bool Wait(DWORD timeout, bool dispatchSentMessages = false) const;

private:
    friend class Runtime;
    ShowDesktopCompletion();
    void Complete(bool prepared);

    HANDLE event_ = nullptr;
    std::atomic_bool prepared_ = false;
};

// One instance belongs to the real desktop host. Settings processes receive
// the status over existing settings IPC and never inspect their own token.
class Runtime final
{
public:
    using Completion = std::function<void(const protocol::Response&)>;
    using PointerCallback = std::function<void(const protocol::PointerEvent&)>;
    Runtime();
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
    void Start();
    void Stop();
    // UI-thread publication; worker/Hook callbacks never call DesktopApp.
    void Poll();
    SupportStatus Status() const;
    CapabilityRoute Resolve(Capability capability, HWND target = nullptr) const;
    // Forwarded event/helper state only. No value means use live native input,
    // including when the native event observer itself is available.
    std::optional<std::uint32_t> PointerButtons() const;
    std::uint32_t PointerPresses() const;
    bool PointerPosition(POINT& point) const;
    void QueueSimulatedTouchPress(POINT point, DWORD time);
    void QueueHardwareTouchPress(POINT point, DWORD time);
    void SetPinAppearance(protocol::PinAppearance appearance);
    void SetPinPeek(HWND target);
    void SetPointerCallback(PointerCallback callback);
    void SetNativeCapability(Capability capability, bool available);
    void RecordFailure(Capability capability, HWND target, Provider provider, DWORD error);
    void SetAuthorizationRequestHandler(std::function<void()> handler);
    void SetStatusChangedHandler(std::function<void()> handler);
    bool RequestPinAuthorization(HWND target);
    // Called on the host UI thread after an explicit request. The next action
    // for the same window and state replaces the previous observation.
    void ObserveWindowAction(WindowAction action, HWND target, DWORD timeoutMs = 5000);
    bool Submit(protocol::Request request, Completion completion = {});
    std::shared_ptr<ShowDesktopCompletion> PrepareShowDesktop(
        protocol::ShowDesktopPreparation preparation, bool alignOnly = false, bool restoring = false);
    void Configure(bool enabled, HWND owner, std::function<void(DWORD)> completion);
    protocol::Response HelperSnapshot() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
Runtime& WindowSupport();
}
