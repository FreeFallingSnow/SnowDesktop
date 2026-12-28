#include "data/atomic_file.h"
#include <sstream>
/**
 * @file category_settings.cpp
 * @brief 桌面文件分类设置持久化与规则匹配
 */

#include "category_settings.h"
#include "layout/category_collection_rules.h"
#include "data/data_paths.h"
#include "common/l10n.h"
#include "common/utils.h"

#include <windows.h>
#include <shlwapi.h>

#include <algorithm>
#include <cwctype>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace
{
    struct LegacyRuleDescriptor
    {
        const wchar_t* id;
        const char* labelKey;
        const char* jsonField;
        const wchar_t* extensions;
    };

    const LegacyRuleDescriptor* LegacyRules(size_t& count)
    {
        static const LegacyRuleDescriptor rules[] = {
            { L"folders", L10N_KEY("widget.categories.folder"), "folders", L".TYPE:FOLDER .LNK:FOLDER" },
            { L"videos", L10N_KEY("widget.categories.default_video"), "videos", L".MP4 .MOV .AVI .MKV .WMV .WEBM .M4V" },
            { L"images", L10N_KEY("widget.categories.default_image"), "images", L".PNG .JPG .JPEG .GIF .BMP .WEBP .HEIC .SVG" },
            { L"documents", L10N_KEY("widget.categories.default_document"), "documents", L".TXT .MD .DOC .DOCX .PDF .XLS .XLSX .PPT .PPTX .CSV" },
            { L"archives", L10N_KEY("widget.categories.default_archive"), "archives", L".ZIP .RAR .7Z .TAR .GZ .BZ2 .XZ" },
            { L"audio", L10N_KEY("widget.categories.default_audio"), "audio", L".MP3 .WAV .FLAC .AAC .M4A .OGG" },
            { L"programs", L10N_KEY("widget.categories.default_program"), "programs", L".EXE .MSI .BAT .CMD .LNK:APP .URL:STEAM .URL:EPIC" },
        };
        count = sizeof(rules) / sizeof(rules[0]);
        return rules;
    }

    std::wstring Utf8ToWideLocal(const std::string& u)
    {
        if (u.empty()) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, u.c_str(), static_cast<int>(u.size()), nullptr, 0);
        std::wstring r(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, u.c_str(), static_cast<int>(u.size()), r.data(), n);
        return r;
    }

    std::wstring UpperWide(std::wstring value)
    {
        for (wchar_t& ch : value)
            ch = static_cast<wchar_t>(std::towupper(ch));
        return value;
    }

    bool ReadDoubleField(const std::string& text, const char* field, double& out)
    {
        std::string marker = "\"" + std::string(field) + "\"";
        size_t p = text.find(marker);
        if (p == std::string::npos) return false;
        p = text.find(':', p);
        if (p == std::string::npos) return false;
        p = text.find_first_not_of(" \t\r\n", p + 1);
        if (p == std::string::npos) return false;
        try { out = std::stod(text.substr(p)); return true; }
        catch (...) { return false; }
    }

    bool ReadStringField(const std::string& text, const char* field, std::string& out)
    {
        std::string marker = "\"" + std::string(field) + "\"";
        size_t p = text.find(marker);
        if (p == std::string::npos) return false;
        p = text.find(':', p);
        if (p == std::string::npos) return false;
        p = text.find_first_not_of(" \t\r\n", p + 1);
        if (p == std::string::npos || text[p] != '"') return false;
        ++p;

        std::string value;
        for (; p < text.size(); ++p)
        {
            char ch = text[p];
            if (ch == '"')
            {
                out = value;
                return true;
            }
            if (ch == '\\' && p + 1 < text.size())
            {
                char esc = text[++p];
                switch (esc)
                {
                case '"': value.push_back('"'); break;
                case '\\': value.push_back('\\'); break;
                case '/': value.push_back('/'); break;
                case 'b': value.push_back('\b'); break;
                case 'f': value.push_back('\f'); break;
                case 'n': value.push_back('\n'); break;
                case 'r': value.push_back('\r'); break;
                case 't': value.push_back('\t'); break;
                default: value.push_back(esc); break;
                }
            }
            else
            {
                value.push_back(ch);
            }
        }
        return false;
    }

    bool IsExtensionDelimiter(wchar_t ch)
    {
        return std::iswspace(ch) || ch == L',' || ch == L';' ||
            ch == L'，' || ch == L'；' || ch == L'|' || ch == L'/';
    }

    bool FindJsonArray(const std::string& text, const char* field, size_t& begin, size_t& end)
    {
        std::string marker = "\"" + std::string(field) + "\"";
        size_t p = text.find(marker);
        if (p == std::string::npos) return false;
        p = text.find(':', p);
        if (p == std::string::npos) return false;
        p = text.find('[', p);
        if (p == std::string::npos) return false;

        bool inString = false;
        bool escape = false;
        int depth = 0;
        for (size_t i = p; i < text.size(); ++i)
        {
            char ch = text[i];
            if (escape)
            {
                escape = false;
                continue;
            }
            if (ch == '\\' && inString)
            {
                escape = true;
                continue;
            }
            if (ch == '"')
            {
                inString = !inString;
                continue;
            }
            if (inString) continue;
            if (ch == '[')
            {
                if (depth == 0) begin = i + 1;
                ++depth;
            }
            else if (ch == ']')
            {
                --depth;
                if (depth == 0)
                {
                    end = i;
                    return true;
                }
            }
        }
        return false;
    }

    std::vector<std::string> JsonObjectsInArray(const std::string& text, size_t begin, size_t end)
    {
        std::vector<std::string> result;
        bool inString = false;
        bool escape = false;
        int depth = 0;
        size_t objectBegin = std::string::npos;

        for (size_t i = begin; i < end; ++i)
        {
            char ch = text[i];
            if (escape)
            {
                escape = false;
                continue;
            }
            if (ch == '\\' && inString)
            {
                escape = true;
                continue;
            }
            if (ch == '"')
            {
                inString = !inString;
                continue;
            }
            if (inString) continue;

            if (ch == '{')
            {
                if (depth == 0) objectBegin = i;
                ++depth;
            }
            else if (ch == '}')
            {
                --depth;
                if (depth == 0 && objectBegin != std::string::npos)
                {
                    result.push_back(text.substr(objectBegin, i - objectBegin + 1));
                    objectBegin = std::string::npos;
                }
            }
        }
        return result;
    }

    std::wstring MakeRuleId(size_t index)
    {
        return L"category-" + std::to_wstring(index + 1);
    }

    const LegacyRuleDescriptor* FindBuiltinRule(const std::wstring& id)
    {
        size_t count = 0;
        const LegacyRuleDescriptor* rules = LegacyRules(count);
        for (size_t index = 0; index < count; ++index)
            if (id == rules[index].id)
                return &rules[index];
        return nullptr;
    }

    void NormalizeRules(CategorySettings& settings)
    {
        std::vector<CategoryRule> normalized;
        std::unordered_set<std::wstring> seenIds;
        normalized.reserve(settings.rules.size());

        for (size_t i = 0; i < settings.rules.size(); ++i)
        {
            CategoryRule rule = settings.rules[i];
            if (rule.id == L"programs") rule.customLabel.clear();
            if (rule.id.empty() || rule.id == L"all" || rule.id == L"others")
                rule.id = MakeRuleId(i);
            if (rule.customLabel.empty() && !FindBuiltinRule(rule.id))
                rule.customLabel = _LW("widget.categories.unnamed");

            rule.extensions = NormalizeCategoryExtensionText(rule.extensions);

            std::wstring baseId = rule.id;
            int suffix = 2;
            while (!seenIds.insert(rule.id).second)
                rule.id = baseId + L"-" + std::to_wstring(suffix++);

            normalized.push_back(std::move(rule));
        }

        settings.rules = std::move(normalized);
        if (!seenIds.contains(L"folders"))
            settings.rules.insert(settings.rules.begin(), {L"folders", L"", FindBuiltinRule(L"folders")->extensions});
        if (!seenIds.contains(L"programs"))
            settings.rules.push_back({L"programs", L"", FindBuiltinRule(L"programs")->extensions});
        size_t builtinCount = 0;
        const auto* builtins = LegacyRules(builtinCount);
        for (size_t index = 0; index < builtinCount; ++index)
        {
            const auto& builtin = builtins[index];
            if (builtin.id == std::wstring_view(L"folders") || builtin.id == std::wstring_view(L"programs") ||
                seenIds.contains(builtin.id)) continue;
            // A formerly deleted built-in returns disabled; keep the user's
            // matching behavior while making its fixed row available again.
            settings.rules.push_back({builtin.id, L"", builtin.extensions, false});
        }
        settings.tabFontSize = std::clamp(settings.tabFontSize, 10.0f, 22.0f);
    }

    bool LoadRulesArray(const std::string& text, std::vector<CategoryRule>& rules)
    {
        size_t begin = 0;
        size_t end = 0;
        if (!FindJsonArray(text, "rules", begin, end))
            return false;

        std::vector<std::string> objects = JsonObjectsInArray(text, begin, end);
        rules.clear();
        for (const std::string& objectText : objects)
        {
            std::string idUtf8;
            std::string customLabelUtf8;
            std::string legacyLabelUtf8;
            std::string extensionsUtf8;
            ReadStringField(objectText, "id", idUtf8);
            const bool hasCustomLabel =
                ReadStringField(objectText, "customLabel", customLabelUtf8);
            const bool hasLegacyLabel =
                ReadStringField(objectText, "label", legacyLabelUtf8);
            ReadStringField(objectText, "extensions", extensionsUtf8);

            CategoryRule rule;
            rule.id = Utf8ToWideLocal(idUtf8);
            if (hasCustomLabel)
            {
                rule.customLabel = Utf8ToWideLocal(customLabelUtf8);
            }
            else if (hasLegacyLabel)
            {
                const std::wstring legacyLabel = Utf8ToWideLocal(legacyLabelUtf8);
                const LegacyRuleDescriptor* builtin = FindBuiltinRule(rule.id);
                if (!builtin ||
                    !Locale::Instance().IsTranslationValue(
                        builtin->labelKey, legacyLabel))
                {
                    rule.customLabel = legacyLabel;
                }
            }
            rule.extensions = NormalizeCategoryExtensionText(Utf8ToWideLocal(extensionsUtf8));
            const auto enabled = objectText.find("\"enabled\"");
            if (enabled != std::string::npos)
            {
                const auto colon = objectText.find(':', enabled);
                const auto value = colon == std::string::npos ? colon : objectText.find_first_not_of(" \t\r\n", colon + 1);
                rule.enabled = value == std::string::npos || objectText.compare(value, 5, "false") != 0;
            }
            if (!rule.id.empty() || !rule.customLabel.empty())
                rules.push_back(std::move(rule));
        }
        return true;
    }
}

void NormalizeCategorySettings(CategorySettings& settings)
{
    NormalizeRules(settings);
}

bool IsBuiltinCategoryRuleId(const std::wstring& categoryId)
{
    return FindBuiltinRule(categoryId) != nullptr;
}

bool IsCategoryRuleEnabled(const CategorySettings& settings, const std::wstring& categoryId)
{
    const auto found = std::find_if(settings.rules.begin(), settings.rules.end(),
        [&](const CategoryRule& rule) { return rule.id == categoryId; });
    return found != settings.rules.end() && found->enabled;
}

CategorySettings CategorySettings::Defaults()
{
    CategorySettings s;
    size_t count = 0;
    const LegacyRuleDescriptor* defaults = LegacyRules(count);
    s.rules.reserve(count);
    for (size_t i = 0; i < count; ++i)
    {
        CategoryRule rule;
        rule.id = defaults[i].id;
        rule.extensions = defaults[i].extensions;
        s.rules.push_back(std::move(rule));
    }
    return s;
}

std::wstring GetCategorySettingsPath()
{
    return GetDataFilePath(L"SnowDesktop.categories.json");
}

std::vector<std::wstring> ParseCategoryExtensionList(const std::wstring& text)
{
    std::vector<std::wstring> result;
    std::unordered_set<std::wstring> seen;
    std::wstring token;

    auto flushToken = [&]() {
        if (token.empty()) return;
        token = snowdesktop::category_collection_rules::NormalizeExtensionToken(std::move(token));
        if (token.size() > 1 && seen.insert(token).second)
            result.push_back(token);
        token.clear();
    };

    for (wchar_t ch : text)
    {
        if (IsExtensionDelimiter(ch))
            flushToken();
        else
            token.push_back(ch);
    }
    flushToken();
    return result;
}

std::wstring NormalizeCategoryExtensionText(const std::wstring& text)
{
    std::vector<std::wstring> extensions = ParseCategoryExtensionList(text);
    std::wstring result;
    for (size_t i = 0; i < extensions.size(); ++i)
    {
        if (i > 0) result.push_back(L' ');
        result += extensions[i];
    }
    return result;
}

bool LoadCategorySettings(const wchar_t* path, CategorySettings& settings)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::ostringstream ss;
    ss << file.rdbuf();
    std::string text = ss.str();
    if (text.empty()) return false;

    settings.collectProgramsEnabled = false;
    const auto enabledField = text.find("\"collectProgramsEnabled\"");
    if (enabledField != std::string::npos)
    {
        const auto colon = text.find(':', enabledField);
        const auto value = colon == std::string::npos ? colon :
            text.find_first_not_of(" \t\r\n", colon + 1);
        settings.collectProgramsEnabled = value != std::string::npos &&
            text.compare(value, 4, "true") == 0;
    }

    double number = 0;
    if (ReadDoubleField(text, "tabFontSize", number))
        settings.tabFontSize = std::clamp(static_cast<float>(number), 10.0f, 22.0f);

    std::vector<CategoryRule> loadedRules;
    if (LoadRulesArray(text, loadedRules))
    {
        settings.rules = std::move(loadedRules);
    }
    else
    {
        CategorySettings migrated = CategorySettings::Defaults();
        size_t count = 0;
        const LegacyRuleDescriptor* defaults = LegacyRules(count);
        for (size_t i = 0; i < count; ++i)
        {
            std::string value;
            if (!ReadStringField(text, defaults[i].jsonField, value))
                continue;
            auto it = std::find_if(migrated.rules.begin(), migrated.rules.end(),
                [&](const CategoryRule& rule) { return rule.id == defaults[i].id; });
            if (it != migrated.rules.end())
                it->extensions = NormalizeCategoryExtensionText(Utf8ToWideLocal(value));
        }
        migrated.tabFontSize = settings.tabFontSize;
        migrated.collectProgramsEnabled = settings.collectProgramsEnabled;
        settings = std::move(migrated);
    }

    NormalizeCategorySettings(settings);
    double syntaxVersion = 0;
    ReadDoubleField(text, "ruleSyntaxVersion", syntaxVersion);
    if (syntaxVersion < 2)
    {
        for (auto& rule : settings.rules)
        {
            if (rule.id != L"programs") continue;
            const auto tokens = snowdesktop::category_collection_rules::MergeLegacyProgramShortcutRules(
                ParseCategoryExtensionList(rule.extensions));
            rule.extensions.clear();
            for (const auto& token : tokens)
            {
                if (!rule.extensions.empty()) rule.extensions += L' ';
                rule.extensions += token;
            }
        }
    }
    if (syntaxVersion < 3)
        for (auto& rule : settings.rules)
            if (rule.id == L"programs" && rule.extensions == L".EXE .MSI .BAT .CMD .LNK:APP .URL:STEAM")
                rule.extensions += L" .URL:EPIC";
    // Before v4, directories implicitly belonged to the folders rule.
    if (syntaxVersion < 4)
    {
        for (auto& rule : settings.rules)
        {
            if (rule.id != L"folders") continue;
            const auto tokens = ParseCategoryExtensionList(rule.extensions);
            if (std::find(tokens.begin(), tokens.end(), L".TYPE:FOLDER") == tokens.end())
                rule.extensions = NormalizeCategoryExtensionText(L".TYPE:FOLDER " + rule.extensions);
        }
    }
    return true;
}

bool SaveCategorySettings(const wchar_t* path, const CategorySettings& settings)
{
    CategorySettings normalized = settings;
    NormalizeCategorySettings(normalized);

    std::ostringstream file;

    file << "{\n";
    file << "  \"ruleSyntaxVersion\": 4,\n";
    file << "  \"tabFontSize\": " << normalized.tabFontSize << ",\n";
    file << "  \"collectProgramsEnabled\": " <<
        (normalized.collectProgramsEnabled ? "true" : "false") << ",\n";
    file << "  \"rules\": [\n";
    for (size_t i = 0; i < normalized.rules.size(); ++i)
    {
        const CategoryRule& rule = normalized.rules[i];
        file << "    { \"id\": \"" << JsonEscapeUtf8(rule.id)
             << "\", \"customLabel\": \"" << JsonEscapeUtf8(rule.customLabel)
              << "\", \"extensions\": \"" << JsonEscapeUtf8(rule.extensions)
              << "\", \"enabled\": " << (rule.enabled ? "true" : "false") << " }";
        if (i + 1 < normalized.rules.size())
            file << ",";
        file << "\n";
    }
    file << "  ]\n";
    file << "}\n";
    return snowdesktop::atomic_file::WriteAll(path, file.str());
}

std::vector<std::wstring> GetCategoryOrder(const CategorySettings& settings)
{
    std::vector<std::wstring> order;
    order.reserve(settings.rules.size() + 3);
    order.push_back(L"all");
    for (const CategoryRule& rule : settings.rules)
        if (!rule.id.empty() && rule.enabled)
            order.push_back(rule.id);
    order.push_back(L"others");
    return order;
}

std::wstring GetCategoryLabel(const CategorySettings& settings, const std::wstring& categoryId)
{
    if (categoryId == L"all") return _LW("widget.categories.all");
    if (categoryId == L"others") return _LW("widget.categories.other");
    auto found = std::find_if(settings.rules.begin(), settings.rules.end(),
        [&](const CategoryRule& rule) { return rule.id == categoryId; });
    if (found == settings.rules.end())
        return _LW("widget.categories.other");
    if (!found->customLabel.empty())
        return found->customLabel;
    if (const LegacyRuleDescriptor* builtin = FindBuiltinRule(found->id))
        return _LW(builtin->labelKey);
    return _LW("widget.categories.unnamed");
}

std::wstring CategoryIdForDirectory(const CategorySettings& settings, std::wstring* snapshotId)
{
    if (snapshotId && !snapshotId->empty()) return *snapshotId;
    auto id = CategoryIdForExtension(settings, L".TYPE:FOLDER");
    if (id.empty()) id = L"others";
    if (snapshotId) *snapshotId = id;
    return id;
}

std::wstring CategoryIdForExtension(const CategorySettings& settings, const std::wstring& extensionUpper)
{
    return CategoryIdForItemType(settings, extensionUpper, {});
}

std::wstring CategoryIdForItemType(const CategorySettings& settings, const std::wstring& extensionUpper,
    const snowdesktop::category_collection_rules::ShortcutTarget& target)
{
    const std::wstring ext = UpperWide(extensionUpper);
    if (ext.empty()) return L"";

    for (const CategoryRule& rule : settings.rules)
    {
        if (!rule.enabled) continue;
        const std::vector<std::wstring> extensions = ParseCategoryExtensionList(rule.extensions);
        if (std::any_of(extensions.begin(), extensions.end(), [&](const std::wstring& ruleText) {
                return snowdesktop::category_collection_rules::MatchesExtensionRule(ruleText, ext, target);
            }))
            return rule.id;
    }
    return L"";
}

std::vector<std::wstring> GetProgramCategoryExtensions(const CategorySettings& settings)
{
    const auto rule = std::find_if(settings.rules.begin(), settings.rules.end(),
        [](const CategoryRule& value) { return value.id == L"programs"; });
    return rule == settings.rules.end() || !rule->enabled ? std::vector<std::wstring>{} :
        ParseCategoryExtensionList(rule->extensions);
}
