local readings = module.require("modules/readouts.lua")
local controls = module.require("modules/ui.lua")
local M = {}
local center = { x = "center", y = "center" }

local function quotaReading(window)
    if window.unlimited then
        return "∞", l10n.tr("lua_widget.magpie_dashboard.unlimited"), 1
    end
    local percent = window.left
    local value = readings.number(percent) .. "%"
    if percent > 0 and percent < 1 then value = "<1%"
    elseif percent < 100 and percent > 99 then value = ">99%" end
    return value, readings.number(percent, 1) .. "%", percent / 100
end

local function addAccountChoices(choices, account, name, group, balanceLabel)
    local primary, finite, unlimited
    local preferred = readings.window(account)
    local duplicates = {}
    for _, window in ipairs(account.windows) do
        if window.left ~= nil or window.unlimited then
            local key = group .. "/q" .. readings.orderKey(window.historyLabel .. "\n" .. (window.family or ""))
            duplicates[key] = (duplicates[key] or 0) + 1
            local index = duplicates[key]
            local period = readings.windowTitle(window)
            if index > 1 then
                key = key .. "." .. index
                period = period .. " · " .. readings.number(index)
            end
            local value, hint, progress = quotaReading(window)
            local choice = { key = key, name = name, account = group, period = period,
                value = value, hint = hint, progress = progress, reset = window.reset }
            choices[#choices + 1] = choice
            if window == preferred then primary = choice end
            if window.unlimited then unlimited = unlimited or choice
            else finite = finite or choice end
        end
    end
    local balance
    if account.balance then
        local amount, unit, compact = readings.balanceValue(account.balance)
        balance = { key = group .. "/balance", name = name, account = group, period = balanceLabel,
            value = (compact or amount) .. (unit or ""), hint = account.balance }
        choices[#choices + 1] = balance
    end
    return primary or finite or unlimited or balance
end

local function saveSelection(model, selected)
    local ids = {}
    for id in pairs(selected) do ids[#ids + 1] = id end
    table.sort(ids)
    storage.set("barAccounts", ids)
    model.barAccounts = selected
end

local function syncSettings(model, automatic, copy)
    if not model.nativeBarSettings then return end
    local options, labels, seen, missing = {}, {}, {}, {}
    for _, choice in ipairs(model.barChoices) do
        options[#options + 1], labels[#labels + 1] = choice.key, choice.name .. " · " .. choice.period
        seen[choice.key] = true
    end
    if #options > 0 then
        for key in pairs(model.barAccounts or {}) do
            if not seen[key] then missing[#missing + 1] = key end
        end
    end
    model.barUsesNativeSettings = #options + #missing <= 64
    local defaults = automatic and { automatic.key } or {}
    if model.barUsesNativeSettings then
        table.sort(missing)
        for index, key in ipairs(missing) do
            options[#options + 1], labels[#labels + 1] = key, copy.unavailable .. " · " .. readings.number(index)
        end
    else
        options, labels, defaults = {}, {}, {}
    end
    local ok, error = widget.setSettingOptions("barAccounts", options, labels, defaults)
    if not ok then widget.log("warning", error) end
end

local function quotaHint(choices)
    local lines, resets, previousAccount = {}, {}, nil
    local now = time.now()
    for _, choice in ipairs(choices) do
        if choice.account ~= previousAccount then
            lines[#lines + 1] = choice.name
            previousAccount = choice.account
        end
        lines[#lines + 1] = "  " .. choice.period .. " " .. choice.hint
        if choice.reset and choice.reset > now then
            local at = time.format(choice.reset, { dateStyle = "short", timeStyle = "short" })
            resets[#resets + 1] = { index = #lines, text = l10n.tr("lua_widget.magpie_dashboard.reset_at", at) }
        end
    end
    -- The default native tooltip can display eleven lines without clipping.
    if #lines + #resets <= 11 then
        for i = #resets, 1, -1 do
            local reset = resets[i]
            table.insert(lines, reset.index + 1, "    " .. reset.text)
        end
    else
        for _, reset in ipairs(resets) do
            lines[reset.index] = lines[reset.index] .. " · " .. reset.text
        end
    end
    return #lines > 0 and table.concat(lines, "\n") or l10n.tr("lua_widget.magpie_dashboard.no_readings")
end

function M.rebuild(model)
    local items, choices, defaults = {}, {}, {}
    local names, copy = readings.accountNames(model), controls.labels()
    local previous = model.barItems and model.barItems[model.barIndex]
    model.barIndex = 1
    local automatic
    for _, account in ipairs(readings.accounts(model)) do
        local key = readings.orderKey(account.id)
        local primary = addAccountChoices(choices, account, names[account.id], key, copy.balance)
        if primary then defaults[key], automatic = primary.key, automatic or primary end
    end

    if model.barAccounts then
        local migrated, changed = {}, false
        for key in pairs(model.barAccounts) do
            migrated[defaults[key] or key] = true
            changed = changed or defaults[key] ~= nil
        end
        if changed then saveSelection(model, migrated) end
    end
    local selected = model.barAccounts or (automatic and { [automatic.key] = true } or {})
    local groups, count = {}, 0
    for key in pairs(selected) do
        local group = key:match("^[^/]+") or key
        if not groups[group] then count = count + 1 end
        groups[group] = (groups[group] or 0) + 1
    end
    for _, choice in ipairs(choices) do
        if selected[choice.key] then
            choice.checked = true
            items[#items + 1] = choice
            if previous and previous.key == choice.key then model.barIndex = #items end
        end
    end
    model.barItems, model.barChoices = items, choices
    model.barGroupCounts, model.barSelectionCount = groups, count
    model.barTooltip = quotaHint(choices)
    syncSettings(model, automatic, copy)
end

function M.check(model, key, checked)
    for _, choice in ipairs(model.barChoices) do
        if choice.key == key then
            local selected = {}
            for id in pairs(model.barAccounts or {}) do selected[id] = true end
            for _, item in ipairs(model.barItems) do selected[item.key] = true end
            selected[key] = checked and true or nil
            saveSelection(model, selected)
            M.rebuild(model)
            return true
        end
    end
    return false
end

function M.advance(model)
    local count = #model.barItems
    if count < 2 then return false end
    model.barIndex = model.barIndex % count + 1
    return true
end

local function geometry(thickness, vertical, hasRing)
    local inner = hasRing and not vertical and thickness >= 40
    return {
        inner = inner, edge = 3, gap = 4,
        radius = hasRing and (inner and 12.5 or math.min(5.5, thickness * 0.23)) or 0,
        valueSize = math.min(12, thickness * 0.54),
        labelSize = math.min(11, thickness * 0.52),
    }
end

local function textWidth(value, font, bold)
    local width = draw.measureText(value, font, 0, bold).width
    if width == 0 then width = (utf8.len(value) or #value) * font * 0.72 end
    return math.ceil(width + 1)
end

local function barContent(model)
    local item = model.barItems[model.barIndex]
    if item then
        local label = item.name
        if model.barSelectionCount == 1 and model.barHideName then label = nil end
        if model.barGroupCounts[item.account] > 1 then
            label = label and (label .. " · " .. item.period) or item.period
        end
        return item.value or "—", label, item
    end
    return "—"
end

function M.size(context, model)
    local thickness = context.logicalSize.height
    local vertical = context.orientation == "vertical"
    local value, label, item = barContent(model)
    local scale = context.dpi.scaleX
    local g = geometry(thickness, vertical, item and item.progress ~= nil)
    if vertical then
        return 2 * g.edge + g.valueSize * 1.25 + (label and (g.labelSize + g.gap) or 0)
            + (g.radius > 0 and (2 * g.radius + g.gap) or 0)
    end
    local valueWidth = g.inner and (2 * g.radius + 1)
        or textWidth(value, g.valueSize * scale, true) / scale
    local nameWidth = label and (textWidth(label, g.labelSize * scale, false) / scale + g.gap) or 0
    local ringWidth = g.radius > 0 and not g.inner and (2 * g.radius + g.gap) or 0
    return 2 * g.edge + valueWidth + nameWidth + ringWidth
end

local function ring(x, y, radius, scale, progress, ink, light)
    local color
    if progress < 0.2 then color = light and 0xCA343C or 0xFF7179
    elseif progress < 0.5 then color = light and 0xAA6200 or 0xFFBE58
    else color = light and 0x177D46 or 0x6FE3A0 end
    local stroke = (radius > 8 * scale and 1.6 or 1.35) * scale
    draw.arc(x, y, radius, -90, 360, stroke, progress == 0 and color or ink, progress == 0 and 0.8 or 0.24)
    if progress > 0 then draw.arc(x, y, radius, -90, progress * 360, stroke, color, 1) end
end

local function shorterLabel(label, width, font, minimum)
    if not label or width <= 0 then return nil, 0 end
    local measured = textWidth(label, font, false)
    if measured <= width then return label, measured end
    local word = label:match("^(%S+)%s")
    local wordWidth = word and textWidth(word, font, false)
    if wordWidth and wordWidth <= width then return word, wordWidth end
    if wordWidth and minimum then
        local fitted = font * (width - 1) / wordWidth
        if fitted >= minimum then return word, width, fitted end
    end
    if width >= font * 2 then return label, width end
    return nil, 0
end

function M.render(context, model)
    local width, height = layout.width(), layout.height()
    if width <= 1 or height <= 1 then return end
    local scale = context.dpi.scaleX
    local light = context.theme.mode == "light"
    local ink = light and 0x000000 or 0xFFFFFF
    local vertical = context.orientation == "vertical"
    local value, label, item = barContent(model)
    local progress = item and item.progress
    local g = geometry((vertical and width or height) / scale, vertical, progress ~= nil)
    local radius, edge, gap = g.radius * scale, g.edge * scale, g.gap * scale
    local valueFont, labelFont = g.valueSize * scale, g.labelSize * scale
    local valueWidth = textWidth(value, valueFont, true)
    local available = math.max(1, width - 2 * edge)
    local cy = height / 2
    if vertical then
        local labelWidth, fitted
        label, labelWidth, fitted = shorterLabel(label, available, labelFont, 8 * scale)
        local ringHeight = radius > 0 and (2 * radius + gap) or 0
        local labelHeight = label and (labelFont + gap) or 0
        local top = (height - ringHeight - labelHeight - valueFont) / 2
        if radius > 0 then ring(width / 2, top + radius, radius, scale, progress, ink, light) end
        valueFont = valueFont * math.min(1, available / valueWidth)
        draw.text(width / 2, top + ringHeight + g.valueSize * scale / 2, value, valueFont, ink,
            available, true, true, height, 1, nil, center)
        if label then
            draw.text(width / 2, height - top - labelFont / 2, label, fitted or labelFont, ink,
                labelWidth, false, true, height, 1, nil, center)
        end
    else
        local inner = g.inner and available >= 2 * radius + scale
        if not inner and g.inner then radius = 5.5 * scale end
        local ringWidth = radius > 0 and (2 * radius + (inner and scale or gap)) or 0
        if not inner and ringWidth + 10 * scale > available then radius, ringWidth = 0, 0 end
        local textSpan = inner and 0 or math.min(valueWidth, available - ringWidth)
        local labelWidth
        label, labelWidth = shorterLabel(label, available - ringWidth - textSpan - gap, labelFont)
        local span = ringWidth + textSpan + (label and (gap + labelWidth) or 0)
        local left = (width - span) / 2
        if radius > 0 then
            local cx = left + radius + (inner and scale / 2 or 0)
            ring(cx, cy, radius, scale, progress, ink, light)
            if inner then
                local ringValue = value:gsub("%%$", "")
                local room = 2 * radius - 2 * scale
                local font = valueFont * math.min(1, (room - scale) / textWidth(ringValue, valueFont, true))
                draw.text(cx, cy, ringValue, font, ink, room, true, true, height, 1, nil, center)
            end
        end
        if not inner then
            valueFont = valueFont * math.min(1, textSpan / valueWidth)
            draw.text(left + ringWidth + textSpan / 2, cy, value, valueFont, ink,
                textSpan, true, true, height, 1, nil, center)
        end
        if label then
            draw.text(left + ringWidth + textSpan + gap, cy, label, labelFont, ink,
                labelWidth, false, true, height, 1, nil, { y = "center" })
        end
    end

    local hint = model.barTooltip
    local slot = model.slots.quota
    if not slot.data or slot.error then
        local copy = controls.labels()
        hint = hint .. "\n" .. (slot.error and copy[slot.error] or copy.loading)
    end
    if #hint > 4096 then
        local cutoff = utf8.offset(hint, 0, 4094)
        hint = hint:sub(1, cutoff - 1) .. "…"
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

function M.options(context, model)
    local colors, copy = controls.palette(context, context.theme.mode), controls.labels()
    local header = controls.row("bar.header", {
        controls.iconButton("bar.options", 0xF053, l10n.tr("lua_widget.magpie_dashboard.bar_back"), colors),
        controls.text("bar.title", l10n.tr("lua_widget.magpie_dashboard.bar_accounts"), 17, colors.text,
            { bold = true, height = 30 }),
        controls.iconButton("details.close", 0xF00D, copy.close, colors),
    }, 5)
    local choices = {}
    for _, choice in ipairs(model.barChoices) do
        choices[#choices + 1] = view.checkbox({
            key = "bar.choice." .. choice.key, label = choice.name .. " · " .. choice.period,
            checked = choice.checked == true,
            width = "fill", height = 35, fontSize = 13, style = { foreground = colors.text },
            action = { id = "bar.account", value = choice.key },
        })
    end
    local body = #choices > 0 and controls.card("bar.choices", colors, choices)
        or controls.statusCard(copy, colors, model.slots.quota,
            l10n.tr("lua_widget.magpie_dashboard.no_readings"))
    local rows = { body }
    if model.barSelectionCount == 1 then
        rows[#rows + 1] = controls.card("bar.name", colors, {
            view.checkbox({
                key = "bar.hideName", label = l10n.tr("lua_widget.magpie_dashboard.bar_hide_name"),
                checked = model.barHideName, width = "fill", height = 35, fontSize = 13,
                style = { foreground = colors.text }, action = { id = "bar.hideName" },
            }),
        })
    end
    return view.column({ key = "bar.accountSettings", width = "fill", height = "fill", gap = 7, children = {
        view.column({ key = "bar.chrome", width = "fill", padding = { horizontal = 10, top = 8 },
            children = { header } }),
        view.scroll({ key = "bar.options.scroll", width = "fill", height = "fill", edgeFade = 12, children = {
            view.column({ key = "bar.rows", width = "fill", padding = { horizontal = 10, bottom = 10 },
                children = rows, gap = 8 }),
        } }),
    } })
end

return M
