#include "system_battery_details.h"

#include <windows.h>
#include <setupapi.h>
#include <winioctl.h>
#include <initguid.h>
#include <poclass.h>

#include <cstddef>
#include <vector>

namespace snowdesktop::system_control
{
namespace
{
struct DeviceSet
{
    HDEVINFO handle;
    ~DeviceSet() { SetupDiDestroyDeviceInfoList(handle); }
};

struct BatteryDevice
{
    HANDLE handle;
    ~BatteryDevice() { CloseHandle(handle); }
};

template<class Input, class Output>
bool Query(HANDLE device, DWORD code, Input& input, Output& output)
{
    DWORD returned = 0;
    return DeviceIoControl(device, code, &input, sizeof(input),
        &output, sizeof(output), &returned, nullptr) && returned == sizeof(output);
}

SystemBatteryDetails ReadDetails(HANDLE device, ULONG tag,
    const BATTERY_INFORMATION& info)
{
    SystemBatteryDetails details;
    const bool absolute = !(info.Capabilities & BATTERY_CAPACITY_RELATIVE);
    if (absolute && info.DesignedCapacity && info.DesignedCapacity != BATTERY_UNKNOWN_CAPACITY)
        details.designMilliwattHours = info.DesignedCapacity;
    if (absolute && info.FullChargedCapacity && info.FullChargedCapacity != BATTERY_UNKNOWN_CAPACITY)
        details.fullMilliwattHours = info.FullChargedCapacity;
    if (info.CycleCount && info.CycleCount != BATTERY_UNKNOWN_CAPACITY)
        details.cycleCount = info.CycleCount;

    BATTERY_WAIT_STATUS wait{};
    wait.BatteryTag = tag;
    BATTERY_STATUS status{};
    if (Query(device, IOCTL_BATTERY_QUERY_STATUS, wait, status))
    {
        if (absolute && status.Capacity != BATTERY_UNKNOWN_CAPACITY)
            details.remainingMilliwattHours = status.Capacity;
        if (absolute && static_cast<ULONG>(status.Rate) != BATTERY_UNKNOWN_RATE)
            details.powerWatts = status.Rate / 1000.0;
        if (status.Voltage && status.Voltage != BATTERY_UNKNOWN_VOLTAGE)
            details.voltageVolts = status.Voltage / 1000.0;
        if (details.powerWatts && details.voltageVolts)
            details.currentAmps = *details.powerWatts / *details.voltageVolts;
    }

    BATTERY_QUERY_INFORMATION query{tag, BatteryTemperature, 0};
    ULONG temperature = 0;
    if (Query(device, IOCTL_BATTERY_QUERY_INFORMATION, query, temperature) &&
        temperature >= 1732 && temperature <= 4732)
        details.temperatureCelsius = temperature / 10.0 - 273.15;
    return details;
}
}

SystemBatteryDetails ReadSystemBatteryDetails()
{
    const auto devices = SetupDiGetClassDevsW(&GUID_DEVICE_BATTERY, nullptr,
        nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devices == INVALID_HANDLE_VALUE) return {};
    const DeviceSet deviceSet{devices};
    std::optional<SystemBatteryDetails> result;
    for (DWORD index = 0;; ++index)
    {
        SP_DEVICE_INTERFACE_DATA interfaceData{};
        interfaceData.cbSize = sizeof(interfaceData);
        if (!SetupDiEnumDeviceInterfaces(devices, nullptr, &GUID_DEVICE_BATTERY,
                index, &interfaceData))
            return GetLastError() == ERROR_NO_MORE_ITEMS ? result.value_or(SystemBatteryDetails{}) : SystemBatteryDetails{};
        DWORD bytes = 0;
        SetupDiGetDeviceInterfaceDetailW(devices, &interfaceData, nullptr, 0, &bytes, nullptr);
        if (bytes < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
        std::vector<std::byte> buffer(bytes);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
        detail->cbSize = sizeof(*detail);
        if (!SetupDiGetDeviceInterfaceDetailW(devices, &interfaceData, detail, bytes, nullptr, nullptr))
            continue;
        const auto device = CreateFileW(detail->DevicePath, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (device == INVALID_HANDLE_VALUE) continue;
        const BatteryDevice battery{device};
        ULONG timeout = 0;
        ULONG tag = BATTERY_TAG_INVALID;
        if (!Query(device, IOCTL_BATTERY_QUERY_TAG, timeout, tag) || tag == BATTERY_TAG_INVALID)
            continue;
        BATTERY_QUERY_INFORMATION query{tag, BatteryInformation, 0};
        BATTERY_INFORMATION info{};
        if (!Query(device, IOCTL_BATTERY_QUERY_INFORMATION, query, info) ||
            !(info.Capabilities & BATTERY_SYSTEM_BATTERY) || (info.Capabilities & BATTERY_IS_SHORT_TERM))
            continue;
        if (result) return {};
        result = ReadDetails(device, tag, info);
    }
}
}
