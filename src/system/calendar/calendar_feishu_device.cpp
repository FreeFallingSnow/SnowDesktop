#include "calendar_feishu_device.h"

#include "common/json_value.h"
#include "common/utils.h"
#include "platform/http_runtime.h"

#include <windows.h>
#include <wincrypt.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <utility>

namespace snowdesktop::calendar
{
namespace
{
using namespace std::chrono;
constexpr std::string_view RegistrationPath = "/oauth/v1/app/registration";
constexpr std::string_view DeviceAuthorizationPath = "/oauth/v1/device_authorization";
constexpr std::string_view TokenPath = "/oauth/v3/token";
constexpr std::string_view CalendarScope = "calendar:calendar offline_access";
constexpr std::string_view TasksScope = " task:task:write task:tasklist:read";

// Official SDK launcher addons are gzip-compressed JSON encoded as base64url.
// Both templates use preset:false and only the requested user scopes.
constexpr std::string_view CalendarAddons =
    "H4sIAAAAAAAC_zXGwQnAIBAEwF72bQXXSgjhuKwQEBXXvMTe88q8ZqEPihOWvYgJitYp2MIrDtiB8MJ6-7A_SGg5l6fy8ghKOPf-ABceqi5JAAAA";
constexpr std::string_view CalendarAndTasksAddons =
    "H4sIAAAAAAAC_03IwQmAMBBE0V7mbAXbiogscQLBoLIT8SD2rgiCl8_nndiCYoNlr2IHpXWjYCd2MWA9klcuk4d9gw5rzrUsHD0lSg8012xvjiiNf6lFzYI-YbiuG3F8ED9wAAAA";

std::string AccountsHost(FeishuRegion region)
{
    return region == FeishuRegion::Lark ? "accounts.larksuite.com" : "accounts.feishu.cn";
}

std::string Field(const JsonValue& value, const char* key)
{
    const auto* field = value.Find(key);
    return field && field->IsString() ? field->string : std::string{};
}

int PositiveInt(const JsonValue& value, const char* key, int fallback, int maximum)
{
    const auto* field = value.Find(key);
    return field && field->IsNumber() && field->number >= 1 && field->number <= maximum ?
        static_cast<int>(field->number) : fallback;
}

bool SafeToken(std::string_view value, std::size_t maximum)
{
    return !value.empty() && value.size() <= maximum &&
        std::ranges::none_of(value, [](unsigned char ch) { return ch <= ' ' || ch >= 127; });
}

std::string Encode(std::string_view value)
{
    constexpr std::string_view hex = "0123456789ABCDEF";
    std::string encoded;
    for (const unsigned char ch : value)
    {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~')
            encoded += static_cast<char>(ch);
        else
        {
            encoded += '%';
            encoded += hex[ch >> 4];
            encoded += hex[ch & 15];
        }
    }
    return encoded;
}

std::wstring BasicAuth(const FeishuDeviceApp& app)
{
    const auto credentials = app.id + ":" + app.secret;
    DWORD length = 0;
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    if (!CryptBinaryToStringW(reinterpret_cast<const BYTE*>(credentials.data()),
        static_cast<DWORD>(credentials.size()), flags, nullptr, &length)) return {};
    std::wstring base64(length, L'\0');
    if (!CryptBinaryToStringW(reinterpret_cast<const BYTE*>(credentials.data()),
        static_cast<DWORD>(credentials.size()), flags, base64.data(), &length)) return {};
    base64.resize(length);
    return L"Authorization: Basic " + base64 + L"\r\n";
}

std::optional<JsonValue> Request(FeishuRegion region, std::string_view path, std::string body,
    std::stop_token stop, std::wstring authorization = {})
{
    const auto host = AccountsHost(region);
    HttpRequestOptions options;
    options.url = L"https://" + Utf8ToWide(host) + Utf8ToWide(std::string(path));
    options.allowedDomains = {host};
    options.method = L"POST";
    options.headers = L"Content-Type: application/x-www-form-urlencoded\r\n" + authorization;
    options.body = std::move(body);
    options.maximumResponseBytes = 64 * 1024;
    options.timeoutMs = 5000;
    options.maxRedirects = 0;
    const auto response = AsyncHttpService::Send(options, stop);
    JsonValue result;
    if (!response.error.empty() || !ParseJson(response.body, result) || !result.IsObject())
        return std::nullopt;
    if ((response.status < 200 || response.status >= 300) && Field(result, "error").empty())
        return std::nullopt;
    return result;
}

std::wstring VerificationUrl(const JsonValue& reply, FeishuRegion region)
{
    const auto url = Field(reply, "verification_uri_complete");
    if (!SafeToken(url, 1200)) return {};
    const auto accountOrigin = "https://" + AccountsHost(region) + "/";
    const auto apiOrigin = "https://" + std::string(FeishuApiHost(region)) + "/";
    if (!url.starts_with(accountOrigin) && !url.starts_with(apiOrigin)) return {};
    auto wide = Utf8ToWide(url);
    return http_security::IsAllowedPublicHttpsUrl(wide) ? wide : std::wstring{};
}

FeishuResult Reject(std::string_view error)
{
    if (error == "access_denied") return FeishuResult::DeviceDenied;
    if (error == "expired_token" || error == "invalid_grant") return FeishuResult::DeviceExpired;
    return FeishuResult::DeviceFailed;
}

template <typename Fetch, typename Complete>
FeishuResult Poll(const JsonValue& begin, std::stop_token stop, int defaultExpiration,
    Fetch fetch, Complete complete)
{
    const auto deviceCode = Field(begin, "device_code");
    if (!SafeToken(deviceCode, 4096)) return FeishuResult::DeviceFailed;
    auto interval = seconds{PositiveInt(begin, "interval", 5, 60)};
    const auto duration = PositiveInt(begin, "expire_in",
        PositiveInt(begin, "expires_in", defaultExpiration, 3600), 3600);
    const auto deadline = steady_clock::now() + seconds{std::min(duration, 600)};
    std::mutex mutex;
    std::unique_lock lock(mutex);
    std::condition_variable_any timer;
    int consecutiveFailures = 0;
    while (!stop.stop_requested() && steady_clock::now() < deadline)
    {
        timer.wait_until(lock, stop, std::min(deadline, steady_clock::now() + interval), [] { return false; });
        if (stop.stop_requested() || steady_clock::now() >= deadline) break;
        const auto reply = fetch(Encode(deviceCode));
        if (stop.stop_requested()) break;
        if (!reply)
        {
            if (++consecutiveFailures == 3) return FeishuResult::DeviceFailed;
            interval = std::min(interval + seconds{1}, seconds{60});
            continue;
        }
        consecutiveFailures = 0;
        const auto error = Field(*reply, "error");
        if (error == "authorization_pending") continue;
        if (error == "slow_down")
        {
            interval = std::min(interval + seconds{5}, seconds{60});
            continue;
        }
        if (!error.empty()) return Reject(error);
        if (auto outcome = complete(*reply)) return *outcome;
    }
    return stop.stop_requested() ? FeishuResult::DeviceCancelled : FeishuResult::DeviceExpired;
}

std::optional<FeishuDeviceToken> ReadToken(const JsonValue& response)
{
    if (!Field(response, "error").empty()) return std::nullopt;
    const auto tokenType = Field(response, "token_type");
    if (!tokenType.empty() && _stricmp(tokenType.c_str(), "Bearer") != 0) return std::nullopt;
    FeishuDeviceToken token{Field(response, "access_token"), Field(response, "refresh_token"),
        Field(response, "scope"), PositiveInt(response, "expires_in", 0, 86400)};
    if (!SafeToken(token.access, 16000) || !SafeToken(token.refresh, 16000) || token.expiresIn == 0)
        return std::nullopt;
    return token;
}

std::string AppFields(const FeishuDeviceApp& app)
{
    return "&client_id=" + Encode(app.id) + "&client_secret=" + Encode(app.secret);
}
}

std::string_view FeishuApiHost(FeishuRegion region)
{
    return region == FeishuRegion::Lark ? "open.larksuite.com" : "open.feishu.cn";
}

FeishuResult RegisterFeishuDeviceApp(FeishuRegion region, bool tasks,
    FeishuDeviceApp& app, const FeishuDevicePrompt& prompt, std::stop_token stop)
{
    const auto begin = Request(region, RegistrationPath,
        "action=begin&archetype=PersonalAgent&auth_method=client_secret&request_user_info=open_id%20tenant_brand", stop);
    if (!begin) return FeishuResult::DeviceFailed;
    if (const auto error = Field(*begin, "error"); !error.empty()) return Reject(error);
    auto url = VerificationUrl(*begin, region);
    if (url.empty()) return FeishuResult::DeviceFailed;
    url += url.find(L'?') != url.npos ? L"&" : L"?";
    url += L"from=sdk&tp=sdk&source=snowdesktop&name=SnowDesktop&addons=";
    url += Utf8ToWide(std::string(tasks ? CalendarAndTasksAddons : CalendarAddons));
    if (app.id.empty())
        url += L"&createOnly=true";
    else
        url += L"&clientID=" + Utf8ToWide(Encode(app.id));
    prompt(FeishuDeviceStep::Register, std::move(url));
    return Poll(*begin, stop, 600, [&](const std::string& code) {
        return Request(region, RegistrationPath, "action=poll&device_code=" + code, stop);
    }, [&](const JsonValue& reply) -> std::optional<FeishuResult> {
        if (const auto* user = reply.Find("user_info"))
        {
            const auto brand = Field(*user, "tenant_brand");
            if (!brand.empty() && brand != (region == FeishuRegion::Lark ? "lark" : "feishu"))
                return FeishuResult::DeviceDenied;
        }
        auto id = Field(reply, "client_id");
        auto secret = Field(reply, "client_secret");
        if (id.empty() && secret.empty()) return std::nullopt;
        if (!id.starts_with("cli_") || !SafeToken(id, 128) || !SafeToken(secret, 512) ||
            (!app.id.empty() && id != app.id))
            return FeishuResult::DeviceFailed;
        app = {std::move(id), std::move(secret)};
        return FeishuResult::Ready;
    });
}

FeishuResult AuthorizeFeishuDeviceApp(FeishuRegion region, bool tasks, const FeishuDeviceApp& app,
    FeishuDeviceToken& token, const FeishuDevicePrompt& prompt, std::stop_token stop)
{
    auto credentials = BasicAuth(app);
    if (credentials.empty()) return FeishuResult::DeviceFailed;
    std::string scope(CalendarScope);
    if (tasks) scope += TasksScope;
    const auto begin = Request(region, DeviceAuthorizationPath,
        "client_id=" + Encode(app.id) + "&scope=" + Encode(scope), stop, std::move(credentials));
    if (!begin) return FeishuResult::DeviceFailed;
    if (const auto error = Field(*begin, "error"); !error.empty()) return Reject(error);
    auto url = VerificationUrl(*begin, region);
    if (url.empty()) return FeishuResult::DeviceFailed;
    prompt(FeishuDeviceStep::Authorize, std::move(url));
    const auto appFields = AppFields(app);
    return Poll(*begin, stop, 240, [&](const std::string& code) {
        return Request(region, TokenPath,
            "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code&device_code=" + code + appFields, stop);
    }, [&](const JsonValue& reply) -> std::optional<FeishuResult> {
        auto accepted = ReadToken(reply);
        if (!accepted) return FeishuResult::DeviceFailed;
        const auto granted = " " + accepted->scopes + " ";
        if (granted.find(" calendar:calendar ") == std::string::npos)
            return FeishuResult::DeviceDenied;
        token = std::move(*accepted);
        return FeishuResult::Ready;
    });
}

std::optional<FeishuDeviceToken> RefreshFeishuDeviceToken(FeishuRegion region, const FeishuDeviceApp& app,
    const std::string& refresh, std::stop_token stop)
{
    const auto reply = Request(region, TokenPath, "grant_type=refresh_token&refresh_token=" + Encode(refresh) +
        AppFields(app), stop);
    return reply ? ReadToken(*reply) : std::nullopt;
}
}
