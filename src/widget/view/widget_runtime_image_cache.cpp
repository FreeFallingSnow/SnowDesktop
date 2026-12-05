#include "widget_runtime_image_cache.h"

#include <algorithm>
#include <cstdint>
#include <unordered_set>
#include <utility>
#include <vector>

namespace snowdesktop::widget_runtime
{
using Microsoft::WRL::ComPtr;
constexpr std::size_t kRuntimeImageBudget = 64 * 1024 * 1024;
constexpr std::size_t kRgbaImageBudget = 16 * 1024 * 1024;
constexpr std::size_t kRgbaOwnerBudget = 4 * 1024 * 1024;
constexpr std::size_t kRgbaImageLimit = 128;
constexpr std::size_t kRgbaOwnerLimit = 16;

static std::shared_ptr<const WidgetRuntimeImagePixels> ConvertRgbaPixels(
    std::uint32_t width, std::uint32_t height, std::string_view rgba)
{
    auto pixels = std::make_shared<WidgetRuntimeImagePixels>();
    pixels->width = width;
    pixels->height = height;
    pixels->stride = width * 4;
    auto& dst = pixels->bgraPremultiplied;
    dst.resize(rgba.size());
    const auto* src = reinterpret_cast<const std::uint8_t*>(rgba.data());
    for (std::size_t offset = 0; offset < rgba.size(); offset += 4)
    {
        const auto alpha = src[offset + 3];
        dst[offset] = static_cast<std::uint8_t>((src[offset + 2] * alpha + 127) / 255);
        dst[offset + 1] = static_cast<std::uint8_t>((src[offset + 1] * alpha + 127) / 255);
        dst[offset + 2] = static_cast<std::uint8_t>((src[offset] * alpha + 127) / 255);
        dst[offset + 3] = alpha;
    }
    return pixels;
}

static std::string BindRuntimeImageToken(
    std::string_view token, std::wstring_view widgetId)
{
    if (!snowdesktop::widget_runtime::IsWidgetRuntimeImageToken(token) ||
        widgetId.empty())
        return {};
    constexpr std::uint64_t offset = 14695981039346656037ull;
    constexpr std::uint64_t prime = 1099511628211ull;
    std::uint64_t hash = offset;
    for (const wchar_t character : widgetId)
    {
        hash ^= static_cast<std::uint16_t>(character);
        hash *= prime;
    }
    std::string result(token);
    result.push_back(':');
    result.append(std::to_string(hash));
    return result.size() <= 64 ? result : std::string{};
}

void WidgetRuntimeImageCache::EraseBitmap(const std::string& key)
{
    if (const auto found = bitmaps_.find(key);
        found != bitmaps_.end())
    {
        sampling_.Remove(found->second.Get());
        bitmaps_.erase(found);
    }
}

void WidgetRuntimeImageCache::MakeRoomForClipboardImage(
    const std::wstring& widgetId, const WidgetRuntimeImagePixels& incoming)
{
    // A large original can use the clipboard cache by itself. Keep other
    // runtime images in their existing, independent cache budget.
    const auto incomingBytes = incoming.bgraPremultiplied.size();
    const auto budget = std::max(kRuntimeImageBudget, incomingBytes);
    for (;;)
    {
        std::size_t bytes = incomingBytes;
        std::size_t count = 0;
        std::size_t ownerCount = 0;
        std::unordered_set<const WidgetRuntimeImagePixels*> counted{&incoming};
        auto oldest = images_.end();
        auto oldestOwned = images_.end();
        for (auto candidate = images_.begin(); candidate != images_.end(); ++candidate)
        {
            const auto& image = candidate->second;
            if (!image.clipboardRevision) continue;
            if (counted.insert(image.pixels.get()).second)
                bytes += image.pixels->bgraPremultiplied.size();
            ++count;
            if (oldest == images_.end() ||
                image.clipboardRevision < oldest->second.clipboardRevision)
                oldest = candidate;
            if (image.ownerWidgetId == widgetId)
            {
                ++ownerCount;
                if (oldestOwned == images_.end() ||
                    image.clipboardRevision < oldestOwned->second.clipboardRevision)
                    oldestOwned = candidate;
            }
        }
        if (bytes <= budget && count < 128 && ownerCount < 16) return;
        const auto victim = ownerCount >= 16 ? oldestOwned : oldest;
        EraseBitmap(victim->first);
        images_.erase(victim);
    }
}

std::string WidgetRuntimeImageCache::Register(const std::wstring& widgetId,
    std::string_view token, std::shared_ptr<const WidgetRuntimeImagePixels> pixels,
    std::string source, bool preserveExisting)
{
    const std::string boundToken = BindRuntimeImageToken(token, widgetId);
    const bool clipboard = token.starts_with("@clipboard:");
    if (boundToken.empty() || !pixels ||
        !IsValidWidgetRuntimeImage(*pixels, clipboard ? kMaximumRuntimeImageDimension : 2048) ||
        source.empty())
        return {};
    if (clipboard)
    {
        if (const auto existing = images_.find(boundToken); existing != images_.end())
        {
            existing->second.clipboardRevision = ++clipboardRevision_;
            return boundToken;
        }
        MakeRoomForClipboardImage(widgetId, *pixels);
        images_.emplace(boundToken, RuntimeImageResource{
            std::move(pixels), widgetId, std::move(source), ++clipboardRevision_ });
        return boundToken;
    }
    std::size_t bytes = pixels->bgraPremultiplied.size();
    std::size_t imageCount = 0;
    for (const auto& [key, resource] : images_)
        if (!resource.clipboardRevision && !resource.rgbaOwner)
        {
            ++imageCount;
            if (key != boundToken && resource.pixels) bytes += resource.pixels->bgraPremultiplied.size();
        }
    if (preserveExisting && (bytes > kRuntimeImageBudget ||
        (!images_.contains(boundToken) &&
            (imageCount >= 128 ||
             std::count_if(images_.begin(), images_.end(),
                 [&widgetId](const auto& entry) {
                     return !entry.second.clipboardRevision && !entry.second.rgbaOwner &&
                        entry.second.ownerWidgetId == widgetId;
                 }) >= 16))))
        return {};
    while (bytes > kRuntimeImageBudget)
    {
        auto victim = std::find_if(images_.begin(), images_.end(),
            [&boundToken](const auto& item) {
                return !item.second.clipboardRevision && !item.second.rgbaOwner &&
                    item.first != boundToken;
            });
        if (victim == images_.end()) break;
        if (victim->second.pixels) bytes -= victim->second.pixels->bgraPremultiplied.size();
        EraseBitmap(victim->first);
        images_.erase(victim);
        --imageCount;
    }
    const std::size_t ownerCount = static_cast<std::size_t>(std::count_if(
        images_.begin(), images_.end(),
        [&widgetId](const auto& item) {
            return !item.second.clipboardRevision && item.second.ownerWidgetId == widgetId;
        }));
    if (!preserveExisting &&
        ((!images_.contains(boundToken) && ownerCount >= 16) ||
         imageCount >= 128))
    {
        std::vector<std::string> removed;
        for (const auto& [key, resource] : images_)
        {
            if (!resource.clipboardRevision && !resource.rgbaOwner &&
                resource.ownerWidgetId == widgetId)
                removed.push_back(key);
        }
        for (const auto& key : removed)
        {
            images_.erase(key);
            EraseBitmap(key);
            --imageCount;
        }
    }
    if (!images_.contains(boundToken) &&
        imageCount >= 128)
    {
        const auto victim = std::find_if(images_.begin(), images_.end(),
            [](const auto& item) {
                return !item.second.clipboardRevision && !item.second.rgbaOwner;
            });
        EraseBitmap(victim->first);
        images_.erase(victim);
    }
    images_.insert_or_assign(
        boundToken, RuntimeImageResource{
            std::move(pixels), widgetId, std::move(source) });
    return boundToken;
}

std::string WidgetRuntimeImageCache::CreateRgbaImage(lua_State* owner,
    const std::wstring& widgetId, std::uint32_t width, std::uint32_t height,
    std::string_view rgba)
{
    if (!owner || widgetId.empty() || !width || !height ||
        width > MaximumRgbaDimension || height > MaximumRgbaDimension ||
        rgba.size() != static_cast<std::size_t>(width) * height * 4)
        return {};

    std::size_t bytes = rgba.size();
    std::size_t ownerBytes = rgba.size();
    std::size_t count = 0;
    std::size_t ownerCount = 0;
    for (const auto& [token, image] : images_)
    {
        if (!image.rgbaOwner) continue;
        const auto size = image.pixels->bgraPremultiplied.size();
        bytes += size;
        ++count;
        if (image.rgbaOwner == owner)
        {
            ownerBytes += size;
            ++ownerCount;
        }
    }
    if (count >= kRgbaImageLimit || ownerCount >= kRgbaOwnerLimit ||
        bytes > kRgbaImageBudget || ownerBytes > kRgbaOwnerBudget)
        return {};

    const std::string token = "@rgba:" + std::to_string(++nextRgbaId_);
    images_.emplace(token, RuntimeImageResource{
        .pixels = ConvertRgbaPixels(width, height, rgba),
        .ownerWidgetId = widgetId,
        .source = "lua-rgba",
        .rgbaOwner = owner,
    });
    return token;
}

const char* WidgetRuntimeImageCache::UpdateRgbaImage(lua_State* owner,
    const std::string& token, std::string_view rgba)
{
    const auto found = images_.find(token);
    if (!owner || found == images_.end() || found->second.rgbaOwner != owner)
        return "invalidHandle";
    auto& image = found->second;
    const auto& old = *image.pixels;
    if (rgba.size() != old.bgraPremultiplied.size())
        return "invalidDataLength";
    // Existing tasks may be holding the previous, immutable CPU snapshot.
    image.pixels = ConvertRgbaPixels(old.width, old.height, rgba);
    image.rgbaNeedsUpload = true;
    return nullptr;
}

void WidgetRuntimeImageCache::RemoveRgbaImages(lua_State* owner)
{
    if (!owner) return;
    std::erase_if(images_, [&](const auto& entry) {
        if (entry.second.rgbaOwner != owner) return false;
        EraseBitmap(entry.first);
        return true;
    });
}

ID2D1Bitmap1* WidgetRuntimeImageCache::LoadBitmap(ID2D1DeviceContext* context,
    const std::wstring& widgetId, std::string_view token)
{
    if (!context || widgetId.empty() || !IsWidgetRuntimeImageToken(token))
        return nullptr;
    const std::string key(token);
    const auto source = images_.find(key);
    if (source == images_.end() || !source->second.pixels ||
        source->second.ownerWidgetId != widgetId)
        return nullptr;
    auto& image = source->second;
    const auto& pixels = *image.pixels;
    if (const auto cached = bitmaps_.find(key); cached != bitmaps_.end())
    {
        if (!image.rgbaNeedsUpload) return cached->second.Get();
        if (SUCCEEDED(cached->second->CopyFromMemory(nullptr,
                pixels.bgraPremultiplied.data(), pixels.stride)))
        {
            sampling_.Remove(cached->second.Get());
            image.rgbaNeedsUpload = false;
            return cached->second.Get();
        }
        EraseBitmap(key);
    }
    auto width = pixels.width;
    auto height = pixels.height;
    auto stride = pixels.stride;
    const auto* data = pixels.bgraPremultiplied.data();
    std::vector<std::uint8_t> preview;
    const auto maximum = std::min<UINT32>(2048, context->GetMaximumBitmapSize());
    if (source->second.clipboardRevision && maximum &&
        std::max(width, height) > maximum)
    {
        const auto longEdge = std::max(width, height);
        width = std::max(1u, static_cast<UINT32>(std::uint64_t(width) * maximum / longEdge));
        height = std::max(1u, static_cast<UINT32>(std::uint64_t(height) * maximum / longEdge));
        stride = width * 4;
        preview.resize(static_cast<std::size_t>(stride) * height);
        for (UINT32 y = 0; y < height; ++y)
        {
            const auto* row = data + std::uint64_t(y) * pixels.height / height * pixels.stride;
            auto* destination = preview.data() + static_cast<std::size_t>(y) * stride;
            for (UINT32 x = 0; x < width; ++x)
                std::copy_n(row + std::uint64_t(x) * pixels.width / width * 4,
                    4, destination + x * 4);
        }
        data = preview.data();
    }
    D2D1_BITMAP_PROPERTIES1 properties = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
            D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    ComPtr<ID2D1Bitmap1> bitmap;
    if (FAILED(context->CreateBitmap(
            D2D1::SizeU(width, height), data, stride,
            &properties, &bitmap)) || !bitmap)
        return nullptr;
    ID2D1Bitmap1* result = bitmap.Get();
    bitmaps_.emplace(key, std::move(bitmap));
    image.rgbaNeedsUpload = false;
    return result;
}

void WidgetRuntimeImageCache::RemoveWidget(const std::wstring& widgetId)
{
    std::erase_if(images_, [&](const auto& entry) {
        if (entry.second.ownerWidgetId != widgetId || entry.second.rgbaOwner)
            return false;
        EraseBitmap(entry.first);
        return true;
    });
}

void WidgetRuntimeImageCache::RemoveSource(std::string_view source)
{
    std::erase_if(images_, [&](const auto& entry) {
        if (entry.second.source != source) return false;
        EraseBitmap(entry.first);
        return true;
    });
}

void WidgetRuntimeImageCache::Retain(const std::wstring& widgetId, std::string_view source,
    std::span<const std::string_view> tokens)
{
    std::erase_if(images_, [&](const auto& entry) {
        if (entry.second.ownerWidgetId != widgetId || entry.second.source != source)
            return false;
        const bool keep = std::any_of(tokens.begin(), tokens.end(), [&](std::string_view token) {
            return !token.empty() && BindRuntimeImageToken(token, widgetId) == entry.first;
        });
        if (!keep) EraseBitmap(entry.first);
        return !keep;
    });
}

std::shared_ptr<const WidgetRuntimeImagePixels> WidgetRuntimeImageCache::GetPixels(
    const std::wstring& widgetId, const std::string& token) const
{
    const auto found = images_.find(token);
    return found != images_.end() && found->second.ownerWidgetId == widgetId
        ? found->second.pixels : nullptr;
}

bool WidgetRuntimeImageCache::ContainsImmutableBitmap(ID2D1Bitmap* bitmap) const
{
    return std::any_of(bitmaps_.begin(), bitmaps_.end(), [&](const auto& entry) {
        if (static_cast<ID2D1Bitmap*>(entry.second.Get()) != bitmap) return false;
        const auto source = images_.find(entry.first);
        return source != images_.end() && !source->second.rgbaOwner;
    });
}

void WidgetRuntimeImageCache::ClearBitmaps()
{
    for (const auto& [key, bitmap] : bitmaps_)
        sampling_.Remove(bitmap.Get());
    bitmaps_.clear();
}

void WidgetRuntimeImageCache::ClearWidgetBitmaps(const std::wstring& widgetId)
{
    for (const auto& [key, image] : images_)
        if (image.ownerWidgetId == widgetId)
            EraseBitmap(key);
}

WidgetRuntimeImageCache::Usage WidgetRuntimeImageCache::Measure() const
{
    Usage usage;
    std::unordered_set<const WidgetRuntimeImagePixels*> unique;
    std::map<std::wstring_view, std::unordered_set<const WidgetRuntimeImagePixels*>> ownerPixels;
    for (const auto& [key, source] : images_)
    {
        auto& owner = usage.owners[source.ownerWidgetId];
        ++owner.sources;
        if (!source.pixels) continue;
        const auto* pixels = source.pixels.get();
        const auto size = pixels->bgraPremultiplied.size();
        if (ownerPixels[source.ownerWidgetId].insert(pixels).second)
            owner.pixelBytes += size;
        if (unique.insert(pixels).second)
            usage.uniquePixelBytes += size;
    }
    for (const auto& [key, bitmap] : bitmaps_)
    {
        if (!bitmap) continue;
        const auto size = bitmap->GetPixelSize();
        const auto bytes = static_cast<std::size_t>(size.width) * size.height * 4;
        usage.bitmapBytes += bytes;
        const auto source = images_.find(key);
        if (source != images_.end())
            usage.owners[source->second.ownerWidgetId].bitmapBytes += bytes;
    }
    return usage;
}
}
