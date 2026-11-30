#include "image_ocr.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>

namespace snowdesktop::image_ocr
{
using winrt::Windows::Media::Ocr::OcrEngine;

bool IsAvailable() noexcept
{
    try
    {
        return static_cast<bool>(OcrEngine::TryCreateFromUserProfileLanguages());
    }
    catch (...)
    {
        return false;
    }
}

winrt::Windows::Foundation::IAsyncOperation<winrt::hstring>
RecognizeFileAsync(winrt::hstring path)
{
    using namespace winrt::Windows::Graphics::Imaging;
    using namespace winrt::Windows::Storage;

    co_await winrt::resume_background();
    const auto engine = OcrEngine::TryCreateFromUserProfileLanguages();
    if (!engine) co_return winrt::hstring{};

    const auto file = co_await StorageFile::GetFileFromPathAsync(path);
    const auto stream = co_await file.OpenAsync(FileAccessMode::Read);
    const auto decoder = co_await BitmapDecoder::CreateAsync(stream);
    const auto width = decoder.PixelWidth();
    const auto height = decoder.PixelHeight();
    const auto limit = OcrEngine::MaxImageDimension();
    if (width == 0 || height == 0 || limit == 0) co_return winrt::hstring{};

    BitmapTransform transform;
    const auto largestDimension = std::max(width, height);
    if (largestDimension > limit)
    {
        const auto scale = [limit, largestDimension](std::uint32_t dimension) {
            return std::max(1u, static_cast<std::uint32_t>(
                std::uint64_t{dimension} * limit / largestDimension));
        };
        transform.ScaledWidth(scale(width));
        transform.ScaledHeight(scale(height));
        transform.InterpolationMode(BitmapInterpolationMode::Fant);
    }
    const auto bitmap = co_await decoder.GetSoftwareBitmapAsync(
        BitmapPixelFormat::Bgra8, BitmapAlphaMode::Ignore, transform,
        ExifOrientationMode::IgnoreExifOrientation, ColorManagementMode::DoNotColorManage);
    const auto recognized = co_await engine.RecognizeAsync(bitmap);
    std::wstring text;
    for (const auto& line : recognized.Lines())
    {
        const auto content = line.Text();
        if (std::wstring_view(content).find_first_not_of(L" \t\r\n") == std::wstring_view::npos)
            continue;
        if (!text.empty()) text += L"\r\n";
        text.append(content.c_str(), content.size());
    }
    co_return winrt::hstring{text};
}
}
