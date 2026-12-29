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
    local selected = storage.get("gpuAdapter")
    local gpu
    for _, candidate in ipairs(adapters) do
        if candidate.id == selected then gpu = candidate break end
        if not gpu or (candidate.dedicatedMemoryBytes or 0) > (gpu.dedicatedMemoryBytes or 0) then
            gpu = candidate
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
        adapter = gpu.id, adapterName = gpu.name, multiple = #adapters > 1,
        cpuTemp = temperatures and number(cpuInfo.temperatureCelsius, "°C") or nil,
        gpuTemp = temperatures and number(gpu.temperatureCelsius, "°C") or nil,
    }
end

local function colors()
    if widget.theme().contentTheme == 1 then
        return 0x192333, 0x425266, 0x006F9B, 0x9B4382, 0x007C62
    end
    return 0xF6F9FF, 0xC7D1DB, 0x62D4FF, 0xFF96B8, 0x65E0B7
end

local function label(x, y, width, text, size, color, bold, align)
    local measured = draw.measureText(text, size, 0, bold == true)
    if measured.width > width * 0.91 then size = size * width * 0.91 / measured.width end
    draw.text(x, y, text, math.max(1, size), color, width, bold == true, true,
        nil, nil, nil, {x = align or "center", y = "center"})
end

local function history(handle, options, width, height, color, scale, dashed, preview)
    local samples = handle and handle:history(options) or {}
    if preview and #samples < 2 then
        -- Offline thumbnails only. Live panels wait for real, consecutive samples.
        for n = 0, 60 do
            local a = dashed and 0.28 or 0.38
            local y = 29 + 9 * math.sin(a * n) + 5 * math.sin(1.3 * n) +
                33 * math.exp(-((n - (dashed and 24 or 40)) ^ 2) / 23)
            samples[#samples + 1] = {timestamp = n * 1000, ageMs = (60 - n) * 1000, value = y + (dashed and 3 or 12)}
        end
    end
    local path, last, ready = {}, nil, false
    local function flush()
        if #path >= 2 then
            ready = true
            for i = 2, #path do
                local a, b = path[i - 1], path[i]
                if not dashed then
                    draw.line(a.x, a.y, b.x, b.y, 1.5 * scale, color)
                else
                    local dx, dy = b.x - a.x, b.y - a.y
                    local n = math.max(1, math.floor(math.sqrt(dx * dx + dy * dy) / (5 * scale)))
                    for j = 0, n - 1 do
                        draw.line(a.x + dx * j / n, a.y + dy * j / n,
                            a.x + dx * (j + 0.62) / n, a.y + dy * (j + 0.62) / n, 1.5 * scale, color)
                    end
                end
            end
            path[#path + 1] = {op = "line", x = path[#path].x, y = height}
            path[#path + 1] = {op = "line", x = path[1].x, y = height}
            path[#path + 1] = {op = "close"}
            draw.path(path, {fillColor = color, alpha = 0.10})
        end
        path, last = {}, nil
    end
    for _, point in ipairs(samples) do
        if not point.value or point.ageMs > 60000 then flush()
        else
            if last and (point.timestamp <= last or point.timestamp - last > 2500) then flush() end
            path[#path + 1] = {op = last and "line" or "move",
                x = width * (1 - math.max(0, point.ageMs) / 60000),
                y = height - 2 * scale - (height - 4 * scale) * math.max(0, math.min(1, point.value / 100))}
            last = point.timestamp
        end
    end
    flush()
    return ready
end

local function dashboard(context, model)
    local w, h = layout.contentWidth(), layout.contentHeight()
    if context.surface == "popover" then w, h = layout.width(), layout.height() end
    local dpi = context.dpi.scaleX
    local ink, muted, accent = colors()
    local values = sample(model)
    local compact = h < 150 * dpi
    local wide = w > h * 1.85
    local tiny = compact and not wide
    local scale = math.min(w / (tiny and 244 or 364), h / (tiny and 152 or 224), dpi * 1.26)
    if scale <= 0 then return end
    local columns = wide and 3 or 2
    local rows = tiny and 2 or 6 / columns
    local pad, gap = 16 * scale, 12 * scale
    local header = compact and 0 or 40 * scale
    local graph = not compact and enabled("chart") and
        math.max(0, math.min(h * 0.37, h - header - rows * (wide and 60 or 66) * scale - 8 * scale)) or 0
    if graph < 44 * scale then graph = 0 end
    if graph > 0 then
        for index = 0, 6 do
            local x = w * index / 6
            draw.line(x, 0, x, graph, 0.5 * scale, muted, 0.2)
        end
        for index = 0, 4 do
            local y = graph * index / 4
            draw.line(0, y, w, y, 0.5 * scale, muted, 0.2)
        end
        local cpu = history(model.cpu, nil, w, graph, accent, scale, false, context.preview)
        local gpu = (context.preview or values.adapter) and history(model.gpu, {adapterId = values.adapter}, w, graph, accent, scale, true, context.preview)
        if not cpu and not gpu then
            label(w / 2, graph / 2, w - 2 * pad, l10n.tr("dash.waiting"), 12 * scale, muted)
        end
    end
    if not compact then
        local y = graph + header / 2
        label(pad, y, w - 2 * pad - 136 * scale, l10n.tr("dash.name"), 17 * scale, ink, true, "start")
        if graph > 0 then
            for n, key in ipairs({"CPU", "GPU"}) do
                local x = w - pad - (2 - n) * 64 * scale - 51 * scale
                if n == 1 then draw.line(x, y, x + 18 * scale, y, 1.5 * scale, accent)
                else
                    for j = 0, 2 do
                        draw.line(x + j * 7 * scale, y, x + (j * 7 + 4) * scale, y, 1.5 * scale, accent)
                    end
                end
                label(x + 23 * scale, y, 32 * scale, key, 12 * scale, muted, false, "start")
            end
        end
    end
    local top = graph + header + (compact and 8 * scale or 0)
    local cellW = (w - pad * 2 - (columns - 1) * gap) / columns
    local pitch = (h - top - 6 * scale) / rows
    local cellH = pitch - 8 * scale
    for n, key in ipairs({"cpu", "gpu", "memory", "processorPower", "traffic", "diskIo"}) do
        if tiny and n > 4 then break end
        local x = pad + (n - 1) % columns * (cellW + gap)
        local y = top + math.floor((n - 1) / columns) * pitch
        local field = values[key]
        local title, main = field[1], field[2]
        local extra = key == "cpu" and values.cpuTemp or key == "gpu" and values.gpuTemp or
            key == "memory" and field[5] or nil
        if extra and extra ~= unavailable and not tiny then title = title .. "  ·  " .. extra end
        if key == "processorPower" then
            main = field[2] .. " / " .. field[3]
            title = tiny and power or power .. "  ·  CPU / GPU"
        end
        local inset = (tiny and 8 or 12) * scale
        local width = cellW - inset * 2
        draw.rect(x, y, cellW, cellH, ink, 7 * scale, 0.065)
        if key == "traffic" or key == "diskIo" then
            label(x + inset, y + cellH * 0.29, width, field[2], 15 * scale, ink, true, "start")
            label(x + inset, y + cellH * 0.71, width, field[3], 15 * scale, ink, true, "start")
        else
            label(x + inset, y + cellH * 0.36, width, main, 22 * scale, ink, true, "start")
            label(x + inset, y + cellH * 0.74, width, title, 12 * scale, muted, false, "start")
        end
    end
    if values.multiple and context.surface ~= "popover" then
        interaction.region({key = "adapters", shape = {type = "rect", x = 0, y = 0, width = w, height = h},
            events = {contextMenu = {id = "gpu.menu", scope = "component"}},
            accessibility = {role = "group", label = values.adapterName or "GPU"}})
    end
end

local function menu(_, model, request)
    if request.id ~= "gpu.menu" then return nil end
    local selected = storage.get("gpuAdapter")
    local choices = {{id = "adapter.auto", label = l10n.tr("dash.auto"), checked = not selected or selected == ""}}
    for _, gpu in ipairs(value(model.gpu).adapters or {}) do
        choices[#choices + 1] = {id = "adapter." .. gpu.id, label = gpu.name, checked = selected == gpu.id}
    end
    if #choices > 2 then
        return ui.menu({{label = "GPU", icon = utf8.char(0xE4A2), iconFont = "fluent", children = choices}})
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
        if second == unavailable then second = nil end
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

local settings = {
    instanceHeading = l10n.tr("dash.barModes"),
    groups = {},
    fields = {
        {key = "chart", type = "bool", label = l10n.tr("dash.chart"), default = true,
         agentDescription = "Shows the last minute of CPU and GPU load when the dashboard is tall enough."},
        {key = "temperatures", type = "bool", label = l10n.tr("dash.temps"), default = true,
         agentDescription = "Shows available CPU and GPU temperatures on this desktop panel when the card is large enough."},
    },
}

local usage, temperature = l10n.tr("dash.readoutUsageOnly"), l10n.tr("dash.readoutTemperatureOnly")
local metrics = {
    {"cpuReadoutMode", l10n.tr("dash.cpuReadoutMode"), "CPU utilization and temperature", usage, temperature},
    {"gpuReadoutMode", l10n.tr("dash.gpuReadoutMode"), "GPU utilization and temperature", usage, temperature},
    {"memoryReadoutMode", l10n.tr("dash.memoryReadoutMode"), "RAM and dedicated VRAM",
        l10n.tr("dash.readoutRamOnly"), l10n.tr("dash.readoutVramOnly")},
    {"processorPowerReadoutMode", l10n.tr("dash.processorPowerReadoutMode"), "CPU and GPU power",
        l10n.tr("dash.readoutCpuPowerOnly"), l10n.tr("dash.readoutGpuPowerOnly")},
    {"trafficReadoutMode", l10n.tr("dash.trafficReadoutMode"), "download and upload rates"},
    {"diskIoReadoutMode", l10n.tr("dash.diskIoReadoutMode"), "disk read and write rates"},
}
local function addScreen(bar, role, label, screen)
    local group = bar.prefix .. role
    table.insert(settings.groups, {
        id = group, label = bar.label .. " · " .. label, collapsible = true, defaultExpanded = false,
    })
    for _, metric in ipairs(metrics) do
        local values = {"0", "1", "2"}
        local labels = {l10n.tr("dash.readoutAdaptive"), l10n.tr("dash.readoutSingleLine"), l10n.tr("dash.readoutAlternating")}
        local help = "Displays " .. metric[3] .. " on " .. screen .. " in the " .. bar.name .. ". " ..
            "0 stacks both readings when space permits, otherwise " .. (metric[4] and "alternates them" or "uses one line") ..
            ". 1 uses one line. 2 alternates every three seconds."
        if metric[4] then
            values[4], values[5] = "3", "4"
            labels[4], labels[5] = metric[4], metric[5]
            help = help .. " 3 shows the first reading only, 4 the second only. Missing readings display a dash."
        end
        if role ~= "first" then
            table.insert(values, 1, "follow")
            table.insert(labels, 1, l10n.tr("dash.follow"))
            help = help .. " follow uses the first monitor's selection for this bar only."
        end
        table.insert(settings.fields, {
            key = storage.monitorKey(bar.prefix .. metric[1], role), group = group,
            type = "select", label = metric[2],
            options = values, optionLabels = labels, default = values[1], agentDescription = help,
        })
    end
end

for _, bar in ipairs({
    {prefix = "", label = l10n.tr("dash.statusBar"), name = "status bar"},
    {prefix = "dock_", label = l10n.tr("dash.dock"), name = "Dock"},
}) do
    addScreen(bar, "first", l10n.tr("dash.first"), "the first monitor")
    addScreen(bar, "last", l10n.tr("dash.last"), "the last monitor")
    addScreen(bar, "other", l10n.tr("dash.other"), "all intermediate monitors")
end

return widget.define({
    name = l10n.tr("dash.name"), showTitle = false, useCustomStyle = true, followPersonalizationDefault = true,
    bg = 0x101925, alpha = 0.75, border = 0xE1ECFF, borderAlpha = 0.16, gradientEndA = 0.66,
    settings = settings,
    setup = setup, render = dashboard, menu = menu,
    statusBar = {size = size, render = bar, panel = dashboard, panelWidth = 366, panelHeight = 340},
    dock = {size = size, render = bar},
    event = function(_, model, event)
        if event.kind == "action" and event.id and event.id:sub(1, 8) == "adapter." then
            local id = event.id:sub(9)
            if id == "auto" then storage.set("gpuAdapter", "")
            else
                for _, adapter in ipairs(value(model.gpu).adapters or {}) do
                    if id == adapter.id then storage.set("gpuAdapter", id) break end
                end
            end
            widget.invalidate()
        end
        if event.kind == "settings.changed" then widget.invalidate() end
    end,
    dispose = function(_, model)
        for _, handle in pairs(model) do handle:unsubscribe() end
    end,
})
