#include "folder_preview_view_state.h"

#include "common/json_value.h"
#include "common/utils.h"
#include "data/atomic_file.h"
#include "data/data_paths.h"
#include "layout/item_location.h"

#include <filesystem>
#include <limits>
#include <sstream>

namespace snowdesktop::folder_preview
{
namespace
{
constexpr wchar_t kFilename[] = L"folder-preview-views.json";
}

void ViewPreferences::Load()
{
    if (loaded_) return;
    loaded_ = true;
    std::string contents;
    if (!atomic_file::ReadAll(GetDataFilePath(kFilename), contents)) return;
    JsonValue root;
    if (!ParseJson(contents, root) || !root.IsObject()) return;
    if (const auto* orders = root.Find("libraryOrders"); orders && orders->IsObject())
        for (const auto& [address, members] : orders->object)
        {
            if (address.empty() || !members.IsArray()) continue;
            auto& order = orders_[Utf8ToWide(address)];
            for (const auto& member : members.array)
                if (member.IsString() && !member.string.empty())
                    order.push_back(Utf8ToWide(member.string));
        }
    if (const auto* names = root.Find("libraryTabNames"); names && names->IsObject())
        for (const auto& [address, members] : names->object)
        {
            if (address.empty() || !members.IsObject()) continue;
            for (const auto& [path, name] : members.object)
                if (!path.empty() && name.IsString() && !name.string.empty())
                    tabNames_[Utf8ToWide(address)].emplace(Utf8ToWide(path), Utf8ToWide(name.string));
        }
    for (const auto& [key, value] : root.object)
    {
        if (key == "libraryOrders" || key == "libraryTabNames") continue;
        const auto* pathValue = value.Find("path");
        if (key.empty() || !pathValue || !pathValue->IsString()) continue;
        auto path = Utf8ToWide(pathValue->string);
        if (!std::filesystem::path(path).is_absolute() &&
            !(path.starts_with(L"::{") && item_location::IsLibraryAddress(path))) continue;
        SavedView view;
        if (const auto* source = value.Find("source"); source && source->IsString())
            view.sourceWidgetId = Utf8ToWide(source->string);
        if (const auto* list = value.Find("listMode"); list && list->IsBoolean()) view.listMode = list->boolean;
        if (const auto* dates = value.Find("dateHeaders"); dates && dates->IsBoolean()) view.dateHeaders = dates->boolean;
        const auto* offset = value.Find("scroll");
        const int scroll = offset && offset->IsNumber() && offset->number >= 0 &&
            offset->number <= (std::numeric_limits<int>::max)() ? static_cast<int>(offset->number) : 0;
        view.page = ViewPage{std::move(path), scroll};
        if (const auto* location = value.Find("libraryLocation"); location && location->IsString())
            view.page->libraryLocation = Utf8ToWide(location->string);
        if (const auto* category = value.Find("category"); category && category->IsString())
            view.page->categoryId = Utf8ToWide(category->string);
        if (const auto* order = value.Find("categoryOrder"); order && order->IsArray())
            for (const auto& id : order->array)
                if (id.IsString()) view.page->categoryOrder.push_back(Utf8ToWide(id.string));
        if (const auto* categoryScroll = value.Find("categoryScroll"); categoryScroll && categoryScroll->IsNumber() &&
            categoryScroll->number >= 0 && categoryScroll->number <= (std::numeric_limits<int>::max)())
            view.page->categoryScroll = static_cast<int>(categoryScroll->number);
        entries_.emplace(Utf8ToWide(key), std::move(view));
    }
}

std::optional<SavedView> ViewPreferences::Get(const std::wstring& key)
{
    Load();
    const auto found = entries_.find(key);
    if (found == entries_.end()) return std::nullopt;
    return found->second;
}

bool ViewPreferences::Set(const std::wstring& key, SavedView view)
{
    if (key.empty()) return false;
    Load();
    if (const auto found = entries_.find(key); found == entries_.end() ? !view.page : found->second == view)
        return true;
    auto updated = entries_;
    if (!view.page) updated.erase(key);
    else updated.insert_or_assign(key, std::move(view));
    if (!Write(updated, orders_, tabNames_)) return false;
    entries_ = std::move(updated);
    return true;
}

const std::vector<std::wstring>& ViewPreferences::LibraryOrder(const std::wstring& address)
{
    static const std::vector<std::wstring> empty;
    Load();
    const auto found = orders_.find(address);
    return found == orders_.end() ? empty : found->second;
}

bool ViewPreferences::SetLibraryOrder(const std::wstring& address, std::vector<std::wstring> order)
{
    if (address.empty()) return false;
    if (LibraryOrder(address) == order) return true;
    auto updated = orders_;
    updated.insert_or_assign(address, std::move(order));
    if (!Write(entries_, updated, tabNames_)) return false;
    orders_ = std::move(updated);
    return true;
}

std::wstring ViewPreferences::LibraryTabName(const std::wstring& address, const std::wstring& path)
{
    Load();
    const auto library = tabNames_.find(address);
    if (library == tabNames_.end()) return {};
    const auto name = library->second.find(path);
    return name == library->second.end() ? std::wstring{} : name->second;
}

bool ViewPreferences::SetLibraryTabName(const std::wstring& address, const std::wstring& path, std::wstring name)
{
    if (address.empty() || path.empty()) return false;
    if (LibraryTabName(address, path) == name) return true;
    auto updated = tabNames_;
    auto& names = updated[address];
    if (name.empty())
    {
        names.erase(path);
        if (names.empty()) updated.erase(address);
    }
    else names.insert_or_assign(path, std::move(name));
    if (!Write(entries_, orders_, updated)) return false;
    tabNames_ = std::move(updated);
    return true;
}

bool ViewPreferences::Write(const Views& views, const Orders& orders, const TabNames& tabNames)
{
    std::ostringstream json;
    json << "{\n";
    bool first = true;
    for (const auto& [owner, stored] : views)
    {
        if (!first) json << ",\n";
        first = false;
        const auto& page = *stored.page;
        json << "  \"" << JsonEscapeUtf8(owner) << "\": {\"path\": \"" << JsonEscapeUtf8(page.path)
             << "\", \"scroll\": " << page.scroll << ", \"source\": \"" << JsonEscapeUtf8(stored.sourceWidgetId)
             << "\", \"listMode\": " << (stored.listMode ? "true" : "false")
             << ", \"dateHeaders\": " << (stored.dateHeaders ? "true" : "false");
        if (!page.libraryLocation.empty())
            json << ", \"libraryLocation\": \"" << JsonEscapeUtf8(page.libraryLocation) << "\"";
        if (!page.categoryId.empty())
            json << ", \"category\": \"" << JsonEscapeUtf8(page.categoryId) << "\"";
        if (!page.categoryOrder.empty())
        {
            json << ", \"categoryOrder\": [";
            for (size_t i = 0; i < page.categoryOrder.size(); ++i)
            {
                if (i != 0) json << ", ";
                json << "\"" << JsonEscapeUtf8(page.categoryOrder[i]) << "\"";
            }
            json << "]";
        }
        if (page.categoryScroll > 0) json << ", \"categoryScroll\": " << page.categoryScroll;
        json << "}";
    }
    if (!orders.empty())
    {
        if (!first) json << ",\n";
        first = false;
        json << "  \"libraryOrders\": {";
        bool firstLibrary = true;
        for (const auto& [address, order] : orders)
        {
            if (!firstLibrary) json << ",";
            firstLibrary = false;
            json << "\n    \"" << JsonEscapeUtf8(address) << "\": [";
            bool firstMember = true;
            for (const auto& member : order)
            {
                if (!firstMember) json << ", ";
                firstMember = false;
                json << "\"" << JsonEscapeUtf8(member) << "\"";
            }
            json << "]";
        }
        json << "\n  }";
    }
    if (!tabNames.empty())
    {
        if (!first) json << ",\n";
        json << "  \"libraryTabNames\": {";
        bool firstLibrary = true;
        for (const auto& [address, names] : tabNames)
        {
            if (!firstLibrary) json << ",";
            firstLibrary = false;
            json << "\n    \"" << JsonEscapeUtf8(address) << "\": {";
            bool firstName = true;
            for (const auto& [path, name] : names)
            {
                if (!firstName) json << ", ";
                firstName = false;
                json << "\"" << JsonEscapeUtf8(path) << "\": \"" << JsonEscapeUtf8(name) << "\"";
            }
            json << "}";
        }
        json << "\n  }";
    }
    json << "\n}\n";
    return atomic_file::WriteAll(GetDataFilePath(kFilename), json.str());
}
}
