#pragma once

#include "app/input/desktop_passthrough_indicator.h"
#include "ui/input/private_pointer.h"
#include "ui/render/demo_cursor.h"
#include "ui/preview/screen_capture.h"
#include "settings/settings_automation.h"
#include "settings/control_icon_settings.h"
#include "settings/settings_ipc_channel.h"
#include "winui/widgets_page_backend.h"
#include "demo/export_service.h"
#include <chrono>
#include <vector>

namespace snowdesktop::app_control
{
// Application-only composition state. Keep adapter headers out of app.h so
// adding capture/automation services does not rebuild unrelated app modules.
struct Runtime
{
    private_pointer::Device privatePointer;
    bool privatePointerShowCursor = true;
    std::wstring privatePointerMonitor;
    std::vector<screen_capture::Monitor> privatePointerScreens;
    std::string privatePointerSessionId;
    std::string privatePointerVisualError;
    std::chrono::steady_clock::time_point privatePointerStarted{};
    HWND privatePointerTimerHost = nullptr;
    UINT_PTR privatePointerTimer = 0;
    DesktopPassthroughIndicator privateInputEdges;
    demo_cursor::Overlay cursor;
    screen_capture::Service capture;
    settings_automation::Service settings;
    control_settings::IconSettingsState controlIcons;
    std::unique_ptr<settings_ipc::Channel> settingsOwnerTasks;
    std::unique_ptr<winui::IWidgetsPageBackend> controlPackages;
    demo::ExportService demo;
    ~Runtime() { Stop(); }
    void UpdatePrivateInputBorder(HINSTANCE instance, bool show) noexcept
    {
        const auto& state = privatePointer.Current();
        if (!state.enabled || state.closing) return;
        if (!show)
        {
            privateInputEdges.Hide();
            return;
        }
        // If the user requests a visible indicator, never continue silently.
        try
        {
            if (privateInputEdges.ShowForPrivateInput(instance)) return;
        }
        catch (...) {}
        privatePointer.End();
    }
    void HidePrivateInputVisuals() noexcept
    {
        if (privatePointerTimerHost && privatePointerTimer) KillTimer(privatePointerTimerHost, privatePointerTimer);
        privatePointerTimer = 0;
        privatePointerTimerHost = nullptr;
        cursor.Hide();
        privateInputEdges.Hide();
    }
    void RevokeAccess()
    {
        privatePointer.End();
        HidePrivateInputVisuals();
        capture.Cancel();
        demo.Cancel();
    }

    void Stop() noexcept
    {
        if (controlPackages) controlPackages->Close();
        controlPackages.reset(); settingsOwnerTasks.reset();
        privatePointer.SetObserver({}); privatePointer.End(); HidePrivateInputVisuals();
        capture.Stop(); settings.Stop(); demo.Stop();
    }
};
}
