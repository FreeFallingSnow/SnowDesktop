#pragma once

#include <cstdint>
#include <string_view>

namespace snowdesktop::winui
{

class DebugPageSession
{
public:
    void Unlock() noexcept { unlocked_ = true; }
    bool Visible(bool temporaryInitialization) noexcept
    {
        unlocked_ = unlocked_ || temporaryInitialization;
        return unlocked_;
    }
private:
    bool unlocked_ = false;
};

/** External links from the About page, including the third-party credits. */
enum class HomeAboutLink : std::uint8_t
{
    Bilibili,
    AuthorGitHub,
    Douyin,
    Xiaohongshu,
    // Value 4 belonged to the retired release-repository link.
    SourceRepository = 5,
    QqGroup,
    EverythingSdk,
    DearImGui,
    Lua,
    PinyinData,
    TranslucentTb,
    OfficialWebsite,
    Yasb,
    MiSans, HarmonyOsSans,
    IntelDptf, Html2Md, Libical, WindowsAppSdk, WindowsMl, WebView2, CppWinRt,
    Libwebp, Rive, VisualCppRuntime, Puff, MinHook, FontAwesome, FluentSystemIcons, WinUiAcrylicNoise,
    Perfetto, GraphicsEffect, AttractionEffect, DeskMakeover, LibreHardwareMonitor, LiteMonitor, SteamworksSdk, QrCodeGenerator,
};

[[nodiscard]] constexpr std::wstring_view HomeAboutLinkUri(
    HomeAboutLink link) noexcept
{
    switch (link)
    {
    case HomeAboutLink::OfficialWebsite:
        return L"https://snowdesktop.com/";
    case HomeAboutLink::Bilibili:
        return L"https://space.bilibili.com/32837853";
    case HomeAboutLink::AuthorGitHub:
        return L"https://github.com/FreeFallingSnow/";
    case HomeAboutLink::Douyin:
        return L"https://www.douyin.com/user/"
               L"MS4wLjABAAAA-O94bwF3BK2sj9JOwM2R2zRlTOiYf4BbaSyIF9DZPyM";
    case HomeAboutLink::Xiaohongshu:
        return L"https://www.xiaohongshu.com/user/profile/"
               L"6819eed7000000000403bf0e";
    case HomeAboutLink::SourceRepository:
        return L"https://github.com/FreeFallingSnow/SnowDesktop";
    case HomeAboutLink::QqGroup:
        return L"https://qm.qq.com/q/HyazkCIRig";
    case HomeAboutLink::EverythingSdk:
        return L"https://www.voidtools.com/support/everything/sdk/";
    case HomeAboutLink::DearImGui:
        return L"https://github.com/ocornut/imgui";
    case HomeAboutLink::Lua:
        return L"https://www.lua.org/";
    case HomeAboutLink::PinyinData:
        return L"https://github.com/mozillazg/pinyin-data";
    case HomeAboutLink::TranslucentTb:
        return L"https://github.com/TranslucentTB/TranslucentTB/tree/"
               L"322e2b7395a51975150126276308b415970e080b";
    case HomeAboutLink::MiSans: return L"https://hyperos.mi.com/font/zh/";
    case HomeAboutLink::HarmonyOsSans: return L"https://developer.huawei.com/consumer/cn/design/resource/";
    case HomeAboutLink::Yasb:
        return L"https://github.com/amnweb/yasb/tree/d6d1e6d553b0aac34fd5fb34928d3ca82b8d055f";
    case HomeAboutLink::IntelDptf:
        return L"https://github.com/intel/dptf/tree/468699545442788999071d0a8ccb71b35332cdf1";
    case HomeAboutLink::Html2Md:
        return L"https://github.com/tim-gromeyer/html2md/tree/b07e348ccea18fd9231b30ebd575047363d37301";
    case HomeAboutLink::Libical:
        return L"https://github.com/libical/libical/tree/v4.0.5";
    case HomeAboutLink::Rive:
        return L"https://pub.dev/packages/rive_native/versions/0.1.11";
    case HomeAboutLink::VisualCppRuntime:
        return L"https://learn.microsoft.com/cpp/windows/redistributing-visual-cpp-files";
    case HomeAboutLink::QrCodeGenerator:
        return L"https://github.com/nayuki/QR-Code-generator/tree/v1.8.0";
    case HomeAboutLink::WindowsAppSdk:
        return L"https://github.com/microsoft/WindowsAppSDK";
    case HomeAboutLink::WindowsMl:
        return L"https://learn.microsoft.com/windows/ai/new-windows-ml/";
    case HomeAboutLink::WebView2:
        return L"https://developer.microsoft.com/microsoft-edge/webview2/";
    case HomeAboutLink::CppWinRt:
        return L"https://github.com/microsoft/cppwinrt";
    case HomeAboutLink::Libwebp:
        return L"https://developers.google.com/speed/webp";
    case HomeAboutLink::Puff:
        return L"https://github.com/madler/zlib/tree/v1.3.1/contrib/puff";
    case HomeAboutLink::MinHook:
        return L"https://github.com/TsudaKageyu/minhook";
    case HomeAboutLink::FontAwesome:
        return L"https://fontawesome.com/license/free";
    case HomeAboutLink::FluentSystemIcons:
        return L"https://github.com/microsoft/fluentui-system-icons";
    case HomeAboutLink::WinUiAcrylicNoise:
        return L"https://github.com/microsoft/microsoft-ui-xaml";
    case HomeAboutLink::Perfetto:
        return L"https://github.com/google/perfetto/releases/tag/v58.2";
    case HomeAboutLink::GraphicsEffect:
        return L"https://github.com/openharmony/graphic_graphics_effect/tree/da8e11652a705ea2141c35de1a1fff501148740e";
    case HomeAboutLink::AttractionEffect:
        return L"https://github.com/openharmony/graphic_graphic_2d/tree/e72069008cd4762ddd150d164861c43f8183e439";
    case HomeAboutLink::DeskMakeover:
        return L"https://github.com/nicepkg/deskmakeover";
    case HomeAboutLink::LibreHardwareMonitor:
        return L"https://github.com/LibreHardwareMonitor/LibreHardwareMonitor/tree/v0.9.6";
    case HomeAboutLink::LiteMonitor:
        return L"https://github.com/Diorser/LiteMonitor";
    case HomeAboutLink::SteamworksSdk:
        return L"https://partner.steamgames.com/doc/sdk/api";
    }
    return {};
}

enum class HomeAboutCommand : std::uint8_t
{
    CheckForUpdates,
    // Value 1 belonged to the removed network-update cancellation.
    OpenProject = 2,
    OpenLicense,
    OpenThirdPartyNotices,
};

} // namespace snowdesktop::winui
