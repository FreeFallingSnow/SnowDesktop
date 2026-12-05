local M = {}

local function labels()
    return {
        name = l10n.tr("lua_widget.magpie_dashboard.name"),
        quota = l10n.tr("lua_widget.magpie_dashboard.quota"),
        usage = l10n.tr("lua_widget.magpie_dashboard.usage"),
        routing = l10n.tr("lua_widget.magpie_dashboard.routing"),
        refresh = l10n.tr("lua_widget.magpie_dashboard.refresh"),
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
    local opacity = context.accessibility.highContrast and 1 or 0.72
    if tone == "light" then
        return { card = 0xF6F6FA, border = 0xDCDCE8, tab = 0xE5E5F2, accent = 0x5046BA,
            positive = 0x24745C, warning = 0xA8442E, track = 0xCCCDDF, cardOpacity = opacity,
            text = 0x181A2A, muted = 0x4C5064 }
    end
    return { card = 0x222437, border = 0x41445D, tab = 0x373858, accent = 0xC0BDFF,
        positive = 0x8CE2C1, warning = 0xFFAA99, track = 0x565B78, cardOpacity = opacity,
        text = 0xF6F5FF, muted = 0xCBCCE1 }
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

local function card(key, colors, children)
    return view.column({ key = key, width = "fill", padding = 10, gap = 6, alignItems = "stretch",
        style = { background = colors.card, borderColor = colors.border, borderWidth = 1,
            cornerRadius = 11, opacity = colors.cardOpacity },
        children = children })
end

local function button(key, label, id, value, selected, colors, width, height)
    return view.button({ key = key, label = label, width = width or "fill", height = height or 28,
        fontSize = 12, bold = selected, textAlign = "center", textInkAligned = true,
        padding = { horizontal = 5 },
        style = { background = selected and colors.tab or nil,
            foreground = selected and colors.accent or colors.text, cornerRadius = 8 },
        hoverStyle = { background = colors.tab }, action = { id = id, value = value } })
end

local function buttons(key, options, selected, copy, colors)
    local nodes = {}
    for _, id in ipairs(options) do
        nodes[#nodes + 1] = button(key .. "." .. id, copy[id], key, id, selected == id, colors)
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

local function quotaWindow(key, item, colors, ringSize, width)
    local label = windowLabel(item.label)
    local percent = item.left and number(item.left, 1) .. "%" or "—"
    local color = not item.left and colors.muted
        or (item.left < 20 and colors.warning or colors.accent)
    local face = {}
    if item.left then
        face[#face + 1] = view.progressRing({ key = key .. ".ring", value = item.left / 100,
            width = ringSize, height = ringSize, thickness = 3.5, trackOpacity = 1,
            style = { foreground = color, background = colors.track },
            accessibility = { label = label .. " " .. percent } })
    end
    face[#face + 1] = text(key .. ".percent", percent, 12, color, { width = "fill", height = "fill",
        textAlign = "center", bold = true })
    local children = {
        view.stack({ key = key .. ".gauge", width = ringSize, height = ringSize, children = face }),
        text(key .. ".label", label, 11, colors.muted, { textAlign = "center" }),
    }
    local hint = label .. " · " .. percent
    if item.reset then
        local reset = l10n.tr("lua_widget.magpie_dashboard.reset_at", date(item.reset))
        hint = hint .. "\n" .. reset
        children[#children + 1] = text(key .. ".reset", reset, 10, colors.muted,
            { height = 29, textWrap = "wrap", maxLines = 2,
            textAlign = "center" })
    else
        children[#children + 1] = view.spacer({ key = key .. ".reset-space", height = 29 })
    end
    return view.column({ key = key, width = width or "fill", gap = 2, alignItems = "center",
        tooltip = hint, children = children })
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

    local used = number(100 - (curve.window.left or curve.last), 1) .. "%"
    local pace = curve.evenUsed and l10n.tr("lua_widget.magpie_dashboard.pace_summary",
        used, number(curve.evenUsed, 1) .. "%") or number(curve.last, 1) .. "%"
    local height = 38
    local plot = view.image({ key = key .. ".line", source = curve.image, width = "fill", height = height,
        fit = "fill", alt = label, tooltip = #hints == 0 and legend or nil })
    return column(key .. ".section", {
        row(key .. ".heading", {
            text(key .. ".label", label, 11, colors.muted),
            text(key .. ".pace", pace, 11, colors.text,
                { width = 202, textAlign = "end", bold = true, tooltip = legend }),
        }),
        chartWithTips(key, height, plot, hints),
        row(key .. ".range", {
            text(key .. ".start", date(curve.start), 10, colors.muted),
            text(key .. ".end", date(curve.finish), 10, colors.muted, { textAlign = "end" }),
        }),
    }, 3)
end

local function quotaPage(model, copy, colors, width)
    local slot = model.slots.quota
    if not slot.data or #slot.data == 0 then return { statusCard(copy, colors, slot, copy.noQuota) } end
    -- Keep the chart hit zones within the host's region budget even with many accounts.
    local fixedTips = 4 + #slot.data
    for _, account in ipairs(slot.data) do
        fixedTips = fixedTips + #account.windows + (account.balance and 1 or 0)
            + (account.resetCount and account.resetCount > 0 and 1 or 0)
    end
    local tipLimit = math.max(0, math.floor((256 - fixedTips) / #slot.data))
    local nodes = {}
    for index, account in ipairs(slot.data) do
        local key = "quota." .. index
        local identity = { text(key .. ".provider", account.name, 16, colors.text, { bold = true }) }
        local detail = account.user or account.plan
        if account.user and account.plan then detail = account.plan .. " · " .. account.user end
        if detail then identity[#identity + 1] = text(key .. ".account", detail, 11, colors.muted) end
        local heading = column(key .. ".identity", identity, 1)
        local children = { heading }
        local firstWindow = 1
        if #account.windows == 1 then
            children[1] = row(key .. ".heading", { heading,
                quotaWindow(key .. ".window.1", account.windows[1], colors, 44, 142) })
            firstWindow = 2
        end
        local columns = width < 285 and 2 or 3
        for first = firstWindow, #account.windows, columns do
            local windows = {}
            for i = first, math.min(first + columns - 1, #account.windows) do
                windows[#windows + 1] = quotaWindow(key .. ".window." .. i, account.windows[i],
                    colors, width < 285 and 39 or 46)
            end
            children[#children + 1] = row(key .. ".windows." .. first, windows)
        end
        if account.balance then
            children[#children + 1] = row(key .. ".balance", {
                text(key .. ".balance.label", copy.balance, 12, colors.muted),
                text(key .. ".balance.value", account.balance, 15, colors.text,
                    { bold = true, textAlign = "end", tooltip = account.balance }),
            })
        end
        local curve = model.curves[account.id]
        local balance = account.balanceTrend
        if curve then
            children[#children + 1] = quotaTrend(key .. ".trend", curve, colors, width - 20, tipLimit)
            if curve.lasts then
                children[#children + 1] = text(key .. ".estimate",
                    l10n.tr("lua_widget.magpie_dashboard.lasts_until_reset"), 11, colors.muted)
            elseif curve.emptyAt and curve.emptyAt > time.now() then
                children[#children + 1] = text(key .. ".estimate", l10n.tr("lua_widget.magpie_dashboard.estimate",
                    date(curve.emptyAt)), 11, colors.muted)
            end
        elseif balance then
            local label = l10n.tr("lua_widget.magpie_dashboard.balance_trend")
            local unit = balance.currency or (account.balance and account.balance:match("^%S+%s+(%a+)$")) or ""
            local chart = balanceTrend(key .. ".trend", balance, label, unit, colors, width - 20, tipLimit)
            if chart then children[#children + 1] = chart end
            if balance.emptyAt and balance.emptyAt > time.now() then
                children[#children + 1] = text(key .. ".estimate", l10n.tr("lua_widget.magpie_dashboard.estimate",
                    date(balance.emptyAt)), 11, colors.muted)
            end
        end
        if account.resetCount and account.resetCount > 0 then
            local expiry = date(account.resetExpiry)
            local value = l10n.tr("lua_widget.magpie_dashboard.reset_cards", number(account.resetCount))
            if expiry then value = value .. " · " .. l10n.tr("lua_widget.magpie_dashboard.expires_at", expiry) end
            children[#children + 1] = text(key .. ".resets", value, 11, colors.muted,
                { height = 29, textWrap = "wrap", maxLines = 2, tooltip = value })
        end
        nodes[#nodes + 1] = card(key, colors, children)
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

local function stat(key, label, amount, detail, color, colors)
    local children = {
        text(key .. ".label", label, 11, colors.muted),
        text(key .. ".amount", amount, 19, color or colors.text, { bold = true }),
    }
    if detail then
        children[#children + 1] = text(key .. ".detail", detail, 10, colors.muted,
            { height = 28, textWrap = "wrap", maxLines = 2, tooltip = detail })
    else
        children[#children + 1] = view.spacer({ key = key .. ".detail-space", height = 28 })
    end
    return card(key, colors, children)
end

local function usagePage(model, copy, colors, width)
    local slot = model.slots.usage
    local usage = slot.data
    if not usage or usage.calls == 0 then return { statusCard(copy, colors, slot, copy.noUsage) } end
    local traffic = l10n.tr("lua_widget.magpie_dashboard.traffic", compact(usage.input),
        compact(usage.output), compact(usage.cache))
    local errors = l10n.tr("lua_widget.magpie_dashboard.errors", number(usage.errors), number(usage.retried))
    local unpriced = l10n.tr("lua_widget.magpie_dashboard.unpriced", number(usage.unpriced))
    local cache = usage.hit and number(usage.hit, 2) .. "%" or "—"
    local stats = {
        stat("usage.tokens", copy.tokens, compact(usage.tokens), traffic, nil, colors),
        stat("usage.calls", copy.calls, compact(usage.calls), errors,
            usage.errors > 0 and colors.warning or nil, colors),
        stat("usage.cost", copy.cost, money(usage.cost, usage.unpriced), unpriced, colors.positive, colors),
        stat("usage.cache", copy.cache, cache, nil, nil, colors),
    }
    local nodes
    if width >= 445 then
        nodes = { row("usage.metrics", stats) }
    else
        nodes = { row("usage.metrics.one", { stats[1], stats[2] }),
            row("usage.metrics.two", { stats[3], stats[4] }) }
    end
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
        -- Host data-series values are bounded. Scaling all bins together
        -- preserves their proportions while the tooltips keep exact counts.
        if peak > 0 then
            for i, value in ipairs(values) do values[i] = value / peak end
        end
        local plot = view.barChart({ key = "usage.chart.bars", values = values, width = "fill", height = 77,
            min = 0, max = 1,
            style = { foreground = colors.accent }, accessibility = { label = copy[model.metric] } })
        chart[#chart + 1] = chartWithTips("usage.chart", 77, plot, hints)
        local first, last = usage.series[1].label, usage.series[#values].label
        if first and last then
            chart[#chart + 1] = row("usage.chart.range", {
                text("usage.chart.start", first, 10, colors.muted),
                text("usage.chart.end", last, 10, colors.muted, { textAlign = "end" }),
            })
        end
    end
    chart[#chart + 1] = buttons("group", { "providers", "models" }, model.group, copy, colors)
    local groups = {}
    for i, entry in ipairs(usage[model.group]) do groups[i] = entry end
    table.sort(groups, function(a, b) return (a[model.metric] or 0) > (b[model.metric] or 0) end)
    local maximum = groups[1] and groups[1][model.metric] or 0
    nodes[#nodes + 1] = card("usage.trend", colors, chart)
    for i, item in ipairs(groups) do
        if i > 32 then break end
        local key, label = "usage.group." .. i, providerName(item, copy)
        local children = { row(key .. ".heading", {
            text(key .. ".name", label, 12, colors.text, { bold = true }),
            text(key .. ".value", metric(item, model.metric), 12, colors.text,
                { width = 102, textAlign = "end", bold = true }),
        }) }
        if maximum and maximum > 0 then
            children[#children + 1] = view.progressBar({ key = key .. ".bar", height = 4, width = "fill",
                value = math.max(0, math.min(1, (item[model.metric] or 0) / maximum)),
                style = { background = colors.track, foreground = colors.accent },
                accessibility = { label = label .. " " .. metric(item, model.metric) } })
        end
        nodes[#nodes + 1] = card(key, colors, children)
    end
    return nodes
end

local function routePage(model, copy, colors)
    local slot = model.slots.route
    local nodes = {}
    local today = model.slots.today.data
    if today then
        nodes[#nodes + 1] = text("route.today", l10n.tr("lua_widget.magpie_dashboard.today_gateway",
            number(today.calls), compact(today.tokens)), 12, "textSecondary")
    end
    if not slot.data or #slot.data == 0 then
        nodes[#nodes + 1] = statusCard(copy, colors, slot, copy.noRoutes)
        return nodes
    end
    for _, route in ipairs(slot.data) do
        local key = "route." .. route.id
        local status = route.done and (route.failed and copy.failed or copy.done) or copy.active
        local accent = route.failed and colors.warning or (route.done and colors.positive or colors.accent)
        local title = route.model or route.provider or route.agent or "—"
        local details = {}
        if route.agent and route.agent ~= title then details[#details + 1] = route.agent end
        if route.provider and route.provider ~= title then details[#details + 1] = route.provider end
        if route.at then details[#details + 1] = date(route.at, true) end
        if route.fallback then details[#details + 1] = copy.fallback end
        nodes[#nodes + 1] = card(key, colors, {
            row(key .. ".summary", {
                text(key .. ".model", title, 13, colors.text, { bold = true, tooltip = title }),
                text(key .. ".state", status, 11, accent, { width = "auto" }),
            }),
            text(key .. ".details", table.concat(details, " · "), 11, colors.muted,
                { tooltip = #details > 0 and table.concat(details, " · ") or nil }),
        })
    end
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

function M.build(context, model)
    local copy = labels()
    local chrome = palette(context, context.theme.mode)
    local colors = model.cardTone == "follow" and chrome or palette(context, model.cardTone)
    local width = context.layoutSize.width - 24
    local chromeNodes = {
        row("header", {
            text("name", copy.name, 17, nil, { bold = true }),
            button("refresh", copy.refresh, "refresh", nil, false, chrome, "auto", 26),
        }),
        buttons("page", { "quota", "usage", "routing" }, model.page, copy, chrome),
    }
    local content
    if model.page == "quota" then
        content = quotaPage(model, copy, colors, width)
    elseif model.page == "usage" then
        chromeNodes[#chromeNodes + 1] = usageTools(model, copy, chrome, width)
        content = usagePage(model, copy, colors, width)
    else
        content = routePage(model, copy, colors)
    end
    local nodes = {
        view.column({ key = "chrome", width = "fill", padding = { horizontal = 10, top = 10 },
            children = chromeNodes, gap = 5 }),
        view.scroll({ key = "scroll." .. model.page, width = "fill", height = "fill", edgeFade = 14,
            children = {
                view.column({ key = "content." .. model.page, width = "fill", gap = 7, alignItems = "stretch",
                    padding = { left = 10, right = 14, bottom = 10 }, children = content }),
            } }),
    }
    local status = footer(model, copy)
    if status ~= "" then
        nodes[#nodes + 1] = view.column({ key = "footer-area", width = "fill", padding = { horizontal = 10 },
            children = { text("footer", status, 10, "textSecondary", { height = 19 }) } })
    end
    return view.column({ key = "dashboard", width = "fill", height = "fill", gap = 5,
        alignItems = "stretch", children = nodes })
end

return M
