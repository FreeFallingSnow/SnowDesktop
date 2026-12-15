#pragma once

#include "widget_rive_protocol.h"
#include <windows.h>
#include <string_view>

namespace snowdesktop::widget_runtime::rive
{
class Client
{
public:
    Client() = default;
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    ~Client() { close(); }

    Error open(const Options& options, std::string_view bytes);
    Error submit(const Request& request);
    void close();
    const Channel* frame() const { return channel_; }
    unsigned width() const { return width_; }
    unsigned height() const { return height_; }
    bool paused = false;

private:
    Error wait(DWORD milliseconds);
    HANDLE job_ = nullptr, process_ = nullptr, mapping_ = nullptr;
    HANDLE request_ = nullptr, done_ = nullptr;
    Channel* channel_ = nullptr;
    unsigned width_ = 0, height_ = 0;
    bool reserved_ = false;
};
const char* Message(Error error);
}
