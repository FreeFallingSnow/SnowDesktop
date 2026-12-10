#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace snowdesktop::folder_preview
{
struct ViewPage
{
    std::wstring path;
    int scroll = 0;
    std::wstring libraryLocation;
    std::wstring categoryId;
    std::vector<std::wstring> categoryOrder;
    int categoryScroll = 0;
    bool operator==(const ViewPage&) const = default;
};

struct SavedView
{
    std::wstring sourceWidgetId;
    std::optional<ViewPage> page;
    bool listMode = false;
    bool dateHeaders = false;
    bool operator==(const SavedView&) const = default;
};

class ViewPreferences
{
public:
    std::optional<SavedView> Get(const std::wstring& key);
    bool Set(const std::wstring& key, SavedView view);
    const std::vector<std::wstring>& LibraryOrder(const std::wstring& address);
    bool SetLibraryOrder(const std::wstring& address, std::vector<std::wstring> order);
    std::wstring LibraryTabName(const std::wstring& address, const std::wstring& path);
    bool SetLibraryTabName(const std::wstring& address, const std::wstring& path, std::wstring name);

private:
    using Views = std::map<std::wstring, SavedView>;
    using Orders = std::map<std::wstring, std::vector<std::wstring>>;
    using TabNames = std::map<std::wstring, std::map<std::wstring, std::wstring>>;
    void Load();
    static bool Write(const Views& views, const Orders& orders, const TabNames& tabNames);
    bool loaded_ = false;
    Views entries_;
    Orders orders_;
    TabNames tabNames_;
};
}
