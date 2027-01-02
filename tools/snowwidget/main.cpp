#include "widget/packages/widget_package_manager.h"
#include "platform/application_version.h"
#include "platform/process_image.h"
#include "widget/packages/widget_package_publisher.h"
#include "widget/packages/widget_package_validation.h"
#include "widget/authoring/widget_author_lint.h"
#include "widget/authoring/widget_author_permissions.h"
#include "widget/authoring/widget_author_test.h"
#include "widget/authoring/widget_preview_grid.h"
#include "widget/api/widget_api_contract_json.h"
#include "widget/api/widget_api_registry.h"
#include "widget/api/widget_panel_options.h"
#include "widget/api/widget_system_contract_json.h"
#include "widget/api/widget_view_contract_json.h"
#include "gpu_diagnostics.h"
#include "commands.h"
#include "docs.h"
#include "common/json_value.h"
#include "common/l10n.h"
#include "diagnostics/performance_capture.h"

#include <windows.h>

#include <algorithm>
#include <cerrno>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace
{
void PrintUsage()
{
    std::cout << "SnowDesktop widget package tool\n"
                 "  snowwidget --help\n"
                 "  snowwidget --version\n"
                 "  snowwidget capabilities\n";
    for (const auto& command : snowdesktop::authoring::commands)
    {
        std::cout << "  snowwidget " << command.name;
        if (!command.arguments.empty()) std::cout << ' ' << command.arguments;
        std::cout << '\n';
    }
}

std::string WideToUtf8(const std::wstring& value)
{
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(),
        static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}

std::string JsonEscape(std::string_view value)
{
    static constexpr char hex[] = "0123456789abcdef";
    std::string output;
    output.push_back('"');
    for (const unsigned char character : value)
    {
        switch (character)
        {
        case '"': output += "\\\""; break;
        case '\\': output += "\\\\"; break;
        case '\b': output += "\\b"; break;
        case '\f': output += "\\f"; break;
        case '\n': output += "\\n"; break;
        case '\r': output += "\\r"; break;
        case '\t': output += "\\t"; break;
        default:
            if (character < 0x20)
            {
                output += "\\u00";
                output.push_back(hex[character >> 4]);
                output.push_back(hex[character & 0x0f]);
            }
            else output.push_back(static_cast<char>(character));
            break;
        }
    }
    output.push_back('"');
    return output;
}

void WriteStringArray(std::ostream& output,
    const std::vector<std::string>& values)
{
    output << '[';
    for (std::size_t index = 0; index < values.size(); ++index)
    {
        if (index) output << ',';
        output << JsonEscape(values[index]);
    }
    output << ']';
}

std::filesystem::path CurrentExecutablePath()
{
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;)
    {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
            static_cast<DWORD>(buffer.size()));
        if (length == 0) return {};
        if (length < buffer.size() - 1)
            return std::filesystem::path(
                std::wstring(buffer.data(), length));
        if (buffer.size() >= 32768) return {};
        buffer.resize(std::min<std::size_t>(buffer.size() * 2, 32768));
    }
}

std::optional<std::filesystem::path> ToolOwnedDirectory(
    std::wstring_view name)
{
    const auto executable = CurrentExecutablePath();
    if (executable.empty()) return std::nullopt;
    const auto directory = executable.parent_path() / L"data" /
        L"snowwidget" / std::wstring(name);
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) return std::nullopt;
    const DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return std::nullopt;
    return directory;
}

std::optional<std::filesystem::path> CreateOwnedTransactionDirectory(
    std::wstring_view area, std::wstring_view prefix)
{
    const auto root = ToolOwnedDirectory(area);
    if (!root) return std::nullopt;
    for (unsigned int attempt = 0; attempt < 100; ++attempt)
    {
        const auto candidate = *root /
            (std::wstring(prefix) + L"-" +
                std::to_wstring(GetCurrentProcessId()) + L"-" +
                std::to_wstring(GetTickCount64()) + L"-" +
                std::to_wstring(attempt));
        std::error_code error;
        if (std::filesystem::create_directory(candidate, error))
            return candidate;
        if (error && error != std::errc::file_exists)
            return std::nullopt;
    }
    return std::nullopt;
}

std::optional<std::filesystem::path> FindPreviewHost(
    const std::filesystem::path& explicitHost)
{
    std::error_code error;
    const auto accept = [&](const std::filesystem::path& candidate)
        -> std::optional<std::filesystem::path> {
        if (candidate.empty() ||
            !std::filesystem::is_regular_file(candidate, error))
        {
            error.clear();
            return std::nullopt;
        }
        return std::filesystem::weakly_canonical(candidate, error);
    };
    if (!explicitHost.empty()) return accept(explicitHost);

    wchar_t environmentHost[32768]{};
    const DWORD environmentLength = GetEnvironmentVariableW(
        L"SNOWDESKTOP_HOST", environmentHost,
        static_cast<DWORD>(std::size(environmentHost)));
    if (environmentLength > 0 && environmentLength < std::size(environmentHost))
        if (auto host = accept(environmentHost)) return host;

    const auto executable = CurrentExecutablePath();
    if (!executable.empty())
    {
        const auto bin = executable.parent_path();
        if (auto host = accept(bin / L"SnowDesktop.exe")) return host;
        auto bundledRoot = bin;
        for (int level = 0; level < 3 && bundledRoot.has_parent_path(); ++level)
            bundledRoot = bundledRoot.parent_path();
        if (auto host = accept(bundledRoot / L"SnowDesktop.exe")) return host;
    }

    wchar_t searched[32768]{};
    const DWORD searchedLength = SearchPathW(nullptr, L"SnowDesktop.exe",
        nullptr, static_cast<DWORD>(std::size(searched)), searched, nullptr);
    if (searchedLength > 0 && searchedLength < std::size(searched))
        return accept(searched);
    return std::nullopt;
}

std::wstring QuoteWindowsArgument(std::wstring_view argument)
{
    if (!argument.empty() &&
        argument.find_first_of(L" \t\n\v\"") == std::wstring_view::npos)
        return std::wstring(argument);
    std::wstring result = L"\"";
    std::size_t slashes = 0;
    for (const wchar_t character : argument)
    {
        if (character == L'\\')
        {
            ++slashes;
            continue;
        }
        if (character == L'\"')
        {
            result.append(slashes * 2 + 1, L'\\');
            result.push_back(L'\"');
            slashes = 0;
            continue;
        }
        result.append(slashes, L'\\');
        slashes = 0;
        result.push_back(character);
    }
    result.append(slashes * 2, L'\\');
    result.push_back(L'\"');
    return result;
}

bool ParseInteger(std::wstring_view text, int minimum,
    int maximum, int& output)
{
    if (text.empty()) return false;
    const std::wstring owned(text);
    wchar_t* end = nullptr;
    errno = 0;
    const long value = std::wcstol(owned.c_str(), &end, 10);
    if (errno != 0 || !end || *end != L'\0' ||
        value < minimum || value > maximum)
        return false;
    output = static_cast<int>(value);
    return true;
}

std::optional<std::filesystem::path> CreateResultPath()
{
    const auto directory = ToolOwnedDirectory(L"preview-results");
    if (!directory) return std::nullopt;
    for (unsigned int attempt = 0; attempt < 100; ++attempt)
    {
        const auto candidate = *directory /
            (L"result-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                std::to_wstring(GetTickCount64()) + L"-" +
                std::to_wstring(attempt) + L".json");
        HANDLE file = CreateFileW(candidate.c_str(), GENERIC_WRITE, 0,
            nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE)
        {
            CloseHandle(file);
            return candidate;
        }
        const DWORD createError = GetLastError();
        if (createError != ERROR_FILE_EXISTS &&
            createError != ERROR_ALREADY_EXISTS)
            return std::nullopt;
    }
    return std::nullopt;
}

std::string ReadUtf8File(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    return std::string(std::istreambuf_iterator<char>(input), {});
}

int ReportHostLocales(const std::filesystem::path& explicitHost)
{
    auto requestedHost = explicitHost;
    const auto cli = CurrentExecutablePath();
    if (requestedHost.empty() && !cli.empty())
    {
        const auto bindingPath = cli.parent_path().parent_path() / L"connection.json";
        JsonValue binding;
        if (ParseJson(ReadUtf8File(bindingPath), binding))
        {
            const auto* executable = binding.Find("executablePath");
            if (executable && executable->IsString())
            {
                const auto path = std::filesystem::path(std::u8string(
                    executable->string.begin(), executable->string.end()));
                if (path.is_absolute()) requestedHost = path;
            }
        }
    }
    const auto host = FindPreviewHost(requestedHost);
    if (!host)
    {
        std::cerr << "{\"ok\":false,\"error\":\"SnowDesktop.exe was not found; pass --host\"}\n";
        return 1;
    }

    auto& locale = Locale::Instance();
    locale.Init((host->parent_path() / L"lang").c_str());
    std::vector<std::string> codes;
    for (const auto& language : locale.GetAvailableLanguages())
        codes.push_back(language.code);
    if (codes.empty())
    {
        std::cerr << "{\"ok\":false,\"error\":\"No readable language catalogs were found beside the selected host\"}\n";
        return 1;
    }
    std::cout << "{\"ok\":true,\"locales\":";
    WriteStringArray(std::cout, codes);
    std::cout << "}\n";
    return 0;
}

struct InstallCheckOptions
{
    std::filesystem::path host;
    std::filesystem::path previousPackage;
};

bool ParseInstallCheckOptions(int argc, wchar_t** argv, int start,
    InstallCheckOptions& options)
{
    for (int index = start; index + 1 < argc; index += 2)
    {
        const std::wstring_view option(argv[index]);
        if (!argv[index + 1][0]) return false;
        if (option == L"--host" && options.host.empty())
            options.host = argv[index + 1];
        else if (option == L"--previous-package" && options.previousPackage.empty())
            options.previousPackage = argv[index + 1];
        else
            return false;
    }
    return (argc - start) % 2 == 0;
}

int VerifyArchiveInstall(const std::filesystem::path& archive,
    const InstallCheckOptions& options, bool printSuccess)
{
    const auto fail = [](std::string_view error) {
        std::cerr << "{\"ok\":false,\"stage\":\"host\",\"error\":"
            << JsonEscape(error) << "}\n";
        return 2;
    };
    auto host = FindPreviewHost(options.host);
    if (host) *host = snowdesktop::process_image::ForExternalHost(*host, snowdesktop::process_image::WidgetInstall);
    if (!host) return fail("SnowDesktop.exe not found; pass --host or set SNOWDESKTOP_HOST");
    const auto resultPath = CreateResultPath();
    if (!resultPath) return fail("cannot reserve installation check result path");
    struct ResultFile
    {
        const std::filesystem::path& path;
        ~ResultFile()
        {
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }
    } resultFile{*resultPath};
    std::wstring command = QuoteWindowsArgument(host->wstring()) +
        L" --widget-author-preview --install-check " +
        QuoteWindowsArgument(std::filesystem::absolute(archive).wstring()) + L" " +
        QuoteWindowsArgument(resultPath->wstring());
    if (!options.previousPackage.empty())
        command += L" " + QuoteWindowsArgument(
            std::filesystem::absolute(options.previousPackage).wstring());

    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(host->c_str(), command.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
        return fail("cannot launch SnowDesktop installation check");
    CloseHandle(process.hThread);
    const auto waited = WaitForSingleObject(process.hProcess, 60000);
    DWORD code = 2;
    if (waited == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &code);
    else
    {
        TerminateProcess(process.hProcess, ERROR_TIMEOUT);
        WaitForSingleObject(process.hProcess, 5000);
    }
    CloseHandle(process.hProcess);
    if (waited != WAIT_OBJECT_0) return fail("SnowDesktop installation check timed out or could not be observed");

    const auto json = ReadUtf8File(*resultPath);
    JsonValue response;
    std::string parseError;
    const bool parsed = ParseJson(json, response, &parseError);
    const auto* ok = parsed ? response.Find("ok") : nullptr;
    if (!ok || !ok->IsBoolean() || ok->boolean != (code == 0) || code > 2)
        return fail("SnowDesktop did not return an installation check result; use the host bundled with this snowwidget version");
    if (code != 0) std::cerr << json;
    else if (printSuccess) std::cout << json;
    return static_cast<int>(code);
}

int ExportAndVerifyPackage(const snowdesktop::widget::WidgetPackageManager& manager,
    const std::filesystem::path& source, const std::filesystem::path& destination,
    const InstallCheckOptions& options, snowdesktop::widget::PackageArtifact& artifact)
{
    const auto uuid = snowdesktop::widget::WidgetPackageManager::GenerateUuid();
    if (uuid.empty())
    {
        std::cerr << "cannot reserve a staging name for the archive\n";
        return 2;
    }
    const auto staged = destination.parent_path() / (".snowwidget-" + uuid + ".snowwidget");
    struct TemporaryArchive
    {
        const std::filesystem::path& path;
        ~TemporaryArchive()
        {
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }
    } temporary{staged};
    snowdesktop::widget::ValidationReport report;
    std::string error;
    if (!manager.ExportDirectory(source, staged, artifact, report, error))
    {
        std::cerr << report.ToJson() << '\n' << error << '\n';
        return 1;
    }
    int result = VerifyArchiveInstall(staged, {options.host, {}}, false);
    if (result == 0 && !options.previousPackage.empty())
        result = VerifyArchiveInstall(staged, options, false);
    if (result != 0) return result;
    if (snowdesktop::widget::WidgetPackageManager::Sha256File(staged) != artifact.sha256)
    {
        std::cerr << "the checked archive changed before export\n";
        return 2;
    }
    if (MoveFileExW(staged.c_str(), destination.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        artifact.localPath = destination;
        return 0;
    }
    std::cerr << "cannot publish the verified archive\n";
    return 2;
}

int RunPreviewHost(const std::filesystem::path& host,
    const std::filesystem::path& source,
    const std::filesystem::path& output,
    int columns, int rows, int dpi,
    std::wstring_view locale,
    std::wstring_view theme,
    std::wstring_view appearance,
    std::wstring_view dataState,
    const std::filesystem::path& backgroundImage,
    int canvasSize, int padding, std::wstring_view cellRatio, bool merged, bool compareBars, bool panelOnly, const std::wstring& dockLayout,
    bool contentOnly, std::wstring_view surface, const std::wstring& floatingId,
    std::optional<int> cornerRadius, int barThickness, bool customTime, std::optional<int> elapsedMs,
    const std::vector<std::wstring>& storage, bool profiling = false,
    const std::vector<std::string>& profileModules = {}, unsigned inputSampleEvery = 1)
{
    const auto resultPath = CreateResultPath();
    if (!resultPath)
    {
        std::cerr << "{\"ok\":false,\"stage\":\"host.result\","
            "\"error\":\"cannot create the preview result file\"}\n";
        return 1;
    }
    std::wstring commandLine = QuoteWindowsArgument(host.wstring());
    const auto append = [&](std::wstring_view value) {
        commandLine.push_back(L' ');
        commandLine += QuoteWindowsArgument(value);
    };
    append(L"--widget-author-preview");
    append(source.wstring());
    append(output.wstring());
    append(std::to_wstring(columns));
    append(std::to_wstring(rows));
    append(std::to_wstring(dpi));
    append(resultPath->wstring());
    append(locale);
    append(theme);
    append(appearance);
    append(dataState);
    append(backgroundImage.wstring());
    if (canvasSize > 0)
        append(L"@preview.canvasSize=" + std::to_wstring(canvasSize));
    if (padding > 0)
        append(L"@preview.padding=" + std::to_wstring(padding));
    if (!cellRatio.empty())
        append(L"@preview.cellRatio=" + std::wstring(cellRatio));
    if (merged) append(L"@preview.merged=1");
    if (compareBars) append(L"@preview.compareBars=1");
    if (panelOnly) append(L"@preview.panelOnly=1");
    if (!dockLayout.empty()) append(L"@preview.dockLayout=" + dockLayout);
    if (contentOnly) append(L"@preview.contentOnly=1");
    if (surface != L"desktop")
    {
        std::wstring argument = L"@preview.surface=";
        argument += surface;
        append(argument);
    }
    if (!floatingId.empty()) append(L"@preview.floatingId=" + floatingId);
    if (cornerRadius) append(L"@preview.cornerRadius=" + std::to_wstring(*cornerRadius));
    if (barThickness > 0)
        append(L"@preview.barThickness=" + std::to_wstring(barThickness));
    for (const auto& pair : storage) append(pair);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> mutableCommand(
        commandLine.begin(), commandLine.end());
    mutableCommand.push_back(L'\0');
    HANDLE profileJob = nullptr;
    if (profiling)
    {
        profileJob = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!profileJob || !SetInformationJobObject(profileJob, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        {
            if (profileJob) CloseHandle(profileJob);
            std::cerr << "{\"ok\":false,\"stage\":\"performance.launch\",\"error\":\"cannot create profiling lifetime job\"}\n";
            return 1;
        }
    }
    BOOL launched = CreateProcessW(host.c_str(),
        mutableCommand.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW | (profiling ? CREATE_SUSPENDED : 0), nullptr, nullptr, &startup, &process);
    if (launched && profiling && (!AssignProcessToJobObject(profileJob, process.hProcess) || ResumeThread(process.hThread) == static_cast<DWORD>(-1)))
    {
        TerminateProcess(process.hProcess, ERROR_PROCESS_ABORTED); WaitForSingleObject(process.hProcess, 5000);
        CloseHandle(process.hThread); CloseHandle(process.hProcess); launched = FALSE;
    }
    if (!launched)
    {
        if (profileJob) CloseHandle(profileJob);
        std::error_code removeError;
        std::filesystem::remove(*resultPath, removeError);
        std::cerr << "{\"ok\":false,\"stage\":\"host.launch\","
            "\"error\":\"cannot launch SnowDesktop preview host (Windows error "
            << GetLastError() << ")\"}\n";
        return 1;
    }
    CloseHandle(process.hThread);
    const DWORD wait = WaitForSingleObject(process.hProcess, profiling ? 300000 : 120000);
    if (wait == WAIT_TIMEOUT)
    {
        TerminateProcess(process.hProcess, ERROR_TIMEOUT);
        WaitForSingleObject(process.hProcess, 5000);
    }
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hProcess);
    if (profileJob) CloseHandle(profileJob);
    const std::string json = ReadUtf8File(*resultPath);
    std::error_code removeError;
    std::filesystem::remove(*resultPath, removeError);
    if ((surface != L"desktop" || customTime || elapsedMs || !cellRatio.empty() ||
        (padding > 0 && !canvasSize)) && exitCode == 0)
    {
        JsonValue value;
        std::string error;
        const bool parsed = ParseJson(json, value, &error);
        const auto* variants = parsed ? value.Find("variants") : nullptr;
        const auto* actualMerged = parsed ? value.Find("merged") : nullptr;
        const auto* actualLayout = parsed ? value.Find("dockLayout") : nullptr;
        const bool framedDock = surface.starts_with(L"dock-") && !panelOnly && !canvasSize && !contentOnly;
        const auto expectedCount = framedDock && dockLayout.empty() ? 4u : 2u;
        const auto* actualPadding = parsed ? value.Find("padding") : nullptr;
        const auto* panelLayout = parsed ? value.Find("panelLayout") : nullptr;
        const auto* opener = parsed ? value.Find("opener") : nullptr;
        const bool barPanel = surface == L"status-panel" || surface == L"dock-panel" || surface == L"dock-panel-vertical";
        const bool popup = barPanel ||
            surface == L"panel" || surface == L"dialog" || surface == L"popover";
        if ((!cellRatio.empty() && (!variants || !variants->IsArray() ||
                variants->array.size() != (cellRatio == L"compare" ? 3u : 1u))) ||
            (compareBars && (!variants || !variants->IsArray() || variants->array.size() != expectedCount)) ||
            (framedDock && (!actualLayout || !actualLayout->IsString() ||
                actualLayout->string != (dockLayout.empty() ? "multi-island" : WideToUtf8(dockLayout)))) ||
            (popup && (!panelLayout || !panelLayout->IsObject())) ||
            (barPanel && !panelOnly && !contentOnly && !canvasSize && (!opener || !opener->IsObject())) ||
            (merged && (!actualMerged || !actualMerged->IsBoolean() || !actualMerged->boolean)) ||
            (padding > 0 && !canvasSize && (!actualPadding || !actualPadding->IsNumber() ||
                actualPadding->number != padding)))
        {
            std::cerr << "{\"ok\":false,\"stage\":\"preview.layoutCapability\","
                "\"error\":\"host did not confirm the requested preview layout; use the matching SnowDesktop.exe\"}\n";
            return 1;
        }
        const auto* actualSurface = parsed ? value.Find("surface") : nullptr;
        const auto* actualId = parsed ? value.Find("floatingId") : nullptr;
        const auto* requestedRadius = parsed ? value.Find("requestedCornerRadius") : nullptr;
        if (cornerRadius && (!requestedRadius || !requestedRadius->IsNumber() ||
            requestedRadius->number != *cornerRadius))
        {
            std::cerr << "{\"ok\":false,\"stage\":\"preview.surfaceCapability\","
                "\"error\":\"host did not confirm the requested corner radius\"}\n";
            return 1;
        }
        const auto* actualThickness = parsed ? value.Find("barThickness") : nullptr;
        const auto* actualTime = parsed ? value.Find("timeMs") : nullptr;
        const auto* actualElapsed = parsed ? value.Find("elapsedMs") : nullptr;
        if (elapsedMs && (!actualElapsed || !actualElapsed->IsNumber() || actualElapsed->number != *elapsedMs))
        {
            std::cerr << "{\"ok\":false,\"stage\":\"preview.timeCapability\","
                "\"error\":\"host did not confirm the requested elapsed time\"}\n";
            return 1;
        }
        if ((!floatingId.empty() && (!actualId || !actualId->IsString() ||
                actualId->string != WideToUtf8(floatingId))) ||
            (surface != L"desktop" && (!actualSurface || !actualSurface->IsString() ||
                actualSurface->string != WideToUtf8(std::wstring(surface)))) ||
            (barThickness > 0 && (!actualThickness || !actualThickness->IsNumber() ||
                actualThickness->number != barThickness)))
        {
            std::cerr << "{\"ok\":false,\"stage\":\"preview.surfaceCapability\","
                "\"error\":\"host did not confirm the requested preview surface or thickness\"}\n";
            return 1;
        }
        if (customTime && (!actualTime || !actualTime->IsNumber()))
        {
            std::cerr << "{\"ok\":false,\"stage\":\"preview.timeCapability\","
                "\"error\":\"host did not confirm the requested preview time\"}\n";
            return 1;
        }
    }
    if (profiling && exitCode == 0)
    {
        JsonValue value; std::string error;
        const auto* performance = ParseJson(json, value, &error) ? value.Find("performance") : nullptr;
        const auto* report = performance && performance->IsObject() ? performance->Find("report") : nullptr;
        if (!report || !report->IsString() || report->string.empty())
        {
            std::cerr << "{\"ok\":false,\"stage\":\"performance.capability\",\"error\":\"host did not provide a performance report; use a host advertising performanceProfile\"}\n";
            return 1;
        }
        const auto* actualModules = performance->Find("moduleFilter");
        const auto* actualSampling = performance->Find("inputSampleEvery");
        bool modulesMatch = profileModules.empty();
        if (!profileModules.empty() && actualModules && actualModules->IsArray() && actualModules->array.size() == profileModules.size())
        {
            modulesMatch = true;
            for (std::size_t index = 0; index < profileModules.size(); ++index)
                modulesMatch = modulesMatch && actualModules->array[index].IsString() && actualModules->array[index].string == profileModules[index];
        }
        if (!modulesMatch || (inputSampleEvery != 1 && (!actualSampling || !actualSampling->IsNumber() || actualSampling->number != inputSampleEvery)))
        {
            std::cerr << "{\"ok\":false,\"stage\":\"performance.filterCapability\",\"error\":\"host did not confirm the requested module filter or input sampling\"}\n";
            return 1;
        }
    }
    if (!json.empty())
        std::cout << json << (json.back() == '\n' ? "" : "\n");
    else
        std::cerr << "{\"ok\":false,\"stage\":\"host.result\","
            "\"error\":\"preview host exited without a result\","
            "\"exitCode\":" << exitCode << "}\n";
    return wait == WAIT_OBJECT_0 && exitCode == 0 && !json.empty()
        ? 0 : 1;
}

int RunNativePreviewHost(const std::filesystem::path& host,
    std::wstring_view component,
    const std::filesystem::path& outputDirectory,
    int dpi, std::wstring_view locale, std::wstring_view appearance,
    const std::filesystem::path& backgroundImage,
    int canvasWidth, int canvasHeight, int padding, bool transparent,
    bool contentOnly, std::wstring_view iconPreset, bool iconOnly)
{
    const auto resultPath = CreateResultPath();
    if (!resultPath)
    {
        std::cerr << "{\"ok\":false,\"stage\":\"host.result\","
            "\"error\":\"cannot create the native preview result file\"}\n";
        return 1;
    }
    std::wstring commandLine = QuoteWindowsArgument(host.wstring());
    const auto append = [&](std::wstring_view value) {
        commandLine.push_back(L' ');
        commandLine += QuoteWindowsArgument(value);
    };
    append(L"--native-component-preview");
    append(component);
    append(outputDirectory.wstring());
    append(std::to_wstring(dpi));
    append(locale);
    append(appearance);
    append(backgroundImage.wstring());
    append(std::to_wstring(canvasWidth));
    append(std::to_wstring(canvasHeight));
    append(std::to_wstring(padding));
    append(transparent ? L"1" : L"0");
    append(contentOnly ? L"1" : L"0");
    append(resultPath->wstring());
    if (iconPreset != L"none" || iconOnly)
    {
        append(L""); // Optional theme package/id remain absent.
        append(L"");
        append(iconPreset);
        append(iconOnly ? L"1" : L"0");
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> mutableCommand(
        commandLine.begin(), commandLine.end());
    mutableCommand.push_back(L'\0');
    const BOOL launched = CreateProcessW(host.c_str(),
        mutableCommand.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    if (!launched)
    {
        std::error_code removeError;
        std::filesystem::remove(*resultPath, removeError);
        std::cerr << "{\"ok\":false,\"stage\":\"host.launch\","
            "\"error\":\"cannot launch SnowDesktop native preview host "
            "(Windows error " << GetLastError() << ")\"}\n";
        return 1;
    }
    CloseHandle(process.hThread);
    const DWORD wait = WaitForSingleObject(process.hProcess, 120000);
    if (wait == WAIT_TIMEOUT)
    {
        TerminateProcess(process.hProcess, ERROR_TIMEOUT);
        WaitForSingleObject(process.hProcess, 5000);
    }
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hProcess);
    const std::string json = ReadUtf8File(*resultPath);
    std::error_code removeError;
    std::filesystem::remove(*resultPath, removeError);
    if (!json.empty())
        std::cout << json << (json.back() == '\n' ? "" : "\n");
    else
        std::cerr << "{\"ok\":false,\"stage\":\"host.result\","
            "\"error\":\"native preview host exited without a result\","
            "\"exitCode\":" << exitCode << "}\n";
    return wait == WAIT_OBJECT_0 && exitCode == 0 && !json.empty()
        ? 0 : 1;
}
}

int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    if (argc == 2 && std::wstring_view(argv[1]) == L"--help")
    {
        PrintUsage();
        return 0;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"--version")
    {
        std::cout << snowdesktop::ApplicationVersion() << '\n';
        return 0;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"capabilities")
    {
        std::cout
            << "{\"ok\":true,\"protocolVersion\":2,\"version\":"
            << JsonEscape(snowdesktop::ApplicationVersion())
            << ",\"format\":\"snowdesktop-widget\","
               "\"authoringSkill\":{\"id\":\"snowdesktop-lua-widget\","
               "\"revision\":"
            << SNOWDESKTOP_WIDGET_SKILL_REVISION
            << "},\"recommendedSchemaVersion\":2,"
               "\"recommendedApiVersion\":2,"
               "\"executableSchemaVersions\":[2],"
               "\"executableApiVersions\":[2],\"hostFeatures\":[";
        bool first = true;
        for (const auto feature : snowdesktop::widget_api::HostFeatures())
        {
            if (!first) std::cout << ',';
            first = false;
            std::cout << JsonEscape(feature);
        }
        std::cout << "],"
               "\"gpuDiagnostics\":{\"schemaVersion\":1,\"format\":\"jsonl\"},"
               "\"performanceProfile\":{\"schemaVersion\":1,\"backend\":\"perfetto\",\"processRole\":\"widget-preview\",\"maxSeconds\":60,\"workloads\":[\"idle\",\"redraw\"],\"moduleFiltering\":true,\"inputSampling\":true,\"modules\":[\"resource\",\"lua\",\"task\",\"frame\",\"input\",\"dock\",\"popup\",\"layout\",\"render\",\"icon\",\"cache\"]},"
               "\"preview\":{\"contentOnly\":true,\"surfaces\":[\"desktop\",\"status-bar\",\"status-panel\",\"dock-horizontal\",\"dock-vertical\",\"dock-panel\",\"dock-panel-vertical\",\"floating\",\"panel\",\"dialog\",\"popover\"],\"floatingId\":true,\"cornerRadius\":true,\"barThickness\":{\"min\":16,\"max\":192},\"hover\":true,\"pressed\":true,\"scroll\":true,\"barChoice\":true,\"previewSurface\":true,\"variant\":true,\"history\":true,\"panelDimensions\":true,\"timeMs\":true,"
               "\"elapsedMs\":true,\"previewPointer\":true,\"surfaceOptions\":true,"
               "\"cellRatio\":true,\"defaultCellRatios\":[\"92:116\",\"3:5\",\"1:1\"],\"paddingDip\":16,\"barFrame\":true,\"mergedStatusBar\":true,"
               "\"single\":true,\"surfaceAliases\":{\"dock\":\"dock-horizontal\"},\"barVariants\":true,\"panelLayout\":true,\"barPanelContext\":true,\"panelOnly\":true,\"dockNeighbours\":true,\"dockLayouts\":[\"multi-island\",\"single-island\"],\"review\":true},"
               "\"nativePreview\":{\"resultVersion\":2,"
               "\"contentOnly\":true,"
               "\"settings\":[\"listMode\",\"scrollContainerMode\","
               "\"dateHeaders\",\"showFileCategories\","
               "\"showSearchBox\"]},\"commands\":[";
        first = true;
        for (const auto& command : snowdesktop::authoring::commands)
        {
            if (!first) std::cout << ',';
            first = false;
            std::cout << JsonEscape(command.name);
        }
        std::cout << "]}" << '\n';
        return 0;
    }
    if (argc >= 2 && std::wstring_view(argv[1]) == L"docs")
    {
        std::vector<std::string> arguments;
        for (int i = 2; i < argc; ++i) arguments.push_back(WideToUtf8(argv[i]));
        return snowdesktop::authoring::RunDocs(arguments);
    }
    if (argc >= 2 && std::wstring_view(argv[1]) == L"locales")
    {
        if (argc == 2) return ReportHostLocales({});
        if (argc == 4 && std::wstring_view(argv[2]) == L"--host" && argv[3][0] != L'\0')
            return ReportHostLocales(argv[3]);
        PrintUsage();
        return 2;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"api-contract")
    {
        std::cout << snowdesktop::widget_api::
            SerializePublicApiContractJson() << '\n';
        return 0;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"system-contract")
    {
        std::cout
            << snowdesktop::widget_api::
                SerializeSystemCapabilityContractJson()
            << '\n';
        return 0;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"view-contract")
    {
        std::cout
            << snowdesktop::widget_runtime::SerializeViewContractJson()
            << '\n';
        return 0;
    }
    if (argc >= 2 && std::wstring_view(argv[1]) == L"gpu-diagnostics")
        return snowdesktop::gpu_diagnostics::Run(argc, argv, snowdesktop::ApplicationVersion());
    if (argc < 3)
    {
        PrintUsage();
        return 2;
    }
    const std::wstring command = argv[1];
    const std::filesystem::path source = argv[2];
    snowdesktop::widget::PackagePaths paths;
    if (const auto staging = ToolOwnedDirectory(L"package-staging"))
        paths.staging = *staging;
    snowdesktop::widget::WidgetPackageManager manager(paths);
    snowdesktop::widget::ValidationReport report;
    snowdesktop::widget::PackageArtifact artifact;
    // Private Workshop Manager probe using the same deterministic archive as pack.
    if (command == L"--manager-probe-package" && argc == 4)
    {
        std::string error;
        if (!manager.ExportDirectory(source, argv[3], artifact, report, error))
        {
            std::cerr << error << '\n';
            return 1;
        }
        std::cout << "{\"ok\":true,\"packageId\":" << JsonEscape(artifact.packageId)
            << ",\"version\":" << JsonEscape(artifact.version)
            << ",\"sha256\":" << JsonEscape(artifact.sha256) << "}\n";
        return 0;
    }
    if (command == L"preview-native")
    {
        const std::wstring_view component = argc >= 3
            ? std::wstring_view(argv[2]) : std::wstring_view{};
        if (argc < 4 ||
            (component != L"collection" &&
             component != L"collection-group" &&
             component != L"file-group" &&
             component != L"file-categories" &&
              component != L"folder-mapping" && component != L"calendar-panel" && component != L"control-panel" && component != L"tray-panel" && component != L"resource-panel" && component != L"status-bar" && component != L"all"))
        {
            std::cerr << "{\"ok\":false,\"error\":\"preview-native requires a supported component or all and an output directory\"}\n";
            return 2;
        }
        const std::filesystem::path outputDirectory = argv[3];
        int dpi = 144;
        int canvasWidth = 1280;
        int canvasHeight = 720;
        int padding = 72;
        std::wstring locale = L"en-US";
        std::wstring appearance = L"dark";
        std::filesystem::path backgroundImage;
        std::filesystem::path explicitHost;
        bool transparent = false;
        bool contentOnly = false;
        std::wstring iconPreset = L"none";
        bool iconOnly = false;
        for (int index = 4; index < argc; ++index)
        {
            const std::wstring_view option(argv[index]);
            if ((option == L"--dpi" || option == L"--locale" ||
                    option == L"--appearance" ||
                    option == L"--icon-preset" ||
                    option == L"--background" ||
                    option == L"--canvas-width" ||
                    option == L"--canvas-height" ||
                    option == L"--padding" || option == L"--host") &&
                index + 1 >= argc)
            {
                std::cerr << "{\"ok\":false,\"error\":\"preview-native option is missing its value\"}\n";
                return 2;
            }
            if (option == L"--dpi")
            {
                if (!ParseInteger(argv[++index], 96, 480, dpi))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"DPI must be an integer from 96 to 480\"}\n";
                    return 2;
                }
            }
            else if (option == L"--locale")
            {
                locale = argv[++index];
                if (locale.empty() || locale.size() > 35)
                {
                    std::cerr << "{\"ok\":false,\"error\":\"locale must contain 1 to 35 characters\"}\n";
                    return 2;
                }
            }
            else if (option == L"--appearance")
            {
                appearance = argv[++index];
                if (appearance != L"dark" && appearance != L"light" &&
                    appearance != L"glass-dark" &&
                    appearance != L"glass-light" &&
                    appearance != L"glass-transparent" &&
                    appearance != L"acrylic-dark" &&
                    appearance != L"acrylic-light")
                {
                    std::cerr << "{\"ok\":false,\"error\":\"appearance must be dark, light, glass-dark, glass-light, glass-transparent, acrylic-dark, or acrylic-light\"}\n";
                    return 2;
                }
            }
            else if (option == L"--background")
                backgroundImage = argv[++index];
            else if (option == L"--transparent")
                transparent = true;
            else if (option == L"--content-only")
                contentOnly = true;
            else if (option == L"--icon-only")
                iconOnly = true;
            else if (option == L"--icon-preset")
            {
                iconPreset = argv[++index];
                if (iconPreset != L"none" && iconPreset != L"default" &&
                    iconPreset != L"transparent-glass" && iconPreset != L"dark-glass" &&
                    iconPreset != L"light-glass")
                {
                    std::cerr << "{\"ok\":false,\"error\":\"unsupported icon beautification preset\"}\n";
                    return 2;
                }
            }
            else if (option == L"--canvas-width")
            {
                if (!ParseInteger(argv[++index], 320, 8192, canvasWidth))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"canvas width must be an integer from 320 to 8192\"}\n";
                    return 2;
                }
            }
            else if (option == L"--canvas-height")
            {
                if (!ParseInteger(argv[++index], 240, 8192, canvasHeight))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"canvas height must be an integer from 240 to 8192\"}\n";
                    return 2;
                }
            }
            else if (option == L"--padding")
            {
                if (!ParseInteger(argv[++index], 0, 4096, padding))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"padding must be an integer from 0 to 4096\"}\n";
                    return 2;
                }
            }
            else if (option == L"--host")
                explicitHost = argv[++index];
            else
            {
                std::cerr << "{\"ok\":false,\"error\":\"unknown preview-native option\"}\n";
                return 2;
            }
        }
        if (padding * 2 >= canvasWidth || padding * 2 >= canvasHeight)
        {
            std::cerr << "{\"ok\":false,\"error\":\"padding must leave a positive canvas content area\"}\n";
            return 2;
        }
        if ((transparent || contentOnly) && !backgroundImage.empty())
        {
            std::cerr << "{\"ok\":false,\"error\":\"--transparent and --content-only cannot be combined with --background\"}\n";
            return 2;
        }
        const auto host = FindPreviewHost(explicitHost);
        if (!host)
        {
            std::cerr << "{\"ok\":false,\"stage\":\"host.locate\","
                "\"error\":\"SnowDesktop.exe was not found; pass --host or set SNOWDESKTOP_HOST\"}\n";
            return 1;
        }
        return RunNativePreviewHost(snowdesktop::process_image::ForExternalHost(*host, snowdesktop::process_image::NativePreview), argv[2], outputDirectory,
            dpi, locale, appearance, backgroundImage,
            canvasWidth, canvasHeight, padding, transparent, contentOnly, iconPreset, iconOnly);
    }

    if (command == L"inspect")
    {
        if (argc != 3 || source.extension() == L".snowwidget")
        {
            std::cerr << "{\"ok\":false,\"error\":\"inspect requires an unpacked component directory\"}\n";
            return 2;
        }
        snowdesktop::widget::PackageManifest manifest;
        report = manager.ValidateDirectory(source, &manifest);
        std::cout << "{\"ok\":" << (report.Ok() ? "true" : "false")
            << ",\"manifest\":{"
            << "\"schemaVersion\":" << manifest.schemaVersion
            << ",\"apiVersion\":" << manifest.apiVersion
            << ",\"id\":" << JsonEscape(manifest.id)
            << ",\"slug\":" << JsonEscape(manifest.slug)
            << ",\"version\":" << JsonEscape(manifest.version)
            << ",\"name\":" << JsonEscape(manifest.name)
            << ",\"description\":" << JsonEscape(manifest.description)
            << ",\"author\":" << JsonEscape(manifest.author)
            << ",\"license\":" << JsonEscape(manifest.license)
            << ",\"preview\":" << JsonEscape(manifest.preview);
        if (manifest.previewGallery)
        {
            std::cout << ",\"previewGallery\":";
            WriteStringArray(std::cout, *manifest.previewGallery);
        }
        std::cout << ",\"permissions\":";
        WriteStringArray(std::cout, manifest.permissions);
        std::cout << ",\"networkDomains\":";
        WriteStringArray(std::cout, manifest.networkDomains);
        std::vector<std::pair<std::string,
            const snowdesktop::widget::LocalizedMetadata*>> locales;
        locales.reserve(manifest.locales.size());
        for (const auto& [locale, localized] : manifest.locales)
            locales.emplace_back(locale, &localized);
        std::sort(locales.begin(), locales.end(),
            [](const auto& left, const auto& right)
            { return left.first < right.first; });
        std::cout << ",\"locales\":{";
        for (std::size_t index = 0; index < locales.size(); ++index)
        {
            if (index) std::cout << ',';
            std::cout << JsonEscape(locales[index].first)
                << ":{\"title\":"
                << JsonEscape(locales[index].second->title)
                << ",\"description\":"
                << JsonEscape(locales[index].second->description) << '}';
        }
        std::cout << '}';
        std::cout << "},\"migration\":{\"required\":"
            << (manifest.schemaVersion < 2 || manifest.apiVersion < 2
                ? "true" : "false")
            << ",\"targetSchemaVersion\":2,\"targetApiVersion\":2,"
               "\"entryContract\":\"return widget.define({...})\"},"
               "\"validation\":" << report.ToJson() << "}\n";
        return report.Ok() ? 0 : 1;
    }

    if (command == L"validate")
    {
        report = source.extension() == L".snowwidget"
            ? manager.ValidateArchive(source)
            : manager.ValidateDirectory(source);
        std::cout << report.ToJson() << '\n';
        return report.Ok() ? 0 : 1;
    }
    if (command == L"lint")
    {
        if (argc != 3 || source.extension() == L".snowwidget")
        {
            std::cerr << "{\"ok\":false,\"error\":\"lint requires an unpacked component directory\"}\n";
            return 2;
        }
        snowdesktop::widget::PackageManifest manifest;
        report = manager.ValidateDirectory(source, &manifest);
        if (!report.Ok())
        {
            std::cout << "{\"ok\":false,\"validation\":"
                << report.ToJson() << ",\"lint\":null}\n";
            return 1;
        }
        const auto lint = snowdesktop::widget_authoring::
            LintWidgetDirectory(source, manifest);
        std::cout << lint.ToJson() << '\n';
        return lint.Ok() ? 0 : 1;
    }
    if (command == L"quality")
    {
        if (argc != 3 || source.extension() == L".snowwidget")
        {
            std::cerr << "{\"ok\":false,\"error\":\"quality requires an unpacked component directory\"}\n";
            return 2;
        }
        snowdesktop::widget::PackageManifest manifest;
        report = manager.ValidateDirectory(source, &manifest);
        if (!report.Ok())
        {
            std::cout << "{\"ok\":false,\"validation\":"
                << report.ToJson() << ",\"lint\":null}\n";
            return 1;
        }
        const auto lint = snowdesktop::widget_authoring::
            LintWidgetDirectory(source, manifest);
        const bool qualityOk = lint.Ok() && lint.WarningCount() == 0;
        std::cout << "{\"ok\":" << (qualityOk ? "true" : "false")
            << ",\"validation\":" << report.ToJson()
            << ",\"lint\":" << lint.ToJson() << "}\n";
        return qualityOk ? 0 : 1;
    }
    if (command == L"test")
    {
        if (argc != 3 || source.extension() == L".snowwidget")
        {
            std::cerr << "{\"ok\":false,\"error\":\"test requires an unpacked component directory\"}\n";
            return 2;
        }
        report = manager.ValidateDirectory(source);
        if (!report.Ok())
        {
            std::cout << "{\"ok\":false,\"validation\":"
                << report.ToJson() << ",\"tests\":null}\n";
            return 1;
        }
        const auto tests = snowdesktop::widget_authoring::
            RunWidgetTests(source);
        std::cout << tests.ToJson() << '\n';
        return tests.Ok() ? 0 : 1;
    }
    if (command == L"permissions")
    {
        if (argc != 3 || source.extension() == L".snowwidget")
        {
            std::cerr << "{\"ok\":false,\"error\":\"permissions requires an unpacked component directory\"}\n";
            return 2;
        }
        snowdesktop::widget::PackageManifest manifest;
        report = manager.ValidateDirectory(source, &manifest);
        if (!report.Ok())
        {
            std::cout << "{\"ok\":false,\"validation\":"
                << report.ToJson() << "}\n";
            return 1;
        }
        const auto permissionReport = snowdesktop::widget_authoring::
            BuildPermissionReport(manifest);
        std::cout << permissionReport.json << '\n';
        return permissionReport.ok ? 0 : 1;
    }
    if (command == L"preview" || command == L"profile")
    {
        const bool profiling = command == L"profile";
        if (argc < 4 || source.extension() == L".snowwidget")
        {
            std::cerr << "{\"ok\":false,\"error\":\"preview requires an unpacked component directory and output PNG\"}\n";
            return 2;
        }
        const auto profileDirectory = std::filesystem::absolute(argv[3]).lexically_normal();
        if (profiling && std::filesystem::exists(profileDirectory))
        {
            std::cerr << "{\"ok\":false,\"stage\":\"performance.output\",\"error\":\"performance output directory must be new\"}\n";
            return 2;
        }
        const std::filesystem::path output = profiling ? profileDirectory / L"preview.png" : std::filesystem::path(argv[3]);
        std::wstring extension = output.extension().wstring();
        std::transform(extension.begin(), extension.end(), extension.begin(),
            [](wchar_t character) { return static_cast<wchar_t>(
                std::towlower(character)); });
        if (extension != L".png")
        {
            std::cerr << "{\"ok\":false,\"error\":\"preview output must use the .png extension\"}\n";
            return 2;
        }
        snowdesktop::widget::PackageManifest manifest;
        report = manager.ValidateDirectory(source, &manifest);
        if (!report.Ok())
        {
            std::cout << "{\"ok\":false,\"stage\":\"package.validate\",\"validation\":"
                << report.ToJson() << "}\n";
            return 1;
        }
        int columns = manifest.defaultColumns;
        int rows = manifest.defaultRows;
        int dpi = 96;
        int canvasSize = 0;
        int padding = 0;
        int barThickness = 0;
        int hoverX = -1, hoverY = -1;
        bool pressed = false;
        std::wstring scroll, barChoice, variant, historyJson;
        int panelWidth = 0, panelHeight = 0;
        bool paddingSpecified = false, merged = false, single = false, panelOnly = false;
        std::wstring cellRatio;
        std::optional<int> cornerRadius;
        std::optional<std::wstring> timeMs;
        std::optional<int> elapsedMs;
        std::wstring surface = L"desktop", floatingId, dockLayout;
        std::wstring locale = L"en-US";
        std::wstring theme = L"dark";
        std::wstring appearance = L"dark";
        std::wstring dataState = L"ready";
        std::filesystem::path backgroundImage;
        bool themeSpecified = false;
        bool appearanceSpecified = false;
        bool contentOnly = false;
        int profileSeconds = 5, profileWarmup = 1, profileInterval = 16;
        int profileInputSampleEvery = 1;
        std::vector<std::string> profileModules;
        bool profileCpu = false, profileOffline = false;
        std::wstring profileWorkload = L"redraw";
        std::filesystem::path explicitHost;
        std::vector<std::wstring> storage;
        for (int index = 4; index < argc; ++index)
        {
            const std::wstring_view option(argv[index]);
            if (profiling && option == L"--modules")
            {
                if (index + 1 >= argc) { std::cerr << "{\"ok\":false,\"error\":\"modules requires a comma-separated value\"}\n"; return 2; }
                const std::wstring_view value(argv[++index]);
                std::size_t begin = 0;
                do
                {
                    const auto end = value.find(L',', begin);
                    const auto token = value.substr(begin, end == value.npos ? value.npos : end - begin);
                    std::string module;
                    bool ascii = true;
                    for (const wchar_t character : token)
                    { if (character > 127) { ascii = false; break; } module.push_back(static_cast<char>(character)); }
                    if (!ascii || std::find(snowdesktop::performance::CaptureModules.begin(), snowdesktop::performance::CaptureModules.end(), module) == snowdesktop::performance::CaptureModules.end() ||
                        std::find(profileModules.begin(), profileModules.end(), module) != profileModules.end())
                    { std::cerr << "{\"ok\":false,\"error\":\"invalid or duplicate profile module\"}\n"; return 2; }
                    profileModules.push_back(std::move(module));
                    if (end == value.npos) break;
                    begin = end + 1;
                } while (begin <= value.size());
                continue;
            }
            if (profiling && option == L"--input-sample-every")
            {
                if (index + 1 >= argc || !ParseInteger(argv[++index], 1, 1000, profileInputSampleEvery))
                { std::cerr << "{\"ok\":false,\"error\":\"input-sample-every requires 1..1000\"}\n"; return 2; }
                continue;
            }
            if (profiling && (option == L"--seconds" || option == L"--warmup-seconds" || option == L"--interval-ms" || option == L"--workload"))
            {
                if (index + 1 >= argc) { std::cerr << "{\"ok\":false,\"error\":\"profile option requires a value\"}\n"; return 2; }
                const std::wstring_view value(argv[++index]);
                bool valid = false;
                if (option == L"--seconds") valid = ParseInteger(value, 1, 60, profileSeconds);
                else if (option == L"--warmup-seconds") valid = ParseInteger(value, 0, 30, profileWarmup);
                else if (option == L"--interval-ms") valid = ParseInteger(value, 8, 1000, profileInterval);
                else { valid = value == L"idle" || value == L"redraw"; profileWorkload = value; }
                if (!valid) { std::cerr << "{\"ok\":false,\"error\":\"profile option outside its supported range\"}\n"; return 2; }
                continue;
            }
            if (profiling && option == L"--scope-cpu") { profileCpu = true; continue; }
            if (profiling && option == L"--offline") { profileOffline = true; continue; }
            if (option == L"--merged") { merged = true; continue; }
            if (option == L"--single") { single = true; continue; }
            if (option == L"--panel-only") { panelOnly = true; continue; }
            if (option == L"--pressed") { pressed = true; continue; }
            if (option == L"--history")
            {
                if (++index >= argc || !historyJson.empty() || !argv[index][0])
                {
                    std::cerr << "{\"ok\":false,\"error\":\"supply one --history JSON array\"}\n";
                    return 2;
                }
                historyJson = argv[index];
                continue;
            }
            if (option == L"--variant")
            {
                if (++index >= argc || !variant.empty() || !argv[index][0])
                {
                    std::cerr << "{\"ok\":false,\"error\":\"supply one --variant ID\"}\n";
                    return 2;
                }
                variant = argv[index];
                continue;
            }
            if (option == L"--bar-choice")
            {
                if (++index >= argc || !barChoice.empty() || !argv[index][0])
                {
                    std::cerr << "{\"ok\":false,\"error\":\"supply one --bar-choice ID\"}\n";
                    return 2;
                }
                barChoice = argv[index];
                continue;
            }
            if (option == L"--scroll")
            {
                if (++index >= argc || !scroll.empty() || !argv[index][0])
                {
                    std::cerr << "{\"ok\":false,\"error\":\"supply one --scroll KEY=PX or KEY=end\"}\n";
                    return 2;
                }
                scroll = argv[index];
                continue;
            }
            if ((option == L"--columns" || option == L"--rows" || option == L"--cell-ratio" ||
                    option == L"--dpi" || option == L"--canvas-size" ||
                    option == L"--padding" || option == L"--storage" ||
                    option == L"--host" || option == L"--locale" ||
                    option == L"--theme" || option == L"--appearance" ||
                    option == L"--data-state" ||
                    option == L"--background" || option == L"--surface" || option == L"--floating-id" ||
                    option == L"--bar-thickness" || option == L"--dock-layout" || option == L"--hover-x" ||
                    option == L"--hover-y" || option == L"--panel-width" || option == L"--corner-radius" ||
                    option == L"--panel-height" || option == L"--time-ms" || option == L"--elapsed-ms") &&
                index + 1 >= argc)
            {
                std::cerr << "{\"ok\":false,\"error\":\"preview option is missing its value\"}\n";
                return 2;
            }
            if (option == L"--cell-ratio")
            {
                const std::wstring_view value(argv[++index]);
                if (!cellRatio.empty() || (value != L"default" &&
                    !snowdesktop::widget_authoring::ParsePreviewCellRatio(value)))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"supply one --cell-ratio default or W:H (integers 1..8192, ratio 1:4..4:1)\"}\n";
                    return 2;
                }
                cellRatio = value;
            }
            else if (option == L"--columns")
            {
                if (!ParseInteger(argv[++index], 1, 8, columns))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"columns must be an integer from 1 to 8\"}\n";
                    return 2;
                }
            }
            else if (option == L"--rows")
            {
                if (!ParseInteger(argv[++index], 1, 8, rows))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"rows must be an integer from 1 to 8\"}\n";
                    return 2;
                }
            }
            else if (option == L"--dpi")
            {
                if (!ParseInteger(argv[++index], 96, 480, dpi))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"DPI must be an integer from 96 to 480\"}\n";
                    return 2;
                }
            }
            else if (option == L"--canvas-size")
            {
                if (!ParseInteger(argv[++index], 64, 8192, canvasSize))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"canvas size must be an integer from 64 to 8192\"}\n";
                    return 2;
                }
            }
            else if (option == L"--padding")
            {
                paddingSpecified = true;
                if (!ParseInteger(argv[++index], 0, 4096, padding))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"padding must be an integer from 0 to 4096\"}\n";
                    return 2;
                }
            }
            else if (option == L"--storage")
            {
                const std::wstring pair = argv[++index];
                if (pair.starts_with(L"@preview.") || pair.find(L'=') == std::wstring::npos ||
                    pair.starts_with(L"="))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"storage must use key=value outside the reserved @preview. namespace\"}\n";
                    return 2;
                }
                storage.push_back(pair);
            }
            else if (option == L"--locale")
            {
                locale = argv[++index];
                if (locale.empty() || locale.size() > 35)
                {
                    std::cerr << "{\"ok\":false,\"error\":\"locale must contain 1 to 35 characters\"}\n";
                    return 2;
                }
            }
            else if (option == L"--theme")
            {
                if (appearanceSpecified)
                {
                    std::cerr << "{\"ok\":false,\"error\":\"theme and appearance cannot be used together\"}\n";
                    return 2;
                }
                themeSpecified = true;
                theme = argv[++index];
                if (theme != L"dark" && theme != L"light")
                {
                    std::cerr << "{\"ok\":false,\"error\":\"theme must be dark or light\"}\n";
                    return 2;
                }
                appearance = theme;
            }
            else if (option == L"--appearance")
            {
                if (themeSpecified)
                {
                    std::cerr << "{\"ok\":false,\"error\":\"theme and appearance cannot be used together\"}\n";
                    return 2;
                }
                appearanceSpecified = true;
                appearance = argv[++index];
                if (appearance != L"dark" && appearance != L"light" &&
                    appearance != L"glass-dark" &&
                    appearance != L"glass-light" &&
                    appearance != L"glass-transparent" &&
                    appearance != L"acrylic-dark" &&
                    appearance != L"acrylic-light")
                {
                    std::cerr << "{\"ok\":false,\"error\":\"appearance must be dark, light, glass-dark, glass-light, glass-transparent, acrylic-dark, or acrylic-light\"}\n";
                    return 2;
                }
                theme = appearance.ends_with(L"light")
                    ? L"light" : L"dark";
            }
            else if (option == L"--data-state")
            {
                dataState = argv[++index];
                if (dataState != L"ready" && dataState != L"empty" &&
                    dataState != L"loading" && dataState != L"error" &&
                    dataState != L"stale" &&
                    dataState != L"permission-denied")
                {
                    std::cerr << "{\"ok\":false,\"error\":\"data state must be ready, empty, loading, error, stale, or permission-denied\"}\n";
                    return 2;
                }
            }
            else if (option == L"--corner-radius")
            {
                int radius = 0;
                if (!ParseInteger(argv[++index], 0, snowdesktop::widget_api::kMaxPanelCornerRadius, radius))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"corner radius must be an integer from 0 to "
                        << snowdesktop::widget_api::kMaxPanelCornerRadius << "\"}\n";
                    return 2;
                }
                cornerRadius = radius;
            }
            else if (option == L"--floating-id") floatingId = argv[++index];
            else if (option == L"--surface")
            {
                surface = argv[++index];
                if (surface == L"dock") surface = L"dock-horizontal";
                if (surface != L"desktop" && surface != L"status-bar" &&
                    surface != L"panel" && surface != L"dialog" && surface != L"popover" &&
                    surface != L"status-panel" && surface != L"dock-horizontal" &&
                    surface != L"dock-vertical" && surface != L"dock-panel" &&
                    surface != L"dock-panel-vertical" && surface != L"floating")
                {
                    std::cerr << "{\"ok\":false,\"error\":\"unknown preview surface\"}\n";
                    return 2;
                }
            }
            else if (option == L"--dock-layout")
            {
                dockLayout = argv[++index];
                if (dockLayout != L"multi-island" && dockLayout != L"single-island")
                {
                    std::cerr << "{\"ok\":false,\"error\":\"--dock-layout requires multi-island or single-island\"}\n";
                    return 2;
                }
            }
            else if (option == L"--bar-thickness")
            {
                if (!ParseInteger(argv[++index], 16, 192, barThickness))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"bar thickness must be an integer from 16 to 192\"}\n";
                    return 2;
                }
            }
            else if (option == L"--hover-x" || option == L"--hover-y")
            {
                int& coordinate = option == L"--hover-x" ? hoverX : hoverY;
                if (!ParseInteger(argv[++index], 0, 8192, coordinate))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"hover coordinate must be from 0 to 8192 pixels\"}\n";
                    return 2;
                }
            }
            else if (option == L"--panel-width" || option == L"--panel-height")
            {
                int& dimension = option == L"--panel-width" ? panelWidth : panelHeight;
                if (!ParseInteger(argv[++index], 1, 8192, dimension))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"panel dimension must be from 1 to 8192 pixels\"}\n";
                    return 2;
                }
            }
            else if (option == L"--elapsed-ms")
            {
                int value = 0;
                if (profiling || elapsedMs || !ParseInteger(argv[++index], 0, 3600000, value))
                {
                    std::cerr << "{\"ok\":false,\"error\":\"preview accepts one --elapsed-ms value from 0 to 3600000\"}\n";
                    return 2;
                }
                elapsedMs = value;
            }
            else if (option == L"--time-ms")
                timeMs = argv[++index];
            else if (option == L"--host")
                explicitHost = argv[++index];
            else if (option == L"--background")
                backgroundImage = argv[++index];
            else if (option == L"--content-only")
                contentOnly = true;
            else
            {
                std::cerr << "{\"ok\":false,\"error\":\"unknown preview option\"}\n";
                return 2;
            }
        }
        const bool bar = surface == L"status-bar" || surface == L"dock-horizontal" ||
            surface == L"dock-vertical";
        if ((surface == L"floating") != !floatingId.empty() || WideToUtf8(floatingId).size() > 128)
        {
            std::cerr << "{\"ok\":false,\"error\":\"floating previews require --floating-id (1 to 128 UTF-8 bytes)\"}\n";
            return 2;
        }
        const bool dockPanel = surface == L"dock-panel" || surface == L"dock-panel-vertical";
        const bool barPanel = dockPanel || surface == L"status-panel";
        const bool withOpener = barPanel && !panelOnly && !contentOnly && !canvasSize;
        if (!dockLayout.empty() && (!surface.starts_with(L"dock-") || panelOnly || contentOnly || canvasSize))
        {
            std::cerr << "{\"ok\":false,\"error\":\"--dock-layout requires a framed Dock preview\"}\n";
            return 2;
        }
        if (panelOnly && !barPanel)
        {
            std::cerr << "{\"ok\":false,\"error\":\"--panel-only requires a bar panel preview\"}\n";
            return 2;
        }
        if ((profiling && surface != L"desktop") || (barThickness > 0 && !bar && !withOpener))
        {
            std::cerr << "{\"ok\":false,\"error\":\"bar thickness requires a status bar or Dock preview, and profile uses the desktop surface\"}\n";
            return 2;
        }
        if ((hoverX >= 0) != (hoverY >= 0) || (pressed && hoverX < 0) ||
            (hoverX >= 0 && (profiling || (bar && canvasSize > 0))) ||
            (!scroll.empty() && (profiling || bar)))
        {
            std::cerr << "{\"ok\":false,\"error\":\"use paired hover coordinates for pointer states, scroll on desktop or panels, and no input states in profiles or square bar previews\"}\n";
            return 2;
        }
        if (!historyJson.empty()) storage.push_back(L"@preview.history=" + historyJson);
        if (!variant.empty()) storage.push_back(L"@preview.variant=" + variant);
        if (!barChoice.empty()) storage.push_back(L"@preview.barChoice=" + barChoice);
        if (pressed) storage.push_back(L"@preview.pressed=1");
        if (!scroll.empty()) storage.push_back(L"@preview.scroll=" + scroll);
        const bool customPanel = dockPanel || surface == L"floating" ||
            surface == L"panel" || surface == L"dialog" || surface == L"popover";
        if (cornerRadius && ((!customPanel && surface != L"status-panel") || contentOnly))
        {
            std::cerr << "{\"ok\":false,\"error\":\"--corner-radius requires a panel or floating preview with a background\"}\n";
            return 2;
        }
        if ((panelWidth > 0 || panelHeight > 0) && !customPanel)
        {
            std::cerr << "{\"ok\":false,\"error\":\"panel dimensions require panel, dialog, popover, dock-panel or floating\"}\n";
            return 2;
        }
        if (hoverX >= 0)
        {
            storage.push_back(L"@preview.hoverX=" + std::to_wstring(hoverX));
            storage.push_back(L"@preview.hoverY=" + std::to_wstring(hoverY));
        }
        if (panelWidth > 0) storage.push_back(L"@preview.panelWidth=" + std::to_wstring(panelWidth));
        if (panelHeight > 0) storage.push_back(L"@preview.panelHeight=" + std::to_wstring(panelHeight));
        if (timeMs) storage.push_back(L"@preview.timeMs=" + *timeMs);
        if (elapsedMs) storage.push_back(L"@preview.elapsedMs=" + std::to_wstring(*elapsedMs));
        if (surface == L"desktop" && (columns < manifest.minColumns || rows < manifest.minRows ||
            (manifest.maxColumns > 0 && columns > manifest.maxColumns) ||
            (manifest.maxRows > 0 && rows > manifest.maxRows)))
        {
            std::cerr << "{\"ok\":false,\"stage\":\"request.size\",\"error\":\"preview size is outside the component manifest bounds\"}\n";
            return 2;
        }
        if ((!cellRatio.empty() && surface != L"desktop") || (merged && surface != L"status-bar" &&
                !(surface == L"status-panel" && withOpener)))
        {
            std::cerr << "{\"ok\":false,\"error\":\"--cell-ratio requires desktop and --merged requires status-bar or a status-panel with its bar\"}\n";
            return 2;
        }
        const bool compare = !single && !canvasSize && !profiling && !contentOnly &&
            !elapsedMs && hoverX < 0 && scroll.empty();
        if (surface == L"desktop" && cellRatio.empty() && compare)
            cellRatio = L"compare";
        if (cellRatio == L"default") cellRatio.clear();
        if (!paddingSpecified && !canvasSize && !profiling && !contentOnly)
            padding = MulDiv(16, dpi, USER_DEFAULT_SCREEN_DPI);
        if (padding > 0 && !canvasSize && (profiling || contentOnly))
        {
            std::cerr << "{\"ok\":false,\"error\":\"profile and content-only require --canvas-size for padding\"}\n";
            return 2;
        }
        if (canvasSize > 0 && padding * 2 >= canvasSize)
        {
            std::cerr << "{\"ok\":false,\"error\":\"padding must leave a positive canvas content area\"}\n";
            return 2;
        }
        if (contentOnly && !backgroundImage.empty())
        {
            std::cerr << "{\"ok\":false,\"error\":\"--content-only cannot be combined with --background\"}\n";
            return 2;
        }
        const auto host = FindPreviewHost(explicitHost);
        if (!host)
        {
            std::cerr << "{\"ok\":false,\"stage\":\"host.locate\","
                "\"error\":\"SnowDesktop.exe was not found; pass --host or set SNOWDESKTOP_HOST\"}\n";
            return 1;
        }
        if (profiling)
        {
            storage.push_back(L"@profile.directory=" + profileDirectory.wstring());
            storage.push_back(L"@profile.seconds=" + std::to_wstring(profileSeconds));
            storage.push_back(L"@profile.warmup=" + std::to_wstring(profileWarmup));
            storage.push_back(L"@profile.interval=" + std::to_wstring(profileInterval));
            storage.push_back(L"@profile.workload=" + profileWorkload);
            std::sort(profileModules.begin(), profileModules.end());
            if (!profileModules.empty())
            {
                std::wstring modules;
                for (const auto& module : profileModules)
                { if (!modules.empty()) modules += L','; modules.append(module.begin(), module.end()); }
                storage.push_back(L"@profile.modules=" + modules);
            }
            if (profileInputSampleEvery != 1) storage.push_back(L"@profile.input-sample-every=" + std::to_wstring(profileInputSampleEvery));
            if (profileCpu) storage.push_back(L"@profile.cpu=1");
            if (profileOffline) storage.push_back(L"@profile.offline=1");
        }
        return RunPreviewHost(snowdesktop::process_image::ForExternalHost(*host, snowdesktop::process_image::WidgetPreview), source, output,
            columns, rows, dpi, locale, theme, appearance,
            dataState, backgroundImage, canvasSize, padding, cellRatio, merged, (bar || withOpener) && compare, panelOnly, dockLayout,
            contentOnly, surface, floatingId, cornerRadius, barThickness, timeMs.has_value(), elapsedMs, storage, profiling, profileModules,
            static_cast<unsigned>(profileInputSampleEvery));
    }
    if (command == L"pack")
    {
        InstallCheckOptions options;
        if (argc < 4 || !ParseInstallCheckOptions(argc, argv, 4, options))
        {
            PrintUsage();
            return 2;
        }
        const std::filesystem::path output(argv[3]);
        auto extension = output.extension().wstring();
        std::transform(extension.begin(), extension.end(), extension.begin(),
            [](wchar_t value) { return static_cast<wchar_t>(std::towlower(value)); });
        if (extension != L".snowwidget")
        {
            std::cerr << "output must use the .snowwidget extension\n";
            return 2;
        }
        const int result = ExportAndVerifyPackage(manager, source, output, options, artifact);
        if (result != 0) return result;
        std::cout << "{\"ok\":true,\"packageId\":"
            << JsonEscape(artifact.packageId)
            << ",\"version\":" << JsonEscape(artifact.version)
            << ",\"sha256\":" << JsonEscape(artifact.sha256)
            << ",\"path\":"
            << JsonEscape(WideToUtf8(artifact.localPath.wstring())) << "}\n";
        return 0;
    }
    if (command == L"verify-install")
    {
        InstallCheckOptions options;
        if (!ParseInstallCheckOptions(argc, argv, 3, options))
        {
            PrintUsage();
            return 2;
        }
        return VerifyArchiveInstall(source, options, true);
    }
    if (command == L"publish-local")
    {
        if (argc != 4)
        {
            PrintUsage();
            return 2;
        }
        snowdesktop::widget::PackageManifest manifest;
        report = manager.ValidateDirectory(source, &manifest);
        if (!report.Ok())
        {
            std::cerr << report.ToJson() << '\n';
            return 1;
        }
        const auto transaction = CreateOwnedTransactionDirectory(
            L"publish-staging", L"publish");
        if (!transaction)
        {
            std::cerr << "cannot create the data staging directory\n";
            return 1;
        }
        const auto temporary = *transaction / L"package.snowwidget";
        const int installResult = ExportAndVerifyPackage(manager, source,
            temporary, {}, artifact);
        if (installResult != 0)
        {
            std::error_code cleanupError;
            std::filesystem::remove_all(*transaction, cleanupError);
            return installResult;
        }
        snowdesktop::widget::LocalCatalogPublisher publisher(
            argv[3], paths.staging);
        snowdesktop::widget::PublishRequest request;
        request.artifact = artifact;
        request.title = manifest.name;
        request.description = manifest.description;
        const auto result = publisher.Publish(request);
        std::error_code ec;
        std::filesystem::remove_all(*transaction, ec);
        if (!result.ok)
        {
            std::cerr << result.error << '\n';
            return 1;
        }
        std::cout << "{\"ok\":true,\"externalItemId\":\""
            << result.externalItemId << "\"}\n";
        return 0;
    }
    PrintUsage();
    return 2;
}
