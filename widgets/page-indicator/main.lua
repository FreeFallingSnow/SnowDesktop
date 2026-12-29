local pages

local function setup()
    pages = data.subscribe("desktop.pages", { whenHidden = "pause" })
    return {}
end

local function dispose()
    if pages then pages:unsubscribe() end
    pages = nil
end

local padding = 4
local dotPitch = 11
local desktopDotPitch = 17
local barPageLimit = 12

local function pageState()
    local snapshot = pages and pages:value()
    if snapshot and snapshot.available then return snapshot.value end
end

local function measureBar()
    local view = pageState()
    if not view then return 0 end
    local count, fixed = view.count, view.fixedCount
    if count == 0 then return 0 end
    return 2 * padding + (fixed + math.min(count - fixed, barPageLimit)) * dotPitch
end

local function displayLabel(page)
    local name = page.name
    if name == "" then
        name = l10n.tr("lua_widget.page_indicator.page", tostring(page.index))
    end
    return l10n.tr("lua_widget.page_indicator.display", tostring(page.displayIndex), name)
end

local function render(context, desktop)
    local view = pageState()
    if not view or view.count == 0 then return end
    local count, fixed, active = view.count, view.fixedCount, view.activeIndex

    local width, height = layout.width(), layout.height()
    local vertical = desktop and height > width or context.orientation == "vertical"
    local length, thickness = vertical and height or width, vertical and width or height
    local scale = vertical and context.dpi.scaleY or context.dpi.scaleX
    local available = length - 2 * padding * scale
    if available <= 0 or thickness <= 0 then return end

    local pageCount = count - fixed
    local minimumPages = math.min(3, pageCount)
    local pitch = math.min((desktop and desktopDotPitch or dotPitch) * scale, available / (fixed + minimumPages))
    local limit = desktop and 48 or barPageLimit
    local shown = math.min(pageCount, limit, math.max(minimumPages, math.floor(available / pitch) - fixed))
    local first = math.max(fixed + 1, math.min(active - math.floor(shown / 2), count - shown + 1))
    local last = first + shown - 1
    local start = (length - (fixed + shown) * pitch) / 2
    local theme = widget.theme()
    local darkForeground = theme and theme.contentTheme == 1
    local foreground = darkForeground and 0x18212D or 0xFFFFFF

    local function renderDot(index, center, fixedDot, atClippedEnd)
        local page = view.pages[index]
        local selected = page.active
        local clickable = not fixedDot and not selected
        local key = "page-" .. page.id
        local x, y = center, thickness / 2
        if vertical then x, y = y, x end

        local radius = math.min(pitch * (desktop and 0.41 or 0.30), thickness * 0.27)
        if radius < 0.5 then return end
        local hovered = interaction.isHovered(key)
        if fixedDot or selected then
            draw.circle(x, y, radius, foreground, fixedDot and 0.62 or 1)
        else
            local ring = radius * (atClippedEnd and 0.53 or 0.83)
            local stroke = math.min((desktop and 1.7 or 1.25) * scale, ring)
            if hovered or interaction.isPressed(key) then
                draw.circle(x, y, radius, foreground, 0.19)
            end
            draw.arc(x, y, ring, 0, 360, stroke, foreground, hovered and 1 or 0.78)
        end

        local label = displayLabel(page)
        local crossSize = desktop and math.min(thickness, math.max(pitch, 16 * scale)) or thickness
        local anchorRadius = radius + scale
        interaction.region({
            key = key,
            shape = { type = "rect", x = x - (vertical and crossSize or pitch) / 2,
                y = y - (vertical and pitch or crossSize) / 2,
                width = vertical and crossSize or pitch, height = vertical and pitch or crossSize },
            cursor = clickable and "hand" or "default",
            events = clickable and { click = { id = "page.jump", value = { pageId = page.id, revision = view.revision } } } or nil,
            tooltip = label,
            tooltipAnchor = desktop and { x = x - anchorRadius, y = y - anchorRadius,
                width = 2 * anchorRadius, height = 2 * anchorRadius } or nil,
            accessibility = { role = clickable and "button" or "text", label = label },
        })
    end

    for index = 1, fixed do
        renderDot(index, start + (index - 0.5) * pitch, true, false)
    end
    start = start + fixed * pitch
    for index = first, last do
        local atClippedEnd = (index == first and first > fixed + 1) or (index == last and last < count)
        renderDot(index, start + (index - first + 0.5) * pitch, false, atClippedEnd)
    end
end

local function event(context, _, value)
    if not context.preview and value.kind == "action" and value.id == "page.jump" and value.value then
        task.start("desktop.pages.switch", value.value)
    end
end

local function renderBar(context)
    render(context, false)
end

return widget.define({
    useCustomStyle = true,
    bg = 0x000000,
    border = 0x000000,
    alpha = 0,
    borderAlpha = 0,
    gradientEndA = 0,
    settings = {
        presets = {
            {
                id = "transparent",
                label = l10n.tr("lua_widget.page_indicator.transparent_theme"),
                default = true,
                values = {
                    bg = 0x000000,
                    border = 0x000000,
                    alpha = 0,
                    borderAlpha = 0,
                    gradientEndA = 0,
                    glassEnabled = false,
                    acrylicEnabled = false,
                    edgeHighlightEnabled = false,
                },
            },
        },
    },
    render = function(context) render(context, true) end,
    setup = setup,
    dispose = dispose,
    event = event,
    statusBar = { mode = "placement", size = measureBar, render = renderBar },
    dock = { size = measureBar, render = renderBar },
})
