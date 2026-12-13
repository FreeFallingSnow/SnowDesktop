#include "calendar_protected_storage.h"

#include "data/atomic_file.h"

#include <windows.h>
#include <dpapi.h>

#include <fstream>
#include <memory>

namespace snowdesktop::calendar
{
namespace
{
std::optional<std::string> ReadFile(const std::filesystem::path& path, std::size_t limit)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size == 0 || size > limit) return std::nullopt;
    std::ifstream file(path, std::ios::binary);
    std::string data(static_cast<std::size_t>(size), '\0');
    if (!file.read(data.data(), static_cast<std::streamsize>(size)) || file.peek() != EOF)
        return std::nullopt;
    return data;
}

std::optional<std::string> Protect(std::string& text, bool encrypt)
{
    DATA_BLOB input{static_cast<DWORD>(text.size()), reinterpret_cast<BYTE*>(text.data())};
    DATA_BLOB output{};
    const BOOL ok = encrypt
        ? CryptProtectData(&input, L"SnowDesktop calendar", nullptr, nullptr, nullptr,
              CRYPTPROTECT_UI_FORBIDDEN, &output)
        : CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output);
    const std::unique_ptr<BYTE, decltype(&LocalFree)> memory(output.pbData, LocalFree);
    if (!ok) return std::nullopt;
    std::string data(reinterpret_cast<const char*>(memory.get()), output.cbData);
    if (!encrypt) SecureZeroMemory(output.pbData, output.cbData);
    return data;
}
}

bool SaveProtected(const std::filesystem::path& path, std::string& text)
{
    const auto data = Protect(text, true);
    return data && atomic_file::WriteAll(path, *data);
}

std::optional<std::string> LoadProtected(const std::filesystem::path& path, std::size_t limit)
{
    auto encrypted = ReadFile(path, limit + 4096);
    auto text = encrypted ? Protect(*encrypted, false) : std::nullopt;
    if (!text || text->size() > limit) return std::nullopt;
    return text;
}
}
