#pragma once

#include "calendar_page_actions.h"

#include <memory>
#include <winrt/Microsoft.UI.Xaml.h>

namespace snowdesktop::winui
{
class FeishuExtrasPresenter
{
public:
    using Localizer = std::function<std::wstring(std::string_view)>;
    using Submit = std::function<bool(calendar::FeishuExtraCommand)>;

    FeishuExtrasPresenter(Localizer localize, Submit submit);
    ~FeishuExtrasPresenter();
    winrt::Microsoft::UI::Xaml::FrameworkElement Content() const;
    void Localize();
    void Update(const calendar::FeishuSnapshot& state);

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
}
