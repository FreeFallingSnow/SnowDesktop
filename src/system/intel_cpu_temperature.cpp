#include "intel_cpu_temperature.h"

#include "../../third_party/intel-dptf/ipf_cpu_interface.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string_view>

namespace snowdesktop
{
namespace
{
using namespace intel_dptf;
using Clock = std::chrono::steady_clock;
constexpr Handle ApplicationHandle = 1;
constexpr std::uint32_t IpcType = 8;
constexpr std::uint16_t IpcVersion = 1;
constexpr std::uint16_t ApplicationVersion = 4;

bool EqualPath(std::wstring_view lhs, std::wstring_view rhs)
{
    return CompareStringOrdinal(lhs.data(), static_cast<int>(lhs.size()), rhs.data(),
        static_cast<int>(rhs.size()), TRUE) == CSTR_EQUAL;
}

std::filesystem::path IpfLibraryPath()
{
    // Only use the Intel service's installed package in the Windows DriverStore.
    // This directory is populated by Windows driver installation and protected
    // from ordinary users. No files from the application or current directory are loaded.
    std::array<wchar_t, MAX_PATH> systemDirectory{};
    const UINT systemLength = GetSystemDirectoryW(systemDirectory.data(), static_cast<UINT>(systemDirectory.size()));
    if (!systemLength || systemLength >= systemDirectory.size()) return {};
    const auto repository = std::filesystem::path(systemDirectory.data()) / L"DriverStore" / L"FileRepository";

    std::array<wchar_t, MAX_PATH + 2> value{};
    DWORD bytes = static_cast<DWORD>(sizeof(value));
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\ipfsvc", L"ImagePath",
            RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS)
        return {};
    std::wstring_view image(value.data());
    if (image.size() >= 2 && image.front() == L'"' && image.back() == L'"')
        image = image.substr(1, image.size() - 2);
    const std::filesystem::path executable(image);
    if (!executable.is_absolute() || !EqualPath(executable.filename().native(), L"ipf_uf.exe")) return {};
    const auto package = executable.parent_path();
    if (!EqualPath(package.parent_path().native(), repository.native())) return {};
    constexpr std::wstring_view prefix = L"ipf_cpu.inf_amd64_";
    const auto name = package.filename().native();
    if (name.size() <= prefix.size() || !EqualPath(std::wstring_view(name).substr(0, prefix.size()), prefix) ||
        name.find_first_not_of(L"0123456789abcdefABCDEF", prefix.size()) != name.npos)
        return {};

    const auto library = package / L"ipfipc.dll";
    const DWORD packageAttributes = GetFileAttributesW(package.c_str());
    const DWORD libraryAttributes = GetFileAttributesW(library.c_str());
    if (packageAttributes == INVALID_FILE_ATTRIBUTES || (packageAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        libraryAttributes == INVALID_FILE_ATTRIBUTES ||
        (libraryAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        return {};
    return library;
}

Result WriteText(Data* output, std::string_view value)
{
    if (!output) return InvalidArgument;
    output->dataLength = static_cast<std::uint32_t>(value.size() + 1);
    if (!output->buffer || output->bufferLength < output->dataLength) return NeedBuffer;
    std::memcpy(output->buffer, value.data(), value.size());
    static_cast<char*>(output->buffer)[value.size()] = '\0';
    return Ok;
}
}

struct IntelCpuTemperature::Impl
{
    struct Target
    {
        Handle participant = InvalidHandle;
        Handle domain = InvalidHandle;
        bool operator==(const Target&) const = default;
    };

    ~Impl() { Close(); }

    std::optional<double> Sample()
    {
        const auto now = Clock::now();
        if (disconnected.load()) Close();
        if (session == InvalidHandle && now >= nextAttempt)
        {
            nextAttempt = now + std::chrono::seconds(30);
            if (!Open()) Close();
        }
        if (session == InvalidHandle) return std::nullopt;

        std::array<Target, 16> domains;
        Handle server;
        Primitive readTemperature;
        {
            const std::lock_guard lock(callbackMutex);
            domains = targets;
            server = serverHandle;
            readTemperature = primitive;
        }
        if (!readTemperature || server == InvalidHandle) return std::nullopt;

        std::optional<double> maximum;
        for (const auto& target : domains)
        {
            if (target.domain == InvalidHandle) continue;
            std::uint32_t decikelvin = 0;
            const Data request{VoidData, nullptr, 0, 0};
            Data response{TemperatureData, &decikelvin, sizeof(decikelvin), 0};
            if (readTemperature(server, target.participant, target.domain, &request, &response,
                    ReadTemperature, 255) != Ok || response.type != TemperatureData ||
                response.dataLength != sizeof(decikelvin) || decikelvin < 2332 || decikelvin > 4232)
                continue;
            const double celsius = decikelvin / 10.0 - 273.15;
            maximum = maximum ? std::max(*maximum, celsius) : celsius;
        }
        return maximum;
    }

private:
    bool Open()
    {
        const auto path = IpfLibraryPath();
        if (path.empty()) return false;
        auto* expected = static_cast<Impl*>(nullptr);
        if (!owner.compare_exchange_strong(expected, this)) return false;
        ownsInterface = true;

        library = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library) return false;
        const auto getInterface = std::bit_cast<GetIpcInterface>(GetProcAddress(library, "GetIpcInterface"));
        ipc.header = {IpcType, IpcVersion, sizeof(IpcInterface)};
        std::memcpy(ipc.clientSdkVersion, SdkVersion, sizeof(SdkVersion));
        if (!getInterface || getInterface(&ipc) != Ok || ipc.header.type != IpcType ||
            ipc.header.version != IpcVersion || ipc.header.size != sizeof(IpcInterface) ||
            !ipc.init || !ipc.exit || !ipc.setApplication || !ipc.create || !ipc.destroy || !ipc.connect)
            return false;
        if (ipc.init() != Ok) return false;
        initialized = true;

        app.header = {0, ApplicationVersion, sizeof(Application)};
        app.callbacks.create = &Created;
        app.callbacks.destroy = &Destroyed;
        app.callbacks.suspend = &NoOperation;
        app.callbacks.resume = &NoOperation;
        app.callbacks.getVersion = [](Data* d) { return WriteText(d, "1.0"); };
        app.callbacks.getIntro = [](Handle, Data* d) { return WriteText(d, "SnowDesktop"); };
        app.callbacks.getDescription = [](Data* d) { return WriteText(d, "CPU temperature monitor"); };
        app.callbacks.getName = [](Data* d) { return WriteText(d, "SnowDesktop"); };
        app.callbacks.participantCreate = [](Handle, Handle, const void*, std::int32_t) { return Ok; };
        app.callbacks.participantDestroy = &ParticipantRemoved;
        app.callbacks.domainCreate = &DomainAdded;
        app.callbacks.domainDestroy = &DomainRemoved;
        app.callbacks.event = [](Handle, Handle, Handle, const Data*, const Data*) { return Ok; };
        if (ipc.setApplication(&app) != Ok) return false;

        const SessionInfo info{1, "SnowDesktop", "1.0", "CPU temperature monitor", "", "pipe://ipfsrv.public", ""};
        session = ipc.create(&info);
        return session != InvalidHandle && ipc.connect(session) == Ok;
    }

    void Close()
    {
        if (session != InvalidHandle) ipc.destroy(session);
        if (initialized) ipc.exit();
        if (library) FreeLibrary(library);
        if (ownsInterface) owner.store(nullptr);
        session = InvalidHandle;
        initialized = false;
        library = nullptr;
        ownsInterface = false;
        disconnected.store(false);
        const std::lock_guard lock(callbackMutex);
        primitive = nullptr;
        serverHandle = InvalidHandle;
        targets = {};
    }

    static Result Created(const Application* driverApi, Handle server, Handle* handle, const void*, std::int32_t)
    {
        auto* self = owner.load();
        if (!self || !driverApi || !handle || driverApi->header.version != ApplicationVersion ||
            driverApi->header.size < sizeof(Application) || !driverApi->primitive)
            return InvalidArgument;
        const std::lock_guard lock(self->callbackMutex);
        self->serverHandle = server;
        self->primitive = driverApi->primitive;
        *handle = ApplicationHandle;
        return Ok;
    }

    static Result Destroyed(Handle handle)
    {
        if (auto* self = owner.load(); self && handle == ApplicationHandle) self->disconnected.store(true);
        return Ok;
    }

    static Result NoOperation(Handle) { return Ok; }

    static Result DomainAdded(Handle handle, Handle participant, Handle domain,
        const DomainMetadata* metadata, std::int32_t)
    {
        auto* self = owner.load();
        if (!self || handle != ApplicationHandle || !metadata || metadata->type != ProcessorDomainType)
            return Ok;
        const std::lock_guard lock(self->callbackMutex);
        const Target target{participant, domain};
        if (std::find(self->targets.begin(), self->targets.end(), target) == self->targets.end())
        {
            const auto empty = std::find(self->targets.begin(), self->targets.end(), Target{});
            if (empty != self->targets.end()) *empty = target;
        }
        return Ok;
    }

    static Result DomainRemoved(Handle handle, Handle participant, Handle domain)
    {
        if (auto* self = owner.load(); self && handle == ApplicationHandle)
        {
            const std::lock_guard lock(self->callbackMutex);
            std::replace(self->targets.begin(), self->targets.end(), Target{participant, domain}, Target{});
        }
        return Ok;
    }

    static Result ParticipantRemoved(Handle handle, Handle participant)
    {
        if (auto* self = owner.load(); self && handle == ApplicationHandle)
        {
            const std::lock_guard lock(self->callbackMutex);
            for (auto& target : self->targets)
                if (target.participant == participant) target = {};
        }
        return Ok;
    }

    inline static std::atomic<Impl*> owner{nullptr};
    HMODULE library = nullptr;
    bool ownsInterface = false;
    bool initialized = false;
    Handle session = InvalidHandle;
    IpcInterface ipc{};
    Application app{};
    Clock::time_point nextAttempt{};
    std::atomic<bool> disconnected{false};
    std::mutex callbackMutex;
    Handle serverHandle = InvalidHandle;
    Primitive primitive = nullptr;
    std::array<Target, 16> targets{};
};

IntelCpuTemperature::IntelCpuTemperature() = default;
IntelCpuTemperature::~IntelCpuTemperature() = default;

std::optional<double> IntelCpuTemperature::Sample()
{
    if (!impl_) impl_ = std::make_unique<Impl>();
    return impl_->Sample();
}

void IntelCpuTemperature::Reset()
{
    impl_.reset();
}
}
