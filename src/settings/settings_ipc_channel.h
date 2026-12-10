#pragma once

#include "settings_ipc_wire.h"
#include <windows.h>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace snowdesktop::settings_ipc
{
/** Inherited anonymous pipes, with callbacks dispatched on the owning STA.
 * Synchronous calls service only this endpoint's messages while waiting. This
 * permits a host action to query the UI without dispatching arbitrary input
 * reentrantly. File pickers and confirmations use asynchronous completions.
 * The endpoint outlives a connection so durable backend completions can still
 * be marshalled to the application after the settings child exits.
 */
class Channel final
{
public:
    using Handler = std::function<Bytes(std::span<const std::byte>)>;
    using Completion = std::function<void(Bytes, std::exception_ptr)>;
    using DeferredHandler = std::function<void(std::span<const std::byte>, Completion)>;
    Channel();
    ~Channel();
    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;

    // Takes ownership of all three handles, including on failure.
    void Open(HANDLE readPipe, HANDLE writePipe, HANDLE peerProcess);
    void Close() noexcept;
    bool Connected() const noexcept;
    DWORD PeerProcessId() const noexcept;
    bool OwnsPeerWindow(HWND window) const noexcept;
    HWND Window() const noexcept;
    bool Post(std::function<void()> task);
    // Weak lifetime-safe callbacks for backend workers that can outlive UI
    // close. They stop accepting work before the owner endpoint is destroyed.
    std::function<bool(std::function<void()>)> Poster();
    std::function<HWND()> WindowProvider();
    void SetDisconnected(std::function<void()> callback);
    void BindRaw(std::string name, Handler handler);
    // Handler starts owner work and acknowledges it later. The responder is
    // lifetime/connection safe and may be called from a worker thread.
    void BindDeferredRaw(std::string name, DeferredHandler handler);
    void Unbind(std::string_view name);
    // Briefly wait for this endpoint's queued frames on its owning STA.
    // An idle timeout leaves the connection and requests alive.
    bool DispatchIncoming(DWORD timeoutMs);
    Bytes Request(std::string_view name, Bytes arguments, DWORD timeoutMs = 30000);
    // Returns after queueing. Completion runs on the owner STA, including on
    // peer failure or timeout. Explicit Close/destruction cancels delivery.
    void RequestAsync(std::string_view name, Bytes arguments, Completion completion,
        DWORD timeoutMs = 30000);
    void NotifyRaw(std::string_view name, Bytes arguments);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace snowdesktop::settings_ipc
