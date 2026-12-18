#pragma once

#include <cstdint>

namespace snowdesktop::taskbar_hook
{
enum class SymbolFile : std::uint8_t { Taskbar, Explorer };
enum class SymbolPhase : std::uint8_t { Idle, Checking, Missing, Downloading, Ready, Unavailable, Failed };

// Stable screenshot identifiers. Keep assigned values when adding new steps.
enum class SymbolStep : std::uint16_t
{
    Unknown = 0,
    HelperStart = 101, HelperWait = 102, HelperResult = 103,
    SystemPath = 201, OpenFile = 202,
    CreateMapping = 211, MapView = 212, QueryRegion = 213, ShortRegion = 214,
    DosHeader = 221, NtHeader = 222, ImageSize = 223, PeHeader = 224,
    Architecture = 225,
    DebugDirectory = 231,
    CodeView = 232,
    CacheDirectory = 301, CacheLookup = 302,
    Session = 401, Connect = 402, Request = 403, Send = 404, Response = 405,
    ContentLength = 411, Receive = 412, DownloadSize = 413,
    CreatePartial = 421, WritePartial = 422, ClosePartial = 423, ReplaceCache = 424,
    Initialize = 501,
    LoadCached = 511, LoadDownloaded = 512,
    VerifyCached = 521, VerifyDownloaded = 522,
    LookupFunction = 531, ValidateFunction = 532,
};

struct SymbolStatus
{
    SymbolPhase phase = SymbolPhase::Idle;
    std::uint32_t received = 0;
    std::uint32_t total = 0;
    std::uint32_t error = 0;
    SymbolStep step = SymbolStep::Unknown;
};
}
