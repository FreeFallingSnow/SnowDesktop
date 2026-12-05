local M = {}
local center = { x = "center", y = "center" }

local function allowance(model)
    for _, account in ipairs(model.slots.quota.data or {}) do
        for _, window in ipairs(account.windows) do
            if window.chartable and window.left ~= nil then return account.name, window end
        end
    end
end

function M.size(context)
    local thickness = context.logicalSize.height
    if context.orientation == "vertical" then return math.max(27, math.min(48, thickness)) end
    return thickness < 22 and 53 or 66
end

function M.render(context, model)
    local width, height = layout.width(), layout.height()
    if width <= 1 or height <= 1 then return end
    local vertical = context.orientation == "vertical"
    local light = context.theme.mode == "light"
    local ink = light and 0x172436 or 0xF4F8FF
    local accent = light and 0x174BC4 or 0xA6C6FF
    local warning = light and 0xA63E27 or 0xFFAD9F
    local scale = context.dpi.scaleX
    local provider, window = allowance(model)
    local left = window and window.left
    local amount = left and l10n.formatNumber(left, { maximumFractionDigits = 0 }) .. "%" or "—"
    local radius = math.min(width, height) * (vertical and 0.42 or 0.28)
    local ringX, ringY = vertical and width * 0.5 or width * 0.23, height * 0.5
    local stroke = math.max(1, math.min(scale * 1.7, radius * 0.19))
    draw.arc(ringX, ringY, radius, -90, 360, stroke, ink, 0.24)
    if left and left > 0 then
        draw.arc(ringX, ringY, radius, -90, left * 3.6, stroke,
            left < 20 and warning or accent, 1)
    end
    local font = math.min(12 * scale, math.min(width, height) * (vertical and 0.29 or 0.53))
    draw.text(vertical and ringX or width * 0.67, ringY, amount, font, ink,
        vertical and radius * 1.8 or width * 0.56, true, true, height, 1, nil, center)

    local title = l10n.tr("lua_widget.magpie_dashboard.name")
    local hint = window and provider .. " · " .. window.label .. " · " .. amount or title
    local dock = context.surface == "dock"
    interaction.region({
        key = "magpie.bar", shape = { type = "rect", x = 0, y = 0, width = width, height = height },
        tooltip = hint, cursor = "hand",
        events = dock and { click = { id = "details.dock" } } or nil,
        accessibility = { label = hint, role = "button" },
        focusable = dock,
    })
end

return M
