local controls = module.require("modules/ui.lua")
local readings = module.require("modules/readouts.lua")
local M = {}
local text, row, column, rule = controls.text, controls.row, controls.column, controls.rule


local function windowEntry(window, colors, width)
    local title = readings.windowTitle(window)
    local scope = window.pool or window.family
    local period = readings.windowLabel(window.label)
    local caption = scope and (period .. " · " .. scope) or period
    if window.unlimited then
        return { label = caption, value = "∞", tone = colors.positive,
            hint = title .. " · " .. l10n.tr("lua_widget.magpie_dashboard.unlimited") }
    end
    local exact = readings.number(window.left, 1) .. "%"
    local value = exact
    if width < 300 then
        if window.left > 0 and window.left < 1 then value = "<1%"
        elseif window.left > 99 and window.left < 100 then value = ">99%"
        else value = readings.number(window.left) .. "%" end
    end
    return { label = caption, value = value,
        hint = l10n.tr("lua_widget.magpie_dashboard.remaining_trend", title) .. " · " .. exact,
        progress = window.left / 100,
        tone = window.left < 20 and colors.warning or colors.accent }
end

local function accountEntries(account, model, labels, colors, width, now)
    local entries, hidden = {}, 0
    for index, window in ipairs(account.windows) do
        if window.unlimited or window.left ~= nil then
            if #entries < 3 then
                local entry = windowEntry(window, colors, width)
                if window.left ~= nil and window.chartable then
                    local _, used, expected, delta = readings.quota(account, model, now, window, index)
                    if delta then
                        entry.delta = delta
                        entry.deltaText = readings.signedPoints(delta) .. "%"
                        entry.deltaTone = delta < 0 and colors.warning
                            or (delta > 0 and colors.positive or colors.text)
                        entry.deltaHint = readings.paceHint(window, used, expected, delta)
                    end
                end
                entries[#entries + 1] = entry
            else hidden = hidden + 1 end
        end
    end
    if account.balance then
        local amount, unit, compact = readings.balanceValue(account.balance)
        local caption = unit and unit:match("^%s*(.-)%s*$")
        entries[#entries + 1] = {
            label = caption and caption ~= "" and caption or l10n.tr("lua_widget.magpie_dashboard.balance"),
            value = amount, compact = compact,
            hint = account.balance, tone = colors.text, balance = true,
        }
    end
    return entries, hidden
end

local function entryCaption(key, entry, colors, compact, expanded, align)
    local captionSize = compact and 10 or (expanded and 11 or 10)
    local captionHeight = expanded and 18 or 15
    if entry.deltaText then
        local deltaWidth = math.ceil((utf8.len(entry.deltaText) or #entry.deltaText)
            * (compact and 6.6 or 7.6)) + 2
        return row(key .. ".captionRow", {
            text(key .. ".caption", entry.label, captionSize, colors.muted,
                { width = "fill", height = captionHeight, textAlign = align }),
            text(key .. ".delta", entry.deltaText, compact and 9 or 11, entry.deltaTone,
                { width = deltaWidth, height = 14, textAlign = "end", bold = true, flexShrink = 0 }),
        }, 3)
    end
    return text(key .. ".caption", entry.label, captionSize, colors.muted,
        { height = captionHeight, textAlign = align })
end

local function quotaCell(key, entry, compact, width, solo, colors, alignStart, showMeter)
    local amount = entry.value
    local size = compact and (width < 57 and 14 or 16) or 18
    local align = (solo or alignStart) and "start" or "end"
    if solo and width >= 66 then size = width >= 95 and 28 or 22 end
    if entry.pace then size = math.min(size, width >= 95 and 21 or 15) end
    if entry.balance and utf8.len(amount) > math.floor(width / (size * 0.58)) then
        amount = entry.compact or amount
        size = math.max(10, math.min(size, math.floor((width - 1) / (utf8.len(amount) * 0.64))))
    end
    local hint = entry.hint or entry.label .. " · " .. amount
    local children = {
        entryCaption(key, entry, colors, compact, solo, align),
        text(key .. ".value", amount, size, entry.tone,
            { height = size + (solo and 8 or 6), textAlign = align, bold = true }),
    }
    if (showMeter or solo) and entry.progress then
        children[#children + 1] = view.progressBar({ key = key .. ".meter", width = "fill", height = 3,
            value = entry.progress, trackOpacity = 1, style = { background = colors.track, foreground = entry.tone },
            accessibility = { label = hint } })
    end
    return view.column({ key = key, width = width, children = children, gap = (solo or showMeter) and 3 or 0 })
end

local function fittedEntryValue(entry, desired, maxWidth)
    local amount = entry.value
    local function fit(value)
        local glyphs = utf8.len(value) or #value
        return math.max(12, math.min(desired, math.floor(maxWidth / (glyphs * 0.64))))
    end
    local size = fit(amount)
    if entry.balance and entry.compact and size < desired * 0.72 then
        amount = entry.compact
        size = fit(amount)
    end
    return amount, size, math.ceil((utf8.len(amount) or #amount) * size * 0.70) + 2
end

local function quotaWideCell(key, entry, colors, width, showMeter)
    local compact = width < 220
    local desired = compact and 26 or 32
    local amount, size, valueWidth = fittedEntryValue(entry, desired, width * 0.5)
    local hint = entry.hint or entry.label .. " · " .. amount
    local children = {
        row(key .. ".main", {
            entryCaption(key, entry, colors, compact, true, "start"),
            text(key .. ".value", amount, size, entry.tone,
                { width = valueWidth, height = size + 6, textAlign = "end", bold = true, flexShrink = 0 }),
        }, 8),
    }
    if showMeter and entry.progress then
        children[#children + 1] = view.progressBar({ key = key .. ".meter", width = "fill", height = 3,
            value = entry.progress, trackOpacity = 1,
            style = { background = colors.track, foreground = entry.tone },
            accessibility = { label = hint } })
    end
    return column(key, children, 4)
end

local function quotaRow(account, model, index, labels, colors, layout, now)
    local key = "summary.account." .. index
    local inset, solo = layout.width < 220 and 8 or 12, layout.solo
    local width = layout.width - inset * 2
    local entries, hidden = accountEntries(account, model, labels, colors, width, now)
    local compact = width < 285
    local stacked = compact or solo or layout.tall
    local nameWidth = stacked and width or math.max(126, math.min(174, width * 0.32))
    local metricsWidth = stacked and width or width - nameWidth - 9
    local heading = layout.name
    -- A child tooltip would register a separate region above the card's click target.
    local hints = { heading }
    for _, entry in ipairs(entries) do
        hints[#hints + 1] = entry.hint
        if entry.deltaHint then hints[#hints + 1] = entry.deltaHint end
    end
    local tooltip = table.concat(hints, "\n")
    if #tooltip > 4096 then tooltip = tooltip:sub(1, utf8.offset(tooltip, 0, 4094) - 1) .. "…" end
    local spec = { key = key, width = "fill", events = { click = {
            id = "summary.account", value = readings.orderKey(account.id) } },
        style = { background = colors.card, opacity = colors.cardOpacity, cornerRadius = 11 },
        hoverStyle = { background = colors.tab, cornerRadius = 11 },
        tooltip = tooltip,
        accessibility = { role = "button", label = heading } }
    local expanded = solo or layout.room ~= nil
    local showMeter = expanded or not stacked

    if #entries == 1 then
        local entry = entries[1]
        local amount, size, valueWidth = fittedEntryValue(entry,
            solo and 36 or (compact and 26 or 32), width * (solo and 0.5 or 0.44))
        local nameFont = solo and 20 or (width < 180 and 15 or (compact and 16 or 18))
        local name = text(key .. ".name", heading .. (width < 195 and "" or " ›"),
            nameFont, colors.text, { width = "fill", bold = true, height = nameFont + 4 })
        local identity = column(key .. ".identity", {
            name,
            entryCaption(key, entry, colors, compact, true, "start"),
        }, 1)
        local children = {
            row(key .. ".main", {
                identity,
                text(key .. ".value", amount, size, entry.tone,
                    { width = valueWidth, height = size + 8, textAlign = "end", bold = true, flexShrink = 0 }),
            }, 8),
        }
        if expanded and entry.progress then
            children[#children + 1] = view.progressBar({ key = key .. ".meter", width = "fill", height = 3,
                value = entry.progress, trackOpacity = 1,
                style = { background = colors.track, foreground = entry.tone },
                accessibility = { label = entry.hint } })
        end
        spec.padding = { horizontal = inset, top = solo and 8 or (compact and 4 or 6),
            bottom = solo and 8 or (compact and 5 or 8) }
        spec.gap, spec.children = 4, children
        spec.flexGrow, spec.justifyContent = math.max(1, #entries), "center"
        return view.column(spec)
    end
    local nameFont = solo and 18 or (width < 195 and 14 or 16)
    local nameHeight = solo and 32 or (compact and nameFont + 3 or 22)
    local name = text(key .. ".name", heading .. (width < 195 and "" or " ›"),
        nameFont, colors.text, { width = stacked and "fill" or nameWidth, bold = true,
            height = stacked and nameHeight or 24 })
    local columns = math.max(1, math.min(4, math.floor((metricsWidth + 8) / 76)))
    local lines = {}
    if #entries == 0 then
        lines[1] = text(key .. ".empty", l10n.tr("lua_widget.magpie_dashboard.no_readings"), 11, colors.muted,
            { height = 21, textAlign = compact and "start" or "end" })
    else
        for first = 1, #entries, columns do
            local last = math.min(#entries, first + columns - 1)
            local count = last - first + 1
            local cellWidth = (metricsWidth - (count - 1) * 8) / count
            if count == 1 and #entries > 1 then
                lines[#lines + 1] = quotaWideCell(key .. ".metric." .. first, entries[first], colors,
                    cellWidth, showMeter)
            else
                local cells = {}
                for i = first, last do
                    cells[#cells + 1] = quotaCell(key .. ".metric." .. i, entries[i], cellWidth < 84, cellWidth,
                        expanded, colors, stacked, showMeter)
                end
                lines[#lines + 1] = row(key .. ".metrics." .. first, cells, 8)
            end
        end
    end
    if hidden > 0 then
        local label = l10n.tr("lua_widget.magpie_dashboard.more_windows", readings.number(hidden))
        lines[#lines + 1] = text(key .. ".more", label, 10, colors.muted, { height = 15, textAlign = "end" })
    end
    if stacked then
        table.insert(lines, 1, name)
        spec.children, spec.gap = lines, (solo or layout.room) and 3 or 2
        spec.padding = { horizontal = inset, top = solo and 8 or (compact and 3 or 4),
            bottom = solo and 8 or (compact and 5 or 8) }
        spec.flexGrow, spec.justifyContent = math.max(1, #entries), "center"
        return view.column(spec)
    end
    spec.children, spec.gap, spec.alignItems = { name, column(key .. ".readings", lines, 3) }, 9, "center"
    spec.padding = { horizontal = inset, top = 8, bottom = 8 }
    return view.row(spec)
end

local function quotaRows(model, labels, copy, colors, width, bodyHeight, cardGap, tall)
    local slot = model.slots.quota
    local accounts, first, last, count = readings.accountPage(model, model.overviewAccountPage or 1, 12)
    if #accounts == 0 then return { controls.statusCard(copy, colors, slot, copy.noQuota) } end
    local nodes, names, now = {}, readings.accountNames(model), time.now()
    local staleHeight = 19
    local cardsHeight = bodyHeight - (count - 1) * cardGap
    if slot.error then cardsHeight = cardsHeight - staleHeight - cardGap end
    local room = tall and count <= 4 and math.min(150, math.floor(cardsHeight / count))
    if room and room < 86 then room = nil end
    for index, account in ipairs(accounts) do
        nodes[#nodes + 1] = quotaRow(account, model, index, labels, colors,
            { width = width, solo = count == 1, tall = tall, room = room or nil, name = names[account.id] }, now)
    end
    if slot.error then
        nodes[#nodes + 1] = text("summary.quota.stale", copy.stale .. " · " .. copy[slot.error], 11,
            colors.warning, { height = staleHeight })
    end
    local navigation
    if count > 12 then
        local nav = { text("summary.range", first .. "–" .. last .. " / " .. count, 11,
            colors.muted, { height = 24, textAlign = "center" }) }
        if first > 1 then
            table.insert(nav, 1, controls.iconButton("summary.prev", 0xF053,
                l10n.tr("lua_widget.magpie_dashboard.quota_previous"), colors))
        end
        if last < count then
            nav[#nav + 1] = controls.iconButton("summary.next", 0xF054,
                l10n.tr("lua_widget.magpie_dashboard.quota_next"), colors)
        end
        navigation = row("summary.navigation", nav, 4)
    end
    return nodes, navigation
end


local function statusLine(key, message, colors, warning)
    return text(key, message, 12, warning and colors.warning or colors.muted,
        { height = 23, textWrap = "wrap", maxLines = 2 })
end

local function metric(key, label, reading, colors, font, hero, width)
    local amount = reading.short
    if width then
        local glyphs = utf8.len(amount) or #amount
        local estimated = glyphs * font * 0.66
        if estimated > width then
            font = math.max(12, math.floor(font * width / estimated))
        end
    end
    local narrow = width and width < 80
    local captionSize = narrow and (width < 70 and 9 or 10) or 11
    local captionOptions = { height = narrow and 30 or 17, tooltip = reading.label }
    if narrow then
        captionOptions.textWrap = "wrap"
        captionOptions.maxLines = 2
    end
    return column(key, {
        text(key .. ".amount", amount, font, hero and colors.accent or colors.text,
            { height = font + 10, bold = true, tooltip = reading.tooltip }),
        text(key .. ".caption", label, captionSize, colors.muted, captionOptions),
    }, 2)
end

local function metricColumns(count, width)
    if count >= 4 then return width >= 430 and 4 or 2 end
    if count == 3 then return width >= 330 and 3 or 2 end
    return math.max(1, count)
end

local function metricWide(key, label, reading, colors, font, hero, width)
    local amount = reading.short
    if width then
        local glyphs = utf8.len(amount) or #amount
        local estimated = glyphs * font * 0.66
        if estimated > width then
            font = math.max(12, math.floor(font * width / estimated))
        end
    end
    local valueWidth = math.ceil((utf8.len(amount) or #amount) * font * 0.70) + 2
    return row(key, {
        text(key .. ".caption", label, 11, colors.muted,
            { width = "fill", height = font + 10, tooltip = reading.label }),
        text(key .. ".amount", amount, font, hero and colors.accent or colors.text,
            { width = valueWidth, height = font + 10, bold = true, textAlign = "end",
                flexShrink = 0, tooltip = reading.tooltip }),
    }, 8)
end

local function summaryCard(key, colors, children, height, justify, gap)
    if not height then return controls.card(key, colors, children) end
    return view.column({ key = key, width = "fill", height = height, padding = 16, gap = gap or 12,
        justifyContent = justify or "center", style = { background = colors.card, cornerRadius = 13,
            opacity = colors.cardOpacity }, children = children })
end

local function usageOverview(model, labels, copy, colors, width, height)
    local slot = model.slots.summary
    if not slot.data then return { controls.statusCard(copy, colors, slot, copy.noUsage) } end
    local names = { tokens = copy.tokens, calls = copy.calls, cost = copy.cost, cache = copy.cache }
    local available = {}
    for _, id in ipairs(readings.groups.usage) do
        local reading = readings.get(id, model, labels[id])
        if reading.value ~= "—" then available[id] = reading end
    end
    if height then
        local innerWidth = width - 32
        local heroFont = math.max(34, math.min(68,
            math.floor(math.min(width * 0.21, height * 0.17))))
        local metricFont = math.max(18, math.min(32,
            math.floor(math.min(height * 0.10, width * 0.13))))
        local topItems = { text("summary.usage.today", copy.today, 13, colors.muted,
            { height = 19, bold = true }) }
        local tokenReading = available.tokens
        if tokenReading then
            local hero = {
                text("summary.usage.tokens.caption", names.tokens, 12, colors.muted,
                    { height = 18, bold = true }),
                text("summary.usage.tokens.amount", tokenReading.short, heroFont, colors.accent,
                    { height = heroFont + 12, bold = true, tooltip = tokenReading.tooltip }),
            }
            local total = slot.data
            local trafficTotal = total
                and (total.input or 0) + (total.output or 0) + (total.cache or 0) or 0
            if trafficTotal > 0 and width >= 220 then
                local traffic = l10n.tr("lua_widget.magpie_dashboard.traffic",
                    readings.compact(total.input or 0), readings.compact(total.output or 0),
                    readings.compact(total.cache or 0))
                hero[#hero + 1] = text("summary.usage.breakdown", traffic, 11, colors.muted,
                    { height = 18, tooltip = traffic })
            end
            topItems[#topItems + 1] = column("summary.usage.hero", hero, 2)
        end
        local metrics = {}
        for _, id in ipairs({ "calls", "cost", "cache" }) do
            if available[id] then metrics[#metrics + 1] = { id = id, reading = available[id] } end
        end
        local bottomItems = {}
        if #metrics > 0 then
            bottomItems[#bottomItems + 1] = rule("summary.usage.rule", colors)
            local columns = metricColumns(#metrics, innerWidth)
            local cellWidth = (innerWidth - (columns - 1) * 14) / columns
            for first = 1, #metrics, columns do
                local last = math.min(first + columns - 1, #metrics)
                if last == first and #metrics > 1 then
                    local item = metrics[first]
                    bottomItems[#bottomItems + 1] = metricWide("summary.usage.metrics.wide." .. first,
                        names[item.id], item.reading, colors, metricFont, false, innerWidth)
                else
                    local cells = {}
                    for i = first, last do
                        local item = metrics[i]
                        cells[#cells + 1] = metric("summary.usage." .. item.id, names[item.id], item.reading,
                            colors, metricFont, false, cellWidth)
                    end
                    bottomItems[#bottomItems + 1] = row("summary.usage.metrics.row." .. first, cells, 14)
                end
            end
        end
        if #topItems == 1 and #bottomItems == 0 then
            bottomItems[#bottomItems + 1] = statusLine("summary.usage.state", copy.noUsage, colors)
        end
        if slot.error then
            bottomItems[#bottomItems + 1] = statusLine("summary.usage.stale",
                copy.stale .. " · " .. copy[slot.error], colors, true)
        end
        local children = { column("summary.usage.top", topItems, 6) }
        if #bottomItems > 0 then children[#children + 1] = column("summary.usage.bottom", bottomItems, 8) end
        return { summaryCard("summary.usage", colors, children, height + (slot.error and 34 or 0),
            "spaceEvenly", 10) }
    end
    local children = { text("summary.usage.today", copy.today, 13, colors.muted,
        { height = 19, bold = true }) }
    local metrics = {}
    for _, id in ipairs(readings.groups.usage) do
        local reading = available[id]
        if reading then metrics[#metrics + 1] = { id = id, reading = reading } end
    end
    if #metrics > 0 then
        if #children > 1 then children[#children + 1] = rule("summary.usage.rule", colors) end
        local columns = metricColumns(#metrics, width)
        local cellWidth = (width - 24 - (columns - 1) * 12) / columns
        for first = 1, #metrics, columns do
            local last = math.min(first + columns - 1, #metrics)
            if last == first and #metrics > 1 then
                local item = metrics[first]
                children[#children + 1] = metricWide("summary.usage.metrics.wide." .. first,
                    names[item.id], item.reading, colors, width < 215 and 18 or 23, false, width - 24)
            else
                local cells = {}
                for i = first, last do
                    local item = metrics[i]
                    cells[#cells + 1] = metric("summary.usage." .. item.id, names[item.id], item.reading,
                        colors, width < 215 and 18 or 23, i == 1, cellWidth)
                end
                children[#children + 1] = row("summary.usage.metrics.row." .. first, cells, 12)
            end
        end
    end
    if #children == 1 then children[#children + 1] = statusLine("summary.usage.state", copy.noUsage, colors) end
    if slot.error then
        children[#children + 1] = statusLine("summary.usage.stale", copy.stale .. " · " .. copy[slot.error], colors, true)
    end
    return { summaryCard("summary.usage", colors, children) }
end

local function routingOverview(model, labels, copy, colors, width, height)
    local primary, totals, error, waiting = nil, {}, nil, false
    for _, id in ipairs(readings.groups.routing) do
        local reading = readings.get(id, model, labels[id])
        if id == "route" then primary = reading end
        if id ~= "route" and reading.data then totals[#totals + 1] = { id = id, value = reading } end
        error = error or reading.error
        waiting = waiting or not reading.data
    end
    local routes = model.slots.route.data or {}
    local recent = primary and primary.note
    if height then
        local innerWidth = width - 32
        local topItems = {}
        local bottomItems = {}
        if recent then
            local recentStatus = width < 220 and primary.short or recent
            topItems[#topItems + 1] = row("summary.routing.heading", {
                text("summary.routing.latest", primary.label, 12, colors.muted, { height = 18 }),
                text("summary.routing.status", recentStatus, 12, colors[primary.tone] or colors.muted,
                    { height = 18, textAlign = "end", tooltip = recent }),
            }, 4)
            local route = routes[1]
            local title = route and (route.model or route.provider or route.agent) or primary.value
            local routeFont = math.max(28, math.min(44,
                math.floor(math.min(width * 0.15, height * 0.135))))
            local hero = { text("summary.routing.model", title, routeFont, colors.text,
                { bold = true, height = routeFont + 10, tooltip = primary.tooltip }) }
            local details = {}
            if route then
                if route.agent and route.agent ~= title then details[#details + 1] = route.agent end
                if route.provider and route.provider ~= title then details[#details + 1] = route.provider end
                if route.fallback then details[#details + 1] = copy.fallback end
            end
            if #details > 0 then
                local detail = table.concat(details, " · ")
                if width < 220 then
                    local preferred
                    if route.provider and route.provider ~= title then preferred = route.provider
                    elseif route.agent and route.agent ~= title then preferred = route.agent end
                    if preferred then
                        detail = preferred
                        if route.fallback then detail = detail .. " · " .. copy.fallback end
                    end
                end
                hero[#hero + 1] = text("summary.routing.detail", detail, 12, colors.muted,
                    { height = 19, tooltip = table.concat(details, " · ") })
            end
            topItems[#topItems + 1] = column("summary.routing.hero", hero, 2)
        elseif primary and primary.data then
            topItems[#topItems + 1] = row("summary.routing.heading", {
                text("summary.routing.latest", primary.label, 12, colors.muted, { height = 18 }),
            }, 4)
            local emptyFont = math.max(22, math.min(30, math.floor(height * 0.08)))
            topItems[#topItems + 1] = text("summary.routing.emptyText", copy.noRoutes, emptyFont,
                colors.text, { bold = true, height = emptyFont + 12, textWrap = "wrap", maxLines = 2 })
        end
        if #totals > 0 then
            bottomItems[#bottomItems + 1] = rule("summary.routing.rule", colors)
            local totalFont = math.max(24, math.min(42,
                math.floor(math.min(width * 0.15, height * 0.125))))
            local cellWidth = (innerWidth - 16) / 2
            local cells = {}
            for i, total in ipairs(totals) do
                cells[i] = metric("summary.routing." .. total.id, total.value.label, total.value, colors,
                    totalFont, false, cellWidth)
            end
            bottomItems[#bottomItems + 1] = row("summary.routing.totals", cells, 16)
        end
        if recent and #routes > 1 then
            local limit = math.max(2, math.min(4, math.floor((height - 250) / 34)))
            local rows = {}
            for index = 2, math.min(#routes, limit + 1) do
                local route = routes[index]
                local status, tone = readings.routeStatus(route)
                local title = route.model or route.provider or route.agent or "—"
                local parts = {}
                if route.agent and route.agent ~= title then parts[#parts + 1] = route.agent end
                if route.provider and route.provider ~= title then parts[#parts + 1] = route.provider end
                if route.fallback then parts[#parts + 1] = copy.fallback end
                local at = route.at and time.parts(route.at)
                local trail = status .. (at and (" · " .. string.format("%02d:%02d", at.hour, at.min)) or "")
                if innerWidth < 200 then trail = status end
                local hint = title .. "\n" .. trail .. (#parts > 0 and ("\n" .. table.concat(parts, " · ")) or "")
                local key = "summary.routing.recent." .. index
                rows[#rows + 1] = row(key, {
                    text(key .. ".model", title, 12, colors.text,
                        { height = 21, bold = true, tooltip = hint }),
                    text(key .. ".state", trail, 11, colors[tone] or colors.muted,
                        { width = innerWidth >= 220 and 118 or 64, height = 21,
                            textAlign = "end", tooltip = hint }),
                }, 6)
            end
            if #rows > 0 then
                bottomItems[#bottomItems + 1] = rule("summary.routing.history.rule", colors)
                bottomItems[#bottomItems + 1] = column("summary.routing.history", rows, 4)
            end
        end
        if error then
            local message = #topItems + #bottomItems > 0 and (copy.stale .. " · " .. copy[error]) or copy[error]
            bottomItems[#bottomItems + 1] = statusLine("summary.routing.error", message, colors, true)
        elseif waiting and #topItems + #bottomItems == 0 then
            bottomItems[#bottomItems + 1] = statusLine("summary.routing.waiting", copy.loading, colors)
        end
        local children = {}
        if #topItems > 0 then children[#children + 1] = column("summary.routing.top", topItems, 6) end
        if #bottomItems > 0 then children[#children + 1] = column("summary.routing.bottom", bottomItems, 8) end
        return { summaryCard("summary.routing", colors, children, height + (error and 34 or 0),
            "spaceEvenly", 8) }
    end
    local children = {}
    if recent then
        local recentStatus = width < 200 and primary.short or recent
        children[#children + 1] = row("summary.routing.heading", {
            text("summary.routing.latest", primary.label, 11, colors.muted, { height = 17 }),
            text("summary.routing.status", recentStatus, 11, colors[primary.tone] or colors.muted,
                { height = 17, textAlign = "end", tooltip = recent }),
        }, 4)
        children[#children + 1] = text("summary.routing.model", primary.value, width < 240 and 18 or 23,
            colors.text, { bold = true, height = 33, tooltip = primary.tooltip })
    elseif primary and primary.data and #totals == 0 then
        children[#children + 1] = text("summary.routing.emptyText", copy.noRoutes,
            width < 240 and 17 or 22, colors.text, { bold = true, height = 37, textWrap = "wrap" })
    end
    if #totals > 0 then
        if recent then children[#children + 1] = rule("summary.routing.rule", colors) end
        local cells = {}
        local compactCellWidth = (width - 24 - 14) / 2
        for i, total in ipairs(totals) do
            cells[i] = metric("summary.routing." .. total.id, total.value.label, total.value, colors,
                width < 240 and 22 or 25, not recent and i == 1, compactCellWidth)
        end
        children[#children + 1] = row("summary.routing.totals", cells, 14)
        if primary and primary.data and not recent and not (#totals == 1 and totals[1].value.value == "0") then
            children[#children + 1] = statusLine("summary.routing.noTrace", copy.noRoutes, colors)
        end
    end
    if error then
        local message = #children > 0 and (copy.stale .. " · " .. copy[error]) or copy[error]
        children[#children + 1] = statusLine("summary.routing.error", message, colors, true)
    elseif waiting and #children == 0 then
        children[#children + 1] = statusLine("summary.routing.waiting", copy.loading, colors)
    end
    return { summaryCard("summary.routing", colors, children) }
end

function M.build(context, model)
    local labels, copy = readings.labels(), controls.labels()
    local colors = controls.palette(context, context.theme.mode)
    if context.theme.mode == "dark" then colors.card = 0x3C3C43 end
    local width, height = context.layoutSize.width - 24, context.layoutSize.height
    local tall = height >= 320 and width / height < 1.35
    local headerInset, headerHeight, sectionGap, bottomInset = 11, 28, 8, 10
    local cardGap = width < 220 and 5 or 8
    local bodyHeight = height - headerInset - headerHeight - sectionGap - bottomInset
    local options = {}
    for index, mode in ipairs(readings.modes) do
        options[index] = { key = mode, label = labels[mode], value = mode }
    end
    local needsOrder = model.overviewMode == "quota" and #(model.slots.quota.data or {}) > 1
    local function labelWidth(label, fontSize)
        return (utf8.len(label) or #label) * fontSize * 0.62 + 6
    end
    local toolCount = 1 + (needsOrder and 1 or 0) + 1
    local controlsWidth = 79 + labelWidth(copy.details, 12) + (toolCount - 1) * 6
    if needsOrder then
        controlsWidth = controlsWidth + labelWidth(l10n.tr("lua_widget.magpie_dashboard.order_short"), 12)
    end
    local brand = width >= 244 and width - headerInset * 2 - controlsWidth >= 60
    local mode = view.select({ key = "summary.mode", width = brand and 79 or "fill", height = headerHeight, options = options,
        selectedValue = model.overviewMode, expanded = model.overviewOpen == true, fontSize = 12,
        style = { foreground = colors.text, background = colors.card, cornerRadius = 8 },
        events = { click = { id = "summary.mode.open" }, change = { id = "summary.mode" } },
        accessibility = { label = l10n.tr("lua_widget.magpie_dashboard.overview_mode") } })
    local tools = {}
    if brand then tools[1] = text("summary.brand", "Magpie", 17, colors.text, { height = headerHeight, bold = true }) end
    tools[#tools + 1] = mode
    if needsOrder then
        tools[#tools + 1] = controls.button("summary.order", l10n.tr("lua_widget.magpie_dashboard.order_short"),
            "summary.order", nil, false, colors, "auto", headerHeight)
    end
    tools[#tools + 1] = controls.button("details", copy.details, "details", nil, false, colors, "auto", headerHeight)
    local content, navigation
    local overviewHeight = tall and bodyHeight or nil
    if model.overviewMode == "quota" then
        content, navigation = quotaRows(model, labels, copy, colors, width, bodyHeight, cardGap, tall)
    elseif model.overviewMode == "usage" then
        content = usageOverview(model, labels, copy, colors, width, overviewHeight)
    else
        content = routingOverview(model, labels, copy, colors, width, overviewHeight)
    end
    local headerItems = { row("summary.header", tools, 6) }
    if navigation then headerItems[#headerItems + 1] = navigation end
    local themedHeader = view.column({ key = "summary.chrome", width = "fill",
        padding = { horizontal = headerInset, top = headerInset }, children = headerItems, gap = 5 })
    local key = model.overviewMode .. "." .. (model.overviewMode == "quota" and (model.overviewAccountPage or 1) or 1)
    -- Cards stop growing near their comfortable desktop proportions; taller
    -- widgets keep the remaining space below instead of stretching the cards.
    local contentHeight = model.overviewMode == "quota"
        and math.min(bodyHeight + bottomInset, 340) or nil
    local body = view.scroll({ key = "summary.scroll." .. key, width = "fill", height = "fill", edgeFade = 12,
        children = { view.column({ key = "summary.content." .. key, width = "fill",
            minHeight = contentHeight, padding = { horizontal = 11, bottom = bottomInset },
            children = content, gap = cardGap }) } })
    return view.column({ key = "summary", width = "fill", height = "fill", gap = sectionGap,
        children = { themedHeader, body } })
end

function M.order(context, model)
    local colors = controls.palette(context, context.theme.mode)
    local accounts, nodes, names = readings.accounts(model), {}, readings.accountNames(model)
    local function move(key, accountKey, direction, glyph, enabled, hint)
        return view.iconButton({ key = key, glyph = utf8.char(glyph), iconFont = "fa", fontSize = 11,
            width = 33, height = 30, enabled = enabled, tooltip = hint, accessibility = { label = hint },
            style = { foreground = colors.text, borderWidth = 0, cornerRadius = 7 },
            action = { id = direction, value = accountKey } })
    end
    for index, account in ipairs(accounts) do
        local accountKey = readings.orderKey(account.id)
        local key = "order." .. accountKey
        local name = names[account.id]
        if index > 1 then nodes[#nodes + 1] = rule(key .. ".divider", colors) end
        nodes[#nodes + 1] = row(key, {
            text(key .. ".name", name, 13, colors.text, { bold = true, height = 32, tooltip = name }),
            move(key .. ".up", accountKey, "order.up", 0xF062, index > 1,
                l10n.tr("lua_widget.magpie_dashboard.order_up")),
            move(key .. ".down", accountKey, "order.down", 0xF063, index < #accounts,
                l10n.tr("lua_widget.magpie_dashboard.order_down")),
        }, 4)
    end
    local close = l10n.tr("lua_widget.magpie_dashboard.close")
    local header = row("order.header", {
        text("order.title", l10n.tr("lua_widget.magpie_dashboard.account_order"), 16, colors.text,
            { bold = true, height = 27 }),
        controls.iconButton("details.close", 0xF00D, close, colors),
    })
    local actions = row("order.footer", {
        controls.button("order.reset", l10n.tr("lua_widget.magpie_dashboard.order_reset"),
            "order.reset", nil, false, colors),
    }, 6)
    return view.column({ key = "order", width = "fill", height = "fill", gap = 6, children = {
        view.column({ key = "order.top", width = "fill", padding = { horizontal = 10, top = 8 },
            children = { header } }),
        view.scroll({ key = "order.scroll", width = "fill", height = "fill", edgeFade = 12, children = {
            view.column({ key = "order.list", width = "fill", padding = { horizontal = 10 },
                children = nodes, gap = 5 }),
        } }),
        view.column({ key = "order.bottom", width = "fill", padding = { horizontal = 10, bottom = 9 },
            children = { actions } }),
    } })
end

return M
