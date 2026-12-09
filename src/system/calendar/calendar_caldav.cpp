#include "calendar_caldav.h"

#include "calendar_ics.h"
#include "common/utils.h"
#include "platform/http_runtime.h"

#include <windows.h>
#include <shlwapi.h>
#include <wincrypt.h>
#include <wrl/client.h>
#include <xmllite.h>

#include <algorithm>
#include <iomanip>
#include <iterator>
#include <set>
#include <sstream>

namespace snowdesktop::calendar
{
namespace
{
constexpr std::wstring_view Dav = L"DAV:";
constexpr std::wstring_view CalDav = L"urn:ietf:params:xml:ns:caldav";
constexpr auto Properties =
    "<d:propfind xmlns:d=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:caldav\"><d:prop>"
    "<d:resourcetype/><d:current-user-principal/><c:calendar-home-set/>"
    "<c:supported-calendar-component-set/></d:prop></d:propfind>";

struct Element
{
    std::wstring ns, name, text;
    std::vector<Element> children;

    bool Is(std::wstring_view space, std::wstring_view local) const
    {
        return ns == space && name == local;
    }
    const Element* Find(std::wstring_view space, std::wstring_view local) const
    {
        const auto found = std::ranges::find_if(children,
            [&](const Element& child) { return child.Is(space, local); });
        return found == children.end() ? nullptr : &*found;
    }
};

std::optional<Element> ReadMultistatus(const std::string& body)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(body.data()),
        static_cast<UINT>(body.size())));
    ComPtr<IXmlReader> reader;
    if (!stream || FAILED(CreateXmlReader(IID_PPV_ARGS(reader.GetAddressOf()), nullptr)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_MaxElementDepth, 24)) ||
        FAILED(reader->SetInput(stream.Get())))
        return std::nullopt;
    Element document;
    std::vector<Element*> path{&document};
    XmlNodeType type{};
    HRESULT result{};
    std::size_t count = 0;
    while ((result = reader->Read(&type)) == S_OK)
    {
        if (++count > 200000) return std::nullopt;
        const wchar_t* value = nullptr;
        UINT size = 0;
        if (type == XmlNodeType_Element)
        {
            auto& element = path.back()->children.emplace_back();
            if (FAILED(reader->GetLocalName(&value, &size))) return std::nullopt;
            element.name.assign(value, size);
            if (FAILED(reader->GetNamespaceUri(&value, &size))) return std::nullopt;
            element.ns.assign(value, size);
            if (!reader->IsEmptyElement()) path.push_back(&element);
        }
        else if (type == XmlNodeType_EndElement)
            path.pop_back();
        else if (type == XmlNodeType_Text || type == XmlNodeType_CDATA ||
            type == XmlNodeType_Whitespace)
        {
            if (FAILED(reader->GetValue(&value, &size))) return std::nullopt;
            path.back()->text.append(value, size);
        }
    }
    if (result != S_FALSE || document.children.size() != 1 ||
        !document.children.front().Is(Dav, L"multistatus"))
        return std::nullopt;
    return std::move(document.children.front());
}

bool OkStatus(const Element* status)
{
    if (!status) return false;
    const auto split = status->text.find(L' ');
    return split != std::wstring::npos && status->text.substr(split + 1, 3) == L"200";
}

const Element* Property(const Element& response, std::wstring_view ns, std::wstring_view local)
{
    for (const auto& child : response.children)
    {
        if (!child.Is(Dav, L"propstat") || !OkStatus(child.Find(Dav, L"status"))) continue;
        const auto* props = child.Find(Dav, L"prop");
        if (const auto* value = props ? props->Find(ns, local) : nullptr) return value;
    }
    return nullptr;
}

const Element* Href(const Element* element)
{
    return element ? element->Find(Dav, L"href") : nullptr;
}

std::wstring Resolve(const std::wstring& origin, const std::wstring& base, std::wstring_view path)
{
    const auto first = path.find_first_not_of(L" \r\n\t");
    if (first == path.npos) return {};
    const auto last = path.find_last_not_of(L" \r\n\t");
    const std::wstring relative(path.substr(first, last - first + 1));
    wchar_t combined[4096]{};
    DWORD length = static_cast<DWORD>(std::size(combined));
    if (FAILED(UrlCombineW(base.c_str(), relative.c_str(), combined, &length, URL_ESCAPE_UNSAFE)))
        return {};
    const std::wstring result(combined);
    if (!IsCalDavUrl(result) || !http_security::HaveSameOrigin(origin, result)) return {};
    return result;
}

std::wstring BasicAuth(const std::wstring& username, const std::wstring& password)
{
    auto input = WideToUtf8(username + L":" + password);
    DWORD size = 0;
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    if (!CryptBinaryToStringW(reinterpret_cast<const BYTE*>(input.data()),
        static_cast<DWORD>(input.size()), flags, nullptr, &size))
        return {};
    std::wstring encoded(size, L'\0');
    const auto encodedOk = CryptBinaryToStringW(reinterpret_cast<const BYTE*>(input.data()),
        static_cast<DWORD>(input.size()), flags, encoded.data(), &size);
    SecureZeroMemory(input.data(), input.size());
    if (!encodedOk) return {};
    encoded.resize(std::char_traits<wchar_t>::length(encoded.c_str()));
    return L"Authorization: Basic " + encoded + L"\r\n";
}

class Client
{
public:
    Client(const std::wstring& origin, std::wstring auth, std::stop_token token)
        : origin_(origin), auth_(std::move(auth)), token_(token) {}

    struct Reply
    {
        std::wstring base;
        Element xml;
    };

    std::optional<Reply> Request(const std::wstring& url, const wchar_t* method,
        const wchar_t* depth, std::string_view body) const
    {
        if (token_.stop_requested() || url.empty() || auth_.empty()) return std::nullopt;
        HttpRequestOptions options;
        options.url = url;
        options.method = method;
        options.headers = auth_ + L"Content-Type: application/xml; charset=utf-8\r\nDepth: " +
            depth + L"\r\n";
        options.body = body;
        options.timeoutMs = 5000;
        options.maximumResponseBytes = HttpRequestOptions::MaximumResponseBytes;
        options.allowAnyHttpOrHttpsUrl = true;
        options.sameOriginRedirectsOnly = true;
        const auto response = AsyncHttpService::Send(options, token_);
        if (!response.error.empty() || response.status != 207) return std::nullopt;
        auto xml = ReadMultistatus(response.body);
        if (!xml) return std::nullopt;
        return Reply{response.finalUrl, std::move(*xml)};
    }

    std::optional<std::set<std::wstring>> Calendars() const
    {
        auto entry = Request(origin_, L"PROPFIND", L"0", Properties);
        if (!entry)
            entry = Request(Resolve(origin_, origin_, L"/.well-known/caldav"), L"PROPFIND", L"0", Properties);
        if (!entry) return std::nullopt;
        const auto* response = entry->xml.Find(Dav, L"response");
        if (!response) return std::nullopt;
        const auto* type = Property(*response, Dav, L"resourcetype");
        if (type && type->Find(CalDav, L"calendar")) return std::set<std::wstring>{entry->base};
        const auto* home = Href(Property(*response, CalDav, L"calendar-home-set"));
        if (!home)
        {
            const auto* principal = Href(Property(*response, Dav, L"current-user-principal"));
            if (!principal) return std::nullopt;
            entry = Request(Resolve(origin_, entry->base, principal->text), L"PROPFIND", L"0", Properties);
            if (!entry) return std::nullopt;
            response = entry->xml.Find(Dav, L"response");
            if (!response) return std::nullopt;
            home = Href(Property(*response, CalDav, L"calendar-home-set"));
            if (!home) return std::nullopt;
        }
        const auto reply = Request(Resolve(origin_, entry->base, home->text), L"PROPFIND", L"1", Properties);
        if (!reply) return std::nullopt;
        std::set<std::wstring> calendars;
        for (const auto& child : reply->xml.children)
        {
            const auto* resourceType = Property(child, Dav, L"resourcetype");
            if (!child.Is(Dav, L"response") || !resourceType || !resourceType->Find(CalDav, L"calendar"))
                continue;
            const auto* href = Href(&child);
            const auto target = href ? Resolve(origin_, reply->base, href->text) : std::wstring{};
            if (!target.empty()) calendars.insert(target);
            if (calendars.size() > 16) return std::nullopt;
        }
        if (calendars.empty()) return std::nullopt;
        return calendars;
    }

private:
    const std::wstring& origin_;
    std::wstring auth_;
    std::stop_token token_;
};

std::string DavDate(std::string date)
{
    std::erase(date, '-');
    return date + "T000000Z";
}
}

bool IsCalDavUrl(const std::wstring& url)
{
    return url.size() <= 4096 && url.starts_with(L"https://") &&
        std::ranges::none_of(url, [](wchar_t ch) { return ch <= L' ' || ch == L'\\' || ch == L'#'; }) &&
        http_security::IsAllowedHttpOrHttpsUrl(url);
}

bool IsCalDavCredentials(const std::wstring& username, const std::wstring& password)
{
    const auto valid = [](const std::wstring& text) {
        return !text.empty() && text.size() <= 1024 &&
            std::ranges::none_of(text, [](wchar_t ch) { return ch < L' ' || ch == 127; });
    };
    return valid(username) && username.find(L':') == username.npos && valid(password);
}

std::optional<std::string> DownloadCalDav(const std::wstring& url,
    const std::wstring& username, const std::wstring& password, const std::string& today,
    std::size_t limit, std::stop_token token)
{
    if (!IsCalDavUrl(url) || !IsCalDavCredentials(username, password)) return std::nullopt;
    const auto start = CalendarService::AddDays(today, -368);
    const auto end = CalendarService::AddDays(today, 733);
    if (!start || !end) return std::nullopt;
    const Client client(url, BasicAuth(username, password), token);
    const auto calendars = client.Calendars();
    if (!calendars) return std::nullopt;
    const std::string query =
        "<c:calendar-query xmlns:d=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:caldav\">"
        "<d:prop><c:calendar-data/></d:prop><c:filter><c:comp-filter name=\"VCALENDAR\">"
        "<c:comp-filter name=\"VEVENT\"><c:time-range start=\"" + DavDate(*start) +
        "\" end=\"" + DavDate(*end) + "\"/></c:comp-filter></c:comp-filter></c:filter></c:calendar-query>";
    std::ostringstream cache;
    cache << "CalDAV1\n";
    for (const auto& calendar : *calendars)
    {
        const auto reply = client.Request(calendar, L"REPORT", L"1", query);
        if (!reply) return std::nullopt;
        const auto identity = WideToUtf8(calendar);
        for (const auto& child : reply->xml.children)
        {
            if (!child.Is(Dav, L"response")) continue;
            const auto* data = Property(child, CalDav, L"calendar-data");
            if (!data || data->text.empty()) return std::nullopt;
            cache << std::quoted(identity) << ' ' << std::quoted(WideToUtf8(data->text)) << '\n';
            if (!cache || cache.tellp() > static_cast<std::streamoff>(limit)) return std::nullopt;
        }
    }
    return std::move(cache).str();
}

std::optional<std::vector<CalendarEvent>> ParseCalDavCache(const std::string& body,
    const std::string& source, const std::string& today, std::stop_token token)
{
    std::istringstream cache(body);
    std::string version, collection, data;
    if (!std::getline(cache, version) || version != "CalDAV1") return std::nullopt;
    std::vector<CalendarEvent> result;
    while (cache >> std::ws && !cache.eof())
    {
        if (token.stop_requested() || !(cache >> std::quoted(collection) >> std::quoted(data)))
            return std::nullopt;
        auto events = ParseIcsEvents(data, source + '\n' + collection, today, token);
        if (!events || result.size() + events->size() > 20000) return std::nullopt;
        result.insert(result.end(), std::make_move_iterator(events->begin()),
            std::make_move_iterator(events->end()));
    }
    std::ranges::sort(result, [](const auto& left, const auto& right) {
        return left.date < right.date || (left.date == right.date && left.id < right.id);
    });
    return result;
}
}
