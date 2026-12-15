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
inline constexpr unsigned MaxImages = 16, MaxImageSide = 2048, MaxPixels = 4194304;
inline constexpr unsigned MaxIndices = 4096 * 3;

// Additional Rive v7 core types. Keep the generated vector allowlist unchanged.
enum ImageType : unsigned { Image = 100, ImageAsset = 105, Contents = 106, Vertex = 108, Mesh = 109 };

inline char ImageField(unsigned type, unsigned key)
{
    switch (type)
    {
    case ImageAsset:
        if (key == 203) return 's';
        if (key == 204) return 'u';
        if (key == 207 || key == 208) return 'f';
        break;
    case Contents: return key == 212 ? 's' : 0;
    case Image:
        if (key == 206 || key == 23 || key == 129) return 'u';
        if ((key >= 13 && key <= 18) || key == 380 || key == 381) return 'f';
        break;
    case Vertex:
        if (key == 24 || key == 25 || key == 215 || key == 216) return 'f';
        break;
    case Mesh:
        if (key == 223) return 's';
        break;
    default: return 0;
    }
    if (type != ImageAsset && (key == 4 || key == 5)) return key == 4 ? 's' : 'u';
    return 0;
}

inline bool CheckPng(std::string_view png, unsigned& pixels)
{
    if (!png.starts_with("\x89PNG\r\n\x1a\n") || png.size() < 45) return false;
    const auto be = [&](size_t pos) {
        unsigned n = 0;
        for (size_t i = 0; i < 4; ++i) n = (n << 8) | static_cast<unsigned char>(png[pos + i]);
        return n;
    };
    if (be(8) != 13 || png.substr(12, 4) != "IHDR") return false;
    const unsigned w = be(16), h = be(20);
    if (!w || !h || w > MaxImageSide || h > MaxImageSide || (pixels += w * h) > MaxPixels)
        return false;
    bool hasData = false;
    for (size_t offset = 33; offset + 12 <= png.size();)
    {
        const auto length = be(offset);
        if (length > png.size() - offset - 12) return false;
        const auto chunk = png.substr(offset + 4, 4);
        offset += length + 12;
        if (chunk == "acTL" || chunk == "IHDR") return false;
        if (chunk == "IDAT" && length) hasData = true;
        if (chunk == "IEND") return !length && hasData && offset == png.size();
    }
    return false;
}

inline bool CheckIndices(std::string_view indices)
{
    unsigned count = 0, shift = 0;
    for (const unsigned char b : indices)
    {
        if (shift == 14 && b > 3) return false;
        if (b & 128u) shift += 7;
        else { shift = 0; ++count; }
    }
    return !shift && count && count <= MaxIndices && count % 3 == 0;
}

// Check before *any* native import. Rive may create its own scripting VM even
// with a null VM parameter. Never allow external assets or executable objects.
inline bool Validate(std::string_view data, bool allowImageMesh = true)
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
    unsigned count = 0, artboards = 0, images = 0, pixels = 0;
    bool expectContents = false;
    while (!data.empty())
    {
        unsigned type = 0;
        if (!read(type) || (count == 0) != (type == 23) || ++count > 16384) return false;
        const bool image = type == Image || type == ImageAsset || type == Contents ||
            type == Vertex || type == Mesh;
        if (image ? !allowImageMesh : (type >= objects.size() || objects[type] != '+')) return false;
        if ((type == Contents) != expectContents) return false;
        expectContents = type == ImageAsset;
        if (expectContents && ++images > MaxImages) return false;
        if (type == Image && !images) return false;
        if (type == 1 && ++artboards > 64) return false;
        unsigned properties = 0;
        bool payload = false;
        for (;;)
        {
            unsigned key = 0;
            if (!read(key)) return false;
            if (!key) break;
            if (++properties > 256 || key >= fields.size() || (!image && !OwnsField(type, key)))
                return false;
            const char field = image ? ImageField(type, key) : fields[key];
            switch (field)
            {
            case 'b':
                if (data.empty() || static_cast<unsigned char>(data.front()) > 1) return false;
                data.remove_prefix(1);
                break;
            case 'u':
                if (!read(value)) return false;
                if (type == Image && ((key == 206 && value >= images) || (key == 23 && value != 3)))
                    return false;
                if (type == Image && key == 206) payload = true;
                break;
            case 's':
                if (!read(value) || (type != Contents && value > 65536) || value > data.size())
                    return false;
                if (type == Contents || (type == Mesh && key == 223))
                {
                    const auto bytes = data.substr(0, value);
                    if (payload || !(type == Contents ? CheckPng(bytes, pixels) : CheckIndices(bytes)))
                        return false;
                    payload = true;
                }
                data.remove_prefix(value);
                break;
            case 'f':
            case 'c':
                if (data.size() < 4) return false;
                std::memcpy(&value, data.data(), 4);
                if (field == 'f' && !std::isfinite(std::bit_cast<float>(value))) return false;
                data.remove_prefix(4);
                break;
            default:
                return false;
            }
        }
        if ((type == Contents || type == Mesh || type == Image) && !payload) return false;
    }
    return artboards > 0 && !expectContents;
}
}
