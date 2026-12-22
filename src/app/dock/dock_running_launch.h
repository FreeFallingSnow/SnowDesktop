#pragma once

#include <string>

struct DockRunningAppInfo;

std::wstring DockRunningApplicationLaunchPath(const DockRunningAppInfo& app);
