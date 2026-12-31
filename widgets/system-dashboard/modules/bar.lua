local function modeKey(context)
    local prefix = context.surface == "dock" and "dock_" or ""
    return prefix .. (context.barChoice or "cpu") .. "ReadoutMode"
end

-- The size and paint callbacks resolve exactly the same rows for each placement.
local function rowsFor(context, fields)
    local choice = context.barChoice or "cpu"
    local mode = storage.getForMonitor(modeKey(context), context.monitor.role) or "0"
    local compact = choice == "traffic" or choice == "diskIo"
    local vertical = context.orientation == "vertical"
    local stacked = mode == "0" and (vertical or context.logicalSize.height >= 40)
    if mode == "3" then return {fields[1]}, false end
    if mode == "4" then return {fields[2]}, false end
    if stacked then return fields, true end
    if fields[1][2] == "—" then return {fields[2]}, false end
    if fields[2][2] == "—" then return {fields[1]}, false end
    if mode == "2" or (mode == "0" and not compact) then
        return {fields[1 + math.floor(time.monotonic() / 3000) % 2]}, false
    end
    return fields, false
end

local digitWidths = {}
local function layoutText(context, fields, paint)
    local rows, stacked = rowsFor(context, fields)
    local s = context.dpi.scaleX
    local font, gap = 12 * s, 4 * s
    local width, height = layout.width(), layout.height()
    local color = context.theme.mode == "light" and 0x202020 or
        (context.surface == "dock" and 0xf4f4f4 or 0xffffff)
    local normal = {weight = 600, vertical = "center", lineHeight = 16 * s, baseline = font}
    local function measure(text, style)
        return draw.measureText(text, font, 0, false, nil, style or normal).width
    end
    local function text(x, y, w, h, value, style, size)
        if not paint or w <= 0 then return end
        draw.text(x, y, value, size or font, color, w, false, true, h, 1, nil, nil, style)
    end
    local label = rows[1][1] .. " " .. rows[1][2]
    if rows[2] then label = label .. (stacked and "\n" or "  ") .. rows[2][1] .. " " .. rows[2][2] end
    if context.orientation == "vertical" then
        if paint then
            local line = height / (2 * #rows)
            local top = 0
            for _, row in ipairs(rows) do
                for _, part in ipairs(row) do
                    local fit = math.min(1, (width - 2) / math.max(1, measure(part)))
                    text(0, top, width, line, part, {weight = 600, align = "center", vertical = "center",
                        lineHeight = 16 * s * fit, baseline = font * fit}, font * fit)
                    top = top + line
                end
            end
        end
        return #rows > 1 and 72 or 40, label
    end
    local digits = digitWidths[font]
    if not digits then
        digits = 0
        for digit = 0, 9 do digits = math.max(digits, measure(tostring(digit))) end
        if digits > 0 then digitWidths[font] = digits end
    end
    local numeric = {weight = 600, vertical = "center", lineHeight = 16 * s,
        baseline = font, digitWidth = digits, align = stacked and "end" or "center"}
    if not stacked then
        text(gap, 0, width - gap * 2, height, label, numeric)
        return (measure(label, numeric) + 2 * gap) / s + 1, label
    end

    local padding, outer, line = {}, 0, 16 * s
    local first, second = rows[1][2], rows[2][2]
    if first:sub(-1) == "%" and second:sub(-4) == " °C" then
        local a, b = measure(first, numeric), measure(second, numeric)
        local target = math.max(a, b, a + (1 + #second - 4 - (#first - 1)) * digits)
        padding[1], padding[2] = math.min(digits, target - a), target - b
    end
    for i, row in ipairs(rows) do
        local top = height / 2 + (i - 2) * line
        local left = measure(row[1]) + 2 * gap
        local value = row[2]
        outer = math.max(outer, left + measure(value, numeric) + (padding[i] or 0) + gap)
        text(gap, top, width - gap * 2, line, row[1], normal)
        if (padding[i] or 0) > 0 then
            local suffix = i == 1 and "%" or " °C"
            local trailing = measure(suffix)
            text(left, top, width - gap - left - trailing - padding[i], line, value:sub(1, -#suffix - 1), numeric)
            text(left, top, width - gap - left, line, suffix, numeric)
        else
            text(left, top, width - gap - left, line, value, numeric)
        end
    end
    return outer / s + 1, label
end

return function(readings, modeFields)
    local function modeField(context)
        return modeFields[storage.monitorKey(modeKey(context), context.monitor.role)]
    end

    local function menu(context)
        local field = modeField(context)
        if not field then return end
        -- Show the stored choice, including "follow", before resolving inheritance.
        local selected = storage.get(field.key) or field.default
        local choices = {}
        for i, value in ipairs(field.options) do
            choices[i] = {id = field.key .. "." .. value, label = field.optionLabels[i],
                checked = value == selected}
        end
        return ui.menu({{label = field.label, icon = utf8.char(0xED69), iconFont = "fluent", children = choices}})
    end

    local function action(context, event)
        if event.kind ~= "action" or event.source ~= "contextMenu" or
            (event.surface ~= "dock" and event.surface ~= "statusBar") then return false end
        local field = modeField(context)
        if not field then return false end
        for _, value in ipairs(field.options) do
            if event.id == field.key .. "." .. value then
                storage.set(field.key, value)
                widget.invalidate()
                return true
            end
        end
        return false
    end

    local function size(context, model)
        local extent = layoutText(context, readings(context.barChoice or "cpu", model), false)
        -- Return a logical length. The host rounds the allocated pixels once.
        return extent
    end
    local function render(context, model)
        local choice = context.barChoice or "cpu"
        local _, label = layoutText(context, readings(choice, model), true)
        interaction.region({
            key = "reading." .. choice, cursor = "hand",
            shape = {type = "rect", x = 0, y = 0, width = layout.width(), height = layout.height()},
            events = {click = {id = "details." .. choice},
                contextMenu = {id = "reading.menu", scope = "component"}},
            accessibility = {role = "button", label = label}
        })
    end
    return {size = size, render = render}, menu, action
end
