local details = {}
local missing = "—"
local titles = {
    cpu = l10n.tr("detail.cpu"), gpu = l10n.tr("detail.gpu"), memory = "RAM / VRAM",
    processorPower = l10n.tr("detail.processorPower"), traffic = l10n.tr("detail.traffic"),
    diskIo = l10n.tr("detail.diskIo"),
}
local readings = module.require("modules/readings.lua")
local timeline = module.require("modules/timeline.lua")
local bytes, watts, clock = readings.bytes, readings.watts, readings.clock

local history = timeline.history

local function content(choice, model)
    local rows, first, second, adapters = readings.values(choice, model)
    local a, b = rows[1][2], rows[2][2]
    local result = {cards = {}, available = a ~= missing, title = titles[choice]}
    local function card(label, text) result.cards[#result.cards + 1] = {label, text} end
    if choice == "cpu" or choice == "gpu" then
        local cpu = choice == "cpu"
        result.primary = cpu and history(model.cpu) or (first.id and history(model.gpu, first.id) or {})
        result.subtitle = first.name
        result.adapters = adapters
        card(l10n.tr("detail.usage"), a)
        if cpu then
            card(l10n.tr("detail.logical"), first.logicalProcessors and tostring(first.logicalProcessors) or missing)
        else
            card(l10n.tr("detail.dedicated"), bytes(first.dedicatedUsageAvailable and first.dedicatedUsedBytes))
            card(l10n.tr("detail.shared"), bytes(first.sharedUsageAvailable and first.sharedUsedBytes))
            card(l10n.tr("detail.capacity"), bytes(first.dedicatedMemoryBytes and first.dedicatedMemoryBytes > 0 and first.dedicatedMemoryBytes))
        end
        result.sensors = {
            {l10n.tr("detail.temperature"), b},
            {l10n.tr("detail.power"), watts(cpu and second.packagePowerWatts or second.powerWatts)},
            {l10n.tr("detail.frequency"), clock(second.frequencyMHz)}
        }
    elseif choice == "memory" then
        result.primary = history(model.memory)
        result.secondary = second.id and history(model.gpu, second.id) or {}
        result.legend = {"RAM", "VRAM"}
        result.available = result.available or b ~= missing
        card(l10n.tr("detail.used"), bytes(first.usedBytes))
        card(l10n.tr("detail.available"), bytes(first.freeBytes))
        card(l10n.tr("detail.total"), bytes(first.totalBytes))
        card(l10n.tr("detail.committed"), bytes(first.commitLimitBytes and first.commitLimitBytes > 0 and first.commitUsedBytes))
        card(l10n.tr("detail.dedicated"), bytes(second.dedicatedUsageAvailable and second.dedicatedUsedBytes))
        card(l10n.tr("detail.capacity"), bytes(second.dedicatedMemoryBytes and second.dedicatedMemoryBytes > 0 and second.dedicatedMemoryBytes))
    elseif choice == "processorPower" then
        result.primary = history(model.cpuInfo)
        result.secondary = first.id and history(model.gpuInfo, first.id) or {}
        result.absolute, result.secondField = true, "value"
        result.available = result.available or b ~= missing
        result.legend = {"CPU", "GPU"}
        card(l10n.tr("detail.cpuPackagePower"), a)
        card(l10n.tr("detail.gpuDraw"), b)
    else
        local disk = choice == "diskIo"
        local source = model.traffic
        if disk then source = model.disk end
        result.primary = history(source)
        result.secondary, result.absolute, result.minimum = result.primary, true, 1024
        result.legend = disk and {rows[1][1], rows[2][1]} or
            {l10n.tr("detail.download"), l10n.tr("detail.upload")}
        card(result.legend[1], a)
        card(result.legend[2], b)
        if disk then
            result.drives = first.disks or {}
        else
            card(l10n.tr("detail.received"), bytes(first.receivedBytes))
            card(l10n.tr("detail.sent"), bytes(first.sentBytes))
        end
    end
    return result
end

local function stroke(points, scale, color, dashed)
    draw.path(points, {strokeColor = color, thickness = 1.5 * scale,
        dash = dashed and "dash" or "solid", cap = dashed and "round" or "flat"})
end

local function chart(data, scale, width, accent, grid)
    local height = 152 * scale
    draw.pushClip(0, 0, width, height)
    for i = 0, 6 do
        draw.line(width * i / 6, 0, width * i / 6, height, .5 * scale, grid, .09)
    end
    for i = 0, 4 do
        draw.line(0, height * i / 4, width, height * i / 4, .5 * scale, grid, .09)
    end
    local maximum = data.minimum or 100
    local traces = {timeline.series(data.primary, "value", data.absolute)}
    if data.secondary then
        traces[2] = timeline.series(data.secondary, data.secondField or "secondary", data.absolute)
    end
    if data.absolute then
        for _, trace in ipairs(traces) do maximum = timeline.maximum(trace, maximum) end
    end
    for channel, trace in ipairs(traces) do
        timeline.plot(trace, width, 2 * scale, height - 2 * scale, maximum, function(path)
            local count = #path
            path[count + 1] = {op = "line", x = path[count].x, y = height}
            path[count + 2] = {op = "line", x = path[1].x, y = height}
            path[count + 3] = {op = "close"}
            draw.path(path, {fillColor = accent, alpha = .10})
            path[count + 1], path[count + 2], path[count + 3] = nil, nil, nil
            stroke(path, scale, accent, channel == 2)
        end)
    end
    draw.popClip()
end

local function region(id, label, x, y, w, h, s)
    interaction.region({key = id, cursor = "hand", tooltip = label,
        shape = {type = "rect", x = x * s, y = y * s, width = w * s, height = h * s},
        events = {click = {id = id}}, accessibility = {role = "button", label = label}})
end

local function height(data)
    local rows = data.drives and math.min(3, math.max(1, #data.drives)) or 0
    return 207 + #data.cards * 35 + (data.sensors and 70 or 0) + (data.available and 0 or 34) + rows * 72
end

local choosing = false
local function panelOptions(choice, model)
    local data = content(choice, model)
    return {title = titles[choice], width = 440, height = height(data), showHeader = false, padding = 0}
end

function details.surfaceOptions(context, model, surface, variant)
    if variant ~= nil then return nil end
    local status = context.surface == "statusBar" and surface == "status-panel"
    local dock = context.surface == "dock" and (surface == "dock-panel" or surface == "dock-panel-vertical")
    if (status or dock) and titles[context.barChoice] then
        return panelOptions(context.barChoice, model)
    end
    return nil
end

function details.action(context, event)
    if event.kind == "panel" and event.action == "closed" then choosing = false end
    if event.kind ~= "action" or not event.id then return false end
    local choice = event.id:match("^details%.(%w+)$")
    if choice and titles[choice] then
        choosing = false
        local source = context.surface == "statusBar" and "status-panel"
            or (context.orientation == "vertical" and "dock-panel-vertical" or "dock-panel")
        widget.openSurface(source)
        return true
    end
    if event.id == "gpu.select" then
        choosing = true
        widget.invalidate()
        return true
    end
    if event.id == "gpu.back" or event.id:sub(1, 8) == "adapter." then
        choosing = false
        if event.id == "gpu.back" then widget.invalidate() return true end
    end
    return false
end

function details.render(context, model)
    local choice = context.barChoice or "cpu"
    local data = content(choice, model)
    local s = math.min(context.dpi.scaleX, layout.width() / 440)
    local width = layout.width() / s
    local light = widget.theme().contentTheme == 1
    local ink, muted = light and 0x202020 or 0xffffff, light and 0x626262 or 0xceced2
    local accent = context.theme.highContrast and context.theme.accentColor or 0x4cc2ff
    local function textStyle(size, bold, align)
        return {fontSize = size * s, weight = bold and 600 or 400, singleLine = true,
            vertical = "center", align = align}
    end
    local function text(value, x, y, w, h, size, bold, secondary, align)
        local style = textStyle(size, bold, align)
        style.width, style.height = w * s, h * s
        draw.text(x * s, y * s, value, style, secondary and muted or ink)
    end
    local function measure(value, size, bold)
        return math.ceil(draw.measureText(value, textStyle(size or 12, bold)).width / s)
    end
    local function button(x, y, w, h)
        draw.rect(x * s, y * s, w * s, h * s, 0xffffff, 7 * s, light and .46 or .065)
    end
    if choosing and data.adapters then
        local selected = storage.get("gpuAdapter") or ""
        local options = {{name = l10n.tr("dash.auto"), id = "auto"}}
        for _, item in ipairs(data.adapters) do options[#options + 1] = item end
        text("‹  " .. data.title, 16, 8, width - 32, 40, 17, true)
        region("gpu.back", l10n.tr("detail.back"), 16, 8, width - 32, 40, s)
        local clip = {type = "rect", x = 0, y = 52 * s, width = layout.width(), height = layout.height() - 60 * s}
        local scroll = interaction.scrollList({key = "adapters", shape = clip, inset = 16 * s, contentHeight = #options * 52 * s})
        width = scroll.content.width / s + 32
        local bounds = scroll.content
        draw.pushClip(bounds.x, bounds.y, bounds.width, bounds.height, {scroll = scroll, interaction = true})
        for i, item in ipairs(options) do
            local top = 52 * i - scroll.offset / s
            if item.id == selected or (i == 1 and selected == "") then
                button(16, top, width - 32, 48)
                draw.rect(16 * s, (top + 12) * s, 3 * s, 24 * s, accent, 1.5 * s)
            end
            text(item.name, 28, top, width - 56, 48, 14)
            region("adapter." .. item.id, item.name, 16, top, width - 32, 48, s)
        end
        draw.popClip()
        return
    end
    chart(data, s, layout.width(), accent, light and 0 or 0xffffff)
    local header = width - 32
    local titleWidth = math.min(header * .43, math.max(102, measure(data.title, 17, true) + 8))
    text(data.title, 16, 161, titleWidth, 32, 17, true)
    if data.legend then
        local a, b = measure(data.legend[1]), measure(data.legend[2])
        local ratio = math.min(1, math.max(2, header - titleWidth - 68) / math.max(1, a + b))
        local right = width - 16
        for i = 2, 1, -1 do
            local w = (i == 2 and b or a) * ratio
            local x = right - w - 23
            stroke({{op = "move", x = x * s, y = 177 * s}, {op = "line", x = (x + 18) * s, y = 177 * s}},
                s, accent, i == 2)
            text(data.legend[i], right - w, 161, w, 32, 12, false, false, "end")
            right = x - 12
        end
    elseif data.subtitle and data.subtitle ~= "" then
        local left = 26 + titleWidth
        local right = width - 16
        if data.adapters and (#data.adapters > 1 or (storage.get("gpuAdapter") or "") ~= "") then
            left = math.max(left, right - math.max(44, measure(data.subtitle) + 24))
            button(left, 161, right - left, 32)
            region("gpu.select", data.subtitle, left, 161, right - left, 32, s)
            left, right = left + 12, right - 12
        end
        text(data.subtitle, left, 161, right - left, 32, 12, false, true, "end")
    end
    local top = 199
    if not data.available then
        text(#data.primary == 0 and l10n.tr("detail.waiting") or l10n.tr("detail.unavailable"),
            16, top, width - 32, 28, 12)
        top = top + 34
    end
    local function cards(items, columns)
        local w = (width - 32 - (columns - 1) * 12) / columns
        for i, pair in ipairs(items) do
            local x = 16 + ((i - 1) % columns) * (w + 12)
            local y = top + math.floor((i - 1) / columns) * 70
            draw.rect(x * s, y * s, w * s, 62 * s, 0xffffff, 10 * s, light and .46 or .065)
            text(pair[2], x + 12, y + 9, w - 24, 27, 22, true)
            text(pair[1], x + 12, y + 37, w - 24, 16, 12, false, true)
        end
        top = top + math.ceil(#items / columns) * 70
    end
    cards(data.cards, 2)
    if data.sensors then cards(data.sensors, 3) end
    if not data.drives then return end
    local visibleHeight = layout.height() - (top + 6) * s
    if visibleHeight <= 0 then return end
    if #data.drives == 0 then
        text(l10n.tr("detail.unavailable"), 16, top, width - 32, 40, 12, false, true)
        return
    end
    local clip = {type = "rect", x = 0, y = top * s, width = layout.width(), height = visibleHeight}
    local scroll = interaction.scrollList({key = "drives", shape = clip, inset = 16 * s, contentHeight = #data.drives * 72 * s})
    width = scroll.content.width / s + 32
    draw.pushClip(clip.x, clip.y, clip.width, clip.height, {scroll = scroll})
    for i, drive in ipairs(data.drives) do
        local y = top + (i - 1) * 72 - scroll.offset / s
        if y + 64 > top and y < top + visibleHeight / s then
            button(16, y, width - 32, 64)
            local model = drive.model or drive.name
            local temp = readings.degrees(drive.temperatureCelsius)
            local id = data.title .. " " .. drive.id
            local caption = id .. "  ·  " .. bytes(drive.capacityBytes)
            local busy = l10n.tr("detail.usage") .. "  " .. readings.percent(drive.busyPercent)
            local busyWidth = math.min(width * .40, measure(busy) + 6)
            text(model, 28, y + 6, width - 146, 25, 15, true)
            text(temp, width - 110, y + 6, 82, 25, 15, true, false, "end")
            text(caption, 28, y + 31, width - 68 - busyWidth, 23, 12, false, true)
            text(busy, width - 28 - busyWidth, y + 31, busyWidth, 23, 12, false, true, "end")
        end
    end
    draw.popClip()
end

return details
