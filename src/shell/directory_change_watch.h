#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace snowdesktop::shell
{

// The kernel retains both OVERLAPPED and buffer addresses until completion.
// This object is deliberately immovable; containers own it through unique_ptr.
class DirectoryChangeWatch
{
public:
    DirectoryChangeWatch(const DirectoryChangeWatch&) = delete;
    DirectoryChangeWatch& operator=(const DirectoryChangeWatch&) = delete;
    ~DirectoryChangeWatch()
    {
        CancelAndDrain();
        if (event_) CloseHandle(event_);
        if (directory_ != INVALID_HANDLE_VALUE) CloseHandle(directory_);
    }

    enum class Filter { Names, NamesAndWrites };

    static std::unique_ptr<DirectoryChangeWatch> Create(const std::wstring& path, bool subtree = true,
        Filter filter = Filter::NamesAndWrites)
    {
        auto watch = std::unique_ptr<DirectoryChangeWatch>(new DirectoryChangeWatch);
        watch->subtree_ = subtree;
        if (filter == Filter::NamesAndWrites)
            watch->filter_ |= FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;
        watch->directory_ = CreateFileW(path.c_str(), FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (watch->directory_ == INVALID_HANDLE_VALUE)
            return {};
        watch->event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!watch->event_ || !watch->Arm())
            return {};
        return watch;
    }

    HANDLE Event() const noexcept { return event_; }

    template<class Visitor>
    void VisitChanges(DWORD bytes, Visitor visit) const
    {
        constexpr auto headerSize = offsetof(FILE_NOTIFY_INFORMATION, FileName);
        if (bytes > buffer_.size()) return;
        for (size_t offset = 0; offset + headerSize <= bytes;)
        {
            const auto& change = *reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer_.data() + offset);
            if (change.FileNameLength > bytes - offset - headerSize) break;
            visit(std::wstring_view(change.FileName, change.FileNameLength / sizeof(wchar_t)));
            if (change.NextEntryOffset < headerSize || change.NextEntryOffset > bytes - offset) break;
            offset += change.NextEntryOffset;
        }
    }

    bool Complete(DWORD& bytes) noexcept
    {
        if (!pending_)
            return false;
        const BOOL result = GetOverlappedResult(directory_, &overlapped_, &bytes, FALSE);
        if (result || GetLastError() != ERROR_IO_INCOMPLETE)
            pending_ = false;
        return result != FALSE;
    }

    bool Arm() noexcept
    {
        if (pending_)
            return false;
        ResetEvent(event_);
        overlapped_ = {};
        overlapped_.hEvent = event_;
        pending_ = ReadDirectoryChangesW(directory_, buffer_.data(),
            static_cast<DWORD>(buffer_.size()), subtree_, filter_, nullptr, &overlapped_, nullptr) != FALSE;
        return pending_;
    }

    void CancelAndDrain() noexcept
    {
        if (!pending_)
            return;
        CancelIoEx(directory_, &overlapped_);
        DWORD bytes = 0;
        // Cancellation is only a request; keep both buffers and the event
        // alive until Windows acknowledges completion (including aborted I/O).
        GetOverlappedResult(directory_, &overlapped_, &bytes, TRUE);
        pending_ = false;
    }

private:
    DirectoryChangeWatch() = default;
    HANDLE directory_ = INVALID_HANDLE_VALUE;
    HANDLE event_ = nullptr;
    OVERLAPPED overlapped_{};
    alignas(DWORD) std::array<BYTE, 64 * 1024> buffer_{};
    bool pending_ = false;
    bool subtree_ = true;
    DWORD filter_ = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME;
};

} // namespace snowdesktop::shell
