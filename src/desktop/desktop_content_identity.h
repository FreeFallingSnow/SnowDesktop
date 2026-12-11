#pragma once

#include <windows.h>
#include <string>

namespace snowdesktop::desktop_content_identity
{
// Record the identity of the entry itself, even when it is a symbolic link.
// Windows preserves this identity for a rename or move on the same volume.
inline std::string Read(const std::wstring& path)
{
    HANDLE file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    FILE_ID_INFO id{};
    FILE_BASIC_INFO basic{};
    const bool read = GetFileInformationByHandleEx(file, FileIdInfo, &id, sizeof(id)) &&
        GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic));
    CloseHandle(file);
    if (!read) return {};

    std::string key;
    constexpr char digits[] = "0123456789abcdef";
    const auto append = [&](const void* value, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(value);
        for (std::size_t index = 0; index < size; ++index)
        {
            key += digits[bytes[index] >> 4];
            key += digits[bytes[index] & 0x0f];
        }
    };
    append(&id.VolumeSerialNumber, sizeof(id.VolumeSerialNumber));
    append(&id.FileId, sizeof(id.FileId));
    append(&basic.CreationTime.QuadPart, sizeof(basic.CreationTime.QuadPart));
    return key;
}
}
