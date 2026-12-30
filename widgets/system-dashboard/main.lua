local memory = l10n.tr("barChoice.memory")
local network = l10n.tr("barChoice.traffic")
local disk = l10n.tr("barChoice.diskIo")
local power = l10n.tr("barChoice.processorPower")
local unavailable = "—"
local cards = {
    {key = "cpu", setting = "showCpu", title = l10n.tr("barChoice.cpu"), name = "CPU utilization"},
    {key = "gpu", setting = "showGpu", title = l10n.tr("barChoice.gpu"), name = "GPU utilization"},
    {key = "memory", setting = "showMemory", title = memory, name = "memory usage"},
    {key = "processorPower", setting = "showPower", title = power, name = "CPU and GPU power"},
    {key = "traffic", setting = "showTraffic", title = network, name = "network speeds"},
    {key = "diskIo", setting = "showDisk", title = disk, name = "disk read and write rates"},
}
local rotationMs = 4000
local rotating, scrollLayouts = {}, {}

local function setup()
    local function source(topic, permission, options)
        if widget.hasPermission(permission) then
            return data.subscribe(topic, options or {maxAgeMs = 1000, whenHidden = "pause"})
        end
    end
    local performance = "system.performance.read"
    local telemetry = {maxAgeMs = 2000, whenHidden = "pause"}
    schedule.every("cards.rotate", rotationMs, {whenHidden = "pause"})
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
        adapter = gpu.id,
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

local function history(handle, options, width, height, plotTop, color, scale, dashed, preview)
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
    if #samples < 2 then return false end
    -- Repaints can precede the next sample. Only show elapsed idle time after a real gap.
    local gapMs = 2500
    local latest = samples[#samples]
    local finish = latest.timestamp + (latest.ageMs > gapMs and latest.ageMs or 0)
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
            if last and (point.timestamp <= last or point.timestamp - last > gapMs) then flush() end
            path[#path + 1] = {op = last and "line" or "move",
                x = width * (1 - (finish - point.timestamp) / 60000),
                y = height - 2 * scale - (height - plotTop - 4 * scale) * math.max(0, math.min(1, point.value / 100))}
            last = point.timestamp
        end
    end
    flush()
    return ready
end

local function chart(context, model, values, w, graph, pad, scale, ink, muted, cpuColor, gpuColor)
    -- Keep the grid behind the legend, but leave the full 0–100% range unobstructed.
    local plotTop = 24 * scale
    for index = 0, 6 do
        local x = w * index / 6
        draw.line(x, 0, x, graph, 0.5 * scale, muted, 0.2)
    end
    for index = 0, 4 do
        local y = plotTop + (graph - plotTop) * index / 4
        draw.line(0, y, w, y, 0.5 * scale, muted, 0.2)
    end
    local cpu = history(model.cpu, nil, w, graph, plotTop, cpuColor, scale, false, context.preview)
    local gpu = (context.preview or values.adapter) and history(model.gpu, {adapterId = values.adapter},
        w, graph, plotTop, gpuColor, scale, true, context.preview)
    if not cpu and not gpu then
        label(w / 2, (plotTop + graph) / 2, w - 2 * pad, l10n.tr("dash.waiting"), 12 * scale, muted)
    end

    local y = 16 * scale
    for n, key in ipairs({"CPU", "GPU"}) do
        local x = w - pad - (2 - n) * 64 * scale - 51 * scale
        if n == 1 then draw.line(x, y, x + 18 * scale, y, 1.5 * scale, cpuColor)
        else
            for j = 0, 2 do
                draw.line(x + j * 7 * scale, y, x + (j * 7 + 4) * scale, y, 1.5 * scale, gpuColor)
            end
        end
        label(x + 23 * scale, y, 32 * scale, key, 12 * scale, ink, false, "start")
    end
end

local function card(x, y, w, h, key, field, extra, color, scale, ink, muted, wide)
    local inset = math.min(w * (wide and 0.055 or 0.085), 12 * scale)
    local left, width = x + inset, w - 2 * inset
    -- Keep chrome at the grid scale, but let larger cards use the extra space for text.
    local textScale = math.max(scale, math.min(width / 74, h / 70))
    local font = wide and math.min(19 * textScale, h * 0.36) or math.min(13 * textScale, h * 0.22)
    local title = field[1]
    if not wide and color and extra and extra ~= unavailable then
        local detail = title .. " " .. extra
        local base = math.min(font, 13 * scale)
        if draw.measureText(detail, base, 0, false).width <= width * 0.91 then title = detail end
    end
    draw.rect(x, y, w, h, ink, 8 * scale, 0.075)
    local right = left + width
    local titleWidth
    if wide then
        -- Give the metric name priority over the optional secondary reading.
        -- Narrow rows need room for both the unit and the longest throughput value.
        local titleLimit = math.min(width * 0.52, math.max(width * 0.42, width - 112 * scale))
        titleWidth = math.min(titleLimit, math.max(width * 0.28,
            draw.measureText(title, font, 0, true).width / 0.91))
        label(left, y + h * (color and 0.43 or 0.5), titleWidth, title, font, ink, true, "start")
    else
        label(left, y + h * 0.2, width, title, font, muted, false, "start")
    end
    if color then
        if wide then
            local middle = y + h * 0.43
            local valueWidth = width * 0.32
            local gap = math.min(8 * scale, width * 0.04)
            local detailWidth = width - titleWidth - valueWidth - gap
            if extra and extra ~= unavailable and detailWidth >= 0.7 * h then
                label(right - valueWidth - gap, middle, detailWidth, extra,
                    math.min(15 * textScale, h * 0.28), muted, false, "end")
            end
            label(right, middle, valueWidth, field[2], math.min(26 * textScale, h * 0.46), ink, true, "end")
        else
            label(left, y + h * 0.55, width, field[2], math.min(26 * textScale, h * 0.38), ink, true, "start")
        end
        local load = field[4]
        if load then
            local bar = math.min(4 * textScale, h * 0.06)
            local filled = width * math.max(0, math.min(1, load / 100))
            draw.rect(left, y + h * 0.82, width, bar, muted, bar / 2, 0.22)
            if filled > 0 then draw.rect(left, y + h * 0.82, filled, bar, color, bar / 2, 1) end
        end
        return
    end

    local first, second = field[2], field[3]
    if key == "processorPower" then
        first, second = "CPU  " .. first, "GPU  " .. second
    end
    local size = math.min(17 * textScale, h * (wide and 0.3 or 0.24))
    local longest = math.max(draw.measureText(first, size, 0, true).width,
        draw.measureText(second, size, 0, true).width)
    if wide then
        local middle = y + h / 2
        local slot = (width - titleWidth) / 2
        -- A change in watts or throughput must not reflow the row.
        if slot >= 5.8 * size then
            local fit = math.min(size, size * slot * 0.91 / longest)
            label(right - slot, middle, slot, first, fit, ink, true, "end")
            label(right, middle, slot, second, fit, ink, true, "end")
        else
            local stacked = math.min(size, size * slot * 2 * 0.91 / longest)
            label(right, y + h * 0.3, slot * 2, first, stacked, ink, true, "end")
            label(right, y + h * 0.7, slot * 2, second, stacked, ink, true, "end")
        end
    else
        if longest > width * 0.91 then size = size * width * 0.91 / longest end
        label(left, y + h * 0.5, width, first, size, ink, true, "start")
        label(left, y + h * 0.79, width, second, size, ink, true, "start")
    end
end

-- Keep whole cards in view. A one-column list scrolls down, a wide strip scrolls across.
local function cardGrid(w, h, count, showChart, strip)
    local rowBudget = showChart and h - 104 or h - 7
    local maxRows = strip and 1 or math.max(1, math.floor(rowBudget / (showChart and 64 or 54)))
    local cardWidth = h < 90 and 96 or math.max(84, math.min(126, h * 0.355))
    local across = math.max(1, math.floor((w - 6) / (cardWidth + 5)))
    if h >= w * 1.45 and maxRows >= count then across = 1 end
    local rows = math.ceil(count / across)
    if rows > maxRows and not strip and (h >= w or (across == 1 and maxRows > 1)) then
        return rows, across, maxRows, across
    end
    rows = math.min(maxRows, rows)
    local columns = math.ceil(count / rows)
    -- Balance partial columns so the last scroll position is not mostly blank.
    rows = math.ceil(count / columns)
    return rows, columns, rows, math.min(across, columns)
end

local function dashboard(context, model)
    local panel = context.surface == "popover"
    local w, h = layout.contentWidth(), layout.contentHeight()
    if panel then w, h = layout.width(), layout.height() end
    if w <= 0 or h <= 0 then return end
    local placement = context.placementId or "desktop"
    local dpi = context.dpi.scaleX
    local ink, muted, cpuColor, gpuColor, memoryColor = colors()
    local visible = {}
    for _, item in ipairs(cards) do
        if panel or enabled(item.setting) then visible[#visible + 1] = item.key end
    end
    if not panel then
        interaction.region({key = "dashboard", shape = {type = "rect", x = 0, y = 0, width = w, height = h},
            events = {contextMenu = {id = "dashboard.menu", scope = "component"}},
            accessibility = {role = "group", label = l10n.tr("dash.name")}})
        rotating[placement] = nil
        if #visible > 1 and layout.columns() == 1 and layout.rows() == 1 then
            rotating[placement] = true
            visible = {visible[math.floor(time.now() / rotationMs) % #visible + 1]}
        end
    end
    local count = #visible
    local values = sample(model)
    local strip = not panel and layout.rows() == 1
    local showChart = not strip and enabled("chart") and w >= 270 * dpi and h >= 300 * dpi
    local rows, columns, down, across = cardGrid(w / dpi, h / dpi, math.max(1, count), showChart, strip)
    local scale = math.min(dpi * 1.25, w / (across * 86), h / (down * 54))
    local pad, gap = 6 * scale, 5 * scale
    local top = pad
    if showChart then
        local unit = math.min(scale, w / 280)
        local graph = math.min(h * 0.38, w * 0.7, h - 2 * pad - down * 64 * dpi)
        if count == 0 then graph = h - pad - 40 * dpi end
        chart(context, model, values, w, graph, pad, unit, ink, muted, cpuColor, gpuColor)
        top = graph + pad
    end
    if count == 0 then
        scrollLayouts[placement] = nil
        local hint = w < 110 * dpi and l10n.tr("dash.cards") or l10n.tr("dash.empty")
        label(w / 2, (top + h) / 2, w * 0.9, hint, 14 * dpi, muted)
        return
    end
    local cellW = (w - pad * 2 - (across - 1) * gap) / across
    local cellH = (h - top - pad - (down - 1) * gap) / down
    -- Single-column strips can use the full row. Keep compact grids stacked
    -- and use the same arrangement even when the last row stretches.
    local wide = (across == 1 and cellW >= 2.5 * cellH)
        or (cellW >= 2.8 * cellH and cellW >= 200 * scale)
    local dx, dy = 0, 0
    local horizontal = columns > across
    local overflow = horizontal or rows > down
    if overflow then
        local viewport = {type = "rect", x = 0, y = top - pad, width = w, height = h - top + pad}
        local spec = {key = "dashboard.cards", shape = viewport}
        if horizontal then
            spec.orientation = "horizontal"
            spec.contentWidth = math.ceil(w + (columns - across) * (cellW + gap))
        else
            spec.contentHeight = math.ceil(viewport.height + (rows - down) * (cellH + gap))
        end
        local scroll = interaction.scroll(spec)
        local signature = table.concat(visible, ",") .. ":" .. scroll.orientation .. ":" .. down .. ":" .. across
        if scrollLayouts[placement] ~= signature then
            scroll.offset = interaction.setScrollOffset(spec.key, 0)
            scrollLayouts[placement] = signature
        end
        if horizontal then dx = scroll.offset else dy = scroll.offset end
        draw.pushClip(0, viewport.y, w, viewport.height, {scroll = scroll, fadeLength = pad})
    elseif not panel then
        scrollLayouts[placement] = nil
    end

    local loadColors = {cpu = cpuColor, gpu = gpuColor, memory = memoryColor}
    for n, key in ipairs(visible) do
        local index = n - 1
        local column, row = index % columns, math.floor(index / columns)
        if horizontal then column, row = math.floor(index / rows), index % rows end
        local width, height = cellW, cellH
        if horizontal and column == columns - 1 then
            height = (h - top - pad + gap) / (count - column * rows) - gap
        elseif not horizontal and row == rows - 1 then
            width = (w - 2 * pad + gap) / (count - row * columns) - gap
        end
        local x = pad + column * (width + gap) - dx
        local y = top + row * (height + gap) - dy
        if x < w and x + width > 0 and y < h and y + height > top - pad then
            local field = values[key]
            local extra = key == "cpu" and values.cpuTemp or key == "gpu" and values.gpuTemp or
                key == "memory" and field[5] or nil
            card(x, y, width, height, key, field, extra, loadColors[key], scale, ink, muted, wide)
        end
    end
    if overflow then draw.popClip() end
end

local function menu(_, model, request)
    if request.id ~= "dashboard.menu" then return nil end
    local toggles = {}
    for _, item in ipairs(cards) do
        toggles[#toggles + 1] = {id = "card." .. item.key, label = item.title,
            checked = enabled(item.setting), keepOpen = true}
    end
    local items = {{label = l10n.tr("dash.cards"), icon = utf8.char(0xE5F2), iconFont = "fluent", children = toggles}}
    local selected = storage.get("gpuAdapter")
    local choices = {{id = "adapter.auto", label = l10n.tr("dash.auto"), checked = not selected or selected == ""}}
    for _, gpu in ipairs(value(model.gpu).adapters or {}) do
        choices[#choices + 1] = {id = "adapter." .. gpu.id, label = gpu.name, checked = selected == gpu.id}
    end
    if #choices > 2 then
        items[#items + 1] = {label = "GPU", icon = utf8.char(0xE4A2), iconFont = "fluent", children = choices}
    end
    return ui.menu(items)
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
    groups = {{id = "cards", label = l10n.tr("dash.cards")}},
    fields = {
        {key = "chart", type = "bool", label = l10n.tr("dash.chart"), default = true,
         agentDescription = "Shows the last minute of CPU and GPU load with a legend inside the chart at the top right on multi-row desktop panels at least 270 by 300 logical pixels. Independent of which cards are selected."},
        {key = "temperatures", type = "bool", label = l10n.tr("dash.temps"), default = true,
         agentDescription = "Shows available CPU and GPU temperatures on this desktop panel when the card is large enough."},
    },
}

for _, item in ipairs(cards) do
    table.insert(settings.fields, {
        key = item.setting, type = "bool", group = "cards", label = item.title, default = true,
        agentDescription = "Shows the " .. item.name .. " card on this desktop placement. " ..
            "The context menu controls the same setting. Enabled cards cycle every four seconds at 1x1 " ..
            "and scroll vertically in tall panels or horizontally in wide strips when needed. Does not change the status bar or Dock.",
    })
end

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
        if event.kind == "schedule" and event.id == "cards.rotate" and next(rotating) then
            widget.invalidate()
        end
        if event.kind == "action" and event.id then
            for _, item in ipairs(cards) do
                if event.id == "card." .. item.key then
                    storage.set(item.setting, enabled(item.setting) and "0" or "1")
                    widget.invalidate()
                    return
                end
            end
        end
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
