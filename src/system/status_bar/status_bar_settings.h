#pragma once
#include "status_bar_settings_types.h"

struct JsonValue;

namespace snowdesktop
{
template<class Visitor> void VisitStatusBarAppearanceRules(Visitor visit)
{
    visit("maximizedWindow", &StatusBarSettings::maximizedWindow);
    visit("appWindow", &StatusBarSettings::appWindow);
}

template<class Visitor> void VisitStatusBarStoredAppearanceRules(Visitor visit)
{
    VisitStatusBarAppearanceRules(visit);
    visit("noWindow", &StatusBarSettings::noWindow);
    visit("shellUi", &StatusBarSettings::legacyShellUi);
    visit("visibleWindow", &StatusBarSettings::legacyVisibleWindow);
}

template<class Visitor> void VisitStatusBarFlags(Visitor visit)
{
    visit("enabled", &StatusBarSettings::enabled);
    visit("showOnlyWhenSummoned", &StatusBarSettings::showOnlyWhenSummoned);
    visit("menu", &StatusBarSettings::menu);
    visit("quickSearch", &StatusBarSettings::quickSearch);
    visit("taskView", &StatusBarSettings::taskView);
    visit("foregroundAppName", &StatusBarSettings::foregroundAppName);
    visit("foregroundAppNameCentered", &StatusBarSettings::foregroundAppNameCentered);
    visit("showDesktop", &StatusBarSettings::showDesktop);
    visit("inputMethod", &StatusBarSettings::inputMethod);
    visit("inputMethodSystemPanel", &StatusBarSettings::inputMethodSystemPanel);
    visit("clockSystemPanel", &StatusBarSettings::clockSystemPanel);
    visit("clockShowSeconds", &StatusBarSettings::clockShowSeconds);
    visit("timeNotificationRightAligned", &StatusBarSettings::timeNotificationRightAligned);
    visit("controlCenterSystemPanel", &StatusBarSettings::controlCenterSystemPanel);
    visit("clock", &StatusBarSettings::clock);
    visit("tray", &StatusBarSettings::tray);
    visit("network", &StatusBarSettings::network);
    visit("volume", &StatusBarSettings::volume);
    visit("battery", &StatusBarSettings::battery);
    visit("controlCenter", &StatusBarSettings::controlCenter);
    visit("controlCenterSingleIcon", &StatusBarSettings::controlCenterSingleIcon);
    visit("notifications", &StatusBarSettings::notifications);
    visit("batteryPercentage", &StatusBarSettings::batteryPercentage);
    visit("cpu", &StatusBarSettings::cpu);
    visit("memory", &StatusBarSettings::memory);
    visit("gpu", &StatusBarSettings::gpu);
    visit("traffic", &StatusBarSettings::traffic);
    visit("processorPower", &StatusBarSettings::processorPower);
    visit("diskIo", &StatusBarSettings::diskIo);
    visit("cpuTemperature", &StatusBarSettings::cpuTemperature);
    visit("cpuPower", &StatusBarSettings::cpuPower);
    visit("cpuFrequency", &StatusBarSettings::cpuFrequency);
    visit("gpuTemperature", &StatusBarSettings::gpuTemperature);
    visit("gpuPower", &StatusBarSettings::gpuPower);
    visit("gpuFrequency", &StatusBarSettings::gpuFrequency);
    visit("audioControls", &StatusBarSettings::audioControls);
    visit("brightnessControls", &StatusBarSettings::brightnessControls);
    visit("wifiControls", &StatusBarSettings::wifiControls);
    visit("bluetoothControls", &StatusBarSettings::bluetoothControls);
    visit("mediaControls", &StatusBarSettings::mediaControls);
    visit("powerControls", &StatusBarSettings::powerControls);
}

template<class Visitor> void VisitStatusBarReadoutModes(Visitor visit)
{
    visit("cpuReadoutMode", &StatusBarSettings::cpuReadoutMode, true);
    visit("memoryReadoutMode", &StatusBarSettings::memoryReadoutMode, true);
    visit("gpuReadoutMode", &StatusBarSettings::gpuReadoutMode, true);
    visit("trafficReadoutMode", &StatusBarSettings::trafficReadoutMode, true);
    visit("processorPowerReadoutMode", &StatusBarSettings::processorPowerReadoutMode, true);
    visit("diskIoReadoutMode", &StatusBarSettings::diskIoReadoutMode, true);
}

void NormalizeStatusBarSettings(StatusBarSettings& value);

bool DecodeStatusBarSettings(const JsonValue& input, StatusBarSettings& output);

std::string EncodeStatusBarSettings(StatusBarSettings value);
}
