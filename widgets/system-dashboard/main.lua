local memory = l10n.tr("barChoice.memory")
local network = l10n.tr("barChoice.traffic")
local disk = l10n.tr("barChoice.diskIo")
local power = l10n.tr("barChoice.processorPower")
local unavailable = "—"

local function setup()
    local function source(topic, permission, options)
        if widget.hasPermission(permission) then
            return data.subscribe(topic, options or {maxAgeMs = 1000, whenHidden = "pause"})
        end
    end
    local performance = "system.performance.read"
    local telemetry = {maxAgeMs = 2000, whenHidden = "pause"}
    return {
        cpu = source("system.cpu", performance),
        gpu = source("system.gpu", performance, {maxAgeMs = 1000, whenHidden = "pause", includeDetails = true}),
        memory = source("system.memory", performance),
        cpuInfo = source("system.cpu.telemetry", performance, telemetry),
        gpuInfo = source("system.gpu.telemetry", performance, telemetry),
        traffic = source("system.network.traffic", "system.network.read"),
        disk = source("system.storage.io", "system.storage.read"),
    }
end

local function value(handle)
    local snapshot = handle and handle:value()
    return snapshot and snapshot.available and not snapshot.warmingUp and snapshot.value or {}
end

local function enabled(key)
    local flag = storage.get(key)
    return flag ~= "0" and flag ~= "false" and flag ~= false
end

local function number(n, unit, scale, precision)
    if not n then return unavailable end
    return string.format(precision or "%.0f", n / (scale or 1)) .. unit
end

local function rate(n)
    if not n then return unavailable end
    if n >= 1048576 then return number(n, " MB/s", 1048576, "%.1f") end
    return number(n, " KB/s", 1024)
end

local function percent(n)
    return number(n, "%")
end

local function sample(model)
    local cpu, ram, adapters = value(model.cpu), value(model.memory), value(model.gpu).adapters or {}
    local index = tonumber(storage.get("gpuNumber")) or 0
    local selected = storage.get("gpuAdapter")
    local gpu = adapters[index]
    if index == 0 then
        for _, candidate in ipairs(adapters) do
            if candidate.id == selected then gpu = candidate break end
            if not gpu or (candidate.dedicatedMemoryBytes or 0) > (gpu.dedicatedMemoryBytes or 0) then
                gpu = candidate
            end
        end
    end
    gpu = gpu or {}
    local cpuInfo, gpuInfo = value(model.cpuInfo), {}
    for _, info in ipairs(value(model.gpuInfo).adapters or {}) do
        if info.id == gpu.id then gpuInfo = info break end
    end
    local net, io = value(model.traffic), value(model.disk)
    local temperatures = enabled("temperatures")
    local function capacity(n)
        return number(n, " GB", 1073741824, "%.1f")
    end
    local function subtitle(temp, watts, fallback)
        if not temperatures or not temp then return fallback end
        return number(temp, "°C") .. (watts and ("  " .. number(watts, " W")) or "")
    end
    return {
        cpu = { l10n.tr("barChoice.cpu"), percent(cpu.usagePercent), number(cpuInfo.temperatureCelsius, "°C"),
            cpu.usagePercent, subtitle(cpuInfo.temperatureCelsius, cpuInfo.packagePowerWatts,
                number(cpuInfo.frequencyMHz, " GHz", 1000, "%.2f")) },
        gpu = { l10n.tr("barChoice.gpu"), percent(gpu.usagePercent), number(gpu.temperatureCelsius, "°C"),
            gpu.usagePercent, subtitle(gpu.temperatureCelsius, gpuInfo.powerWatts, capacity(gpu.dedicatedUsedBytes)) },
        memory = { memory, percent(ram.usagePercent), capacity(gpu.dedicatedUsedBytes), ram.usagePercent,
            capacity(ram.usedBytes) },
        processorPower = {power, number(cpuInfo.packagePowerWatts, " W"), number(gpuInfo.powerWatts, " W")},
        traffic = {network, "↑ " .. rate(net.uploadBytesPerSecond), "↓ " .. rate(net.downloadBytesPerSecond)},
        diskIo = {disk, l10n.tr("dash.read") .. " " .. rate(io.readBytesPerSecond),
            l10n.tr("dash.write") .. " " .. rate(io.writeBytesPerSecond)},
        adapter = gpu.id,
    }
end

local function colors()
    if widget.theme().contentTheme == 1 then
        return 0x192333, 0x425266, 0x006F9B, 0x9B4382, 0x007C62
    end
    return 0xF6F9FF, 0xC7D1DB, 0x62D4FF, 0xFF96B8, 0x65E0B7
end

local function label(x, y, width, text, size, color, bold)
    local measured = draw.measureText(text, size, 0, bold == true)
    if measured.width > width * 0.91 then size = size * width * 0.91 / measured.width end
    draw.text(x, y, text, math.max(1, size), color, width, bold == true, true,
        nil, nil, nil, {x = "center", y = "center"})
end

local function history(handle, options, x, y, width, height, color, scale)
    if not handle then return end
    local points = handle:history(options)
    local lastX, lastY, lastTime
    local drawn = false
    for _, point in ipairs(points or {}) do
        if point.value and point.ageMs <= 60000 then
            local px = x + width * (1 - math.max(0, point.ageMs) / 60000)
            local py = y + height * (1 - math.min(100, math.max(0, point.value)) / 100)
            if lastX and point.timestamp - lastTime < 2200 then
                draw.line(lastX, lastY, px, py, 1.8 * scale, color, 1)
                drawn = true
            end
            lastX, lastY, lastTime = px, py, point.timestamp
        else
            lastX = nil
        end
    end
    return drawn
end

local function dashboard(context, model)
    local w, h = layout.contentWidth(), layout.contentHeight()
    if context.surface == "popover" then w, h = layout.width(), layout.height() end
    local dpi = context.dpi.scaleX
    local scale = math.max(0.4, math.min(w / 325, h / 250, dpi * 1.45))
    local ink, muted, blue, pink, green = colors()
    local accent = {blue, pink, green}
    local values = sample(model)
    local pad = 14 * scale
    local col = (w - 2 * pad) / 3
    local small = h < 176 * dpi
    local chart = enabled("chart") and h >= 224 * dpi and h >= 225 * scale
    local head = small and 0 or 34 * scale
    local foot = small and 0 or math.min(70 * scale, h * 0.24)
    local gauges = chart and (h - head - foot) * 0.54 or h - head - foot
    local cy = head + gauges * (small and 0.52 or 0.44)
    local radius = math.min(col * 0.385, gauges * 0.365)
    if not small then
        label(w / 2, head * 0.57, w - pad * 2, l10n.tr("dash.name"), 14 * scale, ink, true)
    end
    for i, key in ipairs({"cpu", "gpu", "memory"}) do
        local cx = pad + (i - 0.5) * col
        local field = values[key]
        local stroke = math.max(2, radius * 0.12)
        draw.arc(cx, cy, radius, 132, 276, stroke, muted, 0.19)
        if field[4] and field[4] > 0 then
            draw.arc(cx, cy, radius, 132, 2.76 * math.min(100, field[4]), stroke, accent[i], 1)
        end
        label(cx, cy - radius * 0.10, radius * 1.56, field[2], radius * 0.55, ink, true)
        label(cx, cy + radius * 0.51, radius * 1.55, field[1], radius * 0.30, muted, true)
        if not small then
            label(cx, head + gauges * 0.89, col * 0.94, field[5], 11.5 * scale, muted)
        end
    end
    if chart then
        local top, width = head + gauges, w - pad * 2
        local height = h - foot - top
        local axis = top + 26 * scale
        local plot = height - 36 * scale
        label(pad + width * 0.23, top + 12 * scale, width * 0.45, l10n.tr("dash.history") .. " · 60 s",
            11 * scale, muted, true)
        label(pad + width * 0.76, top + 12 * scale, width * 0.16, "CPU", 11 * scale, blue, true)
        label(pad + width * 0.925, top + 12 * scale, width * 0.15, "GPU", 11 * scale, pink, true)
        for i = 0, 3 do
            local y = axis + i * plot / 3
            draw.line(pad, y, pad + width, y, scale, muted, 0.15)
        end
        local cpuReady = history(model.cpu, nil, pad, axis, width, plot, blue, scale)
        local gpuReady = values.adapter and
            history(model.gpu, {adapterId = values.adapter}, pad, axis, width, plot, pink, scale)
        if not cpuReady and not gpuReady then
            label(w / 2, axis + plot / 2, width, l10n.tr("dash.waiting"), 12 * scale, muted)
        end
    end
    if small then return end
    local top = h - foot
    draw.line(w / 2, top + 7 * scale, w / 2, h - 12 * scale, scale, muted, 0.22)
    for i, key in ipairs({"traffic", "diskIo"}) do
        local cx = w * (i - 0.5) / 2
        local field = values[key]
        label(cx, top + foot * 0.26, w * 0.45, field[1], 11 * scale, muted, true)
        label(cx, top + foot * 0.60, w * 0.45, field[2] .. "   " .. field[3], 13 * scale, ink, true)
    end
end

local function size(context)
    if context.orientation == "vertical" then return 64 end
    if context.barChoice == "traffic" or context.barChoice == "diskIo" then return 104 end
    return context.logicalSize.height >= 30 and 84 or 122
end

local function bar(context, model)
    local w, h = layout.width(), layout.height()
    local ink, muted = colors()
    local choice = context.barChoice or "cpu"
    local field = sample(model)[choice]
    if not field then return end
    local first, second = field[2], field[3]
    if choice == "cpu" or choice == "gpu" then
        first = field[1] .. " " .. first
        if not enabled("temperatures") or second == unavailable then second = nil end
    elseif choice == "memory" then
        first, second = "RAM " .. first, "VRAM " .. second
    elseif choice == "processorPower" then
        first, second = "CPU " .. first, "GPU " .. second
    end
    local dpi = context.dpi.scaleX
    if context.orientation == "vertical" and (choice == "cpu" or choice == "gpu") then
        local font = math.min(12 * dpi, w * 0.28)
        label(w / 2, h * 0.20, w - 2, field[1], font * 0.88, muted, true)
        label(w / 2, h * (second and 0.49 or 0.62), w - 2, field[2], font, ink, true)
        if second then label(w / 2, h * 0.78, w - 2, second, font * 0.92, muted) end
        return
    end
    if not second or h < 29 * dpi then
        label(w / 2, h / 2, w * 0.94, first .. (second and "  " .. second or ""), 12 * dpi, ink, true)
    else
        local font = math.min(13 * dpi, h * 0.40)
        label(w / 2, h * 0.30, w * 0.95, first, font, ink, true)
        label(w / 2, h * 0.71, w * 0.95, second, font, muted, true)
    end
end

return widget.define({
    name = l10n.tr("dash.name"), showTitle = false, useCustomStyle = true, followPersonalizationDefault = true,
    bg = 0x101925, alpha = 0.75, border = 0xE1ECFF, borderAlpha = 0.16, gradientEndA = 0.66,
    settings = {fields = {
        {key = "chart", type = "bool", label = l10n.tr("dash.chart"), default = true,
         agentDescription = "Shows the last minute of CPU and GPU load when the dashboard is tall enough."},
        {key = "temperatures", type = "bool", label = l10n.tr("dash.temps"), default = true,
         agentDescription = "Shows available CPU and GPU temperatures on gauges and bar readings."},
        {key = "gpuNumber", type = "int", label = l10n.tr("dash.gpu"), default = 0, min = 0, max = 32,
         agentDescription = "GPU adapter number, starting at 1. Zero uses the saved adapter or the one with most dedicated memory. An absent number leaves GPU readings empty."},
    }},
    setup = setup, render = dashboard,
    statusBar = {size = size, render = bar, panel = dashboard, panelWidth = 366, panelHeight = 340},
    dock = {size = size, render = bar},
    event = function(_, _, event)
        if event.kind == "settings.changed" then widget.invalidate() end
    end,
    dispose = function(_, model)
        for _, handle in pairs(model) do handle:unsubscribe() end
    end,
})
