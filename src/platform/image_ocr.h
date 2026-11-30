#pragma once

#include <winrt/Windows.Foundation.h>

namespace snowdesktop::image_ocr
{
// Call from a COM-initialized thread. The recognizer follows the Windows
// user's preferred languages and requires an installed OCR language pack.
bool IsAvailable() noexcept;
winrt::Windows::Foundation::IAsyncOperation<winrt::hstring>
    RecognizeFileAsync(winrt::hstring path);
}
