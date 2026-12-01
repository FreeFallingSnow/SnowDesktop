-- system-monitor/main.lua - API v2 system data subscriptions
local subscriptions = {}
local gpuSubscriptionDetails
local gpuSelection = {}
local cardLayout = module.require("modules/card_layout.lua")
local cardPreferences = module.require("modules/card_preferences.lua")
local monitorData = module.require("modules/monitor_data.lua")
local monitorSources = module.require("modules/monitor_sources.lua")
local hardware = module.require("modules/hardware_details.lua")

local fluent = {
    refresh = utf8.char(0xF13D),
    style = utf8.char(0xF592),
    size = utf8.char(0xF66C), -- resize_20_regular
    orientation = utf8.char(0xE89F), -- orientation_20_regular
    first = utf8.char(0xE32D), -- chevron_double_up_20_regular
    previous = utf8.char(0xF19B), -- arrow_up_20_regular
    next = utf8.char(0xF148), -- arrow_down_20_regular
    last = utf8.char(0xE329), -- chevron_double_down_20_regular
    reset = utf8.char(0xF19F), -- arrow_reset_20_regular
    gpu = utf8.char(0xE4AC), -- developer_board_20_regular
}

local style = {
    bg = 0x0F172A,
    border = 0xFFFFFF,
    alpha = 0.34,
    borderAlpha = 0.16,
    gradientEndA = 0.30,
}

local settings = {
    fields = {
        { key = "show_cpu",
            agentDescription = "Includes the processor card in the monitor's packed card layout.",
            label = l10n.tr("lua_widget.system_monitor.show_cpu"), type = "bool", default = monitorSources.defaults.cpu
        },
        { key = "show_memory",
            agentDescription = "Includes the physical memory card in the packed card layout.",
            label = l10n.tr("lua_widget.system_monitor.show_memory"), type = "bool", default = monitorSources.defaults.memory
        },
        { key = "show_gpu",
            agentDescription = "Includes the graphics utilization card in the packed card layout.",
            label = l10n.tr("lua_widget.system_monitor.show_gpu"), type = "bool", default = monitorSources.defaults.gpu
        },
        { key = "show_vram",
            agentDescription = "Includes the graphics memory card in the packed card layout.",
            label = l10n.tr("lua_widget.system_monitor.show_vram"), type = "bool", default = monitorSources.defaults.vram
        },
        { key = "show_network",
            agentDescription = "Includes the download and upload rate card in the packed card layout.",
            label = l10n.tr("lua_widget.system_monitor.show_network"), type = "bool", default = monitorSources.defaults.network
        },
        { key = "show_battery",
            agentDescription = "Includes the battery status card where data is available.",
            label = l10n.tr("lua_widget.system_monitor.show_battery"), type = "bool", default = monitorSources.defaults.battery
        },
        { key = "show_storage",
            agentDescription = "Includes the storage capacity card in the packed card layout.",
            label = l10n.tr("lua_widget.system_monitor.show_storage"), type = "bool", default = monitorSources.defaults.storage
        },
        { key = "show_disk_io",
            agentDescription = "Includes the disk throughput card in the packed card layout.",
            label = l10n.tr("lua_widget.system_monitor.show_disk_io"), type = "bool", default = monitorSources.defaults.disk_io
        },
        { key = "show_uptime",
            agentDescription = "Includes the system uptime card in the packed card layout.",
            label = l10n.tr("lua_widget.system_monitor.show_uptime"), type = "bool", default = monitorSources.defaults.uptime
        },
        { key = "show_cpu_temperature",
            agentDescription = "Shows one CPU hardware card with temperature from a compatible Intel platform driver, CPU package power from a Windows RAPL energy meter, and the processor frequency reported by Windows. Each unavailable reading is shown as a dash.",
            label = l10n.tr("lua_widget.system_monitor.cpu_temperature"), type = "bool", default = monitorSources.defaults.cpu_temperature
        },
        { key = "show_gpu_temperature",
            agentDescription = "Shows one hardware card for the GPU selected in System Monitor, with driver temperature, power draw and graphics core frequency. Power and frequency require a compatible NVIDIA driver. Each unavailable reading is shown as a dash.",
            label = l10n.tr("lua_widget.system_monitor.gpu_temperature"), type = "bool", default = monitorSources.defaults.gpu_temperature
        },
    },
}

local cardTitles = {
    cpu = "CPU", memory = l10n.tr("lua_widget.system_monitor.memory"),
    gpu = "GPU", vram = l10n.tr("lua_widget.system_monitor.vram"),
    network = l10n.tr("lua_widget.system_monitor.network"),
    battery = l10n.tr("lua_widget.system_monitor.battery"),
    storage = l10n.tr("lua_widget.system_monitor.storage"),
    disk_io = l10n.tr("lua_widget.system_monitor.disk_io"),
    uptime = l10n.tr("lua_widget.system_monitor.uptime"),
    cpu_temperature = l10n.tr("lua_widget.system_monitor.cpu_temperature"),
    gpu_temperature = l10n.tr("lua_widget.system_monitor.gpu_temperature"),
}
local sizeFields = {}
for _, field in ipairs(settings.fields) do
    local id = field.key:sub(6)
    sizeFields[#sizeFields + 1] = field
    sizeFields[#sizeFields + 1] = {
        key = "size_" .. id,
        agentDescription = "Sets the preferred grid span of this metric card. The component packs visible cards into the current viewport and scrolls when they exceed it.",
        label = l10n.tr("lua_widget.system_monitor.card_size", cardTitles[id]),
        type = "select", default = "1x1", options = cardLayout.sizes,
    }
end
settings.fields = sizeFields
table.insert(settings.fields, 1, {
    key = "main_font_scale",
    agentDescription = "Scales the main numeric readings inside the cards. The card packing sizes are controlled separately.",
    label = l10n.tr("lua_widget.system_monitor.main_font_scale"),
    type = "int", default = 100, min = 70, max = 150,
})
local mainScale = 1
local function mainFont(size)
    return layout.fontCu(size) * mainScale
end

local function getPalette()
    local theme = widget.theme()
    if theme and theme.contentTheme == 1 then
        return {
            cardBg = 0xFFFFFF,
            cardBgA = 0.14,
            cardBd = 0x334155,
            cardBdA = 0.12,
            cardText = 0x1E293B,
            cardSub = 0x334155,
            trackBg = 0xE2E8F0,
            netDown = 0x0D9488,
            netUp = 0xEA580C,
            usageHigh = 0xDC2626,
            usageMed = 0xD97706,
            usageLow = 0x059669,
        }
    end
    return {
        cardBg = 0x000000,
        cardBgA = 0.08,
        cardBd = 0xFFFFFF,
        cardBdA = 0.10,
        cardText = 0xFFFFFF,
        cardSub = 0xF1F5F9,
        trackBg = 0x1E293B,
        netDown = 0x67D5B5,
        netUp = 0xFFB56B,
        usageHigh = 0xFF6B6B,
        usageMed = 0xFFD166,
        usageLow = 0x4ECB71,
    }
end

local function clamp(value)
    return math.max(0, math.min(100, value or 0))
end

local function usageColor(percent, palette)
    if percent >= 90 then return palette.usageHigh end
    if percent >= 70 then return palette.usageMed end
    return palette.usageLow
end

local function formatBytes(bytes)
    return l10n.formatBytes(math.max(0, bytes or 0), {
        base = 1024,
        maximumFractionDigits = 1,
    })
end

local function formatRate(bytes)
    return formatBytes(bytes) .. "/s"
end

local function rateLine(symbol, bytes, color)
    local value = bytes ~= nil and formatRate(bytes) or "—"
    local amount, unit = value:match("^(.-)" .. utf8.char(0x202F) .. "(.+)$")
    return { text = symbol .. " " .. value, symbol = symbol, value = value,
        amount = amount or value, unit = unit, color = color }
end

local function formatPercent(value)
    return l10n.formatNumber(clamp(value), {
        maximumFractionDigits = 0,
    }) .. "%"
end

local function joinDetails(...)
    local values = {}
    local parts = table.pack(...)
    for index = 1, parts.n do
        local value = parts[index]
        if value and value ~= "" then values[#values + 1] = value end
    end
    return #values > 0 and l10n.formatList(values) or nil
end

local function appendMetric(metrics, label, value)
    if value then metrics[#metrics + 1] = label .. "  " .. value end
end

local function temperature(value)
    return hardware.quantity(value, "°C", 0)
end

local function formatUptime(milliseconds)
    local dayMs = 24 * 60 * 60 * 1000
    if milliseconds >= dayMs then
        local days = math.floor(milliseconds / dayMs)
        local hours = math.floor((milliseconds % dayMs) / (60 * 60 * 1000))
        return l10n.tr("lua_widget.system_monitor.days_hours",
            days, hours)
    end
    return l10n.formatDuration(milliseconds, { style = "short" })
end

local function uptimeParts(milliseconds)
    local parts, remaining = {}, math.max(0, milliseconds)
    for _, unit in ipairs({ 86400000, 3600000, 60000, 1000 }) do
        local count = math.floor(remaining / unit)
        remaining = remaining % unit
        if count > 0 then
            local text = unit == 86400000 and l10n.tr("lua_widget.system_monitor.days", count) or
                l10n.formatDuration(count * unit, { style = "short" })
            parts[#parts + 1] = { text = text }
        end
        if #parts == 3 then break end
    end
    if #parts == 0 then parts[1] = { text = l10n.formatDuration(0, { style = "short" }) } end
    return parts
end

local function showCard(name)
    return monitorSources.cardShown(name, storage.get("show_" .. name))
end

local function subscriptionValue(handle, permissionGranted)
    if permissionGranted == false then return nil, "permission" end
    if not handle then return nil, "unavailable" end
    local snapshot = handle:value()
    if snapshot.available then
        return snapshot.value, snapshot.stale and "stale" or nil
    end
    if snapshot.warmingUp then return nil, "waiting" end
    if snapshot.error == "permissionDenied" then
        return nil, "permission"
    end
    if snapshot.error == "notPresent" then return nil, "notPresent" end
    return nil, "unavailable"
end

local function statusText(status)
    if not status then return nil end
    local keys = {
        waiting = "lua_widget.system_monitor.waiting",
        stale = "lua_widget.system_monitor.stale",
        unavailable = "lua_widget.system_monitor.unavailable",
        permission = "lua_widget.system_monitor.permission_required",
        notPresent = "lua_widget.system_monitor.not_present",
    }
    return l10n.tr(keys[status] or keys.unavailable)
end

local function detailsWithStatus(details, status)
    local values = {}
    if details and details ~= "" then values[#values + 1] = details end
    local statusValue = statusText(status)
    if statusValue then values[#values + 1] = statusValue end
    if #values == 0 then return nil end
    return l10n.formatList(values)
end

local function summarizeStorage(value)
    if not value or not value.volumes then return nil end
    local result = { totalBytes = 0, usedBytes = 0, names = {} }
    for _, volume in ipairs(value.volumes) do
        if volume.capacityAvailable and (volume.capacityBytes or 0) > 0 then
            local total = math.max(0, volume.capacityBytes)
            local free = math.max(0, math.min(total,
                volume.freeBytes or 0))
            result.totalBytes = result.totalBytes + total
            result.usedBytes = result.usedBytes + total - free
            if volume.displayName and volume.displayName ~= "" then
                result.names[#result.names + 1] = volume.displayName
            end
        end
    end
    if result.totalBytes <= 0 then return nil end
    return result
end

local function fitFontSize(text, fontSize, minimum, maxWidth, bold, maxHeight)
    local fitted = fontSize
    local metrics = draw.measureText(text, fitted, 0, bold == true)
    while fitted > minimum and (metrics.width > maxWidth or
            (maxHeight and metrics.height > maxHeight)) do
        fitted = fitted - 1
        metrics = draw.measureText(text, fitted, 0, bold == true)
    end
    return fitted, metrics
end

local function drawMarqueeText(key, x, y, text, fontSize, color,
        viewportWidth)
    local metrics = draw.measureText(text, fontSize, 0, false)
    return draw.marqueeText({
        key = key,
        x = x,
        y = y,
        width = viewportWidth,
        height = metrics.height,
        text = text,
        size = fontSize,
        color = color,
        speed = 24,
        gap = layout.cu(24),
    })
end

local function centeredText(x, y, width, height, text, size, color, bold)
    local font = fitFontSize(text, size, layout.fontCu(9), width, bold, height)
    draw.text(x + width / 2, y + height / 2, text, font,
        color, width, bold, true, height, nil, nil, { x = "center", y = "center" })
end

local function gauge(x, y, width, height, info, palette)
    local side = math.max(1, math.min(width, height, layout.cu(120)))
    local cx, cy = x + width / 2, y + height / 2
    local color = info.color or palette.netDown
    if info.id == "battery" then
        local w, h = side * 0.80, side * 0.34
        local left, top = cx - w / 2, cy - h * 0.9
        draw.strokeRect(left, top, w, h, palette.cardSub,
            layout.cu(4), layout.cu(1.5), 0.70)
        draw.rect(left + w, top + h * 0.3, side * 0.04, h * 0.4,
            palette.cardSub, layout.cu(1), 0.70)
        local pad = layout.cu(3)
        if info.progress ~= nil and info.progress > 0 then
            draw.rect(left + pad, top + pad, (w - pad * 2) * info.progress,
                h - pad * 2, color, layout.cu(2), 0.9)
        end
        centeredText(x, top + h + layout.cu(5), width, side * 0.32,
            info.value, math.min(mainFont(32), side * 0.30 * mainScale), palette.cardText, true)
    elseif widget.hasFeature("draw.advanced") then
        local radius = side * 0.43
        local thickness = math.max(layout.cu(3), side * 0.065)
        draw.arc(cx, cy, radius, 135, 270, thickness, palette.cardBd, 0.14)
        if info.progress ~= nil and info.progress > 0 then
            draw.arc(cx, cy, radius, 135, 270 * info.progress, thickness, color, 1)
        end
        centeredText(cx - side * 0.34, cy - side * 0.18, side * 0.68, side * 0.36,
            info.value, math.min(mainFont(32), side * 0.30 * mainScale), palette.cardText, true)
    else
        -- The existing immediate API still gives older hosts a useful layout.
        centeredText(x, y, width, height * 0.75, info.value,
            mainFont(24), palette.cardText, true)
        draw.rect(x, y + height * 0.82, width, layout.cu(5), palette.trackBg, layout.cu(2))
        if info.progress ~= nil and info.progress > 0 then
            draw.rect(x, y + height * 0.82, width * info.progress,
                layout.cu(5), color, layout.cu(2))
        end
    end
end

local function wrappedText(x, y, width, height, text, palette, key)
    if not text or text == "" or height <= 0 then return end
    local size = layout.fontCu(12)
    local metrics = draw.measureText(text, size, width, false)
    if metrics.height > height + 0.5 then
        local lineHeight = draw.measureText(text, size, 0, false).height
        drawMarqueeText(key .. ".detail", x, y + math.max(0, (height - lineHeight) / 2),
            text, size, palette.cardSub, width)
        return
    end
    draw.text(x, y + height / 2, text, size, palette.cardSub,
        width, false, false, height, nil, nil, { y = "center" })
end

local function capacityText(x, y, width, height, info, palette, horizontal)
    local gap = layout.cu(8)
    local cellWidth = horizontal and (width - gap) / 2 or width
    local cellHeight = horizontal and height or (height - gap) / 2
    local values = {
        { l10n.tr("lua_widget.system_monitor.used"), info.capacity.used },
        { l10n.tr("lua_widget.system_monitor.total"), info.capacity.total },
    }
    for index, item in ipairs(values) do
        local left = x + (horizontal and (index - 1) * (cellWidth + gap) or 0)
        local top = y + (horizontal and 0 or (index - 1) * (cellHeight + gap))
        local labelHeight = math.min(layout.cu(16), cellHeight * 0.45)
        draw.text(left, top, item[1], layout.fontCu(10), palette.cardSub,
            cellWidth, false, true, labelHeight)
        local font = fitFontSize(item[2], layout.fontCu(16), layout.fontCu(10), cellWidth, true)
        draw.text(left, top + labelHeight, item[2], font, palette.cardText,
            cellWidth, true, true, cellHeight - labelHeight)
    end
end

local function drawExpanded(x, y, width, height, info, palette, columns, rows)
    local gap = layout.cu(8)
    local large = columns > 1 and rows > 1
    if info.lines or info.timeParts then
        local values = info.lines or info.timeParts
        local horizontal = columns > 1 and (not info.timeParts or rows == 1)
        local footer = info.sub and math.min(layout.cu(rows > 1 and 36 or 18), height * 0.23) or 0
        local progressHeight = info.progress ~= nil and layout.cu(8) or 0
        local bodyHeight = height - footer - progressHeight - gap
        local cellWidth = horizontal and (width - gap * (#values - 1)) / #values or width
        local cellHeight = horizontal and bodyHeight or (bodyHeight - gap * (#values - 1)) / #values
        for index, line in ipairs(values) do
            local left = x + (horizontal and (index - 1) * (cellWidth + gap) or 0)
            local top = y + (horizontal and 0 or (index - 1) * (cellHeight + gap))
            if index > 1 then
                if horizontal then
                    draw.line(left - gap / 2, y, left - gap / 2, y + bodyHeight,
                        layout.cu(1), palette.cardBd, 0.12)
                else
                    draw.line(x, top - gap / 2, x + width, top - gap / 2,
                        layout.cu(1), palette.cardBd, 0.12)
                end
            end
            if line.symbol then
                local groupHeight = math.min(cellHeight, layout.cu(66))
                local groupTop = top + (cellHeight - groupHeight) / 2
                local headingHeight = groupHeight * 0.32
                local heading = line.symbol .. (line.unit and (" " .. line.unit) or "")
                centeredText(left, groupTop, cellWidth, headingHeight, heading,
                    layout.fontCu(12), line.color, false)
                centeredText(left, groupTop + headingHeight, cellWidth, groupHeight - headingHeight,
                    line.amount, mainFont(large and 32 or (rows > 1 and 24 or 22)), line.color, true)
            else
                centeredText(left, top, cellWidth, cellHeight, line.text,
                    mainFont(large and 26 or 20), palette.cardText, true)
            end
        end
        wrappedText(x, y + bodyHeight + gap, width, footer, info.sub, palette, info.id)
        if info.progress ~= nil then
            draw.rect(x, y + height - layout.cu(4), width, layout.cu(4),
                palette.trackBg, layout.cu(2))
            if info.progress > 0 then
                draw.rect(x, y + height - layout.cu(4), width * info.progress,
                    layout.cu(4), info.color, layout.cu(2))
            end
        end
        return
    end

    if rows == 1 then
        local gaugeWidth = width * 0.43
        centeredText(x, y, gaugeWidth, height * 0.72, info.value,
            mainFont(24), palette.cardText, true)
        draw.rect(x, y + height * 0.82, gaugeWidth, layout.cu(4), palette.trackBg, layout.cu(2))
        if info.progress ~= nil and info.progress > 0 then
            draw.rect(x, y + height * 0.82, gaugeWidth * info.progress, layout.cu(4),
                info.color, layout.cu(2))
        end
        local textX, textWidth = x + gaugeWidth + gap, width - gaugeWidth - gap
        if info.capacity then
            local statusHeight = info.expandedStatus and layout.cu(18) or 0
            capacityText(textX, y, textWidth, height - statusHeight, info, palette, false)
            wrappedText(textX, y + height - statusHeight, textWidth, statusHeight,
                info.expandedStatus, palette, info.id)
        else
            wrappedText(textX, y, textWidth, height, info.sub, palette, info.id)
        end
    else
        local detail = info.sub
        if info.capacity then detail = info.expandedSub end
        local detailHeight = detail and math.min(height * 0.30,
            draw.measureText(detail, layout.fontCu(12), width, false).height) or 0
        local capacityHeight = info.capacity and layout.cu(columns > 1 and 40 or 76) or 0
        local gaugeHeight = math.min(layout.cu(info.capacity and 76 or 120),
            math.max(layout.cu(32), height - detailHeight - capacityHeight - gap * 2))
        local groupHeight = gaugeHeight + capacityHeight + detailHeight + gap * (detailHeight > 0 and 2 or 1)
        local groupTop = y + math.max(0, (height - groupHeight) / 2)
        if info.capacity or columns == 1 then
            centeredText(x, groupTop, width, gaugeHeight * 0.74, info.value,
                mainFont(large and 32 or 24), palette.cardText, true)
            draw.rect(x, groupTop + gaugeHeight * 0.85, width, layout.cu(6), palette.trackBg, layout.cu(3))
            if info.progress ~= nil and info.progress > 0 then
                draw.rect(x, groupTop + gaugeHeight * 0.85, width * info.progress,
                    layout.cu(6), info.color, layout.cu(3))
            end
        else
            gauge(x, groupTop, width, gaugeHeight, info, palette)
        end
        if info.capacity then
            capacityText(x, groupTop + gaugeHeight + gap, width, capacityHeight,
                info, palette, columns > 1)
        end
        wrappedText(x, groupTop + gaugeHeight + capacityHeight + gap * 2,
            width, detailHeight, detail, palette, info.id)
    end
end

local function drawHardwareReadings(x, y, width, height, readings, palette)
    local gap = layout.cu(8)
    local labelHeight = math.min(layout.cu(15), height * 0.22)
    local columnWidth = (width - gap) / 2
    local function textAt(left, middle, text, textWidth, textHeight, font, bold, color, minimum)
        local size = fitFontSize(text, font, minimum or layout.fontCu(8), textWidth, bold, textHeight)
        draw.text(left, middle, text, size, color, textWidth, bold, true,
            textHeight, nil, nil, { y = "center" })
    end

    -- Reserve enough room for the units even as readings gain digits.
    local footerMinimum = layout.fontCu(7)
    local footerFits = columnWidth >= layout.cu(28) and
        draw.measureText("8.88 GHz", footerMinimum, 0, true).width + layout.cu(2) <= columnWidth and
        draw.measureText("888.8 W", footerMinimum, 0, true).width + layout.cu(2) <= columnWidth
    if footerFits and columnWidth < layout.cu(52) then
        for index = 2, #readings do
            local item = readings[index]
            if draw.measureText(item.label, layout.fontCu(8), 0, false).width + 1 > columnWidth then
                footerFits = false
            end
        end
    end
    local temperature = readings[1]
    if not footerFits or height < layout.cu(60) then
        local compactLabelHeight = math.min(layout.cu(13), height * 0.2)
        local lineHeight = math.min(layout.cu(21), (height - compactLabelHeight) / #readings)
        local top = y + (height - compactLabelHeight - lineHeight * #readings) / 2
        textAt(x, top + compactLabelHeight / 2, temperature.label, width, compactLabelHeight,
            layout.fontCu(10), false, palette.cardSub)
        local valuesTop = top + compactLabelHeight
        textAt(x, valuesTop + lineHeight / 2, temperature.value, width, lineHeight,
            math.min(mainFont(22), lineHeight * 0.82), true, palette.cardText)
        for index = 2, #readings do
            local reading = readings[index]
            local middle = valuesTop + (index - 0.5) * lineHeight
            local size, measured = fitFontSize(reading.value, mainFont(14),
                layout.fontCu(8), width * 0.61, true, lineHeight)
            local valueWidth = math.min(width, measured.width + layout.cu(1))
            local labelWidth = math.max(1, width - valueWidth - gap / 4)
            local labelFont = fitFontSize(reading.label, layout.fontCu(10), layout.fontCu(7),
                labelWidth, false, lineHeight)
            draw.text(x, middle, reading.label, labelFont, palette.cardSub, labelWidth,
                false, true, lineHeight, nil, nil, { y = "center" })
            draw.text(x + width, middle, reading.value, size, palette.cardText,
                valueWidth, true, true, lineHeight, nil, nil, { x = "end", y = "center" })
        end
        return
    end

    local mainHeight = math.min(layout.cu(68), (height - gap) * 0.59)
    local footerHeight = math.min(layout.cu(44), height - mainHeight - gap)
    local top = y + (height - mainHeight - gap - footerHeight) / 2
    textAt(x, top + labelHeight / 2, temperature.label, width, labelHeight,
        layout.fontCu(11), false, palette.cardSub)
    local valueHeight = mainHeight - labelHeight
    textAt(x, top + labelHeight + valueHeight / 2, temperature.value, width,
        valueHeight, math.min(mainFont(34), valueHeight * 0.84), true, palette.cardText)

    local divider = top + mainHeight + gap / 2
    draw.line(x, divider, x + width, divider, layout.cu(1), palette.cardBd, palette.cardBdA)
    local footerTop = top + mainHeight + gap
    for index = 2, #readings do
        local reading = readings[index]
        local left = x + (index - 2) * (columnWidth + gap)
        textAt(left, footerTop + labelHeight / 2, reading.label, columnWidth, labelHeight,
            layout.fontCu(10), false, palette.cardSub)
        local secondaryHeight = footerHeight - labelHeight
        textAt(left, footerTop + labelHeight + secondaryHeight / 2, reading.value, columnWidth,
            secondaryHeight, math.min(mainFont(17), secondaryHeight * 0.82), true, palette.cardText, footerMinimum)
    end
end

local function drawCard(x, y, width, height, info, palette, columns, rows)
    draw.rect(x, y, width, height, palette.cardBg,
        layout.cu(10), palette.cardBgA)
    draw.strokeRect(x, y, width, height, palette.cardBd,
        layout.cu(10), layout.cu(1.0), palette.cardBdA)

    local inset = layout.cu(8)
    local subFont = layout.fontCu(12)
    local contentWidth = math.max(1, width - inset * 2)
    local title = info.title
    if info.readings then
        local font, measured = fitFontSize(title, subFont, layout.fontCu(8), contentWidth, true)
        subFont = font
        if measured.width > contentWidth then
            title = info.id == "cpu_temperature" and "CPU" or "GPU"
            subFont = layout.fontCu(12)
        end
    end
    local titleTop = y + layout.cu(6)
    local titleHeight = draw.measureText(title, subFont, 0, true).height
    draw.pushClip(x + inset, titleTop, contentWidth,
        math.max(1, height - layout.cu(12)))
    draw.text(x + inset, titleTop, title, subFont,
        palette.cardSub, contentWidth, true, true)

    if info.readings then
        local top = titleTop + titleHeight + layout.cu(3)
        drawHardwareReadings(x + inset, top, contentWidth, math.max(1, y + height - inset - top),
            info.readings, palette)
        draw.popClip()
        return
    end

    if columns > 1 or rows > 1 then
        local top = titleTop + titleHeight + layout.cu(6)
        local bodyHeight = y + height - layout.cu(8) - top
        local metrics = info.metrics or {}
        local metricColumns = columns > 1 and 2 or 1
        local lineHeight = layout.cu(16)
        local chartHeight = rows > 1 and info.history and #info.history > 1 and layout.cu(23) or 0
        local metricRows = rows > 1 and math.min(math.ceil(#metrics / metricColumns),
            math.max(0, math.floor((bodyHeight * 0.53 - chartHeight) / lineHeight))) or 0
        local gap = (metricRows > 0 or chartHeight > 0) and layout.cu(5) or 0
        local mainHeight = bodyHeight - metricRows * lineHeight - chartHeight - gap
        drawExpanded(x + inset, top, contentWidth, mainHeight, info, palette, columns, rows)
        local detailTop = top + mainHeight + gap
        for index = 1, math.min(#metrics, metricRows * metricColumns) do
            local column = (index - 1) % metricColumns
            local row = math.floor((index - 1) / metricColumns)
            local cellWidth = contentWidth / metricColumns
            wrappedText(x + inset + column * cellWidth, detailTop + row * lineHeight,
                cellWidth - layout.cu(3), lineHeight, metrics[index], palette, info.id .. index)
        end
        if chartHeight > 0 then
            local points = info.history
            local finish = points[#points].timestamp
            local maximum = info.lines and 1024 or 100
            if info.lines then
                for _, point in ipairs(points) do
                    maximum = math.max(maximum, point.value or 0, point.secondary or 0)
                end
            end
            local chartTop = detailTop + metricRows * lineHeight
            local function series(key, color)
                local prevX, prevY, prevTime
                for _, point in ipairs(points) do
                    local number = point[key]
                    if number then
                        local px = x + inset + contentWidth * math.max(0, 1 - (finish - point.timestamp) / 60000)
                        local py = chartTop + chartHeight * (1 - math.min(1, math.max(0, number / maximum)))
                        if prevX and point.timestamp - prevTime <= 2500 then
                            draw.line(prevX, prevY, px, py, layout.cu(1.2), color)
                        end
                        prevX, prevY, prevTime = px, py, point.timestamp
                    else
                        prevX = nil
                    end
                end
            end
            series("value", info.lines and palette.netDown or info.color)
            if info.lines then series("secondary", palette.netUp) end
        end
        draw.popClip()
        return
    end

    local barY = info.progress ~= nil and (y + height - layout.cu(16)) or nil
    local subMetrics = info.sub and draw.measureText(info.sub, subFont, 0, false)
    local subBottom = barY and (barY - layout.cu(4)) or
        (y + height - layout.cu(6))
    local bodyTop = titleTop + titleHeight + layout.cu(4)
    local bodyBottom = (subMetrics and (subBottom - subMetrics.height) or
        barY or (y + height - layout.cu(6))) - layout.cu(4)
    local bodyHeight = math.max(1, bodyBottom - bodyTop)

    if info.lines then
        local sideBySide = width > height * 1.5
        local lineGap = layout.cu(2)
        local slotHeight = sideBySide and bodyHeight or
            (bodyHeight - lineGap * (#info.lines - 1)) / #info.lines
        local slotWidth = sideBySide and
            (contentWidth - lineGap * (#info.lines - 1)) / #info.lines or contentWidth
        local fitted, groupHeight = {}, lineGap * (#info.lines - 1)
        for index, line in ipairs(info.lines) do
            local font, metrics = fitFontSize(line.text,
                math.min(mainFont(24), slotHeight * 0.70 * mainScale),
                layout.fontCu(9), slotWidth, false, slotHeight)
            fitted[index] = { font = font, metrics = metrics }
            groupHeight = groupHeight + metrics.height
        end
        local nextY = bodyTop + math.max(0, (bodyHeight - groupHeight) / 2)
        for index, line in ipairs(info.lines) do
            local font, metrics = fitted[index].font, fitted[index].metrics
            local lineX = x + inset + (sideBySide and (index - 1) * (slotWidth + lineGap) or 0)
            local lineY = sideBySide and (bodyTop + bodyHeight / 2) or nextY
            draw.text(lineX, lineY,
                line.text, font, line.color or palette.cardText,
                slotWidth, false, true, metrics.height, nil, nil,
                sideBySide and { y = "center" } or nil)
            nextY = nextY + metrics.height + lineGap
        end
    else
        local valueFont = math.min(mainFont(20), bodyHeight * 0.48 * mainScale)
        if info.wrapValue then
            -- Keep localized duration units intact instead of wrapping a
            -- final CJK character onto a line of its own.
            local count = math.min(2, #info.timeParts)
            local lineHeight = bodyHeight / count
            for index = 1, count do
                centeredText(x + inset, bodyTop + (index - 1) * lineHeight,
                    contentWidth, lineHeight, info.timeParts[index].text,
                    mainFont(15), palette.cardText, true)
            end
        else
            valueFont = fitFontSize(info.value, valueFont,
                layout.fontCu(10), contentWidth, true, bodyHeight)
            draw.text(x + width / 2, bodyTop + bodyHeight / 2,
                info.value, valueFont, palette.cardText, contentWidth, true,
                true, bodyHeight, nil, nil, { x = "center", y = "center" })
        end
    end

    if barY then
        local barInset = layout.cu(8)
        local barHeight = layout.cu(4)
        draw.rect(x + barInset, barY, width - barInset * 2,
            barHeight, palette.trackBg, layout.cu(2), 1.0)
        draw.rect(x + barInset, barY,
            (width - barInset * 2) * info.progress,
            barHeight, info.color, layout.cu(2), 1.0)
    end

    if info.sub then
        drawMarqueeText(info.id, x + layout.cu(8),
            subBottom - subMetrics.height, info.sub, subFont,
            palette.cardSub, contentWidth)
    end
    draw.popClip()
end

local function reconcileSubscriptions()
    gpuSubscriptionDetails = monitorSources.reconcile(subscriptions, showCard,
        widget.hasFeature, widget.hasPermission, data.subscribe,
        gpuSubscriptionDetails)
end

local function selectedGpu(value)
    -- Migrate legacy "all" lazily without writing storage during rendering.
    local savedId = storage.get("gpu_scope") ~= "all" and
        storage.get("gpu_adapter_id") or nil
    local snapshot = subscriptions.gpu and subscriptions.gpu:value()
    local choice = monitorData.rememberGpuChoice(gpuSelection, value, savedId,
        storage.get("gpu_adapter_name"), snapshot and snapshot.timestamp)
    return choice and choice.id or savedId, choice and choice.name or
        storage.get("gpu_adapter_name")
end

local function persistGpuSelection()
    local value = subscriptionValue(subscriptions.gpu)
    local id = selectedGpu(value)
    local choice = monitorData.resolveGpuChoice(value, id)
    if not choice then return end
    if storage.get("gpu_adapter_id") ~= choice.id then
        storage.set("gpu_adapter_id", choice.id)
    end
    if storage.get("gpu_adapter_name") ~= choice.name then
        storage.set("gpu_adapter_name", choice.name)
    end
    if storage.get("gpu_scope") ~= "selected" then
        storage.set("gpu_scope", "selected")
    end
    gpuSelection.sourceId = choice.id
end

local function flushNetworkDaily(model)
    local daily = model.networkDaily
    if not daily.dirty then return end
    storage.set("network_daily", table.concat({daily.day, daily.received, daily.sent}, "|"))
    daily.dirty = false
    daily.lastSaved = time.monotonic()
end

local function recordNetworkDaily(model)
    local traffic, status = subscriptionValue(subscriptions.network,
        widget.hasPermission("system.network.read"))
    if status or not traffic or traffic.observedReceivedBytes == nil then return end
    local parts = time.parts(nil, "local")
    if not parts then return end
    local day = string.format("%04d-%02d-%02d", parts.year, parts.month, parts.day)
    hardware.updateDaily(model.networkDaily, traffic.observedReceivedBytes, traffic.observedSentBytes, day)
    if time.monotonic() - model.networkDaily.lastSaved >= 30000 then flushNetworkDaily(model) end
end

local function refreshNetworkStatistics(model)
    if not widget.hasFeature("schedule.basic") then return end
    local active = subscriptions.network ~= nil and widget.hasFeature("time.calendar") and
        widget.hasFeature("data.system.network.traffic.interfaces")
    if active ~= model.networkTimer then
        model.networkTimer = active
        if active then schedule.every("system.networkDaily", 2500, { whenHidden = "pause" })
        else schedule.cancel("system.networkDaily") end
    end
    if active then recordNetworkDaily(model) end
end

local function setup()
    if not storage.get("hardware_cards_migrated") then
        if monitorSources.cardShown("cpu_frequency", storage.get("show_cpu_frequency")) or
            monitorSources.cardShown("cpu_package_power", storage.get("show_cpu_package_power")) then
            storage.set("show_cpu_temperature", "1")
        end
        storage.set("hardware_cards_migrated", "1")
    end
    reconcileSubscriptions()
    persistGpuSelection()
    local day, received, sent = (storage.get("network_daily") or ""):
        match("^(%d%d%d%d%-%d%d%-%d%d)|(%d+)|(%d+)$")
    local model = { previousLayout = "", networkDaily = {
        day = day, received = tonumber(received) or 0, sent = tonumber(sent) or 0,
        lastSaved = time.monotonic(),
    } }
    refreshNetworkStatistics(model)
    return model
end

local function cardHistory(key, feature, adapterId)
    local handle = subscriptions[key]
    local size = storage.get("size_" .. key)
    if not handle or not size or size:sub(-1) ~= "2" or
        not widget.hasFeature("data.subscription.history") or
        (feature and not widget.hasFeature(feature)) then return nil end
    if key == "gpu" then
        return adapterId and handle:history({ adapterId = adapterId }) or nil
    end
    return handle:history()
end

local function buildCards(model)
    local palette = getPalette()
    local cpu, cpuState = subscriptionValue(subscriptions.cpu)
    local cpuTelemetry = subscriptionValue(subscriptions.cpuTelemetry)
    local memory, memoryState = subscriptionValue(subscriptions.memory)
    local gpuValue, gpuState = subscriptionValue(subscriptions.gpu)
    local gpuTelemetry = subscriptionValue(subscriptions.gpuTelemetry)
    local gpuId, gpuIdentity = selectedGpu(gpuValue)
    local gpuDetails = widget.hasFeature("data.system.gpu.details")
    local gpu = monitorData.summarizeGpu(gpuValue, gpuId, gpuDetails)
    local adapter = gpuValue and hardware.device(gpuValue.adapters, gpuId)
    if not gpu and not gpuState then gpuState = "notPresent" end
    if gpu then
        gpuIdentity = gpu.name
    elseif gpuId and gpuId ~= "" then
        gpuIdentity = l10n.formatList({
            gpuIdentity or l10n.tr("lua_widget.system_monitor.gpu_selected"),
            l10n.tr("lua_widget.system_monitor.gpu_choose_hint"),
        })
    end
    local powerPermission = widget.hasPermission("system.power.read")
    local networkPermission = widget.hasPermission("system.network.read")
    local storagePermission = widget.hasPermission("system.storage.read")
    local power, powerState = subscriptionValue(subscriptions.power,
        powerPermission)
    local network, networkState = subscriptionValue(subscriptions.network,
        networkPermission)
    local networkStatus, networkStatusState = subscriptionValue(
        subscriptions.networkStatus, networkPermission)
    local storageValue, storageState = subscriptionValue(
        subscriptions.storage, storagePermission)
    local storageSummary = summarizeStorage(storageValue)
    if not storageSummary and not storageState then
        storageState = "notPresent"
    end
    local diskIo, diskIoState = subscriptionValue(subscriptions.diskIo,
        storagePermission)
    local disk = diskIo and hardware.device(diskIo.disks, model.diskId)
    if disk and disk.name ~= model.diskName then disk = nil end
    local networkInterface = network and hardware.device(network.interfaces, model.networkId)
    local cards = {}

    if showCard("cpu") then
        local percent = cpu and clamp(cpu.usagePercent) or nil
        cards[#cards + 1] = {
            id = "cpu",
            title = "CPU",
            value = percent and formatPercent(percent) or "—",
            progress = percent and percent / 100 or nil,
            color = usageColor(percent or 0, palette),
            history = cardHistory("cpu"),
            sub = detailsWithStatus(
                cpu and cpu.name ~= "" and cpu.name or
                (cpu and cpu.logicalProcessors and cpu.logicalProcessors > 0 and
                    l10n.tr("lua_widget.system_monitor.threads",
                        cpu.logicalProcessors) or nil), cpuState),
        }
    end

    if showCard("memory") then
        local percent = memory and clamp(memory.usagePercent) or nil
        local metrics = {}
        if memory then
            appendMetric(metrics, l10n.tr("lua_widget.system_monitor.available"),
                memory.freeBytes and formatBytes(memory.freeBytes))
            appendMetric(metrics, l10n.tr("lua_widget.system_monitor.committed"),
                memory.commitLimitBytes and memory.commitLimitBytes > 0 and
                formatBytes(memory.commitUsedBytes) .. " / " .. formatBytes(memory.commitLimitBytes))
        end
        cards[#cards + 1] = {
            id = "memory",
            title = l10n.tr("lua_widget.system_monitor.memory"),
            value = percent and formatPercent(percent) or "—",
            progress = percent and percent / 100 or nil,
            color = usageColor(percent or 0, palette),
            metrics = metrics,
            history = cardHistory("memory", "data.system.memory.history"),
            capacity = memory and memory.totalBytes and memory.totalBytes > 0 and {
                used = formatBytes(memory.usedBytes), total = formatBytes(memory.totalBytes),
            } or nil,
            expandedSub = statusText(memoryState),
            expandedStatus = statusText(memoryState),
            sub = detailsWithStatus(memory and memory.totalBytes and
                memory.totalBytes > 0 and
                    (formatBytes(memory.usedBytes) .. " / " ..
                        formatBytes(memory.totalBytes)) or nil,
                memoryState),
        }
    end

    if showCard("gpu") then
        local percent = gpu and gpu.usagePercent and clamp(gpu.usagePercent) or nil
        local metrics = {}
        local engines = {}
        for _, engine in ipairs(adapter and adapter.engines or {}) do
            local kind = engine.type and engine.type:lower() or ""
            if kind == "3d" or kind == "videodecode" or kind == "videoencode" then
                engines[kind] = math.max(engines[kind] or 0, engine.usagePercent)
            end
        end
        appendMetric(metrics, "3D", engines["3d"] and formatPercent(engines["3d"]))
        appendMetric(metrics, l10n.tr("lua_widget.system_monitor.video_decode"),
            engines.videodecode and formatPercent(engines.videodecode))
        appendMetric(metrics, l10n.tr("lua_widget.system_monitor.video_encode"),
            engines.videoencode and formatPercent(engines.videoencode))
        cards[#cards + 1] = {
            id = "gpu",
            title = "GPU",
            value = percent and formatPercent(percent) or "—",
            progress = percent and percent / 100 or nil,
            color = usageColor(percent or 0, palette),
            metrics = metrics,
            history = cardHistory("gpu", "data.system.gpu.history", adapter and adapter.id),
            sub = detailsWithStatus(gpuIdentity,
                gpuState or (gpu and gpuDetails and not percent and "unavailable")),
        }
    end

    if showCard("vram") then
        local total = gpu and gpu.dedicatedMemoryBytes or 0
        local used = gpu and gpu.dedicatedUsedBytes or nil
        local percent = total > 0 and used and clamp(used / total * 100) or nil
        local details = total > 0 and ((used and formatBytes(used) or "—") ..
            " / " .. formatBytes(total)) or nil
        local metrics = {}
        if gpu and gpu.sharedMemoryBytes > 0 then
            appendMetric(metrics, l10n.tr("lua_widget.system_monitor.shared_memory"),
                (gpu.sharedUsedBytes and formatBytes(gpu.sharedUsedBytes) or "—") ..
                " / " .. formatBytes(gpu.sharedMemoryBytes))
        end
        cards[#cards + 1] = {
            id = "vram",
            title = l10n.tr("lua_widget.system_monitor.vram"),
            value = percent and formatPercent(percent) or "—",
            progress = percent and percent / 100 or nil,
            color = usageColor(percent or 0, palette),
            metrics = metrics,
            capacity = total > 0 and {
                used = used and formatBytes(used) or "—", total = formatBytes(total),
            } or nil,
            expandedSub = statusText(gpuState or (gpu and gpuDetails and not percent and "unavailable")),
            expandedStatus = statusText(gpuState or (gpu and gpuDetails and not percent and "unavailable")),
            sub = detailsWithStatus(details,
                gpuState or (gpu and gpuDetails and not percent and "unavailable")),
        }
    end

    if showCard("network") then
        local connectivity = networkStatus and
            networkStatus.connectivity or nil
        local networkDetails = nil
        if connectivity == "internet" then
            networkDetails = l10n.tr("lua_widget.system_monitor.online")
        elseif connectivity == "local" then
            networkDetails = l10n.tr(
                "lua_widget.system_monitor.local_only")
        elseif connectivity == "none" then
            networkDetails = l10n.tr("lua_widget.system_monitor.offline")
        end
        if networkStatus and networkStatus.costKnown and
            networkStatus.metered then
            networkDetails = networkDetails and l10n.formatList({
                networkDetails,
                l10n.tr("lua_widget.system_monitor.metered"),
            }) or l10n.tr("lua_widget.system_monitor.metered")
        end
        local effectiveNetworkState = networkState or networkStatusState
        if model.networkId and not networkInterface then
            effectiveNetworkState = networkState or "notPresent"
        end
        local traffic = model.networkId and networkInterface or nil
        if not model.networkId and network and network.connected then traffic = network end
        local metrics = {}
        local daily = model.networkDaily
        if networkPermission and daily.day and daily.lastReceived then
            appendMetric(metrics, l10n.tr("lua_widget.system_monitor.today_traffic"),
                "↓ " .. formatBytes(daily.received) .. "  ↑ " .. formatBytes(daily.sent))
        end
        cards[#cards + 1] = {
            id = "network",
            title = l10n.tr("lua_widget.system_monitor.network"),
            lines = {
                rateLine("↓", traffic and traffic.downloadBytesPerSecond, palette.netDown),
                rateLine("↑", traffic and traffic.uploadBytesPerSecond, palette.netUp),
            },
            metrics = metrics,
            history = not model.networkId and cardHistory("network") or nil,
            sub = detailsWithStatus(joinDetails(model.networkName, networkDetails),
                effectiveNetworkState),
        }
    end

    if showCard("battery") then
        local percent = power and clamp(power.batteryPercent) or nil
        local status
        if power and power.charging then
            status = l10n.tr("lua_widget.system_monitor.charging")
        elseif power and power.acPower and percent == 100 then
            status = l10n.tr("lua_widget.system_monitor.battery_full_state")
        elseif power and power.acPower then
            status = l10n.tr("lua_widget.system_monitor.plugged_in")
        elseif percent and percent <= 20 then
            status = l10n.tr("lua_widget.system_monitor.low_battery")
        elseif power then
            status = l10n.tr("lua_widget.system_monitor.battery_on_battery")
        end
        local watts = power and power.powerWatts
        if watts and watts ~= 0 then
            local magnitude = math.abs(watts)
            local reading = magnitude < 0.05 and "<0.1 W" or hardware.quantity(magnitude, "W")
            if reading then
                status = watts < 0 and l10n.tr("lua_widget.system_monitor.discharging_watts", reading)
                    or l10n.tr("lua_widget.system_monitor.charging_watts", reading)
            end
        end
        if power and not power.acPower and
            (power.estimatedRemainingSeconds or 0) > 0 then
            local remaining = l10n.tr(
                "lua_widget.system_monitor.remaining",
                l10n.formatDuration(
                    power.estimatedRemainingSeconds * 1000,
                    { style = "short" }))
            status = status and l10n.formatList({ status, remaining }) or
                remaining
        end
        local batteryMetrics = {}
        if power then
            appendMetric(batteryMetrics, l10n.tr("lua_widget.system_monitor.voltage"),
                hardware.quantity(power.voltageVolts, "V", 2))
            appendMetric(batteryMetrics, l10n.tr("lua_widget.system_monitor.current"),
                hardware.quantity(power.currentAmps, "A", 2))
            appendMetric(batteryMetrics, l10n.tr("lua_widget.system_monitor.battery_temperature"),
                temperature(power.temperatureCelsius))
            appendMetric(batteryMetrics, l10n.tr("lua_widget.system_monitor.battery_capacity"),
                power.remainingMilliwattHours and hardware.quantity(power.remainingMilliwattHours / 1000, "Wh"))
            appendMetric(batteryMetrics, l10n.tr("lua_widget.system_monitor.battery_full"),
                power.fullMilliwattHours and hardware.quantity(power.fullMilliwattHours / 1000, "Wh"))
            appendMetric(batteryMetrics, l10n.tr("lua_widget.system_monitor.battery_design"),
                power.designMilliwattHours and hardware.quantity(power.designMilliwattHours / 1000, "Wh"))
            appendMetric(batteryMetrics, l10n.tr("lua_widget.system_monitor.battery_health"),
                power.fullMilliwattHours and power.designMilliwattHours and power.designMilliwattHours > 0 and
                hardware.quantity(power.fullMilliwattHours / power.designMilliwattHours * 100, "%", 0))
            appendMetric(batteryMetrics, l10n.tr("lua_widget.system_monitor.battery_cycles"),
                power.cycleCount and l10n.formatNumber(power.cycleCount, { maximumFractionDigits = 0 }))
        end
        cards[#cards + 1] = {
            id = "battery",
            title = l10n.tr("lua_widget.system_monitor.battery"),
            value = percent and formatPercent(percent) or "—",
            progress = percent and percent / 100 or nil,
            color = usageColor(100 - (percent or 100), palette),
            metrics = batteryMetrics,
            sub = detailsWithStatus(status, powerState),
        }
    end

    if showCard("storage") then
        local percent = storageSummary and clamp(
            storageSummary.usedBytes / storageSummary.totalBytes * 100) or
            nil
        local details = storageSummary and
            (formatBytes(storageSummary.usedBytes) .. " / " ..
                formatBytes(storageSummary.totalBytes)) or nil
        if storageSummary and #storageSummary.names > 0 then
            details = l10n.formatList({
                details,
                l10n.formatList(storageSummary.names),
            })
        end
        cards[#cards + 1] = {
            id = "storage",
            title = l10n.tr("lua_widget.system_monitor.storage"),
            value = percent and formatPercent(percent) or "—",
            progress = percent and percent / 100 or nil,
            color = usageColor(percent or 0, palette),
            capacity = storageSummary and {
                used = formatBytes(storageSummary.usedBytes), total = formatBytes(storageSummary.totalBytes),
            } or nil,
            expandedSub = detailsWithStatus(storageSummary and l10n.formatList(storageSummary.names), storageState),
            expandedStatus = statusText(storageState),
            sub = detailsWithStatus(details, storageState),
        }
    end

    if showCard("disk_io") then
        local data = model.diskId and disk or nil
        if not model.diskId then data = diskIo end
        local percent = data and data.busyPercent and clamp(data.busyPercent) or nil
        cards[#cards + 1] = {
            id = "disk_io",
            title = l10n.tr("lua_widget.system_monitor.disk_io"),
            lines = {
                rateLine("↓", data and data.readBytesPerSecond, palette.netDown),
                rateLine("↑", data and data.writeBytesPerSecond, palette.netUp),
            },
            progress = percent and percent / 100 or nil,
            color = usageColor(percent or 0, palette),
            sub = detailsWithStatus(joinDetails(temperature(data and data.temperatureCelsius),
                percent and formatPercent(percent), model.diskName),
                diskIoState or (model.diskId and not disk and "notPresent")),
        }
    end

    if showCard("uptime") then
        local uptime = system.uptime()
        cards[#cards + 1] = {
            id = "uptime",
            title = l10n.tr("lua_widget.system_monitor.uptime"),
            value = formatUptime(uptime.milliseconds),
            wrapValue = true,
            timeParts = uptimeParts(uptime.milliseconds),
            color = palette.usageLow,
        }
    end
    local function addReadingCard(id, temp, watts, frequency)
        if not showCard(id) then return end
        cards[#cards + 1] = { id = id, title = cardTitles[id], readings = {
            { label = l10n.tr("lua_widget.system_monitor.metric_temperature"), value = temperature(temp) or "—" },
            { label = l10n.tr("lua_widget.system_monitor.metric_power"), value = hardware.quantity(watts, "W") or "—" },
            { label = l10n.tr("lua_widget.system_monitor.metric_frequency"),
                value = hardware.quantity(frequency and frequency / 1000, "GHz", 2) or "—" },
        } }
    end
    addReadingCard("cpu_temperature", cpuTelemetry and cpuTelemetry.temperatureCelsius,
        cpuTelemetry and cpuTelemetry.packagePowerWatts, cpuTelemetry and cpuTelemetry.frequencyMHz)
    local selectedTelemetry = gpuTelemetry and hardware.device(gpuTelemetry.adapters, gpuId)
    addReadingCard("gpu_temperature", adapter and adapter.temperatureCelsius,
        selectedTelemetry and selectedTelemetry.powerWatts, selectedTelemetry and selectedTelemetry.frequencyMHz)
    return cards, palette
end

local function horizontalGrid()
    return cardPreferences.orientation(storage.get("layout")) == "horizontal" and
        widget.hasFeature("interaction.scroll.orientation")
end

local function canDragCards()
    return widget.hasFeature("interaction.pointerCapture")
end

local function cancelDrag(model)
    if model.dragScrolling and widget.hasFeature("schedule.basic") then
        schedule.cancel("system.dragScroll")
    end
    model.drag = nil
    model.scrollStep = nil
    model.dragScrolling = nil
end

local function dragEvents(id)
    return {
        pointerDown = { id = "system.dragStart", value = id },
        pointerMove = { id = "system.dragMove", value = id },
        pointerUp = { id = "system.dragEnd", value = id },
        contextMenu = { id = "system.menu", scope = "component",
            value = { cardId = id } },
    }
end

local function containsPoint(shape, x, y)
    return shape and type(x) == "number" and type(y) == "number" and
        x >= shape.x and x <= shape.x + shape.width and
        y >= shape.y and y <= shape.y + shape.height
end

local function updateDrag(model, value)
    local drag = model.drag
    if not drag or type(value.x) ~= "number" or type(value.y) ~= "number" then
        return
    end
    drag.x, drag.y = value.x, value.y
    if drag.active or math.max(math.abs(drag.x - drag.startX),
        math.abs(drag.y - drag.startY)) < (model.dragThreshold or 4) then
        return
    end
    drag.active = true
    if widget.hasFeature("schedule.basic") then
        model.dragScrolling = true
        schedule.every("system.dragScroll", 100, { whenHidden = "pause" })
    end
end

local function render(_context, model)
    mainScale = cardPreferences.fontScale(storage.get("main_font_scale"))
    if model.drag and (not canDragCards() or
        not interaction.isPressed("system.card." .. model.drag.id)) then
        cancelDrag(model)
    end
    local width = layout.contentWidth()
    local height = layout.contentHeight()
    -- Use the same rounded viewport the scroll host will hit-test.
    local viewportWidth = cardLayout.hostExtent(width)
    local viewportHeight = cardLayout.hostExtent(height)
    local cards, palette = buildCards(model)
    local savedOrder = storage.get("card_order")
    cards = cardPreferences.arrange(cards, savedOrder)
    local columns = math.max(1, layout.columns())
    local visibleRows = math.max(1, layout.rows())
    local horizontal = horizontalGrid()
    local sizeFor = function(id) return storage.get("size_" .. id) end
    local inset = layout.cu(4)
    local horizontalGap = layout.cu(4)
    local verticalGap = layout.cu(4)
    local availableWidth = math.max(1, viewportWidth - inset * 2)
    local cardWidth = math.max(1, math.floor((availableWidth -
        horizontalGap * (columns - 1)) / columns))
    local function layoutCards(cardList, ordered)
        local cells, packed, signature
        if horizontal then
            cells, packed, signature = cardLayout.pack(cardList, visibleRows,
                function(id) return cardLayout.swapSize(sizeFor(id)) end, ordered)
            cells, packed = cardLayout.transpose(cells)
        else
            cells, packed, signature = cardLayout.pack(cardList, columns,
                sizeFor, ordered)
        end
        local occupiedRows = 0
        for _, cell in ipairs(cells) do
            occupiedRows = math.max(occupiedRows, cell.row + cell.rows)
        end
        local cardHeight = cardLayout.cardHeight(math.max(occupiedRows, #cells > 0 and 1 or 0),
            visibleRows, layout.cellHeight(), viewportHeight, verticalGap, inset)
        local visibleMain = horizontal and columns or visibleRows
        local unit = horizontal and cardWidth or cardHeight
        local gap = horizontal and horizontalGap or verticalGap
        local viewportMain = horizontal and viewportWidth or viewportHeight
        -- A card crossing the viewport edge needs a continuous grid;
        -- otherwise preserve the existing clean break before the overflow.
        local continuous = cardLayout.crossesViewport(cells, visibleMain, horizontal)
        local contentMain = cardLayout.contentHeight(packed, visibleMain, unit,
            gap, inset, viewportMain, continuous)
        local frames = {}
        for index, cell in ipairs(cells) do
            local x, y, w, h = cardLayout.gridFrame(cell, cardWidth, cardHeight,
                horizontalGap, verticalGap, inset, visibleMain, viewportMain,
                continuous, horizontal)
            frames[index] = { id = cardList[index].id, x = x, y = y, w = w, h = h,
                columns = cell.columns, rows = cell.rows }
        end
        return frames, packed, signature, contentMain, cardHeight
    end
    local ordered = cardPreferences.customOrder(savedOrder)
    local restingFrames, rows, signature, contentMain, cardHeight =
        layoutCards(cards, ordered)
    local drawCards, frames = cards, restingFrames
    local draggingId = model.drag and model.drag.active and model.drag.id
    if draggingId and containsPoint({ x = 0, y = 0, width = viewportWidth,
        height = viewportHeight }, model.drag.x, model.drag.y) then
        local previousOffset = model.scrollOffset or 0
        local target = cardLayout.dropTarget(restingFrames, draggingId,
            model.drag.x + (horizontal and previousOffset or 0),
            model.drag.y + (horizontal and 0 or previousOffset), horizontal)
        local previewCards = cardPreferences.preview(cards, draggingId, target)
        if previewCards ~= cards then
            frames, rows, _, contentMain, cardHeight = layoutCards(previewCards, true)
            drawCards = previewCards
        end
    end

    local layoutKey = (horizontal and "h" or "v") .. ":" .. signature ..
        ":" .. columns .. ":" .. visibleRows .. ":" .. viewportWidth ..
        ":" .. viewportHeight
    local resetScroll = layoutKey ~= model.previousLayout
    model.previousLayout = layoutKey
    local viewportShape = { type = "rect", x = 0, y = 0,
        width = viewportWidth, height = viewportHeight }
    local scrollSpec = { key = "system.cards", shape = viewportShape }
    if horizontal then
        scrollSpec.orientation = "horizontal"
        scrollSpec.contentWidth = contentMain
    else
        scrollSpec.contentHeight = contentMain
    end
    local scroll = interaction.scroll(scrollSpec)
    if resetScroll then
        scroll.offset = interaction.setScrollOffset("system.cards", 0)
    end
    if scroll.offset > scroll.maximum then
        scroll.offset = interaction.setScrollOffset("system.cards", scroll.maximum)
    end
    if model.drag and model.drag.active and model.scrollStep then
        scroll.offset = interaction.setScrollOffset("system.cards",
            math.max(0, math.min(scroll.maximum, math.floor(
                scroll.offset + model.scrollStep + 0.5))))
        model.scrollStep = nil
    end
    model.frames = restingFrames
    model.horizontal = horizontal
    model.viewport = viewportShape
    model.scrollOffset = scroll.offset
    model.scrollMaximum = scroll.maximum
    model.dragThreshold = math.max(4, layout.cu(4))
    model.scrollAmount = (horizontal and cardWidth or cardHeight) +
        (horizontal and horizontalGap or verticalGap)
    interaction.region({
        key = "system.surface",
        shape = viewportShape,
        events = { contextMenu = { id = "system.menu", scope = "component" } },
        accessibility = { role = "group",
            label = l10n.tr("lua_widget.system_monitor.name") },
    })
    draw.pushClip(0, 0, viewportWidth, viewportHeight)
    if rows == 0 then
        local emptyText = l10n.tr(
            "lua_widget.system_monitor.no_visible_cards")
        local emptyFont = layout.fontCu(14)
        local emptyMetrics = draw.measureText(
            emptyText, emptyFont, 0, true)
        local emptyWidth = math.min(viewportWidth, emptyMetrics.width)
        draw.text(math.max(0, (viewportWidth - emptyWidth) / 2),
            math.max(0, (viewportHeight - emptyMetrics.height) / 2),
            emptyText, emptyFont, palette.cardSub,
            math.max(1, emptyWidth + layout.cu(1)), true, true,
            0, 0.78)
    else
        for index, card in ipairs(drawCards) do
            local frame = frames[index]
            local x = frame.x - (horizontal and scroll.offset or 0)
            local y = frame.y - (horizontal and 0 or scroll.offset)
            local w, h = frame.w, frame.h
            if x + w > 0 and x < viewportWidth and
                y + h > 0 and y < viewportHeight then
                drawCard(x, y, w, h, card, palette, frame.columns, frame.rows)
                if draggingId == card.id then
                    draw.strokeRect(x, y, w, h, palette.cardText,
                        layout.cu(10), layout.cu(1.5), 0.85)
                else
                    local left = math.max(0, x)
                    local top = math.max(0, y)
                    local right = math.min(viewportWidth, x + w)
                    local bottom = math.min(viewportHeight, y + h)
                    local region = {
                        key = "system.card." .. card.id,
                        shape = { type = "rect", x = left, y = top,
                            width = right - left, height = bottom - top },
                        events = canDragCards() and dragEvents(card.id) or {
                            contextMenu = { id = "system.menu",
                                scope = "component",
                                value = { cardId = card.id } },
                        },
                        accessibility = { role = "group", label = card.title },
                    }
                    if canDragCards() then
                        region.cursor = "hand"
                        region.capturePointer = true
                    end
                    interaction.region(region)
                end
            end
        end
        if draggingId and cardTitles[draggingId] then
            interaction.region({
                key = "system.card." .. draggingId,
                shape = viewportShape,
                cursor = "hand",
                capturePointer = true,
                events = dragEvents(draggingId),
                accessibility = { role = "group",
                    label = cardTitles[draggingId] },
            })
        end
    end
    draw.popClip()

end

local function event(_context, model, value)
    persistGpuSelection()
    if value.kind == "resize" or
        (value.kind == "visibility" and not value.visible) then
        cancelDrag(model)
        if value.kind == "visibility" then flushNetworkDaily(model) end
        return
    end
    if value.kind == "visibility" then
        refreshNetworkStatistics(model)
        widget.invalidate()
        return
    end
    if value.kind == "schedule" and value.id == "system.networkDaily" then
        recordNetworkDaily(model)
        widget.invalidate()
        return
    end
    if value.kind == "schedule" and value.id == "system.dragScroll" then
        local drag, viewport = model.drag, model.viewport
        model.scrollStep = nil
        if drag and drag.active and containsPoint(viewport, drag.x, drag.y) then
            local span = model.scrollAmount or 24
            local leading = model.horizontal and drag.x or drag.y
            local origin = model.horizontal and viewport.x or viewport.y
            local extent = model.horizontal and viewport.width or viewport.height
            local edge = math.min(span, extent / 4)
            if leading < origin + edge and model.scrollOffset > 0 then
                model.scrollStep = -span / 2
            elseif leading > origin + extent - edge and
                model.scrollOffset < model.scrollMaximum then
                model.scrollStep = span / 2
            end
        end
        if model.scrollStep then widget.invalidate() end
        return
    end
    if value.kind == "settings.changed" or value.kind == "environment" then
        cancelDrag(model)
        reconcileSubscriptions()
        refreshNetworkStatistics(model)
        widget.invalidate()
        return
    end
    if value.kind ~= "action" then return end
    local cardId = value.value
    if type(cardId) ~= "string" then cardId = nil end
    if value.id == "system.dragStart" and cardId and value.button == 1 and
        canDragCards() and cardTitles[cardId] then
        cancelDrag(model)
        if containsPoint(model.viewport, value.x, value.y) then
            model.drag = { id = cardId, startX = value.x, startY = value.y,
                x = value.x, y = value.y }
        end
        return
    end
    if value.id == "system.dragMove" and model.drag and model.drag.id == cardId then
        if interaction.isPressed("system.card." .. cardId) then
            updateDrag(model, value)
            if model.drag and model.drag.active then widget.invalidate() end
        else
            cancelDrag(model)
        end
        return
    end
    if value.id == "system.dragEnd" and model.drag and model.drag.id == cardId then
        updateDrag(model, value)
        local drag = model.drag
        if drag.active and value.button == 1 and not value.cancelled and
            containsPoint(model.viewport, value.x, value.y) and model.frames then
            local target = cardLayout.dropTarget(model.frames, cardId,
                value.x + (model.horizontal and model.scrollOffset or 0),
                value.y + (model.horizontal and 0 or model.scrollOffset),
                model.horizontal)
            local saved = cardPreferences.moveTo(storage.get("card_order"),
                cardId, target, showCard)
            if saved then storage.set("card_order", saved) end
        end
        cancelDrag(model)
        widget.invalidate()
        return
    end
    if value.id == "system.orientation.vertical" or
        value.id == "system.orientation.horizontal" then
        local nextMode = value.id == "system.orientation.horizontal" and
            "horizontal" or "vertical"
        if cardPreferences.orientation(storage.get("layout")) ~= nextMode then
            cancelDrag(model)
            storage.set("layout", nextMode)
            widget.invalidate()
        end
    elseif value.id == "system.refresh" then
        refreshNetworkStatistics(model)
        widget.invalidate()
    elseif value.id == "system.order.reset" then
        storage.remove("card_order")
        widget.invalidate()
    elseif value.id and value.id:sub(1, 13) == "system.order." then
        local id, action = value.id:match("^system%.order%.([a-z_]+)%.([a-z]+)$")
        if id and cardTitles[id] and showCard(id) then
            local order = cardPreferences.move(storage.get("card_order"), id, action, showCard)
            if order then storage.set("card_order", order); widget.invalidate() end
        end
    elseif value.id and value.id:sub(1, 12) == "system.size." then
        local id, size = value.id:match("^system%.size%.([a-z_]+)%.([12]x[12])$")
        if id and cardTitles[id] and showCard(id) then
            storage.set("size_" .. id, size)
            widget.invalidate()
        end
    elseif value.id and value.id:sub(1, 18) == "system.gpu.select." then
        local id = value.id:sub(19)
        local gpuValue = subscriptionValue(subscriptions.gpu)
        local choice = monitorData.resolveGpuChoice(gpuValue, id)
        if choice then
            storage.set("gpu_adapter_id", choice.id)
            storage.set("gpu_adapter_name", choice.name)
            storage.set("gpu_scope", "selected")
            gpuSelection = { sourceId = choice.id, choice = choice }
            widget.invalidate()
        end
    elseif value.id and value.id:match("^system%.device%.") then
        local kind, id = value.id:match("^system%.device%.([a-z]+)%.([%w]+)$")
        if kind == "network" or kind == "disk" then
            local data = subscriptionValue(subscriptions[kind == "network" and "network" or "diskIo"])
            local devices = data and (kind == "network" and data.interfaces or data.disks)
            local item = hardware.device(devices, id)
            if item or id == "all" then
                model[kind .. "Id"] = item and item.id or nil
                model[kind .. "Name"] = item and item.name or nil
                widget.invalidate()
            end
        end
    elseif value.id == "system.resetStyle" then
        storage.set("bg", tostring(style.bg))
        storage.set("border", tostring(style.border))
        storage.set("alpha", tostring(style.alpha))
        storage.set("borderAlpha", tostring(style.borderAlpha))
        storage.set("gradientEndA", tostring(style.gradientEndA))
        storage.set("followPersonalization", "1")
    end
end

local function menu(_context, model, request)
    if request.id ~= "system.menu" then return nil end
    persistGpuSelection()
    local keepOpen = widget.hasFeature("interaction.contextMenu.keepOpen")
    local items = {}
    local function appendFlatChoices(choices)
        for _, item in ipairs(choices) do
            if item.checked then
                item.label = item.label .. "\t" .. l10n.tr("menu.status.current")
            end
            item.checked = nil
            items[#items + 1] = item
        end
    end
    local cardId = request.value and request.value.cardId
    if cardId and cardTitles[cardId] and showCard(cardId) then
        local selectedSize = cardLayout.size(storage.get("size_" .. cardId))
        local sizes = {}
        for _, size in ipairs(cardLayout.sizes) do
            sizes[#sizes + 1] = { id = "system.size." .. cardId .. "." .. size,
                label = size:gsub("x", " × "), checked = size == selectedSize,
                keepOpen = keepOpen }
        end
        local heading = l10n.tr("lua_widget.system_monitor.card_size", cardTitles[cardId])
        if widget.hasFeature("interaction.contextMenu.submenu") then
            items[#items + 1] = { label = heading, children = sizes,
                icon = fluent.size, iconFont = "fluent" }
        else
            items[#items + 1] = { id = "system.size.heading", label = heading, enabled = false }
            appendFlatChoices(sizes)
        end
        items[#items + 1] = { type = "separator" }
        local saved = storage.get("card_order")
        local moves = {
            { "first", l10n.tr("lua_widget.system_monitor.order_first") },
            { "previous", l10n.tr("lua_widget.system_monitor.order_previous") },
            { "next", l10n.tr("lua_widget.system_monitor.order_next") },
            { "last", l10n.tr("lua_widget.system_monitor.order_last") },
        }
        for _, move in ipairs(moves) do
            items[#items + 1] = {
                id = "system.order." .. cardId .. "." .. move[1], label = move[2],
                icon = fluent[move[1]], iconFont = "fluent",
                enabled = cardPreferences.move(saved, cardId, move[1], showCard) ~= nil,
            }
        end
        items[#items + 1] = { type = "separator" }
    end
    if widget.hasFeature("interaction.scroll.orientation") then
        local orientation = cardPreferences.orientation(storage.get("layout"))
        local directions = {
            { id = "system.orientation.vertical",
                label = l10n.tr("lua_widget.system_monitor.orientation_vertical"),
                checked = orientation == "vertical", keepOpen = keepOpen },
            { id = "system.orientation.horizontal",
                label = l10n.tr("lua_widget.system_monitor.orientation_horizontal"),
                checked = orientation == "horizontal", keepOpen = keepOpen },
        }
        local heading = l10n.tr("lua_widget.system_monitor.orientation")
        if widget.hasFeature("interaction.contextMenu.submenu") then
            items[#items + 1] = { label = heading, children = directions,
                icon = fluent.orientation, iconFont = "fluent" }
        else
            items[#items + 1] = { id = "system.orientation.heading",
                label = heading, enabled = false }
            appendFlatChoices(directions)
        end
        items[#items + 1] = { type = "separator" }
    end
    items[#items + 1] = { id = "system.order.reset",
        label = l10n.tr("lua_widget.system_monitor.order_reset"),
        icon = fluent.reset, iconFont = "fluent",
        enabled = cardPreferences.customOrder(storage.get("card_order")) }
    items[#items + 1] = { type = "separator" }
    if showCard("gpu") or showCard("vram") or showCard("gpu_temperature") then
        local gpuValue, gpuState = subscriptionValue(subscriptions.gpu)
        local selectedId, selectedName = selectedGpu(gpuValue)
        local choices = monitorData.gpuChoices(gpuValue)
        local gpuItems = {}
        local found = false
        for _, choice in ipairs(choices) do
            found = found or choice.id == selectedId
            gpuItems[#gpuItems + 1] = {
                id = "system.gpu.select." .. choice.id,
                label = choice.label,
                checked = choice.id == selectedId,
                keepOpen = keepOpen,
            }
        end
        if selectedId and selectedId ~= "" and not found then
            -- Choosing a replacement removes this row and closes the menu.
            gpuItems[#gpuItems + 1] = {
                id = "system.gpu.unavailable",
                label = detailsWithStatus(selectedName or
                    l10n.tr("lua_widget.system_monitor.gpu_selected"),
                    gpuState or "notPresent"),
                enabled = false,
            }
        elseif #choices == 0 then
            gpuItems[#gpuItems + 1] = {
                id = "system.gpu.unavailable",
                label = statusText(gpuState or "notPresent"), enabled = false,
            }
        end
        if widget.hasFeature("interaction.contextMenu.submenu") then
            items[#items + 1] = {
                label = l10n.tr("lua_widget.system_monitor.gpu_choose"),
                children = gpuItems,
                icon = fluent.gpu, iconFont = "fluent",
            }
        else
            -- Older hosts still expose selection as ordinary menu items.
            items[#items + 1] = {
                id = "system.gpu.heading",
                label = l10n.tr("lua_widget.system_monitor.gpu_choose"),
                enabled = false,
            }
            appendFlatChoices(gpuItems)
        end
        items[#items + 1] = { type = "separator" }
    end
    local function deviceChoices(kind, title, devices, chosen)
        if type(devices) ~= "table" or #devices == 0 and not chosen then return end
        local prefix = "system.device." .. kind .. "."
        local choices = { { id = prefix .. "all", checked = not chosen, keepOpen = keepOpen,
            label = l10n.tr("lua_widget.system_monitor.all_devices") } }
        for _, device in ipairs(devices) do
            choices[#choices + 1] = { id = prefix .. device.id, checked = device.id == chosen,
                label = device.name ~= "" and device.name or device.id, keepOpen = keepOpen }
        end
        if widget.hasFeature("interaction.contextMenu.submenu") then
            items[#items + 1] = { label = title, children = choices }
        else
            items[#items + 1] = { id = prefix .. "heading", label = title, enabled = false }
            appendFlatChoices(choices)
        end
        items[#items + 1] = { type = "separator" }
    end
    if showCard("network") and (not cardId or cardId == "network") then
        local traffic = subscriptionValue(subscriptions.network)
        deviceChoices("network", l10n.tr("lua_widget.system_monitor.choose_network"),
            traffic and traffic.interfaces or {}, model.networkId)
    end
    if showCard("disk_io") and (not cardId or cardId == "disk_io") then
        local storageIo = subscriptionValue(subscriptions.diskIo)
        deviceChoices("disk", l10n.tr("lua_widget.system_monitor.choose_disk"),
            storageIo and storageIo.disks or {}, model.diskId)
    end
    items[#items + 1] =
        {
            id = "system.refresh",
            label = l10n.tr("lua_widget.system_monitor.refresh"),
            icon = fluent.refresh,
            iconFont = "fluent",
        }
    items[#items + 1] = { type = "separator" }
    items[#items + 1] =
        {
            id = "system.resetStyle",
            label = l10n.tr("lua_widget.common.reset_style"),
            icon = fluent.style,
            iconFont = "fluent",
        }
    return ui.menu(items)
end

local function dispose(_context, model)
    if model then cancelDrag(model) end
    if model and model.networkTimer then schedule.cancel("system.networkDaily") end
    if model then flushNetworkDaily(model) end
    persistGpuSelection()
    for _, handle in pairs(subscriptions) do
        handle:unsubscribe()
    end
    subscriptions = {}
    gpuSubscriptionDetails = nil
    gpuSelection = {}
end

return widget.define({
    name = l10n.tr("lua_widget.system_monitor.name"),
    useCustomStyle = true,
    followPersonalizationDefault = true,
    showTitle = false,
    bottomBarHover = true,
    bg = style.bg,
    border = style.border,
    alpha = style.alpha,
    borderAlpha = style.borderAlpha,
    gradientEndA = style.gradientEndA,
    settings = settings,
    setup = setup,
    render = render,
    event = event,
    menu = menu,
    dispose = dispose,
})
