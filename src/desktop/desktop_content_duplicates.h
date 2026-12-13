#pragma once

#include "shell/shell_file_history.h"
#include "shell/shell_item_visibility.h"

#include <array>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>

namespace snowdesktop::desktop_content_duplicates
{
// Only a Windows desktop file and an additional-folder file can form a pair.
// A public desktop original takes precedence over a personal copy.
struct Candidate
{
    std::wstring stored;
    std::wstring desktop;
    bool publicDesktop = false;
    bool keepStored = false;
};

enum class Comparison { Different, Identical, Retry };

// Retain the read handles through the Shell operation. Neither file can be
// opened for writing. Only the redundant copy allows the Shell to rename it.
class Match
{
    struct File
    {
        HANDLE handle = INVALID_HANDLE_VALUE;
        file_history::Identity identity;
        BY_HANDLE_FILE_INFORMATION info{};

        File() = default;
        File(const File&) = delete;
        File& operator=(const File&) = delete;
        ~File() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }

        bool Open(const std::wstring& path, bool recyclable)
        {
            handle = CreateFileW(path.c_str(), GENERIC_READ,
                FILE_SHARE_READ | (recyclable ? FILE_SHARE_DELETE : 0), nullptr,
                OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (handle == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(handle, &info)) return false;
            identity = {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
                info.ftCreationTime, info.nFileIndexHigh != 0 || info.nFileIndexLow != 0};
            return identity.valid;
        }

        bool OnlyDataStream() const
        {
            // Named streams can contain independent data. A failed or truncated
            // query cannot establish that discarding this copy is safe.
            alignas(FILE_STREAM_INFO) std::array<BYTE, 1024> buffer{};
            if (!GetFileInformationByHandleEx(handle, FileStreamInfo, buffer.data(),
                    static_cast<DWORD>(buffer.size()))) return false;
            const auto& stream = *reinterpret_cast<const FILE_STREAM_INFO*>(buffer.data());
            constexpr wchar_t data[] = L"::$DATA";
            return !stream.NextEntryOffset && stream.StreamNameLength == sizeof(data) - sizeof(wchar_t) &&
                std::memcmp(stream.StreamName, data, stream.StreamNameLength) == 0;
        }
    };

    File kept_, removed_;

public:
    explicit Match(Candidate pair) : candidate(std::move(pair)) {}
    const Candidate candidate;
    const std::wstring& Keep() const { return candidate.keepStored ? candidate.stored : candidate.desktop; }
    const std::wstring& Discard() const { return candidate.keepStored ? candidate.desktop : candidate.stored; }

    Comparison Compare()
    {
        namespace fs = std::filesystem;
        const fs::path source = Discard(), target = Keep();
        if ((candidate.publicDesktop && candidate.keepStored) || !source.has_filename() ||
            _wcsicmp(source.filename().c_str(), target.filename().c_str()) != 0 ||
            shell_item_visibility::IsAlwaysHidden(Discard())) return Comparison::Different;
        constexpr DWORD excluded = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
            FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_DEVICE;
        WIN32_FILE_ATTRIBUTE_DATA leftInfo{}, rightInfo{};
        if (!GetFileAttributesExW(Keep().c_str(), GetFileExInfoStandard, &leftInfo) ||
            !GetFileAttributesExW(Discard().c_str(), GetFileExInfoStandard, &rightInfo))
        {
            // A layout entry or a Shell snapshot can outlive its file.
            const DWORD error = GetLastError();
            return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
                ? Comparison::Different : Comparison::Retry;
        }
        if (((leftInfo.dwFileAttributes | rightInfo.dwFileAttributes) & excluded) ||
            leftInfo.nFileSizeHigh != rightInfo.nFileSizeHigh || leftInfo.nFileSizeLow != rightInfo.nFileSizeLow)
            return Comparison::Different;
        if (!kept_.Open(Keep(), false) || !removed_.Open(Discard(), true)) return Comparison::Retry;
        if (((kept_.info.dwFileAttributes | removed_.info.dwFileAttributes) & excluded) ||
            kept_.identity == removed_.identity ||
            kept_.info.nFileSizeHigh != removed_.info.nFileSizeHigh ||
            kept_.info.nFileSizeLow != removed_.info.nFileSizeLow ||
            !kept_.OnlyDataStream() || !removed_.OnlyDataStream()) return Comparison::Different;

        constexpr DWORD block = 64 * 1024;
        auto bytes = std::make_unique<BYTE[]>(block * 2);
        ULARGE_INTEGER remaining{};
        remaining.HighPart = kept_.info.nFileSizeHigh;
        remaining.LowPart = kept_.info.nFileSizeLow;
        while (remaining.QuadPart)
        {
            const auto count = remaining.QuadPart < block ? remaining.LowPart : block;
            DWORD left = 0, right = 0;
            if (!ReadFile(kept_.handle, bytes.get(), count, &left, nullptr) || left != count ||
                !ReadFile(removed_.handle, bytes.get() + block, count, &right, nullptr) || right != count)
                return Comparison::Retry;
            if (std::memcmp(bytes.get(), bytes.get() + block, count)) return Comparison::Different;
            remaining.QuadPart -= count;
        }
        verified_ = true;
        return Comparison::Identical;
    }

    bool Recycle() const
    {
        if (!verified_ || !(file_history::Identify(Keep()) == kept_.identity)) return false;
        file_history::Group receipt;
        // Never include a similarly named companion folder of an HTML file.
        const auto result = file_history::Recycle({Discard()},
            FOF_SILENT | FOF_NOERRORUI | FOF_NOCONFIRMATION | FOF_NO_CONNECTED_ELEMENTS,
            receipt, true, {}, &removed_.identity);
        return SUCCEEDED(result) && receipt.size() == 1 && receipt.front().identity == removed_.identity;
    }

private:
    bool verified_ = false;
};
}
