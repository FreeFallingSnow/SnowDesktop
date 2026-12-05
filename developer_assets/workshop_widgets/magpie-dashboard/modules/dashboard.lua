local M = {}

local function labels()
    return {
        name = l10n.tr("lua_widget.magpie_dashboard.name"),
        quota = l10n.tr("lua_widget.magpie_dashboard.quota"),
        usage = l10n.tr("lua_widget.magpie_dashboard.usage"),
        routing = l10n.tr("lua_widget.magpie_dashboard.routing"),
        refresh = l10n.tr("lua_widget.magpie_dashboard.refresh"),
        details = l10n.tr("lua_widget.magpie_dashboard.details"),
        close = l10n.tr("lua_widget.magpie_dashboard.close"),
        loading = l10n.tr("lua_widget.magpie_dashboard.loading"),
        offline = l10n.tr("lua_widget.magpie_dashboard.offline"),
        permission = l10n.tr("lua_widget.magpie_dashboard.permission"),
        unavailable = l10n.tr("lua_widget.magpie_dashboard.unavailable"),
        stale = l10n.tr("lua_widget.magpie_dashboard.stale"),
        preview = l10n.tr("lua_widget.magpie_dashboard.preview"),
        noQuota = l10n.tr("lua_widget.magpie_dashboard.no_quota"),
        noUsage = l10n.tr("lua_widget.magpie_dashboard.no_usage"),
        noRoutes = l10n.tr("lua_widget.magpie_dashboard.no_routes"),
        balance = l10n.tr("lua_widget.magpie_dashboard.balance"),
        today = l10n.tr("lua_widget.magpie_dashboard.today"),
        ["7d"] = l10n.tr("lua_widget.magpie_dashboard.week"),
        ["30d"] = l10n.tr("lua_widget.magpie_dashboard.month"),
        all = l10n.tr("lua_widget.magpie_dashboard.all"),
        tokens = l10n.tr("lua_widget.magpie_dashboard.tokens"),
        calls = l10n.tr("lua_widget.magpie_dashboard.requests"),
        cost = l10n.tr("lua_widget.magpie_dashboard.cost"),
        cache = l10n.tr("lua_widget.magpie_dashboard.cache"),
        providers = l10n.tr("lua_widget.magpie_dashboard.providers"),
        models = l10n.tr("lua_widget.magpie_dashboard.models"),
        allProviders = l10n.tr("lua_widget.magpie_dashboard.all_providers"),
        localSessions = l10n.tr("lua_widget.magpie_dashboard.local_sessions"),
        active = l10n.tr("lua_widget.magpie_dashboard.active"),
        done = l10n.tr("lua_widget.magpie_dashboard.done"),
        failed = l10n.tr("lua_widget.magpie_dashboard.failed"),
        fallback = l10n.tr("lua_widget.magpie_dashboard.fallback"),
    }
end

local function palette(context, tone)
    local opacity = context.accessibility.highContrast and 1 or 0.76
    if tone == "light" then
        return { card = 0xF7FAFE, line = 0xBECBDD, tab = 0xE2ECFD, accent = 0x174BC4,
            positive = 0x166446, warning = 0xA63E27, track = 0xC7D5E9, cardOpacity = opacity,
            text = 0x172436, muted = 0x40536A }
    end
    return { card = 0x192433, line = 0x3E526B, tab = 0x294364, accent = 0xA6C6FF,
        positive = 0x8DE0BC, warning = 0xFFAD9F, track = 0x48617D, cardOpacity = opacity,
        text = 0xF2F7FF, muted = 0xB5C7DF }
end

local function text(key, value, size, color, options)
    local p = options or {}
    p.key, p.text, p.fontSize = key, value, size
    p.width, p.height = p.width or "fill", p.height or math.ceil(size * 1.5)
    p.style = { foreground = color or "textPrimary" }
    p.textInkAligned = true
    return view.text(p)
end

local function date(value, clockOnly)
    if not value then return nil end
    if clockOnly then
        local parts = time.parts(value)
        return string.format("%02d:%02d", parts.hour, parts.min)
    end
    return time.format(value, { dateStyle = "short", timeStyle = "short" })
end

local function number(value, precision)
    return l10n.formatNumber(value, { maximumFractionDigits = precision or 0 })
end

local function compact(value)
    if value >= 1e12 then return number(value / 1e12, 1) .. "T" end
    if value >= 1e9 then return number(value / 1e9, 1) .. "B" end
    if value >= 1e6 then return number(value / 1e6, 1) .. "M" end
    if value >= 1e3 then return number(value / 1e3, 1) .. "K" end
    return number(value)
end

local function money(value, unpriced)
    if value == nil then return "—" end
    return "$" .. number(value, 2) .. ((unpriced or 0) > 0 and "+" or "")
end

local function metric(item, field)
    if field == "cost" then return money(item.cost, item.unpriced) end
    return compact(item[field])
end

local function column(key, children, gap)
    return view.column({ key = key, width = "fill", gap = gap or 6, alignItems = "stretch",
        children = children })
end

local function row(key, children, gap)
    return view.row({ key = key, width = "fill", gap = gap or 6, alignItems = "center", children = children })
end

local function card(key, colors, children, dense)
    return view.column({ key = key, width = "fill", padding = dense and 9 or 12,
        gap = dense and 5 or 8, alignItems = "stretch",
        style = { background = colors.card, cornerRadius = 12, opacity = colors.cardOpacity },
        children = children })
end

local function rule(key, colors)
    return view.shape({ key = key, shape = "rectangle", width = "fill", height = 1,
        style = { background = colors.line, opacity = 0.55 } })
end

local function button(key, label, id, value, selected, colors, width, height, fontSize)
    return view.button({ key = key, label = label, width = width or "fill", height = height or 28,
        fontSize = fontSize or 12, bold = selected, textAlign = "center", textInkAligned = true,
        padding = { horizontal = 3 },
        style = { background = selected and colors.tab or nil,
            foreground = selected and colors.accent or colors.text, cornerRadius = 7, borderWidth = 0 },
        hoverStyle = { background = colors.tab }, action = { id = id, value = value } })
end

local function iconButton(key, glyph, label, colors)
    local size = 26
    return view.iconButton({ key = key, glyph = utf8.char(glyph), iconFont = "fa", fontSize = 11,
        width = size, height = size, style = { foreground = colors.muted, borderWidth = 0, cornerRadius = 7 },
        hoverStyle = { background = colors.tab }, action = { id = key }, tooltip = label,
        accessibility = { label = label } })
end

local function buttons(key, options, selected, copy, colors, fontSize)
    local nodes = {}
    for _, id in ipairs(options) do
        nodes[#nodes + 1] = button(key .. "." .. id, copy[id], key, id, selected == id, colors,
            "fill", 28, fontSize)
    end
    return row(key .. ".buttons", nodes, 3)
end

local function statusCard(copy, colors, slot, empty)
    return card("status-card", colors, {
        text("status-message", slot.error and copy[slot.error] or (slot.data and empty or copy.loading),
            13, colors.muted, { height = 46, textWrap = "wrap", maxLines = 2 }),
    })
end

local function windowLabel(label)
    local h = label:match("^(%d+)%s+[Hh]ours?$")
    if h then return l10n.tr("lua_widget.magpie_dashboard.hour_window", h) end
    local d = label:match("^(%d+)%s+[Dd]ays?$")
    if d then return l10n.tr("lua_widget.magpie_dashboard.day_window", d) end
    if label:lower() == "month" then return l10n.tr("lua_widget.magpie_dashboard.month_window") end
    return label
end

local function quotaWindow(key, item, colors, amountSize, showReset)
    local label = windowLabel(item.label)
    local percent = item.left and number(item.left, 1) .. "%" or "—"
    local color = not item.left and colors.muted
        or (item.left < 20 and colors.warning or colors.accent)
    local hint = l10n.tr("lua_widget.magpie_dashboard.remaining_trend", label) .. " · " .. percent
    local reset = item.reset and l10n.tr("lua_widget.magpie_dashboard.reset_at", date(item.reset))
    if reset then hint = hint .. "\n" .. reset end
    local children = {
        text(key .. ".percent", percent, amountSize, color,
            { height = amountSize + 8, bold = true, tooltip = hint }),
        text(key .. ".label", l10n.tr("lua_widget.magpie_dashboard.remaining_trend", label),
            11, colors.muted, { height = 16 }),
    }
    if item.left then
        children[#children + 1] = view.progressBar({ key = key .. ".meter", value = item.left / 100,
            width = "fill", height = 4, trackOpacity = 1,
            style = { foreground = color, background = colors.track },
            accessibility = { label = hint } })
    end
    if showReset and reset then
        children[#children + 1] = text(key .. ".reset", reset, 10, colors.muted,
            { height = 24, textWrap = "wrap", maxLines = 2, verticalAlign = "start" })
    end
    return column(key, children, 3)
end

local function chartWithTips(key, height, plot, hints)
    if #hints == 0 then return plot end
    local zones = {}
    for index, hint in ipairs(hints) do
        zones[index] = view.box({ key = key .. ".tip." .. index, width = "fill", height = "fill",
            tooltip = hint })
    end
    return view.stack({ key = key, width = "fill", height = height, children = {
        plot,
        view.row({ key = key .. ".tips", width = "fill", height = "fill", children = zones }),
    } })
end

local function balanceTrend(key, trend, label, unit, colors, width, tipLimit)
    local points = trend.points
    local first, last = points[1], points[#points]
    if last.at <= first.at then return nil end
    local minimum, maximum = first.value, first.value
    for _, point in ipairs(points) do
        minimum, maximum = math.min(minimum, point.value), math.max(maximum, point.value)
    end
    local change = maximum - minimum
    local padding = change > 0 and change * 0.15 or 0.05
    local function format(value)
        if unit ~= "" then return number(value, 2) .. " " .. unit end
        return number(value, 2)
    end

    -- Map actual sample times onto the chart's uniform horizontal coordinate.
    local values, index = {}, 1
    local function atTime(fraction)
        local at = first.at + (last.at - first.at) * fraction
        while index < #points and points[index + 1].at <= at do index = index + 1 end
        local left, right = points[index], points[index + 1]
        return at, left, right
    end
    for i = 1, 72 do
        local at, left, right = atTime((i - 1) / 71)
        values[i] = left.value
        if right and right.at > left.at then
            values[i] = left.value + (right.value - left.value) * (at - left.at) / (right.at - left.at)
        end
    end

    local hints, count = {}, math.min(tipLimit, 18, math.max(6, math.floor(width / 29)))
    index = 1
    for i = 1, count do
        local at, left, right = atTime((i - 0.5) / count)
        local sample = right and right.at - at < at - left.at and right or left
        hints[i] = label .. " · " .. format(sample.value) .. "\n" .. date(sample.at)
    end

    local height = 52
    local plot = view.lineChart({ key = key .. ".line", width = "fill", height = height,
        values = values, min = minimum - padding, max = maximum + padding,
        thickness = 2, trackOpacity = 0.55, style = { foreground = colors.accent },
        accessibility = { label = label } })
    return column(key .. ".section", {
        row(key .. ".heading", {
            text(key .. ".label", label, 11, colors.muted),
            text(key .. ".latest", format(last.value), 11, colors.text,
                { width = 112, textAlign = "end", bold = true }),
        }),
        chartWithTips(key, height, plot, hints),
        row(key .. ".range", {
            text(key .. ".start", date(first.at), 10, colors.muted),
            text(key .. ".end", date(last.at), 10, colors.muted, { textAlign = "end" }),
        }),
    }, 3)
end

local function quotaPace(curve)
    if not curve.evenUsed then return nil end
    local used = 100 - (curve.window.left or curve.last)
    local comparison = l10n.tr("lua_widget.magpie_dashboard.pace_summary",
        number(used, 1) .. "%", number(curve.evenUsed, 1) .. "%")
    return comparison, used > curve.evenUsed
end

local function quotaTrend(key, curve, colors, width, tipLimit)
    local label = l10n.tr("lua_widget.magpie_dashboard.remaining_trend", windowLabel(curve.window.label))
    local legend = l10n.tr("lua_widget.magpie_dashboard.pace_legend")
    local points, hints = curve.points, {}
    local count = math.min(tipLimit, 18, math.max(6, math.floor(width / 29)))
    local span, index = curve.finish - curve.start, 1
    for i = 1, count do
        local at = curve.start + math.floor(span * (i - 0.5) / count)
        while index < #points and points[index + 1].at <= at do index = index + 1 end
        local point, nextPoint = points[index], points[index + 1]
        if nextPoint and nextPoint.at - at < at - point.at then point = nextPoint end
        if at < points[1].at or at > points[#points].at then
            hints[i] = curve.reset and date(at) .. "\n" .. l10n.tr("lua_widget.magpie_dashboard.even_at",
                number(100 * (curve.finish - at) / span, 1) .. "%") or legend
        else
            local tip = date(point.at) .. "\n" .. label .. " · " .. number(point.value, 1) .. "%"
            if curve.reset then
                tip = tip .. "\n" .. l10n.tr("lua_widget.magpie_dashboard.even_at",
                    number(100 * (curve.finish - point.at) / span, 1) .. "%")
            end
            hints[i] = tip
        end
    end

    local pace, over = quotaPace(curve)
    local height = 44
    local plot = view.image({ key = key .. ".line", source = curve.image, width = "fill", height = height,
        fit = "fill", alt = label, tooltip = #hints == 0 and legend or nil })
    return column(key .. ".section", {
        text(key .. ".pace", pace or label, 12, over and colors.warning or colors.text,
            { bold = true, tooltip = legend }),
        chartWithTips(key, height, plot, hints),
        row(key .. ".range", {
            text(key .. ".start", date(curve.start), 10, colors.muted),
            text(key .. ".end", date(curve.finish), 10, colors.muted, { textAlign = "end" }),
        }),
    }, 3)
end

local function quotaPage(model, copy, colors, width, height, detailView)
    local slot = model.slots.quota
    if not slot.data or #slot.data == 0 then return { statusCard(copy, colors, slot, copy.noQuota) } end
    local compactView = not detailView and width < 220 and height < 300
    local count = compactView and 1 or #slot.data
    -- Keep the chart hit zones within the host's region budget even with many accounts.
    local fixedTips = 6 + count
    for index = 1, count do
        local account = slot.data[index]
        fixedTips = fixedTips + #account.windows + (account.balance and 1 or 0)
            + (account.resetCount and account.resetCount > 0 and 1 or 0)
    end
    local tipLimit = math.max(0, math.floor((256 - fixedTips) / count))
    local cards, nodes = {}, {}
    local horizontal = not detailView and width >= 480 and height < 390
    local cardWidth = horizontal and (width - 8) * 0.5 or width
    local narrow = cardWidth < 250
    for index = 1, count do
        local account = slot.data[index]
        local key = "quota." .. index
        local curve, balance = model.curves[account.id], account.balanceTrend
        local amount, unit
        if account.balance then amount, unit = account.balance:match("^(.-%d)%s+([%a][%a ]*)$") end
        local balanceLabel = unit and (copy.balance .. " · " .. unit) or copy.balance
        local heading = { text(key .. ".provider", account.name, 17, colors.text,
            { bold = true, height = 24 }) }
        if account.plan and (detailView or not narrow) then
            heading[#heading + 1] = text(key .. ".plan", account.plan, 11, colors.muted,
                { width = 84, textAlign = "end" })
        end
        local children = { row(key .. ".heading", heading) }
        if detailView and account.user then
            children[#children + 1] = text(key .. ".account", account.user, 11, colors.muted, { height = 15 })
        end

        local columns = narrow and 2 or 3
        local windowCount = compactView and math.min(columns, #account.windows) or #account.windows
        for first = 1, windowCount, columns do
            local windows = {}
            for i = first, math.min(first + columns - 1, windowCount) do
                windows[#windows + 1] = quotaWindow(key .. ".window." .. i, account.windows[i],
                    colors, #account.windows == 1 and 34 or (narrow and 20 or 23),
                    detailView or (#account.windows == 1 and not narrow))
            end
            if #account.windows == 1 and account.balance and not narrow then
                windows[#windows + 1] = column(key .. ".balance", {
                    text(key .. ".balance.value", amount or account.balance, 17, colors.text,
                        { bold = true, height = 27, tooltip = account.balance }),
                    text(key .. ".balance.label", balanceLabel, 11, colors.muted, { height = 16 }),
                }, 2)
            end
            children[#children + 1] = row(key .. ".windows." .. first, windows)
        end
        if account.balance and (#account.windows ~= 1 or narrow) then
            if #account.windows == 0 then
                children[#children + 1] = column(key .. ".balance", {
                    text(key .. ".balance.value", amount or account.balance, 23, colors.text,
                        { bold = true, tooltip = account.balance }),
                    text(key .. ".balance.label", balanceLabel, 11, colors.muted, { height = 16 }),
                }, 1)
            elseif detailView or not narrow then
                children[#children + 1] = text(key .. ".balance.value", copy.balance .. " · " .. account.balance,
                    12, colors.text, { tooltip = account.balance })
            end
        end
        local showChart = detailView or (index == 1 and cardWidth >= 320 and height >= 410)
        if curve then
            if showChart then
                children[#children + 1] = quotaTrend(key .. ".trend", curve, colors, cardWidth - 24, tipLimit)
            else
                local pace, over = quotaPace(curve)
                if pace then
                    children[#children + 1] = text(key .. ".pace", pace, 11,
                        over and colors.warning or colors.muted, { height = 16, bold = over })
                end
            end
            if showChart and curve.lasts then
                children[#children + 1] = text(key .. ".estimate",
                    l10n.tr("lua_widget.magpie_dashboard.lasts_until_reset"), 11, colors.muted)
            elseif showChart and curve.emptyAt and curve.emptyAt > time.now() then
                children[#children + 1] = text(key .. ".estimate", l10n.tr("lua_widget.magpie_dashboard.estimate",
                    date(curve.emptyAt)), 11, colors.muted)
            end
        elseif balance and showChart then
            local label = l10n.tr("lua_widget.magpie_dashboard.balance_trend")
            local unit = balance.currency or (account.balance and account.balance:match("^%S+%s+(%a+)$")) or ""
            local chart = balanceTrend(key .. ".trend", balance, label, unit, colors, cardWidth - 24, tipLimit)
            if chart then children[#children + 1] = chart end
            if balance.emptyAt and balance.emptyAt > time.now() then
                children[#children + 1] = text(key .. ".estimate", l10n.tr("lua_widget.magpie_dashboard.estimate",
                    date(balance.emptyAt)), 11, colors.muted)
            end
        end
        if detailView and account.resetCount and account.resetCount > 0 then
            local expiry = date(account.resetExpiry)
            local value = l10n.tr("lua_widget.magpie_dashboard.reset_cards", number(account.resetCount))
            if expiry then value = value .. " · " .. l10n.tr("lua_widget.magpie_dashboard.expires_at", expiry) end
            children[#children + 1] = text(key .. ".resets", value, 11, colors.muted,
                { height = 29, textWrap = "wrap", maxLines = 2, tooltip = value })
        end
        cards[#cards + 1] = card(key, colors, children, compactView)
    end
    if not horizontal then return cards end
    for first = 1, #cards, 2 do
        local pair = { cards[first] }
        if cards[first + 1] then pair[2] = cards[first + 1] end
        nodes[#nodes + 1] = view.row({ key = "quota.pair." .. first, width = "fill",
            gap = 8, alignItems = "start", children = pair })
    end
    return nodes
end

local function providerName(item, copy)
    if item.id == "session-unknown" then return copy.localSessions end
    return item.name
end

local function usageTools(model, copy, colors, width)
    local period = buttons("period", { "today", "7d", "30d", "all" }, model.period, copy, colors)
    if #model.providerChoices == 0 then return period end
    local options = { { key = "all", value = "@all", label = copy.allProviders } }
    for index, provider in ipairs(model.providerChoices) do
        if index > 63 then break end
        options[#options + 1] = { key = "vendor." .. index, value = provider.id,
            label = providerName(provider, copy) }
    end
    local selector = view.select({ key = "usage-provider", width = width < 345 and "fill" or 138, height = 28,
        selectedValue = model.provider == "" and "@all" or model.provider, options = options,
        expanded = model.providerOpen == true, fontSize = 11,
        events = { click = { id = "provider.open" }, change = { id = "provider" } },
        style = { foreground = "textPrimary", background = colors.card, cornerRadius = 8 },
        accessibility = { label = copy.providers } })
    if width < 345 then return column("usage-tools", { period, selector }, 3) end
    return row("usage-tools", { period, selector }, 4)
end

local function stat(key, label, amount, detail, color, colors, size)
    return column(key, {
        text(key .. ".amount", amount, size, color or colors.text,
            { height = size + 8, bold = true, tooltip = detail }),
        text(key .. ".label", label, 11, colors.muted, { height = 16 }),
    }, 1)
end

local function usagePage(model, copy, colors, width, height, detailView)
    local slot = model.slots.usage
    local usage = slot.data
    if not usage or usage.calls == 0 then return { statusCard(copy, colors, slot, copy.noUsage) } end
    local traffic = l10n.tr("lua_widget.magpie_dashboard.traffic", number(usage.input),
        number(usage.output), number(usage.cache))
    local errors = l10n.tr("lua_widget.magpie_dashboard.errors", number(usage.errors), number(usage.retried))
    local unpriced = l10n.tr("lua_widget.magpie_dashboard.unpriced", number(usage.unpriced))
    local cache = usage.hit and number(usage.hit, 2) .. "%" or "—"
    local exactCost = money(usage.cost, usage.unpriced)
    local cost = exactCost
    if usage.cost and usage.cost >= 1000 then
        cost = "$" .. compact(usage.cost) .. (usage.unpriced > 0 and "+" or "")
    end
    local tokenValue = compact(usage.tokens)
    local small = width < 265
    local stats = {
        stat("usage.tokens", copy.tokens, tokenValue, number(usage.tokens) .. "\n" .. traffic,
            colors.accent, colors, small and 23 or 29),
        stat("usage.calls", copy.calls, compact(usage.calls), number(usage.calls) .. "\n" .. errors,
            nil, colors, small and 18 or 21),
        stat("usage.cost", copy.cost, cost, exactCost .. "\n" .. unpriced,
            nil, colors, small and 17 or 21),
        stat("usage.cache", copy.cache, cache, nil, nil, colors, small and 17 or 21),
    }
    local summary = {}
    if not detailView and (width < 285 or height < 270) then
        summary[#summary + 1] = text("usage.period.caption", copy[model.period], 11, colors.muted, { height = 15 })
    end
    if width >= 395 then
        summary[#summary + 1] = row("usage.metrics", stats, 10)
    else
        summary[#summary + 1] = row("usage.metrics.one", { stats[1], stats[2] }, 8)
        summary[#summary + 1] = row("usage.metrics.two", { stats[3], stats[4] }, 8)
    end
    local nodes = { card("usage.summary", colors, summary) }
    if detailView then
        local chart = { buttons("metric", { "tokens", "cost", "calls" }, model.metric, copy, colors) }
        local values, hints, peak = {}, {}, 0
        for i, point in ipairs(usage.series) do
            values[i] = point[model.metric] or 0
            peak = math.max(peak, values[i])
            local precise = model.metric == "cost" and money(point.cost, point.unpriced)
                or number(values[i])
            hints[i] = (point.label and point.label .. "\n" or "") .. copy[model.metric] .. " · " .. precise
        end
        if #values > 0 then
            -- The host bounds samples; relative heights and exact hints both survive scaling.
            if peak > 0 then
                for i, value in ipairs(values) do values[i] = value / peak end
            end
            local plot = view.barChart({ key = "usage.chart.bars", values = values, width = "fill",
                height = 96, min = 0, max = 1,
                style = { foreground = colors.accent }, accessibility = { label = copy[model.metric] } })
            chart[#chart + 1] = chartWithTips("usage.chart", 96, plot, hints)
            local first, last = usage.series[1].label, usage.series[#values].label
            if first and last then
                chart[#chart + 1] = row("usage.chart.range", {
                    text("usage.chart.start", first, 11, colors.muted),
                    text("usage.chart.end", last, 11, colors.muted, { textAlign = "end" }),
                })
            end
        end
        nodes[#nodes + 1] = card("usage.trend", colors, chart)
    end

    if not detailView and (width < 200 or height < 325) then return nodes end
    local group = detailView and model.group or "providers"
    local field = detailView and model.metric or "tokens"
    local groups = {}
    for i, entry in ipairs(usage[group]) do groups[i] = entry end
    table.sort(groups, function(a, b) return (a[field] or 0) > (b[field] or 0) end)
    local maximum = groups[1] and groups[1][field] or 0
    local list = {
        detailView and buttons("group", { "providers", "models" }, group, copy, colors)
            or text("usage.breakdown.title", copy.providers, 13, colors.text, { bold = true, height = 20 }),
    }
    local limit = detailView and 32 or 4
    for i, item in ipairs(groups) do
        if i > limit then break end
        local key, label = "usage.group." .. i, providerName(item, copy)
        local value = metric(item, field)
        local children = { row(key .. ".heading", {
            text(key .. ".name", label, 12, colors.text, { height = 21, tooltip = label }),
            text(key .. ".value", value, 13, colors.text,
                { width = 88, textAlign = "end", bold = true, height = 21 }),
        }) }
        if detailView and maximum and maximum > 0 then
            children[#children + 1] = view.progressBar({ key = key .. ".bar", height = 3, width = "fill",
                value = math.max(0, math.min(1, (item[field] or 0) / maximum)),
                style = { background = colors.track, foreground = colors.accent },
                accessibility = { label = label .. " " .. value } })
        end
        list[#list + 1] = column(key, children, 4)
    end
    if #list > 1 then nodes[#nodes + 1] = card("usage.breakdown", colors, list) end
    return nodes
end

local function routePage(model, copy, colors, width, height, detailView)
    local slot = model.slots.route
    local nodes = {}
    local today = model.slots.today.data
    if today then
        local todayText = l10n.tr("lua_widget.magpie_dashboard.today_gateway",
            number(today.calls), number(today.tokens))
        nodes[#nodes + 1] = card("route.today", colors, {
            text("route.today.label", copy.today, 11, colors.muted, { height = 15, tooltip = todayText }),
            row("route.metrics", {
                stat("route.calls", copy.calls, compact(today.calls), todayText, colors.accent, colors, 21),
                stat("route.tokens", copy.tokens, compact(today.tokens), todayText, nil, colors, 21),
            }),
        })
    end
    if not slot.data or #slot.data == 0 then
        nodes[#nodes + 1] = statusCard(copy, colors, slot, copy.noRoutes)
        return nodes
    end
    if today and not detailView and width < 220 and height < 265 then return nodes end
    local entries = {}
    local limit = detailView and 24 or (height < 315 and 1 or 4)
    for i, route in ipairs(slot.data) do
        if i > limit then break end
        local key = "route." .. route.id
        local status = route.done and (route.failed and copy.failed or copy.done) or copy.active
        local accent = route.failed and colors.warning or (route.done and colors.positive or colors.accent)
        local title = route.model or route.provider or route.agent or "—"
        local details = {}
        if route.agent and route.agent ~= title then details[#details + 1] = route.agent end
        if route.provider and route.provider ~= title then details[#details + 1] = route.provider end
        if route.at then details[#details + 1] = date(route.at, true) end
        if route.fallback then details[#details + 1] = copy.fallback end
        if i > 1 then entries[#entries + 1] = rule(key .. ".rule", colors) end
        local detail = table.concat(details, " · ")
        entries[#entries + 1] = column(key, {
            row(key .. ".summary", {
                text(key .. ".model", title, 13, colors.text,
                    { bold = true, tooltip = title, height = 21 }),
                text(key .. ".state", status, 11, accent,
                    { width = width < 245 and 49 or 86, textAlign = "end", tooltip = status, height = 21 }),
            }),
            text(key .. ".details", detail, 11, colors.muted,
                { tooltip = #details > 0 and detail or nil, height = 17 }),
        }, 1)
    end
    if #entries > 0 then nodes[#nodes + 1] = card("route.list", colors, entries) end
    return nodes
end

local function footer(model, copy)
    if model.preview then return copy.preview end
    local slot = model.slots[model.page == "routing" and "route" or model.page]
    if slot.error and slot.data then
        return copy.stale .. " · " .. copy[slot.error]
    end
    return ""
end

local function surfaceView(context, model, detailView)
    local copy = labels()
    local chrome = palette(context, context.theme.mode)
    local colors = model.cardTone == "follow" and chrome or palette(context, model.cardTone)
    local width, height = context.layoutSize.width - 24, context.layoutSize.height
    local caption = detailView and copy.details or (width < 285 and "Magpie" or copy.name)
    local entry = detailView and iconButton("details.close", 0xF00D, copy.close, chrome)
        or button("details", copy.details, "details", nil, false, chrome, "auto", 26)
    local chromeNodes = {
        row("header", {
            text("name", caption, width < 230 and 16 or 18, nil, { bold = true, height = 27 }),
            iconButton("refresh", 0xF021, copy.refresh, chrome),
            entry,
        }, 5),
        buttons("page", { "quota", "usage", "routing" }, model.page, copy, chrome,
            width < 215 and 10 or 12),
    }
    local content
    if model.page == "quota" then
        content = quotaPage(model, copy, colors, width, height, detailView)
    elseif model.page == "usage" then
        if detailView or (width >= 285 and height >= 270) then
            chromeNodes[#chromeNodes + 1] = usageTools(model, copy, chrome, width)
        end
        content = usagePage(model, copy, colors, width, height, detailView)
    else
        content = routePage(model, copy, colors, width, height, detailView)
    end
    local nodes = {
        view.column({ key = "chrome", width = "fill", padding = { horizontal = 10, top = 8 },
            children = chromeNodes, gap = 6 }),
        view.scroll({ key = "scroll." .. model.page, width = "fill", height = "fill", edgeFade = 12,
            children = {
                view.column({ key = "content." .. model.page, width = "fill", gap = 8, alignItems = "stretch",
                    padding = { left = 10, right = 14, bottom = 10 }, children = content }),
            } }),
    }
    local status = footer(model, copy)
    if status ~= "" then
        nodes[#nodes + 1] = view.column({ key = "footer-area", width = "fill", padding = { horizontal = 10 },
            children = { text("footer", status, 10, "textSecondary", { height = 19 }) } })
    end
    return view.column({ key = "dashboard", width = "fill", height = "fill", gap = 7,
        alignItems = "stretch", children = nodes })
end

function M.build(context, model)
    return surfaceView(context, model, model.previewDetails == true)
end

function M.details(context, model)
    return surfaceView(context, model, true)
end

return M
