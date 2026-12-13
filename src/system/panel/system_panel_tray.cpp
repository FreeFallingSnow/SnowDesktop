#include "system_panel_model.h"
#include "common/l10n.h"
#include "system/tray/tray_order.h"
#include "system/tray/tray_presentation.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace snowdesktop
{
namespace
{
namespace ui = native_ui;
constexpr float PanelWidth = 208.f;
constexpr float PanelPadding = 10.f;
constexpr float PanelGap = 8.f;
constexpr float Cell = 36.f;
constexpr float Step = 38.f;
constexpr float HorizontalStep = Cell;
constexpr int Columns = 5;

constexpr float PanelHeight(int rows)
{
    return PanelPadding + Step * static_cast<float>(rows) + 8.f;
}

bool Contains(D2D1_RECT_F r, D2D1_POINT_2F p)
{
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}

bool Visible(D2D1_RECT_F r)
{
    return r.right > r.left && r.bottom > r.top;
}

D2D1_RECT_F Intersect(D2D1_RECT_F a, D2D1_RECT_F b)
{
    return {std::max(a.left, b.left), std::max(a.top, b.top),
        std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
}

bool OnPanel(const ui::Node& node, D2D1_RECT_F panel)
{
    return node.id.starts_with("tray:") && node.bounds.top >= panel.top && node.bounds.top < panel.bottom;
}

int NextTrayPanelId(const StatusBarSettings& settings)
{
    for (int id = 1; id <= kMaxTrayPanelId; ++id)
        if (std::ranges::find(settings.trayPanels, id, &TrayPanelSettings::id) == settings.trayPanels.end())
            return id;
    return 0;
}
}

void SystemPanelModel::Tray()
{
    const auto snapshot = source_.tray ? source_.tray() : tray::Snapshot{};
    struct Group
    {
        int id;
        bool horizontal;
        std::vector<const tray::Icon*> icons;
        float height = 0;
    };
    std::vector<Group> groups{{0, settings_.trayHorizontalScroll, {}}};
    for (const auto& panel : settings_.trayPanels)
        groups.push_back({panel.id, panel.horizontalScroll, {}});
    for (const auto& icon : snapshot.icons)
    {
        if ((icon.state & NIS_HIDDEN) || tray::DuplicatesControlCenter(icon) ||
            std::ranges::find(settings_.pinnedTrayItems, icon.persistentKey) != settings_.pinnedTrayItems.end())
            continue;
        const auto group = std::ranges::find(groups, tray::PanelForItem(settings_, icon.persistentKey), &Group::id);
        if (group != groups.end()) group->icons.push_back(&icon);
    }
    std::erase_if(groups, [](const Group& group) { return group.id != 0 && group.icons.empty(); });
    const wchar_t* notice = snapshot.degraded ? _LW("statusBar.trayUnavailable") :
        !snapshot.connected ? _LW("statusBar.trayConnecting") :
        groups.front().icons.empty() ? _LW("statusBar.trayEmpty") : nullptr;
    const auto rank = [this](const tray::Icon* icon) {
        return std::ranges::find(settings_.trayOrder, icon->persistentKey) - settings_.trayOrder.begin();
    };
    float contentHeight = -PanelGap;
    for (auto& group : groups)
    {
        std::ranges::stable_sort(group.icons, {}, rank);
        const auto count = static_cast<int>(group.icons.size());
        const int rows = group.horizontal ? (count > 0 ? 1 : 0) : (count + Columns - 1) / Columns;
        group.height = PanelHeight(rows);
        if (group.id == 0 && notice) group.height += 44.f;
        contentHeight += group.height + PanelGap;
    }

    const bool bottom = settings_.position == DockPosition::Bottom;
    if (bottom) std::ranges::reverse(groups);
    const float addHeight = PanelHeight(1);
    const float extra = trayDropPreview_ && NextTrayPanelId(settings_) != 0 ? addHeight + PanelGap : 0.f;
    const float viewportHeight = std::min(contentHeight, available_ - extra);
    const bool followBottom = bottom && scroll_ >= maxScroll_;
    maxScroll_ = contentHeight - viewportHeight;
    scroll_ = followBottom ? maxScroll_ : std::clamp(scroll_, 0.f, maxScroll_);
    const float viewportTop = bottom ? extra : 0.f;
    scene_.width = PanelWidth;
    scene_.height = viewportHeight + extra;
    scrollViewport_ = {0, viewportTop, PanelWidth, viewportTop + viewportHeight};
    trayPanelLayout_.clear();
    trayAddBounds_ = {};
    std::erase_if(trayHorizontalOffsets_, [this](const auto& entry) {
        return entry.first != 0 &&
            std::ranges::find(settings_.trayPanels, entry.first, &TrayPanelSettings::id) == settings_.trayPanels.end();
    });

    float top = viewportTop - scroll_;
    for (const auto& group : groups)
    {
        const D2D1_RECT_F bounds{0, top, PanelWidth, top + group.height};
        const auto visibleBounds = Intersect(bounds, scrollViewport_);
        const float contentWidth = HorizontalStep * static_cast<float>(group.icons.size());
        const float horizontalMax = group.horizontal ?
            std::max(0.f, contentWidth - (PanelWidth - 2 * PanelPadding)) : 0.f;
        auto& offset = trayHorizontalOffsets_[group.id];
        offset = std::clamp(offset, 0.f, horizontalMax);
        // Preserve the inset at a content endpoint. A side with more items
        // can show a partial icon all the way to the panel edge.
        const D2D1_RECT_F iconViewport{offset > 0 ? 0.f : PanelPadding, scrollViewport_.top,
            offset < horizontalMax ? PanelWidth : PanelWidth - PanelPadding, scrollViewport_.bottom};
        const float contentLeft = PanelPadding - offset;
        trayPanelLayout_.push_back({group.id, bounds, visibleBounds, iconViewport, horizontalMax});
        if (Visible(visibleBounds)) scene_.cards.push_back(visibleBounds);

        const auto firstIcon = scene_.nodes.size();
        int index = 0;
        for (const auto* icon : group.icons)
        {
            const float x = group.horizontal
                ? contentLeft + HorizontalStep * static_cast<float>(index)
                : PanelPadding + Step * static_cast<float>(index % Columns);
            const float y = top + PanelPadding + Step * static_cast<float>(group.horizontal ? 0 : index / Columns);
            auto& node = Add("tray:" + icon->key, ui::Role::Icon, {x, y, x + Cell, y + Cell}, L"", L"\uE8A5");
            node.clip = iconViewport;
            node.tooltip = tray::TooltipText(*icon);
            if (icon->width && icon->height && icon->Pixels().size() == static_cast<std::size_t>(icon->width) * icon->height)
            {
                auto bitmap = std::make_shared<ui::Image>();
                bitmap->width = icon->width;
                bitmap->height = icon->height;
                bitmap->stride = icon->width * 4;
                bitmap->pixels = icon->Pixels();
                node.image = std::move(bitmap);
            }
            ++index;
        }
        if (horizontalMax > 0.f && Visible(visibleBounds))
        {
            const auto row = Intersect(iconViewport, {iconViewport.left, top + PanelPadding,
                iconViewport.right, top + PanelPadding + Cell});
            if (Visible(row))
            {
                const float hiddenLeft = std::max(0.f, row.left - contentLeft);
                const float hiddenRight = std::max(0.f, contentLeft + contentWidth - row.right);
                scene_.horizontalScrollClips.push_back({firstIcon, scene_.nodes.size(), row,
                    hiddenLeft, hiddenLeft + hiddenRight});
            }
        }
        if (group.id == 0 && notice)
        {
            auto& label = Add("tray.notice", ui::Role::Text,
                {PanelPadding, bounds.bottom - 52.f, PanelWidth - PanelPadding, bounds.bottom - 12.f}, notice);
            label.clip = scrollViewport_;
            label.fontSize = 12;
            label.wrap = true;
        }
        top = bounds.bottom + PanelGap;
    }
    if (maxScroll_ > 0)
    {
        const auto axis = ScrollbarGeometry();
        Add("scrollbar", ui::Role::Scrollbar, {PanelWidth - 4, static_cast<float>(axis.thumbStart),
            PanelWidth - 2, static_cast<float>(axis.thumbEnd)});
    }
    if (extra > 0)
    {
        const float addTop = bottom ? 0.f : viewportHeight + PanelGap;
        trayAddBounds_ = {0, addTop, PanelWidth, addTop + addHeight};
        scene_.cards.push_back(trayAddBounds_);
        auto& add = Add("tray.addPanel", ui::Role::Text, trayAddBounds_, L"", L"\uF109");
        add.fluentGlyph = add.outlined = true;
        add.tooltip = add.accessibilityLabel = _LW("statusBar.trayPanelAdd");
    }
}

bool SystemPanelModel::SetTrayDropPreview(bool dragging)
{
    if (closed_ || action_ != StatusBarAction::Tray || trayDropPreview_ == dragging) return false;
    trayDropPreview_ = dragging;
    return true;
}

const SystemPanelModel::TrayPanelLayout* SystemPanelModel::TrayLayoutAt(D2D1_POINT_2F point) const
{
    if (closed_ || action_ != StatusBarAction::Tray) return nullptr;
    const auto panel = std::ranges::find_if(trayPanelLayout_, [point](const auto& layout) {
        return Contains(layout.visible, point);
    });
    return panel == trayPanelLayout_.end() ? nullptr : &*panel;
}

std::optional<int> SystemPanelModel::TrayPanelAt(D2D1_POINT_2F point) const
{
    if (const auto* panel = TrayLayoutAt(point)) return panel->id;
    return std::nullopt;
}

std::optional<bool> SystemPanelModel::TrayPanelHorizontal(int panelId) const
{
    if (closed_ || action_ != StatusBarAction::Tray) return std::nullopt;
    if (panelId == 0) return settings_.trayHorizontalScroll;
    const auto panel = std::ranges::find(settings_.trayPanels, panelId, &TrayPanelSettings::id);
    if (panel == settings_.trayPanels.end()) return std::nullopt;
    return panel->horizontalScroll;
}

void SystemPanelModel::SaveTraySettings(StatusBarSettings next)
{
    if (next == settings_) return;
    settings_ = std::move(next);
    const auto changed = source_.trayChanged;
    if (changed) changed(settings_);
    if (!closed_) Refresh(available_);
}

bool SystemPanelModel::SetTrayPanelHorizontal(int panelId, bool horizontal)
{
    const auto previous = TrayPanelHorizontal(panelId);
    if (!previous || *previous == horizontal) return false;
    auto next = settings_;
    if (panelId == 0) next.trayHorizontalScroll = horizontal;
    else std::ranges::find(next.trayPanels, panelId, &TrayPanelSettings::id)->horizontalScroll = horizontal;
    SaveTraySettings(std::move(next));
    return true;
}

bool SystemPanelModel::RemoveTrayPanel(int panelId)
{
    if (closed_ || action_ != StatusBarAction::Tray || panelId == 0) return false;
    auto next = settings_;
    if (!std::erase_if(next.trayPanels, [panelId](const auto& panel) { return panel.id == panelId; }))
        return false;
    // An unassigned identity belongs to the first panel, including identities
    // whose applications are temporarily offline. Keep the shared order.
    SaveTraySettings(std::move(next));
    return true;
}

bool SystemPanelModel::CanScrollTrayHorizontally(D2D1_POINT_2F point) const
{
    const auto* panel = TrayLayoutAt(point);
    return panel && panel->maximumHorizontalScroll > 0 && Contains(panel->iconViewport, point);
}

bool SystemPanelModel::ScrollTrayHorizontally(D2D1_POINT_2F point, float delta)
{
    if (!std::isfinite(delta) || !CanScrollTrayHorizontally(point)) return false;
    const auto* panel = TrayLayoutAt(point);
    auto& offset = trayHorizontalOffsets_[panel->id];
    const float next = std::clamp(offset + delta, 0.f, panel->maximumHorizontalScroll);
    if (next != offset)
    {
        offset = next;
        Refresh(available_);
    }
    return true;
}

bool SystemPanelModel::RevealTrayIcon(const ui::Node& node)
{
    const auto panel = std::ranges::find_if(trayPanelLayout_, [&](const auto& value) { return OnPanel(node, value.bounds); });
    if (panel == trayPanelLayout_.end()) return false;
    const auto portion = [](float start, float end, float clipStart, float clipEnd) {
        if (start < clipStart) return start - clipStart;
        if (end > clipEnd) return end - clipEnd;
        return 0.f;
    };
    auto& offset = trayHorizontalOffsets_[panel->id];
    const float x = std::clamp(offset + portion(node.bounds.left, node.bounds.right,
        node.clip.left, node.clip.right), 0.f, panel->maximumHorizontalScroll);
    const float y = std::clamp(scroll_ + portion(node.bounds.top, node.bounds.bottom,
        node.clip.top, node.clip.bottom), 0.f, maxScroll_);
    if (x == offset && y == scroll_) return false;
    offset = x;
    scroll_ = y;
    Refresh(available_);
    return true;
}

std::optional<SystemPanelModel::TrayDropTarget> SystemPanelModel::ResolveTrayDrop(
    std::string_view key, D2D1_POINT_2F point) const
{
    if (closed_ || action_ != StatusBarAction::Tray || !source_.tray) return std::nullopt;
    const auto* panel = TrayLayoutAt(point);
    const bool create = Contains(trayAddBounds_, point);
    if (!panel && !create) return std::nullopt;
    const auto snapshot = source_.tray();
    const int id = create ? NextTrayPanelId(settings_) : panel->id;
    const auto eligible = [&](const ui::Node& node) {
        if (!OnPanel(node, panel->bounds)) return false;
        const auto identity = std::string_view(node.id).substr(5);
        return std::ranges::any_of(snapshot.icons, [&](const tray::Icon& icon) {
            return icon.key == identity && !(icon.state & NIS_HIDDEN) && !icon.persistentKey.empty() &&
                !tray::DuplicatesControlCenter(icon) && tray::PanelForItem(settings_, icon.persistentKey) == id &&
                std::ranges::find(settings_.pinnedTrayItems, icon.persistentKey) == settings_.pinnedTrayItems.end();
        });
    };
    std::string_view before;
    D2D1_RECT_F indicator = create ? trayAddBounds_ : panel->visible;
    const ui::Node* last = nullptr;
    if (panel)
    {
        for (const auto& node : scene_.nodes)
        {
            if (!eligible(node)) continue;
            const auto visible = scene_.VisibleBounds(node);
            if (!Visible(visible))
            {
                if (last) { before = std::string_view(node.id).substr(5); break; }
                continue;
            }
            if (point.y < node.bounds.top ||
                (point.y < node.bounds.bottom && point.x < (node.bounds.left + node.bounds.right) / 2))
            {
                before = std::string_view(node.id).substr(5);
                indicator = {visible.left - 2, visible.top, visible.left, visible.bottom};
                last = nullptr;
                break;
            }
            last = &node;
        }
        if (last)
        {
            const auto visible = scene_.VisibleBounds(*last);
            indicator = {visible.right, visible.top, visible.right + 2, visible.bottom};
        }
    }
    if (indicator.right - indicator.left > 4.f && indicator.bottom - indicator.top > 4.f)
    {
        indicator.left += 3; indicator.right -= 3;
        indicator.top += 3; indicator.bottom -= 3;
    }
    TrayDropTarget target{settings_, indicator};
    if (create)
    {
        if (id == 0) return std::nullopt;
        target.settings.trayPanels.push_back({id, false, {}});
    }
    if (!tray::PlaceIcon(target.settings, snapshot, key, false, before, id)) return std::nullopt;
    return target;
}

std::optional<D2D1_RECT_F> SystemPanelModel::TrayDropIndicator(std::string_view key, D2D1_POINT_2F point) const
{
    const auto target = ResolveTrayDrop(key, point);
    return target ? std::optional(target->indicator) : std::nullopt;
}

bool SystemPanelModel::Drop(std::string_view key, D2D1_POINT_2F point)
{
    auto target = ResolveTrayDrop(key, point);
    if (!target) return false;
    SaveTraySettings(std::move(target->settings));
    return true;
}
}
