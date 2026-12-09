#pragma once

#include "system/calendar/calendar_feishu_types.h"

#include <functional>
#include <memory>
#include <optional>
#include <winrt/Microsoft.UI.Xaml.h>

namespace snowdesktop::winui
{
class FeishuCalendarPresenter
{
public:
    using Localizer = std::function<std::wstring(std::string_view)>;
    using Snapshot = std::function<std::optional<calendar::FeishuSnapshot>(std::uint64_t)>;
    using Submit = std::function<calendar::FeishuResult(calendar::FeishuCommand)>;
    FeishuCalendarPresenter(const winrt::Microsoft::UI::Xaml::Style&, Localizer localize, Snapshot snapshot, Submit submit);
    ~FeishuCalendarPresenter();
    winrt::Microsoft::UI::Xaml::FrameworkElement Content() const;
    winrt::Microsoft::UI::Xaml::FrameworkElement FocusTarget() const;
    void Refresh();
    void Localize();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
