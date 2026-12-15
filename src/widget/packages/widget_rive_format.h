#pragma once

#include "../../../third_party/rive/vector_format.h"

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace snowdesktop::widget::rive_format
{
// Check before *any* native import. Rive may create its own scripting VM even
// with a null VM parameter. Accept only self-contained v7 vector objects.
inline bool Validate(std::string_view data)
{
    if (!data.starts_with("RIVE") || data.size() > 2 * 1024 * 1024)
        return false;
    data.remove_prefix(4);
    const auto read = [&](unsigned& out) {
        out = 0;
        for (unsigned shift = 0; shift <= 28 && !data.empty(); shift += 7)
        {
            const auto b = static_cast<unsigned char>(data.front());
            data.remove_prefix(1);
            if (shift == 28 && b > 15) return false;
            out |= (b & 127u) << shift;
            if (b < 128) return true;
        }
        return false;
    };
    unsigned value = 0;
    if (!read(value) || value != 7 || !read(value) || !read(value)) return false;
    unsigned keys = 0;
    for (;;)
    {
        if (!read(value)) return false;
        if (!value) break;
        if (++keys > 2048 || value > 65535) return false;
    }
    const size_t tableBytes = ((keys + 3) / 4) * 4;
    if (tableBytes > data.size()) return false;
    data.remove_prefix(tableBytes);
    unsigned count = 0, artboards = 0;
    while (!data.empty())
    {
        unsigned type = 0;
        if (!read(type) || type >= objects.size() || objects[type] != '+' ||
            (count == 0) != (type == 23) || ++count > 16384) return false;
        if (type == 1 && ++artboards > 64) return false;
        unsigned properties = 0;
        for (;;)
        {
            unsigned key = 0;
            if (!read(key)) return false;
            if (!key) break;
            if (++properties > 256 || key >= fields.size() || !OwnsField(type, key)) return false;
            switch (fields[key])
            {
            case 'b':
                if (data.empty() || static_cast<unsigned char>(data.front()) > 1) return false;
                data.remove_prefix(1);
                break;
            case 'u':
                if (!read(value)) return false;
                break;
            case 's':
                if (!read(value) || value > 65536 || value > data.size()) return false;
                data.remove_prefix(value);
                break;
            case 'f':
            case 'c':
                if (data.size() < 4) return false;
                std::memcpy(&value, data.data(), 4);
                if (fields[key] == 'f' && !std::isfinite(std::bit_cast<float>(value))) return false;
                data.remove_prefix(4);
                break;
            default:
                return false;
            }
        }
    }
    return artboards > 0;
}
}
