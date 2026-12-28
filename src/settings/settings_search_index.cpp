#include "settings_search_index.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace snowdesktop
{
namespace
{

// Simplified Chinese lexical rules operate on input and index keys only.
// Display text always comes from the localized settings catalog.
namespace zhCN
{
constexpr wchar_t labelOpacity[] = L"不透明度"; // l10n-allow: search alias matching only
constexpr wchar_t labelIcons[] = L"图标"; // l10n-allow: search alias matching only
constexpr wchar_t labelDesktop[] = L"桌面"; // l10n-allow: search alias matching only
constexpr wchar_t labelExposedWidget[] = L"组件外露"; // l10n-allow: search alias matching only
constexpr wchar_t labelSize[] = L"字号"; // l10n-allow: search alias matching only
constexpr wchar_t labelFontSize[] = L"字体大小"; // l10n-allow: search alias matching only
constexpr wchar_t labelVersion[] = L"版本与更新"; // l10n-allow: search alias matching only
constexpr wchar_t labelUpdateTerms[] = L"更新 检查更新 软件更新"; // l10n-allow: search alias matching only
constexpr wchar_t labelMonitorScope[] = L"显示范围"; // l10n-allow: search alias matching only
constexpr wchar_t labelMonitor[] = L"显示器"; // l10n-allow: search alias matching only
constexpr char32_t queryStartup[] = U"开机自启动"; // l10n-allow: query normalization only
constexpr char32_t queryStartupAlias[] = U"开机自启"; // l10n-allow: query normalization only
constexpr char32_t queryTime[] = U"屏幕时间"; // l10n-allow: query normalization only
constexpr char32_t queryTimeAlias[] = U"屏幕使用时间"; // l10n-allow: query normalization only
constexpr char32_t queryTransparency[] = U"透明度"; // l10n-allow: query normalization only
constexpr char32_t queryFontSize[] = U"字体大小"; // l10n-allow: query normalization only
constexpr char32_t querySize[] = U"字号"; // l10n-allow: query normalization only
} // namespace zhCN

char32_t FoldCase(char32_t value) noexcept
{
    if (value >= U'A' && value <= U'Z') return value + 0x20;
    if ((value >= 0x00c0 && value <= 0x00d6) ||
        (value >= 0x00d8 && value <= 0x00de))
        return value + 0x20;

    if (value >= 0x0100 && value <= 0x012f && value % 2 == 0)
        return value + 1;
    if (value >= 0x0132 && value <= 0x0137 && value % 2 == 0)
        return value + 1;
    if (value >= 0x0139 && value <= 0x0148 && value % 2 == 1)
        return value + 1;
    if (value >= 0x014a && value <= 0x0177 && value % 2 == 0)
        return value + 1;
    if (value >= 0x0179 && value <= 0x017e && value % 2 == 1)
        return value + 1;

    if (value >= 0x0391 && value <= 0x03a1) return value + 0x20;
    if (value >= 0x03a3 && value <= 0x03ab) return value + 0x20;
    if (value == 0x03c2) return 0x03c3;
    if (value >= 0x0400 && value <= 0x040f) return value + 0x50;
    if (value >= 0x0410 && value <= 0x042f) return value + 0x20;
    if (value >= 0x0460 && value <= 0x0481 && value % 2 == 0)
        return value + 1;
    if (value >= 0x0531 && value <= 0x0556) return value + 0x30;
    if (value >= 0x1c90 && value <= 0x1cbf) return value - 0x0bc0;
    if (value >= 0xff21 && value <= 0xff3a) return value + 0x20;
    if (value >= 0x10400 && value <= 0x10427) return value + 0x28;

    switch (value)
    {
    case 0x0130: return U'i';
    case 0x0178: return 0x00ff;
    case 0x1e9e: return 0x00df;
    case 0x2126: return 0x03c9;
    case 0x212a: return U'k';
    case 0x212b: return 0x00e5;
    default: return value;
    }
}

bool IsSeparator(char32_t value) noexcept
{
    if (value <= 0x7f)
    {
        return !((value >= U'a' && value <= U'z') ||
            (value >= U'A' && value <= U'Z') ||
            (value >= U'0' && value <= U'9'));
    }

    if (value == 0x0085 || value == 0x00a0 || value == 0x1680 ||
        value == 0x180e || value == 0x3000 || value == 0xfeff)
        return true;
    if ((value >= 0x2000 && value <= 0x206f) ||
        (value >= 0x2e00 && value <= 0x2e7f) ||
        (value >= 0x3001 && value <= 0x303f) ||
        (value >= 0xfe10 && value <= 0xfe1f) ||
        (value >= 0xfe30 && value <= 0xfe4f) ||
        (value >= 0xff01 && value <= 0xff0f) ||
        (value >= 0xff1a && value <= 0xff20) ||
        (value >= 0xff3b && value <= 0xff40) ||
        (value >= 0xff5b && value <= 0xff65))
        return true;
    return false;
}

template <typename Callback>
void ForEachCodePoint(std::wstring_view text, Callback&& callback)
{
    if constexpr (sizeof(wchar_t) == 2)
    {
        for (std::size_t index = 0; index < text.size(); ++index)
        {
            char32_t value = static_cast<char32_t>(text[index]);
            if (value >= 0xd800 && value <= 0xdbff &&
                index + 1 < text.size())
            {
                const char32_t low =
                    static_cast<char32_t>(text[index + 1]);
                if (low >= 0xdc00 && low <= 0xdfff)
                {
                    value = 0x10000 + ((value - 0xd800) << 10) +
                        (low - 0xdc00);
                    ++index;
                }
            }
            callback(value);
        }
    }
    else
    {
        for (wchar_t value : text)
            callback(static_cast<char32_t>(value));
    }
}

std::u32string Normalize(std::wstring_view text)
{
    std::u32string result;
    result.reserve(text.size());
    bool pendingSpace = false;
    ForEachCodePoint(text, [&](char32_t value) {
        value = FoldCase(value);
        if (IsSeparator(value))
        {
            pendingSpace = !result.empty();
            return;
        }
        if (pendingSpace)
        {
            result.push_back(U' ');
            pendingSpace = false;
        }
        result.push_back(value);
    });
    return result;
}

void AppendNormalized(std::u32string& destination,
    std::wstring_view value)
{
    const std::u32string normalized = Normalize(value);
    if (normalized.empty()) return;
    if (!destination.empty()) destination.push_back(U' ');
    destination.append(normalized);
}

std::vector<std::u32string> SplitTerms(const std::u32string& query)
{
    std::vector<std::u32string> terms;
    std::size_t begin = 0;
    while (begin < query.size())
    {
        const std::size_t end = query.find(U' ', begin);
        terms.emplace_back(query.substr(begin,
            end == std::u32string::npos
                ? std::u32string::npos : end - begin));
        if (end == std::u32string::npos) break;
        begin = end + 1;
    }
    return terms;
}

int MatchField(const std::u32string& field,
    const std::u32string& term, int baseScore)
{
    const std::size_t position = field.find(term);
    if (position == std::u32string::npos)
        return (std::numeric_limits<int>::max)();
    if (position == 0) return baseScore;
    if (field[position - 1] == U' ') return baseScore + 2;
    return baseScore + 5;
}

// Match complete aliases before looser terms scattered across a label.
// A space between a product name and a Chinese verb is optional.
bool ContainsPhrase(std::u32string_view field, std::u32string_view phrase)
{
    if (phrase.empty()) return false;
    for (auto pos = field.find(phrase); pos != std::u32string_view::npos;
         pos = field.find(phrase, pos + 1))
    {
        const auto end = pos + phrase.size();
        if ((pos == 0 || field[pos - 1] == U' ') &&
            (end == field.size() || field[end] == U' '))
            return true;
    }
    return false;
}

bool PageMayBeIndexed(SettingsPage page,
    const SettingsSearchIndexInput& input) noexcept
{
    if (page == SettingsPage::Debug)
        return input.debugVisible;
    return true;
}

using EntryIdentity = std::tuple<int, std::wstring, std::string>;

} // namespace

const char* SettingsSearchResult::TypeKey() const noexcept
{
    if (focusId.empty()) return "settings.search.type.page";
    if (focusId.ends_with(".hotkey") || focusId == "general.pageNavigation.previous" ||
        focusId == "general.pageNavigation.next")
        return "app.settings.hotkey";
    if (focusId == "screenTime.clear") return "settings.search.type.action";

    // Only label verified switch targets. Focus IDs may also address a card,
    // picker or section even when the underlying setting is a boolean.
    static constexpr std::string_view switches[] = {
        "screenTime.enabled", "general.autoStart", "general.steamRunningStatus",
        "general.quickNavigation", "general.pageNavigation", "desktop.softwareDesktop",
        "desktop.softwareDesktopHotkey", "desktop.passthrough", "desktop.passthrough.holdAlt",
        "desktop.doubleClickHide", "desktop.showDesktopOnWallpaperClick", "desktop.idleHide",
        "desktop.idleHide.autoRestore", "desktop.idleHide.pauseWithWindows",
        "desktop.groupComponentBadges", "dock.enable", "dock.floatingShortcutMode",
        "dock.showOnlyWhenSummoned",
        "statusBar.enable", "statusBar.showOnlyWhenSummoned", "statusBar.menu",
        "statusBar.quickSearch", "statusBar.taskView", "statusBar.foregroundAppName",
        "statusBar.cpu", "statusBar.gpu", "statusBar.memory", "statusBar.processorPower",
        "statusBar.traffic", "statusBar.diskIo", "statusBar.inputMethod", "statusBar.clock",
        "statusBar.notifications", "statusBar.batteryPercentage", "statusBar.audioControls",
        "statusBar.brightnessControls", "statusBar.wifiControls", "statusBar.bluetoothControls",
        "statusBar.mediaControls", "statusBar.powerControls", "statusBar.clockShowSeconds",
        "statusBar.showDesktop", "statusBar.reserveScreenSpace", "dock.reserveScreenSpace", "dock.blurReservedSpace",
        "dock.showWindowsButton", "dock.startMenuKeepTaskbarHidden", "dock.showQuickSearchButton",
        "dock.showFrequentItems", "dock.summonOnAppMinimize", "taskbar.glass",
        "gameMode.automatic", "gameMode.anyFullscreen", "gameMode.maskDockWidgets",
        "gameMode.maskStatusInformation"
    };
    for (const auto id : switches)
        if (id == focusId) return "settings.search.type.toggle";
    return "settings.search.type.setting";
}

std::wstring SettingsSearchResult::DisplayContext(std::wstring_view localizedType) const
{
    std::wstring text(localizedType);
    if (!context.empty() && context != label)
    {
        if (!text.empty()) text += L" · ";
        text += context;
    }
    return text;
}

SettingsSearchIndex::SettingsSearchIndex(
    const SettingsSearchIndexInput& input)
{
    Rebuild(input);
}

void SettingsSearchIndex::Rebuild(
    const SettingsSearchIndexInput& input)
{
    std::vector<Entry> rebuilt;
    rebuilt.reserve(input.staticSettings.size());
    std::set<EntryIdentity> identities;
    std::size_t ordinal = 0;
    std::set<SettingsPage> pages;
    std::map<std::wstring_view, std::size_t> descriptions;
    for (const auto& item : input.staticSettings)
        if (!item.description.empty())
            ++descriptions[item.description];

    for (const auto& descriptor : input.staticSettings)
    {
        if (!descriptor.visible || descriptor.focusId.empty() ||
            descriptor.page == SettingsPage::WidgetSettings || descriptor.label.empty() ||
            !PageMayBeIndexed(descriptor.page, input))
            continue;

        const SettingsRoute route = SettingsRoute::ForPage(
            descriptor.page, descriptor.focusId);
        if (!route.IsValid()) continue;
        const EntryIdentity identity{
            static_cast<int>(descriptor.page), {}, descriptor.focusId };
        if (!identities.insert(identity).second) continue;

        // One route for the page itself. Its breadcrumb can qualify a
        // multi-word query without making every control on the page a hit.
        if (!descriptor.context.empty() && pages.insert(route.page).second)
        {
            Entry page;
            page.result.route = SettingsRoute::ForPage(route.page);
            const auto separator = descriptor.context.rfind(L" \u203a ");
            page.result.label = separator == std::wstring::npos
                ? descriptor.context : descriptor.context.substr(separator + 3);
            if (separator != std::wstring::npos)
                page.result.context = descriptor.context.substr(0, separator);
            page.normalizedLabel = Normalize(page.result.label);
            page.normalizedContext = Normalize(page.result.context);
            if (page.result.route.IsValid() && !page.normalizedLabel.empty())
            {
                page.ordinal = ordinal++;
                rebuilt.push_back(std::move(page));
            }
        }

        Entry entry;
        entry.result.kind = SettingsSearchEntryKind::StaticSetting;
        entry.result.route = route;
        entry.result.focusId = descriptor.focusId;
        entry.result.label = descriptor.label;
        entry.result.description = descriptor.description;
        entry.result.context = descriptor.context;
        entry.normalizedLabel = Normalize(descriptor.label);
        if (!descriptor.description.empty() && descriptions.at(descriptor.description) == 1)
            entry.normalizedDescription = Normalize(descriptor.description);
        // Search synonyms only. Keep the original localized label for display.
        auto alias = descriptor.label;
        if (const auto pos = alias.find(zhCN::labelOpacity); pos != std::wstring::npos)
        {
            alias.erase(pos, 1);
            AppendNormalized(entry.normalizedKeywords, alias);
            if (alias.starts_with(zhCN::labelIcons))
                AppendNormalized(entry.normalizedKeywords, zhCN::labelDesktop + alias);
            if (alias.starts_with(zhCN::labelExposedWidget))
                AppendNormalized(entry.normalizedKeywords, alias.erase(2, 2));
        }
        if (const auto pos = alias.find(zhCN::labelSize); pos != std::wstring::npos)
        {
            alias.replace(pos, 2, zhCN::labelFontSize);
            AppendNormalized(entry.normalizedKeywords, alias);
        }
        AppendNormalized(entry.normalizedContext, descriptor.context);
        for (const auto& keyword : descriptor.keywords)
            AppendNormalized(entry.normalizedKeywords, keyword);
        if (descriptor.focusId == "about.version" && descriptor.label == zhCN::labelVersion)
            AppendNormalized(entry.normalizedKeywords, zhCN::labelUpdateTerms);
        if (descriptor.focusId.ends_with(".monitor") && descriptor.label == zhCN::labelMonitorScope)
            AppendNormalized(entry.normalizedKeywords, zhCN::labelMonitor);
        entry.ordinal = ordinal++;
        rebuilt.push_back(std::move(entry));
    }

    languageTag_ = input.languageTag;
    entries_.swap(rebuilt);
}

std::vector<SettingsSearchResult> SettingsSearchIndex::Search(
    std::wstring_view query, std::size_t maximumResults) const
{
    auto normalizedQuery = Normalize(query);
    if (normalizedQuery == zhCN::queryStartup) normalizedQuery = zhCN::queryStartupAlias;
    if (normalizedQuery == zhCN::queryTime) normalizedQuery = zhCN::queryTimeAlias;
    auto compactQuery = normalizedQuery;
    std::erase(compactQuery, U' ');
    if (normalizedQuery.empty() || maximumResults == 0) return {};
    const std::vector<std::u32string> terms =
        SplitTerms(normalizedQuery);

    struct Match
    {
        const Entry* entry = nullptr;
        int score = 0;
    };
    std::vector<Match> matches;
    matches.reserve(entries_.size());
    enum class Tier { Direct, PartialAlias, Description };
    Tier bestTier = Tier::Description;
    const bool pageQuery = std::any_of(entries_.begin(), entries_.end(),
        [&](const Entry& entry) {
            return entry.result.focusId.empty() && entry.normalizedLabel == normalizedQuery;
        });

    for (const Entry& entry : entries_)
    {
        int score = 0;
        bool matched = true;
        bool primary = false;
        Tier tier = Tier::Direct;
        const bool exactAlias = !pageQuery && normalizedQuery.size() > 1 &&
            (ContainsPhrase(entry.normalizedKeywords, normalizedQuery) ||
             (terms.size() > 1 && ContainsPhrase(entry.normalizedKeywords, compactQuery)));
        for (const std::u32string& term : terms)
        {
            int termScore = MatchField(entry.normalizedLabel, term, 0);
            if (!pageQuery && normalizedQuery.size() > 1)
                termScore = (std::min)(termScore, MatchField(entry.normalizedKeywords, term, 10));
            if (termScore < 20)
            {
                primary = true;
                // A fragment of a long task alias is useful as a fallback,
                // but should not pollute direct name matches.
                if (termScore >= 10 && terms.size() == 1 && !exactAlias &&
                    term.find(zhCN::queryTransparency) == std::u32string::npos &&
                    term.find(zhCN::queryFontSize) == std::u32string::npos)
                    tier = Tier::PartialAlias;
            }
            else if (terms.size() > 1 && MatchField(entry.normalizedContext, term, 0) < 10)
                termScore = 20;
            else if (normalizedQuery.size() > 1)
            {
                termScore = MatchField(entry.normalizedDescription, term, 30);
                tier = Tier::Description;
            }
            if (termScore == (std::numeric_limits<int>::max)())
            {
                matched = false;
                break;
            }
            score += termScore;
        }
        if (!matched || (!primary && tier != Tier::Description) || tier > bestTier)
            continue;
        if (tier < bestTier)
        {
            matches.clear();
            bestTier = tier;
        }

        if (entry.normalizedLabel == normalizedQuery)
            score -= entry.result.focusId.empty() ? 150 : 100;
        else if (exactAlias)
            score = -60;
        else if (entry.normalizedLabel.starts_with(normalizedQuery))
            score -= 40;
        if (entry.result.focusId.empty() && score >= 0)
            score -= 8;
        if (normalizedQuery == zhCN::queryFontSize || normalizedQuery == zhCN::querySize)
        {
            if (entry.result.focusId == "desktop.itemFontSize" ||
                entry.result.focusId == "desktop.listFontSize" ||
                entry.result.focusId == "desktop.fanTitleFontSize")
                score -= 20;
        }
        if (entry.result.route.page == SettingsPage::DiagnosticLogs ||
            entry.result.route.page == SettingsPage::Debug)
            score += 110;
        matches.push_back({ &entry, score });
    }

    std::stable_sort(matches.begin(), matches.end(),
        [](const Match& left, const Match& right) {
            if (left.score != right.score)
                return left.score < right.score;
            return left.entry->ordinal < right.entry->ordinal;
        });

    const std::size_t count = (std::min)(
        maximumResults, matches.size());
    std::vector<SettingsSearchResult> results;
    results.reserve(count);
    // A page and its primary section can share the localized title. Keep
    // the page when both match, but preserve section-only alias searches.
    std::set<std::pair<SettingsPage, std::u32string_view>> pageTitles;
    for (const auto& match : matches)
        if (match.entry->result.focusId.empty())
            pageTitles.emplace(match.entry->result.route.page, match.entry->normalizedLabel);
    for (const auto& match : matches)
    {
        const auto& result = match.entry->result;
        if (!result.focusId.empty() &&
            pageTitles.contains({ result.route.page, match.entry->normalizedLabel }) &&
            std::string_view(result.TypeKey()) == "settings.search.type.setting")
            continue;
        results.push_back(result);
        if (results.size() == count) break;
    }
    return results;
}

} // namespace snowdesktop
