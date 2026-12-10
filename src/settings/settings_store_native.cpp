#include "general_settings.h"
#include "navigation/navigation_settings.h"
#include "theme/personalization.h"
#include "category_settings.h"
#include "settings_store.h"
#include "settings_values.h"
#include "dock/dock_settings.h"
#include "personalization_initialization.h"
#include "profile_initialization.h"

#include "common/l10n.h"
#include "theme/theme_library_settings.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <utility>

namespace snowdesktop
{
namespace
{
class NativeSettingsStore final : public SettingsStore
{
public:
    SettingsActionResult Load(SettingsValues& values) override
    {
        SettingsActionResult result = SettingsActionResult::Success();
        const auto recordLoadFailure = [&result](
            SettingsDomain domain,
            const wchar_t* message) {
            result.status = SettingsActionStatus::Failed;
            result.failedDomains |= domain;
            if (!result.message.empty()) result.message += L"\n";
            result.message += message;
        };
        const auto fileExists = [&recordLoadFailure](
            const std::wstring& path,
            SettingsDomain domain) {
            std::error_code error;
            const bool exists = std::filesystem::exists(path, error);
            if (error)
            {
                recordLoadFailure(
                    domain,
                    L"Failed to inspect a settings file.");
            }
            return exists;
        };

        bool categorizedTabHeightLoaded = false;
        bool contextMenuStyleMigrated = false;
        const std::wstring personalizationPath = GetPersonalizationPath();
        const bool newProfile = IsNewSettingsProfile(personalizationPath);
        const bool personalizationExists = fileExists(
            personalizationPath, SettingsDomain::Personalization);
        const bool personalizationLoaded = LoadInitialPersonalization(
            personalizationPath.c_str(),
            values.personalization,
            &categorizedTabHeightLoaded,
            &contextMenuStyleMigrated);
        if (personalizationExists && !personalizationLoaded)
        {
            recordLoadFailure(
                SettingsDomain::Personalization,
                L"Failed to read personalization settings.");
        }

        const std::wstring dockPath = GetDockSettingsPath();
        if (!LoadDockSettings(dockPath.c_str(), values.dock))
        {
            if (fileExists(dockPath, SettingsDomain::Dock))
            {
                recordLoadFailure(
                    SettingsDomain::Dock,
                    L"Failed to read Dock settings.");
            }
            else if (newProfile)
            {
                // Save before the appearance migration or desktop startup creates profile files.
                auto initialDock = values.dock;
                initialDock.startMenuKeepTaskbarHidden = true;
                initialDock.startMenuKeepTaskbarHiddenOnWinKey = true;
                if (::SaveDockSettings(dockPath.c_str(), initialDock))
                    values.dock = std::move(initialDock);
                else
                    recordLoadFailure(SettingsDomain::Dock, L"Failed to save initial Dock settings.");
            }
        }
        NormalizeDockSettings(values.dock);

        const std::wstring navigationPath = GetNavigationSettingsPath();
        if (!LoadNavigationSettings(
                navigationPath.c_str(), values.navigation) &&
            fileExists(navigationPath, SettingsDomain::Navigation))
        {
            recordLoadFailure(
                SettingsDomain::Navigation,
                L"Failed to read navigation settings.");
        }

        const std::wstring generalPath = GetGeneralSettingsPath();
        if (!LoadGeneralSettings(generalPath.c_str(), values.general))
        {
            if (fileExists(generalPath, SettingsDomain::General))
                recordLoadFailure(SettingsDomain::General, L"Failed to read general settings.");
            else if (newProfile && !HasSettingsDomain(result.failedDomains, SettingsDomain::General))
            {
                auto initialGeneral = values.general;
                initialGeneral.contextMenuSubmenuEffect = animation::DefaultSubmenuEffectForCurrentWindows();
                if (::SaveGeneralSettings(generalPath.c_str(), initialGeneral))
                    values.general = std::move(initialGeneral);
                else
                    recordLoadFailure(SettingsDomain::General, L"Failed to save initial general settings.");
            }
        }

        if (!HasSettingsDomain(result.failedDomains, SettingsDomain::Personalization) &&
            !HasSettingsDomain(result.failedDomains, SettingsDomain::General) &&
            !HasSettingsDomain(result.failedDomains, SettingsDomain::Navigation))
        {
            // Correct residues from older theme switches in the authoritative
            // snapshot, without overwriting files during a read or losing a
            // custom/legacy profile after a recoverable load error.
            themes::RestoreBuiltinQuickPanel(values.navigation, values.general, values.personalization);
        }

        const std::wstring categoryPath = GetCategorySettingsPath();
        if (!LoadCategorySettings(categoryPath.c_str(), values.category) &&
            fileExists(categoryPath, SettingsDomain::Category))
        {
            recordLoadFailure(
                SettingsDomain::Category,
                L"Failed to read category settings.");
        }

        if (std::strcmp(values.general.language, "system") != 0 &&
            !Locale::Instance().HasLanguage(values.general.language))
        {
            std::strncpy(
                values.general.language,
                "system",
                sizeof(values.general.language) - 1);
            values.general.language[sizeof(values.general.language) - 1] = '\0';
        }

        const bool migrateCategorizedTabHeight =
            (!personalizationExists || personalizationLoaded) && !categorizedTabHeightLoaded;
        if (migrateCategorizedTabHeight)
        {
            // Before 1.0.1.0 this value lived in category settings as a font
            // size. Preserve the existing one-time migration while moving the
            // state owner out of SettingsWindow.
            values.personalization.categorizedTabHeight = std::clamp(
                values.category.tabFontSize * 34.0f / 15.0f,
                24.0f,
                48.0f);
        }
        if ((migrateCategorizedTabHeight || (personalizationLoaded && contextMenuStyleMigrated)) &&
            !::SavePersonalization(personalizationPath.c_str(), values.personalization))
            recordLoadFailure(SettingsDomain::Personalization, L"Failed to save personalization settings.");

        // Even on a per-file read error, defaults provide a usable snapshot.
        // The failed domain remains visible so WinUI can show an InfoBar, and
        // no damaged file is overwritten merely because loading failed.
        result.completedDomains = SettingsDomain::NativeStored;
        return result;
    }

    SettingsActionResult SavePersonalization(
        const PersonalizationSettings& settings) override
    {
        if (::SavePersonalization(
                GetPersonalizationPath().c_str(), settings))
        {
            return SettingsActionResult::Success(
                SettingsDomain::Personalization);
        }
        return SettingsActionResult::Failure(
            L"Failed to save personalization settings.",
            SettingsDomain::Personalization);
    }

    SettingsActionResult SaveDock(
        const DockSettings& settings) override
    {
        if (::SaveDockSettings(GetDockSettingsPath().c_str(), settings))
            return SettingsActionResult::Success(SettingsDomain::Dock);
        return SettingsActionResult::Failure(
            L"Failed to save Dock settings.", SettingsDomain::Dock);
    }

    SettingsActionResult SaveNavigation(
        const NavigationSettings& settings) override
    {
        if (::SaveNavigationSettings(
                GetNavigationSettingsPath().c_str(), settings))
        {
            return SettingsActionResult::Success(
                SettingsDomain::Navigation);
        }
        return SettingsActionResult::Failure(
            L"Failed to save navigation settings.",
            SettingsDomain::Navigation);
    }

    SettingsActionResult SaveGeneral(
        const GeneralSettings& settings) override
    {
        if (::SaveGeneralSettings(GetGeneralSettingsPath().c_str(), settings))
            return SettingsActionResult::Success(SettingsDomain::General);
        return SettingsActionResult::Failure(
            L"Failed to save general settings.", SettingsDomain::General);
    }

    SettingsActionResult SaveCategory(
        const CategorySettings& settings) override
    {
        if (::SaveCategorySettings(
                GetCategorySettingsPath().c_str(), settings))
        {
            return SettingsActionResult::Success(
                SettingsDomain::Category);
        }
        return SettingsActionResult::Failure(
            L"Failed to save category settings.",
            SettingsDomain::Category);
    }
};
} // namespace

std::shared_ptr<SettingsStore> CreateNativeSettingsStore()
{
    return std::make_shared<NativeSettingsStore>();
}
} // namespace snowdesktop
