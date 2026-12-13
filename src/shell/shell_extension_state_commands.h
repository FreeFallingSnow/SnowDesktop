#pragma once
#include <array>
#include <string>
#include <string_view>

namespace snowdesktop::shell_extensions
{
// Only explicit canonical Windows pairs share visibility. Captions and
// arbitrary third-party verbs never establish a paired command identity.
struct StateCommandPair
{
    std::string_view id, forward, reverse;
};
inline constexpr std::array StateCommandPairs{
    StateCommandPair{"state:start-pin", "pintostartscreen", "unpinfromstartscreen"},
    StateCommandPair{"state:taskbar-pin", "taskbarpin", "taskbarunpin"},
    StateCommandPair{"state:home-pin", "pintohome", "unpinfromhome"},
    StateCommandPair{"state:file-favorite", "pintohomefile", "unpinfromhomefile"}};
inline std::string StateCommandLower(std::string_view value)
{
    std::string result(value);
    for (auto &c : result) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return result;
}
inline const StateCommandPair *StatePairForVerb(std::string_view verb)
{
    const auto lower = StateCommandLower(verb);
    for (const auto &pair : StateCommandPairs)
        if (lower == pair.forward || lower == pair.reverse) return &pair;
    return nullptr;
}
inline std::string StateVisibilityId(const std::string &id)
{
    const auto lower = StateCommandLower(id);
    for (const auto &pair : StateCommandPairs) if (lower == pair.id) return std::string(pair.id);
    std::string_view verb;
    if (lower.starts_with("verb:")) verb = std::string_view(lower).substr(5);
    else if (lower.starts_with("reg:"))
    {
        const auto shell = lower.rfind("\\shell\\");
        if (shell != std::string::npos) verb = std::string_view(lower).substr(shell + 7);
    }
    if (const auto *pair = StatePairForVerb(verb)) return std::string(pair->id);
    return id;
}
inline const StateCommandPair *StatePairForId(const std::string &id)
{
    const auto key = StateVisibilityId(id);
    for (const auto &pair : StateCommandPairs) if (key == pair.id) return &pair;
    return nullptr;
}

inline constexpr std::string_view CompressToCommand = "{7ae6900f-6eb0-44a2-9ca1-db2f7ef352af}";
inline constexpr std::string_view CompressZipCommand = "{888dca60-fc0a-11cf-8f0f-00c04fd7d062}";
inline constexpr std::string_view Compress7zCommand = "{21def7e5-832f-44d1-9109-e1161753b062}";
inline constexpr std::string_view CompressTarCommand = "{3da1a190-b430-49f5-86bf-765d29f7b9f0}";
inline constexpr std::string_view CompressOptionsCommand = "{812ee37b-5065-4c14-b0d1-a2266454b0c1}";
inline constexpr std::string_view StartPinCommand = "{470c0ebd-5d73-4d58-9ced-e91e22e23282}";

inline bool IsBuiltinFileExtractKey(std::string_view normalizedKey)
{
    return normalizedKey == "extract" || normalizedKey == "windows.compressedfile.extract";
}

inline bool IsBuiltinFileVerb(std::string_view verb)
{
    const auto key = StateCommandLower(verb);
    if (const auto* pair = StatePairForVerb(key))
        return pair->id != "state:taskbar-pin";
    return IsBuiltinFileExtractKey(key) || key == "windows.compressto" ||
        key == CompressToCommand || key == StartPinCommand;
}

inline bool IsBuiltinFileCommandId(const std::string& id)
{
    if (const auto* pair = StatePairForId(id))
        return pair->id != "state:taskbar-pin";
    const auto key = StateCommandLower(id);
    if (key.starts_with("verb:")) return IsBuiltinFileVerb(std::string_view(key).substr(5));
    if (key.starts_with("clsid:"))
        return IsBuiltinFileVerb(std::string_view(key).substr(6)) ||
            key == "clsid:{b8cdcb65-b1bf-4b42-9428-1dfdb7ee92af}" ||
            key == "clsid:{ee07cef5-3441-4cfb-870a-4002c724783a}";
    const auto shell = key.rfind("\\shell\\");
    return key.starts_with("reg:") && shell != std::string::npos &&
        IsBuiltinFileVerb(std::string_view(key).substr(shell + 7));
}

inline bool IsBuiltinDesktopSettingVerb(std::string_view verb)
{
    const auto key = StateCommandLower(verb);
    return key == "display" || key == "personalize";
}

inline bool IsBuiltinDesktopSettingId(const std::string& id)
{
    constexpr std::string_view registration = "reg:desktopbackground\\shell\\";
    const auto key = StateCommandLower(id);
    return (key.starts_with(registration) && IsBuiltinDesktopSettingVerb(std::string_view(key).substr(registration.size()))) ||
        (key.starts_with("verb:") && IsBuiltinDesktopSettingVerb(std::string_view(key).substr(5)));
}
} // namespace snowdesktop::shell_extensions
