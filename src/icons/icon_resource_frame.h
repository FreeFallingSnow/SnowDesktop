#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace snowdesktop::icon_resource_frame
{
// ICO and RT_GROUP_ICON share their header and the first 12 bytes of each
// directory entry. The payload is a file offset (4 bytes) or resource ID (2).
inline constexpr std::size_t kMaxEntries = 256;
inline constexpr std::size_t kHeaderBytes = 6;
inline constexpr std::size_t kFileEntryBytes = 16;
inline constexpr std::size_t kGroupEntryBytes = 14;

// Pick the smallest sufficient native square, or the largest available.
// Zero delegates unknown directories to the Shell. Windows still chooses the
// appropriate color depth and decodes the actual frame.
constexpr int SelectEdge(std::span<const std::uint8_t> directory, std::size_t stride, int target)
{
    if (directory.size() < kHeaderBytes || directory[0] || directory[1] ||
        directory[2] != 1 || directory[3] ||
        (stride != kFileEntryBytes && stride != kGroupEntryBytes)) return 0;
    const auto count = static_cast<std::size_t>(directory[4] | (directory[5] << 8));
    if (count > kMaxEntries || directory.size() < kHeaderBytes + count * stride) return 0;

    int best = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto entry = directory.subspan(kHeaderBytes + i * stride, stride);
        if (entry[0] != entry[1]) continue;
        const int edge = entry[0] ? entry[0] : 256;
        if (edge == target) return edge;
        if (best < target ? edge > best : edge >= target && edge < best)
            best = edge;
    }
    return best;
}
} // namespace snowdesktop::icon_resource_frame
