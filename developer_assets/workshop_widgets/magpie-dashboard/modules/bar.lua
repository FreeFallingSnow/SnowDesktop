local readings = module.require("modules/readouts.lua")
local controls = module.require("modules/ui.lua")
local M = {}
local center = { x = "center", y = "center" }

local function eligibleQuota(id, account, model, now)
    if id == "balance" then return account.balance ~= nil end
    if id == "pace" then return readings.pace(account, model, now) ~= nil end
    return readings.window(account) ~= nil
end

local function entries(model)
    local list = {}
    if model.barSeconds == 0 then
        if model.barReadouts[1] then list[1] = { id = model.barReadouts[1] } end
        return list
    end

    local accounts, now = readings.accounts(model), time.now()
    for _, id in ipairs(model.barReadouts) do
        local source = readings.sources[id]
        if source == "quota" then
            for _, account in ipairs(accounts) do
                if eligibleQuota(id, account, model, now) then
                    list[#list + 1] = { id = id, account = account }
                    if not model.barRotateAccounts then break end
                end
            end
        else
            local data = model.slots[source].data
            if data and (id ~= "route" or data[1])
                and (id ~= "cost" or data.cost ~= nil) and (id ~= "cache" or data.hit ~= nil) then
                list[#list + 1] = { id = id }
            end
        end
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
    if thickness >= 40 then return 118 end
    if thickness >= 28 then return 100 end
    return thickness < 22 and 72 or 84
end

local function fit(text, size, width, minimum, bold)
    if width <= 2 then return nil end
    local measured = draw.measureText(text, size, 0, bold).width
    if measured > 0 then size = size * math.min(1, (width - 1) / measured) end
    if size >= minimum then return size end
end


local function ring(x, y, radius, stroke, reading, ink, color)
    draw.arc(x, y, radius, -90, 360, stroke, ink, 0.28)
    if reading.progress > 0 then
        draw.arc(x, y, radius, -90, reading.progress * 360, stroke, color, 1)
    end
end

local function quotaReading(width, height, scale, vertical, reading, label, ink, color)
    local x, y = width / 2, height / 2
    local wide = not vertical and width >= 110 * scale and height >= 40 * scale
    local edge = 4 * scale
    local gap = 6 * scale
    local value = reading.short
    local wideRadius = 12.5 * scale
    local widthInside = 2 * wideRadius - 2 * scale
    local innerFont = wide and fit(value, 10 * scale, widthInside, 6 * scale, true)
    if innerFont then
        local radius = wideRadius
        local available = width - 2 * edge - 2 * radius - gap
        local labelSize = fit(label, 11 * scale, available, 9 * scale, true)
        if not labelSize then
            label = reading.label
            labelSize = fit(label, 10.5 * scale, available, 8.5 * scale, false)
        end
        if labelSize then
            local labelWidth = math.ceil(draw.measureText(label, labelSize, 0, true).width) + scale
            x = (width - (2 * radius + gap + labelWidth)) / 2 + radius
            draw.text(x + radius + gap, y, label, labelSize, ink,
                labelWidth, true, true, height, 1, nil, { y = "center" })
        end
        ring(x, y, radius, 1.5 * scale, reading, ink, color)
        draw.text(x, y, value, innerFont, color, widthInside, true, true, height, 1, nil, center)
        return
    end

    local radius = math.min(5.5 * scale, height * 0.21, width * 0.13)
    local wanted = math.min(12 * scale, height * 0.49)
    if vertical then
        local font = fit(value, wanted, width - 2 * edge, 7 * scale, true)
        if not font then return end
        local designHeight = 2 * radius + 3 * scale + font * 1.2
        local top = (height - designHeight) / 2
        ring(width / 2, top + radius, radius, 1.3 * scale, reading, ink, color)
        draw.text(width / 2, top + 2 * radius + 3 * scale + font * 0.6, value, font, color,
            width - 2 * edge, true, true, height, 1, nil, center)
        return
    end

    local available = width - 2 * edge - 2 * radius - gap
    local font = fit(value, wanted, available, 7 * scale, true)
    if not font then
        local textWidth = width - 2 * scale
        font = fit(value, wanted, textWidth, 6 * scale, true)
        if font then draw.text(width / 2, y, value, font, color, textWidth, true, true, height, 1, nil, center) end
        return
    end
    local valueWidth = math.ceil(draw.measureText(value, font, 0, true).width) + scale
    local labelSize = reading.accountName and fit(label, math.min(10.5 * scale, height * 0.45),
        available - valueWidth - gap, 8.8 * scale, false)
    local labelWidth = labelSize and (math.ceil(draw.measureText(label, labelSize, 0, false).width) + scale) or 0
    local span = 2 * radius + gap + valueWidth + (labelSize and (labelWidth + gap) or 0)
    x = (width - span) / 2
    ring(x + radius, y, radius, 1.3 * scale, reading, ink, color)
    local left = x + 2 * radius + gap
    draw.text(left, y, value, font, color, valueWidth, true, true, height, 1, nil, { y = "center" })
    if labelSize then
        draw.text(left + valueWidth + gap, y, label, labelSize, ink,
            labelWidth, false, true, height, 0.88, nil, { y = "center" })
    end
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
        or { label = title, value = "—", short = "—", data = true,
            tooltip = l10n.tr("lua_widget.magpie_dashboard.no_readings") }
    local color = reading.error and warning or ({ warning = warning, positive = positive, accent = accent })[reading.tone] or ink
    local label = reading.accountName or reading.label
    if reading.progress then
        quotaReading(width, height, scale, vertical, reading, label, ink, color)
    elseif reading.data and reading.short == "—" then
        local message = reading.value
        if message == "—" then message = l10n.tr("lua_widget.magpie_dashboard.no_readings") end
        local available = width - 8 * scale
        local font = fit(message, math.min(10.5 * scale, height * 0.48), available, 8 * scale, false)
        if font then draw.text(width / 2, height / 2, message, font, ink, available, false, true, height, 0.85, nil, center) end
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
