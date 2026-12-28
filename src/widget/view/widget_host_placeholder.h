#pragma once

#include "common/l10n.h"
#include "widget/runtime/widget_host_state.h"

namespace snowdesktop::widget_runtime
{

struct WidgetHostPlaceholderText
{
    const char* title;
    const char* message;
};

constexpr WidgetHostPlaceholderText WidgetHostPlaceholderTextFor(
    WidgetHostStateKind kind, PackageImageQuota quota = PackageImageQuota::None) noexcept
{
    switch (kind)
    {
    case WidgetHostStateKind::PackageMissing:
        return {L10N_KEY("app.widget.missing_component"), L10N_KEY("app.widget.missing_local_hint")};
    case WidgetHostStateKind::HostUpdateRequired:
        return {L10N_KEY("app.widget.placeholder.update_title"), L10N_KEY("app.widget.placeholder.feature_required")};
    case WidgetHostStateKind::PermissionPending:
        return {L10N_KEY("app.widget.placeholder.permission_title"), L10N_KEY("app.widget.placeholder.permission_pending")};
    case WidgetHostStateKind::PermissionDenied:
        return {L10N_KEY("app.widget.placeholder.permission_title"), L10N_KEY("app.widget.placeholder.permission_denied")};
    case WidgetHostStateKind::QuotaExceeded:
        return {L10N_KEY("app.widget.placeholder.quota_title"), L10N_KEY("app.widget.placeholder.quota_body")};
    case WidgetHostStateKind::PackageImageQuotaExceeded:
        switch (quota)
        {
        case PackageImageQuota::SingleImage:
            return {L10N_KEY("app.widget.placeholder.quota_title"), L10N_KEY("app.widget.placeholder.image_quota_single")};
        case PackageImageQuota::PixelBytes:
            return {L10N_KEY("app.widget.placeholder.quota_title"), L10N_KEY("app.widget.placeholder.image_quota_pixels")};
        case PackageImageQuota::EncodedBytes:
            return {L10N_KEY("app.widget.placeholder.quota_title"), L10N_KEY("app.widget.placeholder.image_quota_encoded")};
        default:
            return {L10N_KEY("app.widget.placeholder.quota_title"), L10N_KEY("app.widget.placeholder.quota_body")};
        }
    case WidgetHostStateKind::RuntimeSuspended:
        return {L10N_KEY("app.widget.placeholder.runtime_title"), L10N_KEY("app.widget.placeholder.runtime_suspended")};
    case WidgetHostStateKind::LoadFailed:
        return {L10N_KEY("settings.widget.loadFailed"), L10N_KEY("app.widget.placeholder.load_failed")};
    case WidgetHostStateKind::Ready:
        return {L10N_KEY("settings.widget.loadFailed"), ""};
    }
    return {L10N_KEY("settings.widget.loadFailed"), ""};
}

} // namespace snowdesktop::widget_runtime
