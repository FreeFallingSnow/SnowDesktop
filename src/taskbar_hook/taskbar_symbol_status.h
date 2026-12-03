#pragma once

#include <cstdint>

namespace snowdesktop::taskbar_hook
{
enum class SymbolFile : std::uint8_t { Taskbar, Explorer };
enum class SymbolPhase : std::uint8_t { Idle, Checking, Missing, Downloading, Ready, Unavailable, Failed };

struct SymbolStatus
{
    SymbolPhase phase = SymbolPhase::Idle;
    std::uint32_t received = 0;
    std::uint32_t total = 0;
    std::uint32_t error = 0;
};
}
