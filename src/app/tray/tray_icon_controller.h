#pragma once

#include <windows.h>

#include <string>

enum class TrayCallbackAction
{
    None,
    ShowContextMenu,
    ShowSettings,
    RestartApplication,
};

/** Owns the Windows notification icon and its resource lifetime. */
class TrayIconController
{
public:
    TrayIconController() = default;
    ~TrayIconController();

    TrayIconController(const TrayIconController&) = delete;
    TrayIconController& operator=(
        const TrayIconController&) = delete;

    bool Add(HWND owner, bool force = false);
    void RequestRestore() { restoreRequested_ = true; }
    void Remove(HWND fallbackOwner = nullptr);
    bool ShowBalloon(
        HWND owner,
        const std::string& notificationId,
        const std::wstring& title,
        const std::wstring& message);
    bool ShowRestartNotification(HWND owner, const std::wstring& title, const std::wstring& message);
    bool UpdateBalloon(
        HWND owner,
        const std::string& notificationId,
        const std::wstring& title,
        const std::wstring& message);
    bool DismissBalloon(
        HWND owner,
        const std::string& notificationId);

    bool IsAdded() const { return added_; }
    TrayCallbackAction ClassifyCallback(LPARAM value);
    static TrayCallbackAction ClassifyCallback(LPARAM value, UINT version);

private:
    HICON icon_ = nullptr;
    HWND owner_ = nullptr;
    bool added_ = false;
    bool restoreRequested_ = false;
    bool registering_ = false;
    bool registrationFailed_ = false;
    bool restartNotificationPending_ = false;
    UINT callbackVersion_ = 0;
    std::string activeNotificationId_;
};
