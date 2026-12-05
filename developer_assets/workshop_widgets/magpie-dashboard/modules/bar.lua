local readings = module.require("modules/readouts.lua")
local controls = module.require("modules/ui.lua")
local M = {}
local center = { x = "center", y = "center" }

local function entries(model)
    local list = {}
    local accounts = model.barSeconds > 0 and model.barRotateAccounts and readings.accounts(model) or {}
    for _, id in ipairs(model.barReadouts) do
        local initialCount = #list
        if readings.sources[id] == "quota" then
            for _, account in ipairs(accounts) do
                local window = readings.window(account)
                if (id == "balance" and account.balance) or (id ~= "balance" and window) then
                    list[#list + 1] = { id = id, account = account }
                end
            end
        end
        if #list == initialCount then list[#list + 1] = { id = id } end
    end
    return list
end

function M.advance(model)
    local count = #entries(model)
    if count < 2 then return false end
    model.barIndex = model.barIndex % count + 1
    return true
end

function M.size(context)
    local thickness = context.logicalSize.height
    if context.orientation == "vertical" then return math.max(28, math.min(48, thickness)) end
    return thickness < 22 and 72 or 92
end

function M.render(context, model)
    local width, height = layout.width(), layout.height()
    if width <= 1 or height <= 1 then return end
    local vertical = context.orientation == "vertical"
    local light = context.theme.mode == "light"
    local ink = light and 0x172436 or 0xF4F8FF
    local accent = light and 0x174BC4 or 0xA6C6FF
    local warning = light and 0xA63E27 or 0xFFAD9F
    local positive = light and 0x166446 or 0x8DE0BC
    local scale = context.dpi.scaleX
    local labels, items = readings.labels(), entries(model)
    local title = l10n.tr("lua_widget.magpie_dashboard.name")
    local entry = #items > 0 and items[(model.barIndex - 1) % #items + 1]
    local reading = entry and readings.get(entry.id, model, labels[entry.id], time.now(), entry.account)
        or { label = title, short = "—", tooltip = title }
    local color = reading.error and warning or ({ warning = warning, positive = positive, accent = accent })[reading.tone] or ink
    local label = reading.accountName or reading.label
    if reading.progress then
        local radius = math.min(width, height) * 0.43
        local x = vertical and width / 2 or radius + 4 * scale
        local y = height / 2
        local stroke = math.max(1, math.min(scale * 1.7, radius * 0.2))
        draw.arc(x, y, radius, -90, 360, stroke, ink, 0.24)
        if reading.progress > 0 then
            draw.arc(x, y, radius, -90, reading.progress * 360, stroke, color, 1)
        end
        local thin = height < 20 * scale
        local ringText = thin and reading.short:gsub("%%$", "") or reading.short
        local textWidth = radius * 1.86
        local font = math.min(12 * scale, radius * 0.93)
        local measured = draw.measureText(ringText, font, 0, true).width
        if measured > 0 then font = font * math.min(1, (textWidth - scale) / measured) end
        draw.text(x, y, ringText, font, color, textWidth, true, true, height, 1, nil, center)
        if not vertical then
            local left = x + radius + 5 * scale
            local available = width - left - 3 * scale
            local twoLines = height >= 32 * scale and reading.accountName ~= nil
            draw.text(left, twoLines and height * 0.36 or y, label,
                math.min(11 * scale, height * 0.48), ink, available, twoLines, true,
                height, 1, nil, { y = "center" })
            if twoLines then
                draw.text(left, height * 0.71, reading.label, 8.5 * scale, ink,
                    available, false, true, height, 0.76, nil, { y = "center" })
            end
        end
    else
        local font = math.min(12 * scale, height * 0.41)
        if vertical then font = math.min(font, width * 0.29) end
        draw.text(width / 2, height * 0.29, label, math.min(9 * scale, height * 0.32), ink,
            width - 4 * scale, false, true, height, 0.85, nil, center)
        draw.text(width / 2, height * 0.70, reading.short, font, color,
            width - 4 * scale, true, true, height, 1, nil, center)
    end

    local hint = reading.tooltip
    if reading.error then
        local copy = controls.labels()
        hint = hint .. "\n" .. (copy[reading.error] or "")
    end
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
