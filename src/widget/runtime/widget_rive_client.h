#pragma once

#include "widget_rive_protocol.h"
#include <windows.h>
#include <future>
#include <string>
#include <string_view>
#include <vector>

namespace snowdesktop::widget_runtime::rive
{
// The transport buffer belongs to the worker until its reply. Keep only the
// completed pixels and metadata needed by draw.animation and player:status.
struct Frame
{
    std::vector<std::uint8_t> pixels;
    bool machine = false, active = false;
    float artboardWidth = 0, artboardHeight = 0;
};

class Client
{
public:
    Client() = default;
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    ~Client();

    Error open(const Options& options, std::string_view bytes);
    Error submit(const Request& request);
    const Frame& frame() const { return frame_; }
    unsigned width() const { return options_.width; }
    unsigned height() const { return options_.height; }
    bool paused = false;

private:
    Error launch();
    void reconnect();
    void disconnect();
    void publish();
    Error wait(DWORD milliseconds);
    HANDLE job_ = nullptr, process_ = nullptr, mapping_ = nullptr;
    HANDLE request_ = nullptr, done_ = nullptr;
    Channel* channel_ = nullptr;
    Options options_{};
    std::string asset_;
    Frame frame_;
    std::future<Error> opening_;
    ULONGLONG nextRetry_ = 0;
    Error failure_ = Error::None;
    bool reserved_ = false;
};
const char* Message(Error error);
}
