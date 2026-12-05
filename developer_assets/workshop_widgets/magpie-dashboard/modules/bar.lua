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
                if (id == "balance" and account.balance)
                    or (id == "remaining" and (window or account.balance))
                    or (id == "pace" and window) then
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
    if thickness >= 44 and context.surface == "dock" then return 124 end
    if thickness >= 28 then return 104 end
    return thickness < 22 and 76 or 88
end

local function fit(text, size, width, minimum, bold)
    if width <= 2 then return nil end
    local measured = draw.measureText(text, size, 0, bold).width
    if measured > 0 then size = size * math.min(1, (width - 1) / measured) end
    if size >= minimum then return size end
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
        local radius = math.min(width, height, 45 * scale) * 0.43
        local available = width - radius * 2 - 12 * scale
        local wideDock = context.surface == "dock" and not vertical
            and height >= 44 * scale and width >= 112 * scale
        local labelSize
        if not vertical then
            local desired = math.min(11 * scale, height * 0.47)
            local minimum = math.min(desired, 8.8 * scale)
            labelSize = fit(label, desired, available, minimum, wideDock)
            if not labelSize then
                label = reading.label
                labelSize = fit(label, desired, available, minimum, false)
                wideDock = false
            end
        end
        local x = labelSize and radius + 4 * scale or width / 2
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
        if labelSize then
            local left = x + radius + 5 * scale
            local subtitle = wideDock and reading.accountName
                and fit(reading.label, 9 * scale, available, 8 * scale, false)
            draw.text(left, subtitle and height * 0.37 or y, label, labelSize,
                ink, available, wideDock, true, height, 1, nil, { y = "center" })
            if subtitle then
                draw.text(left, height * 0.70, reading.label, subtitle, ink,
                    available, false, true, height, 0.76, nil, { y = "center" })
            end
        end
    else
        local available = width - 6 * scale
        local heightForTwoLines = height >= 32 * scale and (vertical or width >= 112 * scale)
        local font = fit(reading.short, math.min(13 * scale, height * 0.52, width * 0.28),
            available, 6 * scale, true)
        local caption = heightForTwoLines and fit(label, 9 * scale, available, 8 * scale, false)
        if caption then
            draw.text(width / 2, height * 0.28, label, caption, ink, available, false, true, height, 0.85, nil, center)
        end
        draw.text(width / 2, caption and height * 0.69 or height / 2, font and reading.short or "—",
            font or math.min(10 * scale, height * 0.5), color, available, true, true, height, 1, nil, center)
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
