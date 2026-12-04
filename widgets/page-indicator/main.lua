local host = ...

local padding = 4
local groupGap = 4
local dotPitch = 11
local barPageLimit = 12

local function pageState(context)
    if context.preview then return 5, 2, 4, 0 end
    if host then return host.state() end
    return 0, 0, 0, 0
end

local function measureBar(context)
    local count, fixed = pageState(context)
    if count == 0 then return 0 end
    local gap = fixed > 0 and groupGap or 0
    return 2 * padding + gap + (fixed + math.min(count - fixed, barPageLimit)) * dotPitch
end

local function displayLabel(index, screen, visible, preview)
    local name = not preview and host and host.name(index)
    if not name or name == "" then
        name = l10n.tr("lua_widget.page_indicator.page", tostring(index))
    end
    if visible then
        return l10n.tr("lua_widget.page_indicator.showing", tostring(screen), name)
    end
    return l10n.tr("lua_widget.page_indicator.switch", tostring(screen), name)
end

local function render(context)
    local count, fixed, active, revision = pageState(context)
    if count == 0 then return end

    local vertical = context.orientation == "vertical"
    local width, height = layout.width(), layout.height()
    local length, thickness = vertical and height or width, vertical and width or height
    local scale = vertical and context.dpi.scaleY or context.dpi.scaleX
    local available = length - 2 * padding * scale
    if available <= 0 or thickness <= 0 then return end

    local gap = fixed > 0 and math.min(groupGap * scale, available * 0.1) or 0
    local pageCount = count - fixed
    local minimumPages = math.min(3, pageCount)
    local pitch = math.min(dotPitch * scale, (available - gap) / (fixed + minimumPages))
    local limit = context.surface == "desktop" and 48 or barPageLimit
    local shown = math.min(pageCount, limit, math.max(minimumPages, math.floor((available - gap) / pitch) - fixed))
    local first = math.max(fixed + 1, math.min(active - math.floor(shown / 2), count - shown + 1))
    local last = first + shown - 1
    local start = (length - (fixed + shown) * pitch - gap) / 2
    local theme = widget.theme()
    local foreground = theme and theme.contentTheme == 1 and 0x18212D or 0xFFFFFF

    local function renderDot(index, center, fixedDot, atClippedEnd)
        local selected = index == active
        local clickable = not fixedDot and not selected
        local key = "page-" .. index
        local x, y = center, thickness / 2
        if vertical then x, y = y, x end

        local radius = math.min(pitch * 0.30, thickness * 0.23)
        if radius < 0.5 then return end
        local hovered = interaction.isHovered(key)
        if fixedDot or selected then
            draw.circle(x, y, radius, foreground, fixedDot and 0.62 or 1)
        else
            local ring = radius * (atClippedEnd and 0.53 or 0.83)
            if hovered or interaction.isPressed(key) then
                draw.circle(x, y, radius, foreground, 0.19)
            end
            draw.arc(x, y, ring, 0, 360, math.min(1.25 * scale, ring), foreground, hovered and 1 or 0.78)
        end

        local label = displayLabel(index, fixedDot and index or fixed + 1, not clickable, context.preview)
        interaction.region({
            key = key,
            shape = { type = "rect", x = vertical and 0 or x - pitch / 2, y = vertical and y - pitch / 2 or 0,
                width = vertical and thickness or pitch, height = vertical and pitch or thickness },
            cursor = clickable and "hand" or "default",
            events = clickable and { click = { id = "page.jump", value = { index = index, revision = revision } } } or nil,
            tooltip = label,
            accessibility = { role = clickable and "button" or "text", label = label },
        })
    end

    for index = 1, fixed do
        renderDot(index, start + (index - 0.5) * pitch, true, false)
    end
    start = start + fixed * pitch + gap
    for index = first, last do
        local atClippedEnd = (index == first and first > fixed + 1) or (index == last and last < count)
        renderDot(index, start + (index - first + 0.5) * pitch, false, atClippedEnd)
    end
end

local function event(context, _, value)
    if host and not context.preview and value.kind == "action" and value.id == "page.jump" and value.value then
        host.jump(value.value.index, value.value.revision)
    end
end

return widget.define({
    render = render,
    event = event,
    statusBar = { mode = "placement", size = measureBar, render = render },
    dock = { size = measureBar, render = render },
})
