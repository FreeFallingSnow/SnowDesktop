#pragma once

#include <cstdint>
#include <type_traits>

namespace snowdesktop::widget_runtime::rive
{
// Private same-build protocol. Only the worker sees Rive objects. The parent
// owns dimensions and never uses peer-supplied offsets or pointers.
constexpr unsigned MaxSide = 1024;
constexpr unsigned MaxBytes = 2 * 1024 * 1024;
constexpr unsigned MaxInputs = 32;
constexpr unsigned Slot = 128;
constexpr unsigned Protocol = 0x52495601;

enum class Op : unsigned { Open, Advance, Seek, Set, Trigger };
enum class Error : unsigned { None, Invalid, Unsupported, Artboard, Playback,
    Input, Renderer, Timeout, Closed, Worker, Limit, InvalidOperation };
enum class Kind : unsigned { Boolean, Number, Trigger };

struct Options
{
    char artboard[Slot], machine[Slot], animation[Slot];
    unsigned width, height;
};
struct Input
{
    char name[Slot];
    Kind kind;
    float number;
};
struct Request
{
    Op op;
    float seconds;
    unsigned count;
    Input inputs[MaxInputs];
};
struct Channel
{
    unsigned protocol;
    Options options;
    unsigned length;
    Request request;
    Error error;
    bool machine;
    bool active;
    float artboardWidth, artboardHeight;
    // Initial file data is replaced by premultiplied BGRA after import.
    std::uint8_t buffer[MaxSide * MaxSide * 4];
};
static_assert(std::is_trivial_v<Channel> && sizeof(Channel::buffer) >= MaxBytes);
}
