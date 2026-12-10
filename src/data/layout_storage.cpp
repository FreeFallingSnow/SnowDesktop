#include "layout_storage.h"

#include "data/atomic_file.h"
#include "common/json_value.h"
#include "icons/icon_appearance_codec.h"
#include "icons/icon_library.h"
#include "icons/large_icon_config_codec.h"
#include <set>

#include <windows.h>

#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

namespace snowdesktop::layout_storage
{
namespace
{
void WriteJsonString(std::ostream& out, std::string_view value)
{
    constexpr char hex[] = "0123456789abcdef";
    out << '"';
    for (unsigned char ch : value)
    {
        if (ch == '"' || ch == '\\')
            out << '\\' << static_cast<char>(ch);
        else if (ch < 0x20)
            out << "\\u00" << hex[ch >> 4] << hex[ch & 15];
        else
            out << static_cast<char>(ch);
    }
    out << '"';
}

void WriteJsonValue(std::ostream& out, const JsonValue& value)
{
    switch (value.type)
    {
    case JsonValue::Type::Null: out << "null"; break;
    case JsonValue::Type::Boolean: out << (value.boolean ? "true" : "false"); break;
    case JsonValue::Type::Number: out << value.number; break;
    case JsonValue::Type::String: WriteJsonString(out, value.string); break;
    case JsonValue::Type::Array:
        out << '[';
        for (size_t i = 0; i < value.array.size(); ++i)
        {
            if (i) out << ',';
            WriteJsonValue(out, value.array[i]);
        }
        out << ']';
        break;
    case JsonValue::Type::Object:
        out << '{';
        bool first = true;
        for (const auto& [key, child] : value.object)
        {
            if (!first) out << ',';
            first = false;
            WriteJsonString(out, key);
            out << ':';
            WriteJsonValue(out, child);
        }
        out << '}';
        break;
    }
}

JsonValue BooleanValue(bool value)
{
    JsonValue encoded;
    encoded.type = JsonValue::Type::Boolean;
    encoded.boolean = value;
    return encoded;
}

JsonValue NumberValue(double value)
{
    JsonValue encoded;
    encoded.type = JsonValue::Type::Number;
    encoded.number = value;
    return encoded;
}

JsonValue EncodeDockLayout(const DockLayoutSettings& settings, int monitorVisibility = kDefaultBarMonitorVisibility)
{
    JsonValue encoded;
    encoded.type = JsonValue::Type::Object;
    encoded.object = {
        {"position", NumberValue(static_cast<int>(settings.position))},
        {"edgeAttached", BooleanValue(settings.edgeAttached)},
        {"edgeCentered", BooleanValue(settings.edgeCentered)},
        {"singleIsland", BooleanValue(settings.singleIsland)},
        {"edgeDistanceScale", NumberValue(settings.edgeDistanceScale)},
        {"monitorScope", NumberValue(static_cast<int>(settings.monitorScope))},
        {"monitorVisibility", NumberValue(monitorVisibility)},
        {"showWindowsButton", BooleanValue(settings.showWindowsButton)},
        {"showQuickSearchButton", BooleanValue(settings.showQuickSearchButton)},
        {"showFrequentItems", BooleanValue(settings.showFrequentItems)},
        {"keepWhenDesktopHidden", BooleanValue(settings.keepWhenDesktopHidden)},
        {"allowDesktopContentOverlap", BooleanValue(settings.allowDesktopContentOverlap)},
        {"showOnlyWhenSummoned", BooleanValue(settings.showOnlyWhenSummoned)},
        {"reserveScreenSpace", BooleanValue(settings.reserveScreenSpace)},
        {"frequentItemCount", NumberValue(settings.frequentItemCount)},
        {"thicknessScale", NumberValue(settings.thicknessScale)},
        {"mergedIconScale", NumberValue(settings.mergedIconScale)},
        {"lastMonitorUseHomeSize", BooleanValue(settings.lastMonitorUseHomeSize)},
        {"mergedBarHeight", NumberValue(settings.mergedBarHeight)},
        {"mergedCenterWidthScalePercent", NumberValue(settings.mergedCenterWidthScalePercent)},
    };
    return encoded;
}

bool Fail(std::string* error, std::string_view path,
    std::string_view expectation)
{
    if (error)
    {
        *error = std::string(path);
        *error += " ";
        *error += expectation;
    }
    return false;
}

bool DecodeInteger(const JsonValue& value, int& output)
{
    if (!value.IsNumber() || !std::isfinite(value.number) ||
        std::trunc(value.number) != value.number ||
        value.number < static_cast<double>(std::numeric_limits<int>::min()) ||
        value.number > static_cast<double>(std::numeric_limits<int>::max()))
    {
        return false;
    }
    output = static_cast<int>(value.number);
    return true;
}

bool DecodeFloat(const JsonValue& value, float& output)
{
    if (!value.IsNumber() || !std::isfinite(value.number) ||
        value.number < -static_cast<double>(
            std::numeric_limits<float>::max()) ||
        value.number > static_cast<double>(
            std::numeric_limits<float>::max()))
    {
        return false;
    }
    output = static_cast<float>(value.number);
    return true;
}

bool ReadRequiredString(const JsonValue& object, std::string_view name,
    std::string_view path, std::string& output, std::string* error)
{
    const JsonValue* value = object.Find(name);
    if (!value)
        return Fail(error, path, "is required");
    if (!value->IsString())
        return Fail(error, path, "must be a string");
    output = value->string;
    return true;
}

bool ReadString(const JsonValue& object, std::string_view name,
    std::string_view path, std::string& output, std::string* error)
{
    const JsonValue* value = object.Find(name);
    if (!value) return true;
    if (!value->IsString())
        return Fail(error, path, "must be a string");
    output = value->string;
    return true;
}

bool ReadOptionalString(const JsonValue& object, std::string_view name,
    std::string_view path, std::optional<std::string>& output,
    std::string* error)
{
    const JsonValue* value = object.Find(name);
    if (!value) return true;
    if (!value->IsString())
        return Fail(error, path, "must be a string");
    output = value->string;
    return true;
}

bool ReadRequiredInteger(const JsonValue& object, std::string_view name,
    std::string_view path, int& output, std::string* error)
{
    const JsonValue* value = object.Find(name);
    if (!value)
        return Fail(error, path, "is required");
    if (!DecodeInteger(*value, output))
        return Fail(error, path, "must be an integer");
    return true;
}

bool ReadInteger(const JsonValue& object, std::string_view name,
    std::string_view path, int& output, std::string* error)
{
    const JsonValue* value = object.Find(name);
    if (!value) return true;
    if (!DecodeInteger(*value, output))
        return Fail(error, path, "must be an integer");
    return true;
}

bool ReadOptionalInteger(const JsonValue& object, std::string_view name,
    std::string_view path, std::optional<int>& output,
    std::string* error)
{
    const JsonValue* value = object.Find(name);
    if (!value) return true;
    int decoded = 0;
    if (!DecodeInteger(*value, decoded))
        return Fail(error, path, "must be an integer");
    output = decoded;
    return true;
}

bool ReadOptionalFloat(const JsonValue& object, std::string_view name,
    std::string_view path, std::optional<float>& output,
    std::string* error)
{
    const JsonValue* value = object.Find(name);
    if (!value) return true;
    float decoded = 0.0f;
    if (!DecodeFloat(*value, decoded))
        return Fail(error, path, "must be a finite number");
    output = decoded;
    return true;
}

bool ReadBoolean(const JsonValue& object, std::string_view name,
    std::string_view path, bool& output, std::string* error)
{
    const JsonValue* value = object.Find(name);
    if (!value) return true;
    if (!value->IsBoolean())
        return Fail(error, path, "must be a boolean");
    output = value->boolean;
    return true;
}

bool ReadOptionalBoolean(const JsonValue& object, std::string_view name,
    std::string_view path, std::optional<bool>& output,
    std::string* error)
{
    const JsonValue* value = object.Find(name);
    if (!value) return true;
    if (!value->IsBoolean())
        return Fail(error, path, "must be a boolean");
    output = value->boolean;
    return true;
}

bool ReadOptionalRootBoolean(const JsonValue& object,
    std::string_view name, std::optional<bool>& output,
    std::string* error)
{
    return ReadOptionalBoolean(
        object, name, name, output, error);
}

bool ReadStringArray(const JsonValue& object, std::string_view name,
    std::string_view path, std::vector<std::string>& output,
    std::string* error)
{
    const JsonValue* value = object.Find(name);
    if (!value) return true;
    if (!value->IsArray())
        return Fail(error, path, "must be an array");
    output.clear();
    output.reserve(value->array.size());
    for (size_t index = 0; index < value->array.size(); ++index)
    {
        if (!value->array[index].IsString())
        {
            return Fail(error,
                std::string(path) + "[" + std::to_string(index) + "]",
                "must be a string");
        }
        output.push_back(value->array[index].string);
    }
    return true;
}

bool ReadObjectArray(const JsonValue& root, std::string_view name,
    const JsonValue*& output, std::string* error)
{
    output = root.Find(name);
    if (!output) return true;
    if (!output->IsArray())
        return Fail(error, name, "must be an array");
    for (size_t index = 0; index < output->array.size(); ++index)
    {
        if (!output->array[index].IsObject())
        {
            return Fail(error,
                std::string(name) + "[" + std::to_string(index) + "]",
                "must be an object");
        }
    }
    return true;
}

bool DecodePages(const JsonValue& root, Document& document,
    std::string* error)
{
    const JsonValue* pages = nullptr;
    if (!ReadObjectArray(root, "pages", pages, error)) return false;
    if (!pages) return true;
    document.pages.reserve(pages->array.size());
    for (size_t index = 0; index < pages->array.size(); ++index)
    {
        const JsonValue& object = pages->array[index];
        const std::string path = "pages[" + std::to_string(index) + "]";
        PageRecord record;
        if (!ReadRequiredString(object, "id", path + ".id",
                record.id, error) ||
            !ReadOptionalString(object, "name", path + ".name",
                record.name, error) ||
            !ReadOptionalInteger(object, "columns", path + ".columns",
                record.columns, error) ||
            !ReadOptionalInteger(object, "rows", path + ".rows",
                record.rows, error))
        {
            return false;
        }
        document.pages.push_back(std::move(record));
    }
    return true;
}

bool DecodeItems(const JsonValue& root, Document& document,
    std::string* error)
{
    const JsonValue* items = nullptr;
    if (!ReadObjectArray(root, "items", items, error)) return false;
    if (!items) return true;
    document.items.reserve(items->array.size());
    for (size_t index = 0; index < items->array.size(); ++index)
    {
        const JsonValue& object = items->array[index];
        const std::string path = "items[" + std::to_string(index) + "]";
        ItemRecord record;
        if (!ReadRequiredString(object, "key", path + ".key",
                record.key, error) ||
            !ReadOptionalString(object, "page", path + ".page",
                record.page, error) ||
            !ReadOptionalInteger(object, "x", path + ".x",
                record.column, error) ||
            !ReadOptionalInteger(object, "y", path + ".y",
                record.row, error) ||
            !ReadInteger(object, "w", path + ".w",
                record.width, error) ||
            !ReadInteger(object, "h", path + ".h",
                record.height, error))
        {
            return false;
        }
        const int gridParts = static_cast<int>(record.page.has_value()) +
            static_cast<int>(record.column.has_value()) +
            static_cast<int>(record.row.has_value());
        if (gridParts != 0 && gridParts != 3)
            return Fail(error, path,
                "must provide page, x, and y together");
        if (const auto* large = object.Find("largeIcon"))
        {
            LargeIconConfig config;
            if (!DecodeLargeIconConfig(*large, config))
                return Fail(error, path + ".largeIcon", "invalid or unsupported large icon configuration");
            record.largeIcon = std::move(config);
        }
        document.items.push_back(std::move(record));
    }
    return true;
}

bool DecodeMissingItems(const JsonValue& object, const std::string& path,
    std::vector<MissingItemRecord>& output, std::string* error)
{
    const JsonValue* items = nullptr;
    if (!ReadObjectArray(object, "missingItems", items, error)) return false;
    if (!items) return true;
    for (size_t index = 0; index < items->array.size(); ++index)
    {
        const auto& item = items->array[index];
        const auto itemPath = path + ".missingItems[" + std::to_string(index) + "]";
        MissingItemRecord record;
        if (!ReadRequiredString(item, "key", itemPath + ".key", record.key, error) ||
            !ReadRequiredInteger(item, "index", itemPath + ".index", record.index, error))
            return false;
        if (record.key.empty() || record.index < 0)
            return Fail(error, itemPath, "requires a nonempty key and a nonnegative index");
        const auto* stamp = item.Find("missingSince");
        // JSON numbers must represent UTC seconds exactly, including after 2038.
        constexpr double maxExactInteger = 9007199254740991.0;
        if (!stamp || !stamp->IsNumber() || !std::isfinite(stamp->number) ||
            std::trunc(stamp->number) != stamp->number || stamp->number <= 0 ||
            stamp->number > maxExactInteger)
            return Fail(error, itemPath + ".missingSince", "must be a positive exact integer");
        record.missingSince = static_cast<std::int64_t>(stamp->number);
        output.push_back(std::move(record));
    }
    return true;
}

bool DecodeWidgets(const JsonValue& root, Document& document,
    std::string* error)
{
    const JsonValue* widgets = nullptr;
    if (!ReadObjectArray(root, "widgets", widgets, error)) return false;
    if (!widgets) return true;
    document.widgets.reserve(widgets->array.size());
    for (size_t index = 0; index < widgets->array.size(); ++index)
    {
        const JsonValue& object = widgets->array[index];
        const std::string path = "widgets[" + std::to_string(index) + "]";
        WidgetRecord record;
        if (!ReadRequiredString(object, "id", path + ".id",
                record.id, error) ||
            !ReadRequiredString(object, "page", path + ".page",
                record.page, error) ||
            !ReadRequiredInteger(object, "x", path + ".x",
                record.column, error) ||
            !ReadRequiredInteger(object, "y", path + ".y",
                record.row, error) ||
            !ReadInteger(object, "w", path + ".w",
                record.width, error) ||
            !ReadInteger(object, "h", path + ".h",
                record.height, error) ||
            !ReadString(object, "type", path + ".type",
                record.type, error) ||
            !ReadOptionalString(object, "title", path + ".title",
                record.title, error) ||
            !ReadOptionalString(object, "customTitle",
                path + ".customTitle", record.customTitle, error) ||
            !ReadOptionalString(object, "titleMode", path + ".titleMode",
                record.titleMode, error) ||
            !ReadString(object, "demoIconCategory",
                path + ".demoIconCategory", record.demoIconCategory,
                error) ||
            !ReadString(object, "dockIconAssetId", path + ".dockIconAssetId", record.dockIconAssetId, error) ||
            !ReadInteger(object, "barPosition", path + ".barPosition", record.barPosition, error) ||
            !ReadInteger(object, "barOrder", path + ".barOrder", record.barOrder, error) ||
            !ReadInteger(object, "barVisibility", path + ".barVisibility", record.barVisibility, error) ||
            !ReadBoolean(object, "barShortcut", path + ".barShortcut", record.barShortcut, error) ||
            !ReadString(object, "sourceFolderPath",
                path + ".sourceFolderPath", record.sourceFolderPath,
                error) ||
            !ReadString(object, "sourceDesktopItemKey",
                path + ".sourceDesktopItemKey", record.sourceDesktopItemKey,
                error) ||
            !ReadString(object, "collectionRendererId", path + ".collectionRendererId", record.collectionRendererId, error) ||
            !ReadBoolean(object, "collectionRenderer", path + ".collectionRenderer", record.collectionRenderer, error) ||
            !ReadString(object, "packageId", path + ".packageId",
                record.packageId, error) ||
            !ReadString(object, "packageSourceProvider",
                path + ".packageSourceProvider",
                record.packageSourceProvider, error) ||
            !ReadString(object, "packageSourceExternalItemId",
                path + ".packageSourceExternalItemId",
                record.packageSourceExternalItemId, error) ||
            !ReadString(object, "packageSourceUrl",
                path + ".packageSourceUrl",
                record.packageSourceUrl, error) ||
            !ReadString(object, "activeCategory",
                path + ".activeCategory", record.activeCategory,
                error) ||
            !ReadInteger(object, "scrollOffset", path + ".scrollOffset",
                record.scrollOffset, error) ||
            !ReadInteger(object, "tabScrollOffset",
                path + ".tabScrollOffset", record.tabScrollOffset,
                error) ||
            !ReadInteger(object, "folderSortMode",
                path + ".folderSortMode", record.folderSortMode,
                error) ||
            !ReadBoolean(object, "folderSortAscending",
                path + ".folderSortAscending", record.folderSortAscending,
                error) ||
            !ReadBoolean(object, "autoCollect", path + ".autoCollect",
                record.autoCollect, error) ||
            !ReadStringArray(object, "autoCollectCategoryIds",
                path + ".autoCollectCategoryIds",
                record.autoCollectCategoryIds, error) ||
            !ReadBoolean(object, "dissolveWhenSingle", path + ".dissolveWhenSingle",
                record.dissolveWhenSingle, error) ||
            !ReadBoolean(object, "listMode", path + ".listMode",
                record.listMode, error) ||
            !ReadInteger(object, "listColumns", path + ".listColumns",
                record.listColumns, error) ||
            !ReadBoolean(object, "fanPopup", path + ".fanPopup",
                record.fanPopup, error) ||
            !ReadBoolean(object, "showDetails", path + ".showDetails",
                record.showDetails, error) ||
            !ReadBoolean(object, "detailShowModified",
                path + ".detailShowModified",
                record.detailShowModified, error) ||
            !ReadBoolean(object, "detailShowType",
                path + ".detailShowType",
                record.detailShowType, error) ||
            !ReadBoolean(object, "detailShowSize",
                path + ".detailShowSize",
                record.detailShowSize, error) ||
            !ReadOptionalFloat(object, "detailModifiedWidth",
                path + ".detailModifiedWidth",
                record.detailModifiedWidth, error) ||
            !ReadOptionalFloat(object, "detailTypeWidth",
                path + ".detailTypeWidth",
                record.detailTypeWidth, error) ||
            !ReadOptionalFloat(object, "detailSizeWidth",
                path + ".detailSizeWidth",
                record.detailSizeWidth, error) ||
            !ReadOptionalFloat(object, "detailModifiedPosition",
                path + ".detailModifiedPosition",
                record.detailModifiedPosition, error) ||
            !ReadOptionalFloat(object, "detailTypePosition",
                path + ".detailTypePosition",
                record.detailTypePosition, error) ||
            !ReadOptionalFloat(object, "detailSizePosition",
                path + ".detailSizePosition",
                record.detailSizePosition, error) ||
            !ReadString(object, "contentSortColumn",
                path + ".contentSortColumn",
                record.contentSortColumn, error) ||
            !ReadBoolean(object, "contentSortAscending",
                path + ".contentSortAscending",
                record.contentSortAscending, error) ||
            !ReadBoolean(object, "dateHeaders", path + ".dateHeaders",
                record.dateHeaders, error) ||
            !ReadBoolean(object, "showFileCategories",
                path + ".showFileCategories", record.showFileCategories,
                error) ||
            !ReadBoolean(object, "showSearchBox", path + ".showSearchBox",
                record.showSearchBox, error) ||
            !ReadBoolean(object, "showOnHoverOnly",
                path + ".showOnHoverOnly", record.showOnHoverOnly,
                error) ||
            !ReadBoolean(object, "privacyMode", path + ".privacyMode",
                record.privacyMode, error) ||
            !ReadBoolean(object, "singleCellIconMode", path + ".singleCellIconMode",
                record.singleCellIconMode, error) ||
            !ReadBoolean(object, "scrollContainerMode",
                path + ".scrollContainerMode", record.scrollContainerMode,
                error) ||
            !ReadBoolean(object, "titleBarCollapsed",
                path + ".titleBarCollapsed", record.titleBarCollapsed,
                error) ||
            !ReadBoolean(object, "titleBarExpandOnHover",
                path + ".titleBarExpandOnHover", record.titleBarExpandOnHover,
                error) ||
            !ReadBoolean(object, "largeFolderTitleless",
                path + ".largeFolderTitleless",
                record.largeFolderTitleless, error) ||
            !ReadBoolean(object, "keepWhenDesktopHidden",
                path + ".keepWhenDesktopHidden",
                record.keepWhenDesktopHidden, error) ||
            !ReadOptionalBoolean(object, "showTitle", path + ".showTitle",
                record.showTitle, error) ||
            !ReadOptionalBoolean(object, "bottomBarHover",
                path + ".bottomBarHover", record.bottomBarHover, error) ||
            !ReadOptionalBoolean(object, "userRenamed",
                path + ".userRenamed", record.userRenamed, error) ||
            !ReadStringArray(object, "categoryTabOrder", path + ".categoryTabOrder",
                record.categoryTabOrder, error) ||
            !ReadStringArray(object, "items", path + ".items",
                record.items, error) ||
            !DecodeMissingItems(object, path, record.missingItems, error) ||
            !ReadStringArray(object, "childWidgets",
                path + ".childWidgets", record.childWidgets, error))
        {
            return false;
        }
        if (!record.dockIconAssetId.empty() && !IsIconAssetId(record.dockIconAssetId))
            return Fail(error, path + ".dockIconAssetId", "invalid icon library identity");
        document.widgets.push_back(std::move(record));
    }
    return true;
}

bool DecodeDockEntries(const JsonValue& root, Document& document,
    std::string* error)
{
    const JsonValue* entries = nullptr;
    if (!ReadObjectArray(root, "dockEntries", entries, error)) return false;
    if (!entries) return true;
    document.dockEntries.reserve(entries->array.size());
    for (size_t index = 0; index < entries->array.size(); ++index)
    {
        const JsonValue& object = entries->array[index];
        const std::string path =
            "dockEntries[" + std::to_string(index) + "]";
        DockRecord record;
        if (!ReadRequiredString(object, "type", path + ".type",
                record.type, error) ||
            !ReadRequiredString(object, "ref", path + ".ref",
                record.reference, error) ||
            !ReadOptionalInteger(object, "freeOrderSection", path + ".freeOrderSection",
                record.freeOrderSection, error) ||
            !ReadBoolean(object, "keepOnDesktop",
                path + ".keepOnDesktop", record.keepOnDesktop, error) ||
            !ReadInteger(object, "folderSortMode",
                path + ".folderSortMode", record.folderSortMode, error) ||
            !ReadBoolean(object, "folderSortAscending",
                path + ".folderSortAscending",
                record.folderSortAscending, error) ||
            !ReadStringArray(object, "folderItems",
                path + ".folderItems", record.folderItems, error) ||
            !ReadBoolean(object, "showSearchBox", path + ".showSearchBox", record.showSearchBox, error) ||
            !ReadBoolean(object, "showFileCategories", path + ".showFileCategories", record.showFileCategories, error) ||
            !ReadBoolean(object, "dateHeaders", path + ".dateHeaders", record.dateHeaders, error) ||
            !ReadStringArray(object, "categoryTabOrder", path + ".categoryTabOrder", record.categoryTabOrder, error) ||
            !ReadBoolean(object, "listMode",
                path + ".listMode", record.listMode, error) ||
            !ReadInteger(object, "listColumns", path + ".listColumns",
                record.listColumns, error) ||
            !ReadBoolean(object, "fanPopup", path + ".fanPopup",
                record.fanPopup, error) ||
            !ReadBoolean(object, "detailShowModified",
                path + ".detailShowModified",
                record.detailShowModified, error) ||
            !ReadBoolean(object, "detailShowType",
                path + ".detailShowType",
                record.detailShowType, error) ||
            !ReadBoolean(object, "detailShowSize",
                path + ".detailShowSize",
                record.detailShowSize, error) ||
            !ReadOptionalFloat(object, "detailModifiedPosition",
                path + ".detailModifiedPosition",
                record.detailModifiedPosition, error) ||
            !ReadOptionalFloat(object, "detailTypePosition",
                path + ".detailTypePosition",
                record.detailTypePosition, error) ||
            !ReadOptionalFloat(object, "detailSizePosition",
                path + ".detailSizePosition",
                record.detailSizePosition, error))
        {
            return false;
        }
        document.dockEntries.push_back(std::move(record));
    }
    return true;
}

bool DecodeDockLayout(const JsonValue& root, Document& document,
    std::string* error)
{
    const auto* value = root.Find("dockLayout");
    if (!value) return true;
    if (!value->IsObject())
        return Fail(error, "dockLayout", "must be an object");
    DockLayoutSettings decoded;
    int position = static_cast<int>(decoded.position);
    int monitorScope = static_cast<int>(decoded.monitorScope);
    std::optional<float> thickness;
    std::optional<float> edgeDistanceScale;
    std::optional<float> mergedIconScale;
    if (!ReadInteger(*value, "position", "dockLayout.position", position, error) ||
        !ReadInteger(*value, "monitorScope", "dockLayout.monitorScope", monitorScope, error) ||
        !ReadInteger(*value, "frequentItemCount", "dockLayout.frequentItemCount", decoded.frequentItemCount, error) ||
        !ReadOptionalFloat(*value, "thicknessScale", "dockLayout.thicknessScale", thickness, error) ||
        !ReadOptionalFloat(*value, "edgeDistanceScale", "dockLayout.edgeDistanceScale", edgeDistanceScale, error) ||
        !ReadOptionalFloat(*value, "mergedIconScale", "dockLayout.mergedIconScale", mergedIconScale, error) ||
        !ReadBoolean(*value, "edgeAttached", "dockLayout.edgeAttached", decoded.edgeAttached, error) ||
        !ReadBoolean(*value, "edgeCentered", "dockLayout.edgeCentered", decoded.edgeCentered, error) ||
        !ReadBoolean(*value, "singleIsland", "dockLayout.singleIsland", decoded.singleIsland, error) ||
        !ReadBoolean(*value, "showWindowsButton", "dockLayout.showWindowsButton", decoded.showWindowsButton, error) ||
        !ReadBoolean(*value, "showQuickSearchButton", "dockLayout.showQuickSearchButton", decoded.showQuickSearchButton, error) ||
        !ReadBoolean(*value, "showFrequentItems", "dockLayout.showFrequentItems", decoded.showFrequentItems, error) ||
        !ReadBoolean(*value, "keepWhenDesktopHidden", "dockLayout.keepWhenDesktopHidden", decoded.keepWhenDesktopHidden, error) ||
        !ReadBoolean(*value, "allowDesktopContentOverlap", "dockLayout.allowDesktopContentOverlap", decoded.allowDesktopContentOverlap, error) ||
        !ReadBoolean(*value, "showOnlyWhenSummoned", "dockLayout.showOnlyWhenSummoned", decoded.showOnlyWhenSummoned, error) ||
        !ReadBoolean(*value, "lastMonitorUseHomeSize", "dockLayout.lastMonitorUseHomeSize", decoded.lastMonitorUseHomeSize, error) ||
        !ReadInteger(*value, "mergedBarHeight", "dockLayout.mergedBarHeight", decoded.mergedBarHeight, error) ||
        !ReadInteger(*value, "mergedCenterWidthScalePercent", "dockLayout.mergedCenterWidthScalePercent",
            decoded.mergedCenterWidthScalePercent, error) ||
        !ReadBoolean(*value, "reserveScreenSpace", "dockLayout.reserveScreenSpace", decoded.reserveScreenSpace, error))
        return false;
    if (position < 0 || position > 3)
        return Fail(error, "dockLayout.position", "must be between 0 and 3");
    if (monitorScope < 0 || monitorScope > 2)
        return Fail(error, "dockLayout.monitorScope", "must be between 0 and 2");
    if (decoded.frequentItemCount < 1 || decoded.frequentItemCount > 8)
        return Fail(error, "dockLayout.frequentItemCount", "must be between 1 and 8");
    decoded.thicknessScale = thickness.value_or(decoded.thicknessScale);
    decoded.edgeDistanceScale = edgeDistanceScale.value_or(decoded.edgeDistanceScale);
    decoded.mergedIconScale = mergedIconScale.value_or(ClampMergedDockIconScale(decoded.thicknessScale));
    if (decoded.mergedBarHeight < 32 || decoded.mergedBarHeight > 96)
        return Fail(error, "dockLayout.mergedBarHeight", "must be between 32 and 96");
    if (decoded.mergedCenterWidthScalePercent < kMergedCenterMinimumWidthScalePercent ||
        decoded.mergedCenterWidthScalePercent > kMergedCenterMaximumWidthScalePercent)
        return Fail(error, "dockLayout.mergedCenterWidthScalePercent", "is outside the supported range");
    if (decoded.thicknessScale < kDockMinimumScale || decoded.thicknessScale > kDockMaximumScale)
        return Fail(error, "dockLayout.thicknessScale", "is outside the supported range");
    if (decoded.edgeDistanceScale < kDockMinimumEdgeDistanceScale || decoded.edgeDistanceScale > kDockMaximumEdgeDistanceScale)
        return Fail(error, "dockLayout.edgeDistanceScale", "is outside the supported range");
    if (decoded.mergedIconScale < kDockMinimumScale || decoded.mergedIconScale > 1.f)
        return Fail(error, "dockLayout.mergedIconScale", "is outside the supported range");
    decoded.position = static_cast<DockPosition>(position);
    decoded.monitorScope = static_cast<DockMonitorScope>(monitorScope);
    if (value->Find("monitorVisibility"))
    {
        int mask = kDefaultBarMonitorVisibility;
        if (!ReadInteger(*value, "monitorVisibility", "dockLayout.monitorVisibility", mask, error))
            return false;
        if (mask < kDefaultBarMonitorVisibility || mask > kAllBarMonitorRoles)
            return Fail(error, "dockLayout.monitorVisibility", "must be between -1 and 7");
        document.dockMonitorVisibility = mask;
    }
    document.dockLayout = decoded;
    return true;
}

bool DecodeDockContentStorage(const JsonValue& root, dock_content_storage::State& state, std::string* error)
{
    const auto* value = root.Find("dockContentStorage");
    if (!value) return true;
    if (!value->IsObject()) return Fail(error, "dockContentStorage", "must be an object");
    if (!ReadOptionalBoolean(*value, "reconciledEnabled", "dockContentStorage.reconciledEnabled", state.reconciledEnabled, error)) return false;
    if (!value->Find("reconciledEnabled")) state.reconciledEnabled.reset();
    if (!ReadInteger(*value, "completed", "dockContentStorage.completed", state.completed, error) ||
        !ReadInteger(*value, "total", "dockContentStorage.total", state.total, error)) return false;
    if (state.completed < 0 || state.total < state.completed)
    {
        state.completed = 0;
        state.total = 0;
        state.reconciledEnabled.reset();
    }
    if (const auto* homes = value->Find("homes"))
    {
        if (!homes->IsObject()) return Fail(error, "dockContentStorage.homes", "must be an object");
        for (const auto& [key, home] : homes->object)
        {
            if (!home.IsString()) return Fail(error, "dockContentStorage.homes", "entries must be paths");
            state.homes.emplace(key, home.string);
        }
    }
    const auto decodeMove = [&](const JsonValue& move, dock_content_storage::Move& record,
        const std::string& field) {
        if (!move.IsObject()) return Fail(error, field, "must be an object");
        int phase = 0;
        for (const auto& [key, member] : std::initializer_list<std::pair<const char*, std::string*>>{
            {"source", &record.source}, {"target", &record.target}, {"stagingDirectory", &record.stagingDirectory},
            {"home", &record.home}, {"sourceStamp", &record.sourceStamp}, {"targetStamp", &record.targetStamp}})
            if (!ReadString(move, key, field + "." + key, *member, error)) return false;
        if (!ReadBoolean(move, "storing", field + ".storing", record.storing, error) ||
            !ReadInteger(move, "phase", field + ".phase", phase, error)) return false;
        if (phase < 0 || phase > static_cast<int>(dock_content_storage::MovePhase::Committed))
            return Fail(error, field + ".phase", "unsupported phase");
        record.phase = static_cast<dock_content_storage::MovePhase>(phase);
        return true;
    };
    if (const auto* move = value->Find("move"); move &&
        !decodeMove(*move, state.move.emplace(), "dockContentStorage.move")) return false;
    if (const auto* deferred = value->Find("deferredMoves"))
    {
        if (!deferred->IsArray()) return Fail(error, "dockContentStorage.deferredMoves", "must be an array");
        for (const auto& move : deferred->array)
            if (!decodeMove(move, state.deferredMoves.emplace_back(), "dockContentStorage.deferredMoves"))
                return false;
    }
    return true;
}

bool DecodeDocument(const JsonValue& root, Document& document,
    std::string* error)
{
    if (!root.IsObject())
        return Fail(error, "layout root", "must be an object");

    Document decoded;
    const JsonValue* overrides = nullptr;
    if (!ReadObjectArray(root, "iconOverrides", overrides, error)) return false;
    if (overrides) for (const auto& object : overrides->array)
    {
        std::string target, asset;
        if (!ReadRequiredString(object, "target", "iconOverrides.target", target, error) ||
            !ReadRequiredString(object, "asset", "iconOverrides.asset", asset, error)) return false;
        if (!IsIconAssetId(asset) || target.empty())
            return Fail(error, "iconOverrides", "invalid target or asset");
        decoded.iconOverrides.emplace_back(std::move(target), std::move(asset));
    }
    const JsonValue* appearances = nullptr;
    if (!ReadObjectArray(root, "iconBeautifyOverrides", appearances, error)) return false;
    std::set<std::string> appearanceTargets;
    if (appearances) for (const auto& object : appearances->array)
    {
        std::string target, name, themeId;
        IconAppearanceRecord record;
        if (!ReadRequiredString(object, "target", "iconBeautifyOverrides.target", target, error) ||
            !ReadRequiredString(object, "name", "iconBeautifyOverrides.name", name, error) ||
            !ReadRequiredString(object, "themeId", "iconBeautifyOverrides.themeId", themeId, error)) return false;
        std::optional<bool> followGlobalTheme;
        if (!ReadOptionalBoolean(object, "followGlobalTheme", "iconBeautifyOverrides.followGlobalTheme", followGlobalTheme, error)) return false;
        record.followGlobalTheme = followGlobalTheme.value_or(false);
        if (record.followGlobalTheme && !themeId.empty()) return Fail(error, "iconBeautifyOverrides", "inherited theme cannot bind a library theme");
        const auto* style = object.Find("style");
        record.target = icon_appearance::ToWide(target); record.name = icon_appearance::ToWide(name); record.themeId = themeId;
        if (!icon_appearance::ValidTarget(record.target) || !appearanceTargets.insert(target).second ||
            !style || !icon_appearance::DecodeStyle(*style, record.settings))
            return Fail(error, "iconBeautifyOverrides", "invalid or duplicate target/style");
        decoded.iconBeautifyOverrides.push_back(std::move(record));
    }
    const JsonValue* missingIconTargets = nullptr;
    if (!ReadObjectArray(root, "missingIconTargets", missingIconTargets, error)) return false;
    std::set<std::string> missingTargets;
    if (missingIconTargets) for (const auto& object : missingIconTargets->array)
    {
        MissingIconTargetRecord record;
        if (!ReadRequiredString(object, "target", "missingIconTargets.target", record.target, error)) return false;
        const auto* stamp = object.Find("missingSince");
        if (!icon_appearance::ValidTarget(icon_appearance::ToWide(record.target)) ||
            !missingTargets.insert(record.target).second || !stamp || !stamp->IsNumber() ||
            !std::isfinite(stamp->number) || stamp->number <= 0 ||
            stamp->number > 9007199254740991.0 || std::floor(stamp->number) != stamp->number)
            return Fail(error, "missingIconTargets", "invalid or duplicate target/timestamp");
        record.missingSince = static_cast<std::int64_t>(stamp->number);
        decoded.missingIconTargets.push_back(std::move(record));
    }
    std::optional<int> sourceSchemaVersion;
    if (!ReadOptionalInteger(root, "layoutSchemaVersion",
            "layoutSchemaVersion", sourceSchemaVersion, error))
    {
        return false;
    }
    decoded.sourceSchemaVersion = sourceSchemaVersion.value_or(0);
    if (decoded.sourceSchemaVersion != 0 &&
        decoded.sourceSchemaVersion != kCurrentSchemaVersion)
    {
        return Fail(error, "layoutSchemaVersion", "is unsupported");
    }

    if (!ReadOptionalInteger(root, "widgetTitleSchemaVersion",
            "widgetTitleSchemaVersion",
            decoded.widgetTitleSchemaVersion, error) ||
        !ReadOptionalInteger(root, "widgetContentOptionsSchemaVersion",
            "widgetContentOptionsSchemaVersion",
            decoded.widgetContentOptionsSchemaVersion, error) ||
        !ReadOptionalString(root, "firstPageMonitor", "firstPageMonitor",
            decoded.firstPageMonitor, error) ||
        !ReadOptionalString(root, "lastPageMonitor", "lastPageMonitor",
            decoded.lastPageMonitor, error) ||
        !ReadOptionalRootBoolean(root, "dockEnabled",
            decoded.dockEnabled, error) ||
        !DecodeDockLayout(root, decoded, error) ||
        !ReadOptionalFloat(root, "itemFontSizeCu", "itemFontSizeCu",
            decoded.itemFontSizeCu, error) ||
        !ReadOptionalFloat(root, "listItemFontSizeCu", "listItemFontSizeCu",
            decoded.listItemFontSizeCu, error) ||
        !ReadOptionalFloat(root, "fanTitleFontSizeCu", "fanTitleFontSizeCu",
            decoded.fanTitleFontSizeCu, error) ||
        !ReadOptionalFloat(root, "itemFontSize", "itemFontSize",
            decoded.itemFontSize, error) ||
        !ReadOptionalFloat(root, "listItemFontSize", "listItemFontSize",
            decoded.listItemFontSize, error) ||
        !ReadOptionalFloat(root, "itemFontWeight", "itemFontWeight",
            decoded.itemFontWeight, error) ||
        !ReadOptionalInteger(root, "desktopTitleLines", "desktopTitleLines", decoded.desktopTitleLines, error) ||
        !ReadOptionalInteger(root, "largeFolderTitleLines", "largeFolderTitleLines", decoded.largeFolderTitleLines, error) ||
        !ReadOptionalInteger(root, "scrollingTitleLines", "scrollingTitleLines", decoded.scrollingTitleLines, error) ||
        !ReadOptionalRootBoolean(root, "titleEllipsis", decoded.titleEllipsis, error) ||
        !ReadOptionalFloat(root, "iconSpacing", "iconSpacing",
            decoded.iconSpacing, error) ||
        !ReadOptionalFloat(root, "scrollingIconSpacingY", "scrollingIconSpacingY",
            decoded.scrollingIconSpacingY, error) ||
        !ReadOptionalFloat(root, "listRowSpacing", "listRowSpacing",
            decoded.listRowSpacing, error) ||
        !ReadOptionalFloat(root, "componentSpacing", "componentSpacing",
            decoded.componentSpacing, error) ||
        !ReadOptionalFloat(root, "iconSizeScale", "iconSizeScale",
            decoded.iconSizeScale, error) ||
        !ReadOptionalRootBoolean(root, "collectionLargeFolderTitleless",
            decoded.collectionLargeFolderTitleless, error) ||
        !ReadOptionalInteger(root, "shortcutArrowMode", "shortcutArrowMode",
            decoded.shortcutArrowMode, error) ||
        !ReadOptionalRootBoolean(root, "groupComponentBadges",
            decoded.groupComponentBadges, error) ||
        !ReadOptionalRootBoolean(root, "iconBeautifyEnabled",
            decoded.iconBeautifyEnabled, error) ||
        !ReadOptionalRootBoolean(root, "beautifyFileThumbnails",
            decoded.beautifyFileThumbnails, error) ||
        !ReadOptionalRootBoolean(root, "iconShadowFan", decoded.iconShadowFan, error) ||
        !ReadOptionalRootBoolean(root, "iconShadowDock", decoded.iconShadowDock, error) ||
        !ReadOptionalRootBoolean(root, "iconShadowDockThumbnailBadge", decoded.iconShadowDockThumbnailBadge, error) ||
        !ReadOptionalRootBoolean(root, "iconShadowExposedWidget", decoded.iconShadowExposedWidget, error) ||
        !ReadOptionalRootBoolean(root, "iconShadowDesktop", decoded.iconShadowDesktop, error) ||
        !ReadOptionalRootBoolean(root, "iconShadowPopup", decoded.iconShadowPopup, error) ||
        !ReadOptionalRootBoolean(root, "iconShadowQuickNavigation", decoded.iconShadowQuickNavigation, error) ||
        !ReadOptionalRootBoolean(root, "iconShadowSubject", decoded.iconShadowSubject, error) ||
        !ReadOptionalRootBoolean(root, "iconShadowStrengthsAreRelative", decoded.iconShadowStrengthsAreRelative, error) ||
        !ReadOptionalInteger(root, "iconShadowFanStrength", "iconShadowFanStrength",
            decoded.iconShadowFanStrength, error) ||
        !ReadOptionalInteger(root, "iconShadowDockStrength", "iconShadowDockStrength",
            decoded.iconShadowDockStrength, error) ||
        !ReadOptionalInteger(root, "iconShadowDockThumbnailBadgeStrength", "iconShadowDockThumbnailBadgeStrength",
            decoded.iconShadowDockThumbnailBadgeStrength, error) ||
        !ReadOptionalInteger(root, "iconShadowExposedWidgetStrength", "iconShadowExposedWidgetStrength",
            decoded.iconShadowExposedWidgetStrength, error) ||
        !ReadOptionalInteger(root, "iconShadowDesktopStrength", "iconShadowDesktopStrength",
            decoded.iconShadowDesktopStrength, error) ||
        !ReadOptionalInteger(root, "iconShadowPopupStrength", "iconShadowPopupStrength",
            decoded.iconShadowPopupStrength, error) ||
        !ReadOptionalInteger(root, "iconShadowQuickNavigationStrength", "iconShadowQuickNavigationStrength",
            decoded.iconShadowQuickNavigationStrength, error) ||
        !ReadOptionalInteger(root, "iconShadowSubjectStrength", "iconShadowSubjectStrength",
            decoded.iconShadowSubjectStrength, error) ||
        !ReadOptionalBoolean(root, "iconBeautifyGlassEnabled", "iconBeautifyGlassEnabled",
            decoded.iconBeautifyGlassEnabled, error) ||
        !ReadOptionalFloat(root, "iconBeautifyGlassBlurRadius", "iconBeautifyGlassBlurRadius",
            decoded.iconBeautifyGlassBlurRadius, error) ||
        !ReadOptionalBoolean(root, "iconBeautifyEdgeHighlightEnabled", "iconBeautifyEdgeHighlightEnabled",
            decoded.iconBeautifyEdgeHighlightEnabled, error) ||
        !ReadOptionalFloat(root, "iconBeautifyEdgeHighlightWidth", "iconBeautifyEdgeHighlightWidth",
            decoded.iconBeautifyEdgeHighlightWidth, error) ||
        !ReadOptionalFloat(root, "iconBeautifyEdgeHighlightStrength", "iconBeautifyEdgeHighlightStrength",
            decoded.iconBeautifyEdgeHighlightStrength, error) ||
        !ReadOptionalInteger(root, "iconBeautifyPreset", "iconBeautifyPreset",
            decoded.iconBeautifyPreset, error) ||
        !ReadOptionalInteger(root, "iconBeautifyMode", "iconBeautifyMode",
            decoded.iconBeautifyMode, error) ||
        !ReadOptionalFloat(root, "iconBeautifyBgOpacity",
            "iconBeautifyBgOpacity", decoded.iconBeautifyBgOpacity,
            error) ||
        !ReadOptionalRootBoolean(root, "iconBeautifyGradientEnabled",
            decoded.iconBeautifyGradientEnabled, error) ||
        !ReadOptionalInteger(root, "iconBeautifyGradientDirection",
            "iconBeautifyGradientDirection",
            decoded.iconBeautifyGradientDirection, error) ||
        !ReadOptionalFloat(root, "iconBeautifyBgStartR",
            "iconBeautifyBgStartR", decoded.iconBeautifyBgStartR,
            error) ||
        !ReadOptionalFloat(root, "iconBeautifyBgStartG",
            "iconBeautifyBgStartG", decoded.iconBeautifyBgStartG,
            error) ||
        !ReadOptionalFloat(root, "iconBeautifyBgStartB",
            "iconBeautifyBgStartB", decoded.iconBeautifyBgStartB,
            error) ||
        !ReadOptionalFloat(root, "iconBeautifyBgEndR",
            "iconBeautifyBgEndR", decoded.iconBeautifyBgEndR,
            error) ||
        !ReadOptionalFloat(root, "iconBeautifyBgEndG",
            "iconBeautifyBgEndG", decoded.iconBeautifyBgEndG,
            error) ||
        !ReadOptionalFloat(root, "iconBeautifyBgEndB",
            "iconBeautifyBgEndB", decoded.iconBeautifyBgEndB,
            error) ||
        !ReadOptionalInteger(root, "iconBeautifyShape",
            "iconBeautifyShape", decoded.iconBeautifyShape, error) ||
        !ReadOptionalFloat(root, "iconBeautifyContentScale",
            "iconBeautifyContentScale", decoded.iconBeautifyContentScale,
            error) ||
        !ReadOptionalInteger(root, "iconBeautifyFinish",
            "iconBeautifyFinish", decoded.iconBeautifyFinish, error) ||
        !ReadOptionalFloat(root, "iconBeautifyTextureHighlightStrength",
            "iconBeautifyTextureHighlightStrength",
            decoded.iconBeautifyTextureHighlightStrength, error) ||
        !ReadOptionalFloat(root, "iconBeautifyTextureHighlightSize",
            "iconBeautifyTextureHighlightSize",
            decoded.iconBeautifyTextureHighlightSize, error) ||
        !ReadOptionalFloat(root, "iconBeautifyTextureHighlightAngle",
            "iconBeautifyTextureHighlightAngle",
            decoded.iconBeautifyTextureHighlightAngle, error) ||
        !ReadOptionalFloat(root, "iconBeautifyTextureShadeStrength",
            "iconBeautifyTextureShadeStrength",
            decoded.iconBeautifyTextureShadeStrength, error) ||
        !ReadOptionalFloat(root, "iconBeautifyTextureEdgeHighlight",
            "iconBeautifyTextureEdgeHighlight",
            decoded.iconBeautifyTextureEdgeHighlight, error) ||
        !ReadOptionalRootBoolean(root, "iconBeautifyFilterEnabled",
            decoded.iconBeautifyFilterEnabled, error) ||
        !ReadOptionalFloat(root, "iconBeautifyFilterStrength",
            "iconBeautifyFilterStrength", decoded.iconBeautifyFilterStrength,
            error) ||
        !ReadOptionalFloat(root, "iconBeautifyFilterTintR",
            "iconBeautifyFilterTintR", decoded.iconBeautifyFilterTintR,
            error) ||
        !ReadOptionalFloat(root, "iconBeautifyFilterTintG",
            "iconBeautifyFilterTintG", decoded.iconBeautifyFilterTintG,
            error) ||
        !ReadOptionalFloat(root, "iconBeautifyFilterTintB",
            "iconBeautifyFilterTintB", decoded.iconBeautifyFilterTintB,
            error) ||
        !ReadOptionalRootBoolean(root, "iconBeautifyOutlineEnabled",
            decoded.iconBeautifyOutlineEnabled, error) ||
        !ReadOptionalInteger(root, "iconBeautifyOutlineMode",
            "iconBeautifyOutlineMode", decoded.iconBeautifyOutlineMode,
            error) ||
        !ReadOptionalFloat(root, "iconBeautifyOutlineWidth",
            "iconBeautifyOutlineWidth", decoded.iconBeautifyOutlineWidth,
            error) ||
        !ReadOptionalFloat(root, "iconBeautifyOutlineOpacity",
            "iconBeautifyOutlineOpacity", decoded.iconBeautifyOutlineOpacity,
            error) ||
        !ReadOptionalFloat(root, "iconBeautifyOutlineR",
            "iconBeautifyOutlineR", decoded.iconBeautifyOutlineR, error) ||
        !ReadOptionalFloat(root, "iconBeautifyOutlineG",
            "iconBeautifyOutlineG", decoded.iconBeautifyOutlineG, error) ||
        !ReadOptionalFloat(root, "iconBeautifyOutlineB",
            "iconBeautifyOutlineB", decoded.iconBeautifyOutlineB, error) ||
        !ReadOptionalFloat(root, "iconBeautifyShadowStrength",
            "iconBeautifyShadowStrength", decoded.iconBeautifyShadowStrength,
            error) ||
        !DecodePages(root, decoded, error) ||
        !DecodeItems(root, decoded, error) ||
        !DecodeWidgets(root, decoded, error) ||
        !DecodeDockEntries(root, decoded, error) ||
        !DecodeDockContentStorage(root, decoded.dockContentStorage, error) ||
        !ReadStringArray(root, "navTabOrder", "navTabOrder",
            decoded.navTabOrder, error))
    {
        return false;
    }

    if (const auto* light = root.Find("iconBeautifyEdgeLight"))
    {
        EdgeLightSettings value;
        if (!DecodeEdgeLight(*light, value)) return Fail(error, "iconBeautifyEdgeLight", "has invalid edge-light parameters");
        decoded.iconBeautifyEdgeLight = value;
    }
    if (const auto* gradient = root.Find("iconBeautifyBackgroundGradient"))
    {
        PanelGradient value;
        if (!DecodePanelGradient(*gradient, value)) return Fail(error, "iconBeautifyBackgroundGradient", "has invalid gradient parameters");
        decoded.iconBeautifyBackgroundGradient = value;
    }
    if (!ReadOptionalInteger(root, "iconBeautifyBackgroundSource", "iconBeautifyBackgroundSource", decoded.iconBeautifyBackgroundSource, error) ||
        !ReadOptionalInteger(root, "iconBeautifyFilterMode", "iconBeautifyFilterMode", decoded.iconBeautifyFilterMode, error)) return false;
    if ((decoded.iconBeautifyBackgroundSource && (*decoded.iconBeautifyBackgroundSource < 0 || *decoded.iconBeautifyBackgroundSource > 2)) ||
        (decoded.iconBeautifyFilterMode && (*decoded.iconBeautifyFilterMode < 0 || *decoded.iconBeautifyFilterMode > 2)))
        return Fail(error, "iconBeautify", "has an unsupported color source or filter mode");

    // Schema 0 used the same structural fields but had no explicit version.
    // Decoding it into the current in-memory model is its v0 -> v1 migration.
    decoded.schemaVersion = kCurrentSchemaVersion;
    document = std::move(decoded);
    return true;
}

bool ReadAndDecode(const std::filesystem::path& path,
    Document& document, std::string& error)
{
    std::string contents;
    if (!atomic_file::ReadAll(path, contents, &error))
        return false;
    return ParseDocument(contents, document, &error);
}
}

std::filesystem::path BackupPath(const std::filesystem::path& layoutPath)
{
    return atomic_file::RecoveryPath(layoutPath);
}

bool ParseDocument(std::string_view contents, Document& document,
    std::string* error)
{
    if (error) error->clear();
    JsonValue root;
    if (!ParseJson(contents, root, error))
        return false;
    return DecodeDocument(root, document, error);
}

bool ValidateDocument(std::string_view contents, std::string* error)
{
    Document document;
    return ParseDocument(contents, document, error);
}

LoadResult LoadDocument(const std::filesystem::path& layoutPath,
    Document& document)
{
    document = {};
    std::error_code existsError;
    const bool primaryExists =
        std::filesystem::exists(layoutPath, existsError);
    std::string primaryError;
    if (primaryExists &&
        ReadAndDecode(layoutPath, document, primaryError))
    {
        return { LoadStatus::LoadedPrimary, {} };
    }

    const auto backupPath = BackupPath(layoutPath);
    const bool backupExists =
        std::filesystem::exists(backupPath, existsError);
    std::string backupError;
    if (backupExists &&
        ReadAndDecode(backupPath, document, backupError))
    {
        return {
            LoadStatus::RecoveredBackup,
            primaryExists ? primaryError : "primary layout is missing"
        };
    }

    document = {};
    if (!primaryExists && !backupExists)
        return { LoadStatus::Missing, {} };
    std::string error = "layout is invalid";
    if (primaryExists && !primaryError.empty())
        error += ": primary: " + primaryError;
    if (backupExists && !backupError.empty())
        error += "; backup: " + backupError;
    return { LoadStatus::Invalid, std::move(error) };
}

bool SaveDocument(const std::filesystem::path& layoutPath,
    std::string_view contents, std::string* error)
{
    Document replacement;
    if (!ParseDocument(contents, replacement, error))
        return false;

    std::string previous;
    std::string previousError;
    Document previousDocument;
    const bool hasValidPrevious =
        atomic_file::ReadAll(layoutPath, previous, &previousError) &&
        ParseDocument(previous, previousDocument, nullptr);
    return atomic_file::WriteAll(layoutPath, contents,
        hasValidPrevious ? BackupPath(layoutPath) :
            std::filesystem::path{},
        error);
}

bool NeedsGridInitialization(const Document& document) noexcept
{
    return document.pages.empty() && document.items.empty() &&
        document.widgets.empty() && document.dockEntries.empty();
}

std::string SerializeDockContentStorage(const dock_content_storage::State& state)
{
    const auto stringValue = [](const std::string& text) {
        JsonValue value;
        value.type = JsonValue::Type::String;
        value.string = text;
        return value;
    };
    JsonValue root;
    root.type = JsonValue::Type::Object;
    if (state.reconciledEnabled) root.object["reconciledEnabled"] = BooleanValue(*state.reconciledEnabled);
    root.object["completed"] = NumberValue(state.completed);
    root.object["total"] = NumberValue(state.total);
    JsonValue homes;
    homes.type = JsonValue::Type::Object;
    for (const auto& [path, home] : state.homes) homes.object.emplace(path, stringValue(home));
    root.object["homes"] = std::move(homes);
    const auto encodeMove = [&](const dock_content_storage::Move& move) {
        JsonValue record;
        record.type = JsonValue::Type::Object;
        record.object["source"] = stringValue(move.source);
        record.object["target"] = stringValue(move.target);
        record.object["stagingDirectory"] = stringValue(move.stagingDirectory);
        record.object["home"] = stringValue(move.home);
        record.object["sourceStamp"] = stringValue(move.sourceStamp);
        record.object["targetStamp"] = stringValue(move.targetStamp);
        record.object["storing"] = BooleanValue(move.storing);
        record.object["phase"] = NumberValue(static_cast<int>(move.phase));
        return record;
    };
    if (state.move) root.object["move"] = encodeMove(*state.move);
    if (!state.deferredMoves.empty())
    {
        JsonValue deferred;
        deferred.type = JsonValue::Type::Array;
        for (const auto& move : state.deferredMoves) deferred.array.push_back(encodeMove(move));
        root.object["deferredMoves"] = std::move(deferred);
    }
    std::ostringstream output;
    WriteJsonValue(output, root);
    return output.str();
}

std::string SerializeDockLayout(const DockLayoutSettings& settings, int monitorVisibility)
{
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << std::setprecision(std::numeric_limits<float>::max_digits10);
    WriteJsonValue(output, EncodeDockLayout(settings, monitorVisibility));
    return output.str();
}

std::string SerializeMissingItems(const std::vector<MissingItemRecord>& items)
{
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << '[';
    for (size_t index = 0; index < items.size(); ++index)
    {
        if (index) output << ',';
        const auto& item = items[index];
        output << "{\"key\":";
        WriteJsonString(output, item.key);
        output << ",\"index\":" << item.index
               << ",\"missingSince\":" << item.missingSince << '}';
    }
    output << ']';
    return output.str();
}

std::string SerializeMissingIconTargets(const std::vector<MissingIconTargetRecord>& targets)
{
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << '[';
    for (size_t index = 0; index < targets.size(); ++index)
    {
        if (index) output << ',';
        output << "{\"target\":";
        WriteJsonString(output, targets[index].target);
        output << ",\"missingSince\":" << targets[index].missingSince << '}';
    }
    output << ']';
    return output.str();
}

bool BuildClearedDocument(std::string_view contents, std::string& cleared,
    std::string* error)
{
    cleared.clear();
    JsonValue root;
    Document document;
    if (!ParseJson(contents, root, error) || !DecodeDocument(root, document, error))
        return false;
    for (const char* key : {"pages", "items", "widgets", "dockEntries", "navTabOrder",
             "firstPageMonitor", "lastPageMonitor"})
        root.object.erase(key);
    root.object["dockEnabled"] = BooleanValue(kDefaultDockEnabled);
    root.object["dockLayout"] = EncodeDockLayout(DockLayoutSettings{});
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << std::setprecision(std::numeric_limits<double>::max_digits10);
    WriteJsonValue(output, root);
    output << '\n';
    cleared = output.str();
    return ValidateDocument(cleared, error);
}

bool SaveClearedDocument(const std::filesystem::path& layoutPath,
    std::string_view cleared, std::string* error)
{
    Document document;
    if (!ParseDocument(cleared, document, error) ||
        !document.pages.empty() || !document.items.empty() ||
        !document.widgets.empty() || !document.dockEntries.empty() ||
        !document.navTabOrder.empty())
        return Fail(error, "cleared layout", "must not contain placement records");

    return atomic_file::WriteWithRecovery(layoutPath, cleared, error);
}

bool PrepareInitializationExperiment(const std::filesystem::path& originalLayout,
    const std::filesystem::path& experimentDirectory, std::string* error)
{
    std::string original, cleared;
    if (!atomic_file::ReadAll(originalLayout, original, error) ||
        !BuildClearedDocument(original, cleared, error)) return false;
    std::error_code ec;
    if (!std::filesystem::create_directory(experimentDirectory, ec))
        return Fail(error, "initialization experiment", "directory must be new: " + ec.message());
    return SaveClearedDocument(experimentDirectory / L"SnowDesktop.layout.json", cleared, error) &&
        atomic_file::WriteAll(experimentDirectory / L"SnowDesktop.storage.json", "{}\n", {}, error);
}

bool ClearLayoutAndStorage(const std::filesystem::path& layoutPath,
    const std::filesystem::path& storagePath, std::string* error)
{
    std::string previous, cleared, previousRecovery;
    const auto recovery = BackupPath(layoutPath);
    std::error_code filesystemError;
    const bool hadRecovery = std::filesystem::exists(recovery, filesystemError);
    if (filesystemError || !atomic_file::ReadAll(layoutPath, previous, error) ||
        !BuildClearedDocument(previous, cleared, error) ||
        (hadRecovery && !atomic_file::ReadAll(recovery, previousRecovery, error)))
        return false;
    if (!SaveClearedDocument(layoutPath, cleared, error))
        return false;
    if (atomic_file::WriteWithRecovery(storagePath, "{}\n", error))
        return true;

    // A failed atomic storage write leaves its old contents in place. Restore
    // both layout documents before the application reloads or reports failure.
    std::string rollbackError;
    const bool primaryRestored =
        atomic_file::WriteAll(layoutPath, previous, {}, &rollbackError);
    const bool recoveryRestored = hadRecovery
        ? atomic_file::WriteAll(recovery, previousRecovery, {}, &rollbackError)
        : (std::filesystem::remove(recovery, filesystemError), !filesystemError);
    if ((!primaryRestored || !recoveryRestored) && error)
        *error += "; layout rollback failed: " + rollbackError + filesystemError.message();
    return false;
}

bool DeleteBackupPair(const std::filesystem::path& layoutPath,
    const std::filesystem::path& storagePath, std::string* error)
{
    struct File
    {
        HANDLE value = INVALID_HANDLE_VALUE;
        ~File() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    } layout, storage;
    const auto fail = [&](const char* operation, DWORD code) {
        if (error) *error = std::string(operation) + ": Win32 error " + std::to_string(code);
        return false;
    };
    const auto open = [](const std::filesystem::path& path) {
        return CreateFileW(path.c_str(), DELETE | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    };
    layout.value = open(layoutPath);
    if (layout.value == INVALID_HANDLE_VALUE)
        return fail("cannot open layout backup for deletion", GetLastError());
    storage.value = open(storagePath);
    if (storage.value == INVALID_HANDLE_VALUE)
    {
        const DWORD code = GetLastError();
        if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND)
            return fail("cannot open component storage backup for deletion", code);
    }
    // A shared reader that disallows delete is rejected by the two opens above.
    // Keep both handles alive until both dispositions have been accepted.
    FILE_DISPOSITION_INFO disposition{TRUE};
    if (storage.value != INVALID_HANDLE_VALUE &&
        !SetFileInformationByHandle(storage.value, FileDispositionInfo,
            &disposition, sizeof(disposition)))
        return fail("cannot delete component storage backup", GetLastError());
    if (!SetFileInformationByHandle(layout.value, FileDispositionInfo,
            &disposition, sizeof(disposition)))
    {
        const DWORD code = GetLastError();
        disposition.DeleteFile = FALSE;
        if (storage.value != INVALID_HANDLE_VALUE &&
            !SetFileInformationByHandle(storage.value, FileDispositionInfo,
                &disposition, sizeof(disposition)))
            return fail("cannot roll back component storage deletion", GetLastError());
        return fail("cannot delete layout backup", code);
    }
    if (error) error->clear();
    return true;
}
}
