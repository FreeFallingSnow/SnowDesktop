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

local function palette(context)
    local opacity = context.accessibility.highContrast and 1 or 0.72
    if context.theme.mode == "light" then
        return { card = 0xF6F6FA, border = 0xDCDCE8, tab = 0xE5E5F2, accent = 0x5046BA,
            positive = 0x24745C, warning = 0xA8442E, track = 0xD6D7E4, cardOpacity = opacity }
    end
    return { card = 0x222437, border = 0x41445D, tab = 0x373858, accent = 0xACA8FF,
        positive = 0x8CE2C1, warning = 0xFFAA99, track = 0x4B4F68, cardOpacity = opacity }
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
            foreground = selected and colors.accent or "textPrimary", cornerRadius = 8 },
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
            13, "textSecondary", { height = 46, textWrap = "wrap", maxLines = 2 }),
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
    local color = not item.left and "textSecondary"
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
        text(key .. ".label", label, 11, "textSecondary", { textAlign = "center" }),
    }
    if item.reset then
        children[#children + 1] = text(key .. ".reset", l10n.tr("lua_widget.magpie_dashboard.reset_at",
            date(item.reset)), 10, "textSecondary", { height = 29, textWrap = "wrap", maxLines = 2,
            textAlign = "center" })
    else
        children[#children + 1] = view.spacer({ key = key .. ".reset-space", height = 29 })
    end
    return view.column({ key = key, width = width or "fill", gap = 2, alignItems = "center",
        children = children })
end

local function quotaPage(model, copy, colors, width)
    local slot = model.slots.quota
    if not slot.data or #slot.data == 0 then return { statusCard(copy, colors, slot, copy.noQuota) } end
    local nodes = {}
    for index, account in ipairs(slot.data) do
        local key = "quota." .. index
        local identity = { text(key .. ".provider", account.name, 16, nil, { bold = true }) }
        local detail = account.user or account.plan
        if account.user and account.plan then detail = account.plan .. " · " .. account.user end
        if detail then identity[#identity + 1] = text(key .. ".account", detail, 11, "textSecondary") end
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
                text(key .. ".balance.label", copy.balance, 12, "textSecondary"),
                text(key .. ".balance.value", account.balance, 15, nil, { bold = true, textAlign = "end" }),
            })
        end
        local history = model.slots.history.data
        history = history and history[account.id]
        local window = account.windows[1]
        local trend = window and history and history[window.label]
        if trend and #trend.values > 1 then
            children[#children + 1] = view.sparkline({ key = key .. ".trend", width = "fill", height = 26,
                values = trend.values, min = 0, max = 100, thickness = 1.5,
                style = { foreground = colors.accent },
                accessibility = { label = copy.quota .. " " .. windowLabel(window.label) } })
            if trend.emptyAt and trend.emptyAt > time.now() then
                children[#children + 1] = text(key .. ".estimate", l10n.tr("lua_widget.magpie_dashboard.estimate",
                    date(trend.emptyAt)), 11, "textSecondary")
            end
        end
        if account.resetCount and account.resetCount > 0 then
            local expiry = date(account.resetExpiry)
            local value = l10n.tr("lua_widget.magpie_dashboard.reset_cards", number(account.resetCount))
            if expiry then value = value .. " · " .. l10n.tr("lua_widget.magpie_dashboard.expires_at", expiry) end
            children[#children + 1] = text(key .. ".resets", value, 11, "textSecondary",
                { height = 29, textWrap = "wrap", maxLines = 2 })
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
        text(key .. ".label", label, 11, "textSecondary"),
        text(key .. ".amount", amount, 19, color, { bold = true }),
    }
    if detail then
        children[#children + 1] = text(key .. ".detail", detail, 10, "textSecondary",
            { height = 28, textWrap = "wrap", maxLines = 2 })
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
    local values = {}
    for i, point in ipairs(usage.series) do values[i] = point[model.metric] or 0 end
    if #values > 0 then
        chart[#chart + 1] = view.barChart({ key = "usage.chart", values = values, width = "fill", height = 77,
            style = { foreground = colors.accent }, accessibility = { label = copy[model.metric] } })
        local first, last = usage.series[1].label, usage.series[#values].label
        if first and last then
            chart[#chart + 1] = row("usage.chart.range", {
                text("usage.chart.start", first, 10, "textSecondary"),
                text("usage.chart.end", last, 10, "textSecondary", { textAlign = "end" }),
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
            text(key .. ".name", label, 12, nil, { bold = true }),
            text(key .. ".value", metric(item, model.metric), 12, nil,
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
                text(key .. ".model", title, 13, nil, { bold = true }),
                text(key .. ".state", status, 11, accent, { width = "auto" }),
            }),
            text(key .. ".details", table.concat(details, " · "), 11, "textSecondary"),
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
    if slot.updated then return l10n.tr("lua_widget.magpie_dashboard.updated", date(slot.updated, true)) end
    return ""
end

function M.build(context, model)
    local copy, colors = labels(), palette(context)
    local width = context.layoutSize.width - 20
    local nodes = {
        row("header", {
            text("name", copy.name, 17, nil, { bold = true }),
            button("refresh", copy.refresh, "refresh", nil, false, colors, "auto", 26),
        }),
        buttons("page", { "quota", "usage", "routing" }, model.page, copy, colors),
    }
    local content
    if model.page == "quota" then
        content = quotaPage(model, copy, colors, width)
    elseif model.page == "usage" then
        nodes[#nodes + 1] = usageTools(model, copy, colors, width)
        content = usagePage(model, copy, colors, width)
    else
        content = routePage(model, copy, colors)
    end
    nodes[#nodes + 1] = view.scroll({ key = "scroll." .. model.page, width = "fill", height = "fill",
        children = { column("content." .. model.page, content, 7) } })
    local status = footer(model, copy)
    if status ~= "" then nodes[#nodes + 1] = text("footer", status, 10, "textSecondary", { height = 17 }) end
    return view.column({ key = "dashboard", width = "fill", height = "fill", padding = 10, gap = 5,
        alignItems = "stretch", children = nodes })
end

return M
