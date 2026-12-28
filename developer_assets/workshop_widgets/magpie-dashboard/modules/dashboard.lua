local controls = module.require("modules/ui.lua")
local readings = module.require("modules/readouts.lua")
local bar = module.require("modules/bar.lua")
local summary = module.require("modules/summary.lua")
local heatmapView = module.require("modules/heatmap_view.lua")
local M = {}
local labels, palette, text = controls.labels, controls.palette, controls.text
local column, row, card, rule = controls.column, controls.row, controls.card, controls.rule
local buttons, iconButton, statusCard = controls.buttons, controls.iconButton, controls.statusCard
local number, compact, money = readings.number, readings.compact, readings.money

local function date(value, clockOnly)
    if not value then return nil end
    if clockOnly then
        local parts = time.parts(value)
        return string.format("%02d:%02d", parts.hour, parts.min)
    end
    return time.format(value, { dateStyle = "short", timeStyle = "short" })
end

local function metric(item, field)
    if field == "cost" then return money(item.cost, item.unpriced) end
    return compact(item[field])
end

local function quotaPercent(item)
    return item.unlimited and l10n.tr("lua_widget.magpie_dashboard.unlimited")
        or (item.left and number(item.left, 1) .. "%" or "—")
end

local function quotaWindow(key, item, colors, amountSize, showReset)
    local label = readings.windowTitle(item)
    local percent = quotaPercent(item)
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
    if item.left and not item.unlimited then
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
    local scale = math.max(1, math.abs(minimum), math.abs(maximum))
    local low, high = minimum / scale, maximum / scale
    local span = high - low
    local function normalize(value)
        if span <= 0 then return 0.5 end
        return 0.1 + 0.8 * ((value / scale - low) / span)
    end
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
        values[i] = normalize(left.value)
        if right and right.at > left.at then
            local fraction = (at - left.at) / (right.at - left.at)
            values[i] = values[i] + (normalize(right.value) - values[i]) * fraction
        end
    end

    local hints, count = {}, math.min(tipLimit, 18, math.max(6, math.floor(width / 29)))
    index = 1
    for i = 1, count do
        local at, left, right = atTime((i - 0.5) / count)
        local sample = right and right.at - at < at - left.at and right or left
        hints[i] = date(sample.at)
    end

    local height = 52
    local plot = view.lineChart({ key = key .. ".line", width = "fill", height = height,
        values = values, min = 0, max = 1,
        thickness = 2, trackOpacity = 0.55, style = { foreground = colors.accent },
        accessibility = { label = label } })
    local latest, latestText = format(last.value), format(last.value)
    if #latest > 16 then
        local sign = last.value < 0 and "−" or ""
        latestText = sign .. compact(math.abs(last.value)) .. (unit ~= "" and " " .. unit or "")
    end
    return column(key .. ".section", {
        row(key .. ".heading", {
            text(key .. ".label", label, 11, colors.muted),
            text(key .. ".latest", latestText, 11, colors.text,
                { width = 130, textAlign = "end", bold = true, tooltip = latest }),
        }),
        chartWithTips(key, height, plot, hints),
        row(key .. ".range", {
            text(key .. ".start", date(first.at), 10, colors.muted),
            text(key .. ".end", date(last.at), 10, colors.muted, { textAlign = "end" }),
        }),
    }, 3)
end

local function paceMetric(key, label, value, color, align, legend)
    return column(key, {
        text(key .. ".label", label, 10, nil, { height = 16, textAlign = align, tooltip = legend }),
        text(key .. ".number", value, 17, color, { height = 23, bold = true, textAlign = align, tooltip = legend }),
    }, 0)
end

local function quotaComparison(key, used, even, delta, colors)
    local legend = l10n.tr("lua_widget.magpie_dashboard.pace_legend")
    local tone = delta < 0 and colors.warning or (delta > 0 and colors.positive or colors.text)
    return row(key, {
        paceMetric(key .. ".actual", l10n.tr("lua_widget.magpie_dashboard.pace_actual_remaining"),
            number(100 - used, 1) .. "%", colors.text, "start", legend),
        paceMetric(key .. ".even", l10n.tr("lua_widget.magpie_dashboard.pace_even_remaining"),
            number(100 - even, 1) .. "%", colors.text, "center", legend),
        paceMetric(key .. ".gap", l10n.tr("lua_widget.magpie_dashboard.pace_delta"),
            readings.signedPoints(delta) .. "%", tone, "end", readings.pointsLabel(readings.signedPoints(delta))),
    }, 6)
end

local function quotaComparisonCompact(key, used, even, delta, colors)
    local tone = delta < 0 and colors.warning or (delta > 0 and colors.positive or colors.text)
    return row(key, {
        text(key .. ".actual", l10n.tr("lua_widget.magpie_dashboard.pace_actual_remaining") .. " "
            .. number(100 - used, 1) .. "%", 11, colors.text, { height = 18 }),
        text(key .. ".even", l10n.tr("lua_widget.magpie_dashboard.pace_even_remaining") .. " "
            .. number(100 - even, 1) .. "%", 11, colors.muted, { height = 18 }),
        text(key .. ".gap", l10n.tr("lua_widget.magpie_dashboard.pace_delta") .. " "
            .. readings.signedPoints(delta) .. "%", 11, tone,
            { width = 120, textAlign = "end", bold = true, height = 18 }),
    }, 6)
end

local function quotaTrend(key, curve, colors, width, tipLimit)
    local label = l10n.tr("lua_widget.magpie_dashboard.remaining_trend", readings.windowTitle(curve.window))
    local hints = {}
    local count = math.min(tipLimit, 18, math.max(6, math.floor(width / 25)))
    local span = curve.finish - curve.start
    for i = 1, count do
        hints[i] = date(curve.start + math.floor(span * (i - 0.5) / count))
    end
    local height = 56
    local plot = view.image({ key = key .. ".line", source = curve.image, width = "fill", height = height,
        fit = "fill", alt = label })
    return column(key .. ".section", {
        chartWithTips(key, height, plot, hints),
        row(key .. ".range", {
            text(key .. ".start", date(curve.start), 10, colors.muted),
            text(key .. ".end", date(curve.finish), 10, colors.muted, { textAlign = "end" }),
        }),
    }, 3)
end

local function quotaBalance(key, balance, copy, colors, right, estimate)
    local amount, unit = balance:match("^(.-%d)%s+([%a][%a ]*)$")
    local align = right and "end" or "start"
    local label = unit and (copy.balance .. " · " .. unit) or copy.balance
    local children = {
        text(key .. ".value", amount or balance, 25, colors.text,
            { bold = true, height = right and 43 or 34, tooltip = balance, textAlign = align }),
        text(key .. ".label", label, 11, colors.muted, { height = 16, textAlign = align, tooltip = balance }),
    }
    if estimate then
        children[#children + 1] = text(key .. ".estimate", estimate, 10, colors.muted,
            { height = 21, textAlign = align, tooltip = estimate })
    end
    return column(key, children, 3)
end

local function quotaCard(model, account, copy, colors, width, tipLimit, index, focus, dense)
    local key = "quota." .. index
    local balance = account.balanceTrend
    local heading = { text(key .. ".provider", account.name, 17, colors.text, { bold = true, height = 24 }) }
    if account.plan then
        heading[#heading + 1] = text(key .. ".plan", account.plan, 11, colors.muted,
            { width = 84, textAlign = "end", tooltip = account.plan })
    end
    local children = {}
    if not focus then children[1] = row(key .. ".heading", heading) end
    if focus and account.plan then
        children[#children + 1] = text(key .. ".plan", account.plan, 11, colors.muted, { height = 15 })
    end

    local function curveEstimate(curve)
        if not curve then return nil end
        if curve.lasts then return l10n.tr("lua_widget.magpie_dashboard.lasts_until_reset") end
        if curve.emptyAt and curve.emptyAt > time.now() then
            return l10n.tr("lua_widget.magpie_dashboard.estimate", date(curve.emptyAt))
        end
    end
    local balanceBesideQuota = #account.windows == 1 and account.balance ~= nil
    local singleCurve = balanceBesideQuota and readings.curve(account, model, 1) or nil
    local estimate = curveEstimate(singleCurve)
    local columns = width < 260 and 2 or 3
    for first = 1, #account.windows, columns do
        local windows = {}
        for i = first, math.min(first + columns - 1, #account.windows) do
            windows[#windows + 1] = quotaWindow(key .. ".window." .. i, account.windows[i],
                colors, #account.windows == 1 and 35 or 23, true)
        end
        if balanceBesideQuota then
            windows[#windows + 1] = quotaBalance(key .. ".balance", account.balance, copy, colors, true, estimate)
        end
        children[#children + 1] = view.row({ key = key .. ".windows." .. first, width = "fill", gap = 14,
            alignItems = "start", children = windows })
    end
    if account.balance and #account.windows ~= 1 then
        children[#children + 1] = quotaBalance(key .. ".balance", account.balance, copy, colors, false)
    end

    local now = time.now()
    local sections = 0
    local denseNodes = {}
    local multiple = #account.windows > 1
    for windowIndex, window in ipairs(account.windows) do
        local curve = readings.curve(account, model, windowIndex)
        local _, used, even, delta = readings.quota(account, model, now, window, windowIndex)
        if delta or curve then
            local sectionKey = key .. ".window." .. windowIndex
            local part = {}
            if multiple then
                local caption = readings.windowTitle(window)
                part[#part + 1] = text(sectionKey .. ".period", caption, 11, colors.muted,
                    { height = 16, tooltip = caption })
            end
            if delta then
                part[#part + 1] = dense
                    and quotaComparisonCompact(sectionKey .. ".comparison", used, even, delta, colors)
                    or quotaComparison(sectionKey .. ".comparison", used, even, delta, colors)
            end
            if curve then
                part[#part + 1] = quotaTrend(sectionKey .. ".trend", curve, colors, width - 24, tipLimit)
                local textEstimate = not balanceBesideQuota and curveEstimate(curve) or nil
                if textEstimate then
                    part[#part + 1] = text(sectionKey .. ".estimate", textEstimate, 11, colors.muted,
                        { tooltip = textEstimate })
                end
            end
            if #part > 0 then
                if dense then
                    for _, node in ipairs(part) do denseNodes[#denseNodes + 1] = node end
                else
                    children[#children + 1] = rule(sectionKey .. ".rule", colors)
                    children[#children + 1] = column(sectionKey .. ".section", part, 6)
                end
                sections = sections + 1
            end
        end
    end
    if dense and #denseNodes > 0 then
        children[#children + 1] = rule(key .. ".sections.rule", colors)
        for _, node in ipairs(denseNodes) do children[#children + 1] = node end
    end
    if sections == 0 and focus and not balance then
        local history = model.slots.history
        local message = history.error and copy[history.error] or (history.data
            and l10n.tr("lua_widget.magpie_dashboard.no_curve") or copy.loading)
        children[#children + 1] = text(key .. ".history.status", message, 12, colors.muted, { height = 30 })
    end

    if balance then
        local label = l10n.tr("lua_widget.magpie_dashboard.balance_trend")
        local unit = balance.currency or (account.balance and account.balance:match("^%S+%s+(%a+)$")) or ""
        local chart = balanceTrend(key .. ".balance.trend", balance, label, unit, colors, width - 24, tipLimit)
        if chart then children[#children + 1] = chart end
        if balance.emptyAt and balance.emptyAt > time.now() then
            children[#children + 1] = text(key .. ".balance.estimate",
                l10n.tr("lua_widget.magpie_dashboard.estimate", date(balance.emptyAt)), 11, colors.muted)
        end
    end
    if account.resetCount and account.resetCount > 0 then
        local expiry = date(account.resetExpiry)
        local value = l10n.tr("lua_widget.magpie_dashboard.reset_cards", number(account.resetCount))
        if expiry then value = value .. " · " .. l10n.tr("lua_widget.magpie_dashboard.expires_at", expiry) end
        children[#children + 1] = text(key .. ".resets", value, 11, colors.muted,
            { height = 26, textWrap = "wrap", maxLines = 2, tooltip = value })
    end
    return card(key, colors, children)
end

local function compactQuotaCard(account, colors, index)
    local key = "quota." .. index
    local amounts = {}
    for _, window in ipairs(account.windows) do
        amounts[#amounts + 1] = readings.windowTitle(window) .. " · " .. quotaPercent(window)
    end
    if account.balance then amounts[#amounts + 1] = account.balance end
    local children = { text(key .. ".provider", account.name .. " ›", 16, colors.text, { bold = true }) }
    if #amounts > 0 then
        children[#children + 1] = text(key .. ".amounts", table.concat(amounts, "    "), 13, colors.accent,
            { height = 20, bold = true })
    end
    return view.column({ key = key, width = "fill", padding = 12, gap = 4, children = children,
        style = { background = colors.card, cornerRadius = 12, opacity = colors.cardOpacity },
        hoverStyle = { background = colors.tab, cornerRadius = 12 },
        events = { click = { id = "quota.expand", value = readings.orderKey(account.id) } },
        accessibility = { role = "button", label = account.name } })
end

local function quotaPage(model, copy, colors, width, focus, account)
    local slot = model.slots.quota
    if not slot.data or (focus and not account) or #slot.data == 0 then
        return { statusCard(copy, colors, slot, copy.noQuota) }
    end
    local accounts = focus and { account } or readings.accounts(model)
    local cards = {}
    if not focus and readings.compactQuotas(accounts) then
        for index, entry in ipairs(accounts) do cards[index] = compactQuotaCard(entry, colors, index) end
        return cards
    end
    local windows = 0
    for _, entry in ipairs(accounts) do
        for _, window in ipairs(entry.windows) do
            if window.chartable and not window.unlimited and window.left ~= nil then
                windows = windows + 1
            end
        end
    end
    local dense = not focus and windows > 6
    local tipLimit = dense and (windows <= 12 and 6 or 5) or 14
    for index, entry in ipairs(accounts) do
        cards[index] = quotaCard(model, entry, copy, colors, width, tipLimit, index, focus, dense)
    end
    return cards
end

local function providerName(item, copy)
    if item.id == "session-unknown" then return copy.localSessions end
    return item.name
end

local function usageTools(model, copy, colors, width)
    local period = buttons("period", { "today", "7d", "30d", "all" }, model.period, copy, colors)
    local choices = model.providerChoices or {}
    local options = { { key = "all", value = "@all", label = copy.allProviders } }
    local visible, included, selected = {}, {}, nil
    for index, provider in ipairs(choices) do
        if provider.id == model.provider then selected = provider end
        if index <= 63 then
            visible[#visible + 1] = provider
            included[provider.id] = true
        end
    end
    if model.provider ~= "" and not included[model.provider] then
        local descriptor = selected or { id = model.provider, name = model.provider }
        if #visible >= 63 then visible[#visible] = descriptor
        else visible[#visible + 1] = descriptor end
    end
    for index, provider in ipairs(visible) do
        options[#options + 1] = { key = "vendor." .. index, value = provider.id,
            label = providerName(provider, copy) }
    end
    local selector = view.select({ key = "usage-provider", width = width < 345 and "fill" or 138, height = 28,
        selectedValue = model.provider == "" and "@all" or model.provider, options = options,
        enabled = #options > 1, expanded = #options > 1 and model.providerOpen == true, fontSize = 11,
        events = { click = { id = "provider.open" }, change = { id = "provider" } },
        style = { foreground = "textPrimary", background = colors.card, cornerRadius = 8 },
        accessibility = { label = copy.providers } })
    if width < 345 then return column("usage-tools", { period, selector }, 3) end
    return row("usage-tools", { period, selector }, 4)
end

local statPadding, statGap, statLabelHeight = 8, 1, 16

local function stat(key, label, amount, detail, color, colors, size, cellWidth, scale)
    local amountHeight = size + statPadding
    if cellWidth then
        local measured = draw.measureText(amount, size * scale, 0, true).width / scale
        if measured <= 0 then measured = (utf8.len(amount) or #amount) * size * 0.68 end
        size = math.max(8, math.min(size, math.floor(size * (cellWidth - 3) / measured)))
    end
    return column(key, {
        text(key .. ".amount", amount, size, color or colors.text,
            { height = amountHeight, bold = true, tooltip = detail }),
        text(key .. ".label", label, 11, colors.muted, { height = statLabelHeight }),
    }, statGap)
end

local function usageSummary(slot, copy, colors, width, scale)
    local usage = slot.data
    local small, fourAcross = width < 265, width >= 395
    local tokenSize, costSize = small and 23 or 29, small and 17 or 21
    local rowGap = 8
    if not usage or usage.calls == 0 then
        -- Reserve the same one or two metric rows while the period changes.
        local extra = statPadding + statGap + statLabelHeight
        local height = tokenSize + extra + (fourAcross and 0 or rowGap + costSize + extra)
        local message = copy[slot.error] or (usage and copy.noUsage or copy.loading)
        return card("usage.summary", colors, {
            text("usage.status", message, 13, colors.muted, { height = height,
                textAlign = "center", verticalAlign = "center", textWrap = "wrap", maxLines = 3 }),
        })
    end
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
    local cellWidth = fourAcross and (width - 50) / 4 or (width - 28) / 2
    local stats = {
        stat("usage.tokens", copy.tokens, tokenValue, number(usage.tokens) .. "\n" .. traffic,
            colors.accent, colors, tokenSize, cellWidth, scale),
        stat("usage.calls", copy.calls, compact(usage.calls), number(usage.calls) .. "\n" .. errors,
            nil, colors, small and 18 or 21, cellWidth, scale),
        stat("usage.cost", copy.cost, cost, exactCost .. "\n" .. unpriced,
            nil, colors, costSize, cellWidth, scale),
        stat("usage.cache", copy.cache, cache, nil, nil, colors, costSize, cellWidth, scale),
    }
    local summary = {}
    if fourAcross then
        summary[#summary + 1] = row("usage.metrics", stats, 10)
    else
        summary[#summary + 1] = row("usage.metrics.one", { stats[1], stats[2] }, 8)
        summary[#summary + 1] = row("usage.metrics.two", { stats[3], stats[4] }, 8)
    end
    return card("usage.summary", colors, summary)
end

local function usagePage(model, copy, colors, width, scale)
    local slot = model.slots.usage
    local nodes = {}
    local map = heatmapView.build(model, copy, colors, width - 24, "usage.heatmap.view")
    if map then nodes[#nodes + 1] = card("usage.heatmap", colors, { map }) end
    nodes[#nodes + 1] = usageSummary(slot, copy, colors, width, scale)

    local usage = slot.data
    if not usage or usage.calls == 0 then return nodes end
    do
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
            local tipHints = hints
            if #tipHints > 24 then
                local sampled = {}
                local step = (#tipHints - 1) / 23
                for index = 0, 23 do
                    sampled[#sampled + 1] = tipHints[1 + math.floor(index * step + 0.5)]
                end
                tipHints = sampled
            end
            chart[#chart + 1] = chartWithTips("usage.chart", 96, plot, tipHints)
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

    local group, field = model.group, model.metric
    local groups = {}
    for i, entry in ipairs(usage[group]) do groups[i] = entry end
    table.sort(groups, function(a, b) return (a[field] or 0) > (b[field] or 0) end)
    local maximum = groups[1] and groups[1][field] or 0
    local list = {
        buttons("group", { "providers", "models" }, group, copy, colors),
    }
    for i, item in ipairs(groups) do
        if i > 32 then break end
        local key, label = "usage.group." .. i, providerName(item, copy)
        local value = metric(item, field)
        local children = { row(key .. ".heading", {
            text(key .. ".name", label, 12, colors.text, { height = 21, tooltip = label }),
            text(key .. ".value", value, 13, colors.text,
                { width = 88, textAlign = "end", bold = true, height = 21 }),
        }) }
        if maximum > 0 then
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

local function routePage(model, copy, colors, width)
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
    local entries = {}
    for i, route in ipairs(slot.data) do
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

local function footer(model, copy, page)
    if model.preview then return copy.preview end
    local slot = model.slots[page == "routing" and "route" or page]
    if slot.error and slot.data then
        return copy.stale .. " · " .. copy[slot.error]
    end
    return ""
end

local function surfaceView(context, model, focus, account, fromBar)
    local copy = labels()
    local chrome = palette(context, context.theme.mode)
    local colors = model.cardTone == "follow" and chrome or palette(context, model.cardTone)
    local width = context.layoutSize.width - 24
    local rootKey = "dashboard"
    if model.detailsOrderOpen and not focus then
        return view.column({ key = rootKey, width = "fill", height = "fill", gap = 7,
            alignItems = "stretch", children = summary.orderSections(context, model) })
    end
    if model.expandedQuota and not focus then
        focus = true
        account = readings.selectedAccount(model, model.expandedQuota)
    end
    local caption = focus and account and account.name or copy.details
    local header = {
        text("name", caption, width < 230 and 16 or 18, nil, { bold = true, height = 27 }),
    }
    if model.expandedQuota then
        table.insert(header, 1, iconButton("quota.back", 0xF060,
            l10n.tr("lua_widget.magpie_dashboard.bar_back"), chrome))
    elseif fromBar then
        header[#header + 1] = controls.button("bar.options",
            l10n.tr("lua_widget.magpie_dashboard.bar_accounts"), "bar.options", nil, false, chrome, "auto", 28)
    end
    if not focus then
        header[#header + 1] = iconButton("details.order", 0xF0DC,
            l10n.tr("lua_widget.magpie_dashboard.order_short"), chrome)
    end
    header[#header + 1] = iconButton("refresh", 0xF021, copy.refresh, chrome)
    header[#header + 1] = iconButton("details.close", 0xF00D, copy.close, chrome)
    local chromeNodes = { row("header", header, 5) }
    if not focus then
        chromeNodes[#chromeNodes + 1] = buttons("page", { "quota", "usage", "routing" },
            model.page, copy, chrome, width < 215 and 10 or 12)
    end
    local content
    if focus or model.page == "quota" then
        content = quotaPage(model, copy, colors, width, focus, account)
    elseif model.page == "usage" then
        chromeNodes[#chromeNodes + 1] = usageTools(model, copy, chrome, width)
        content = usagePage(model, copy, colors, width, context.dpi.scaleX)
    else
        content = routePage(model, copy, colors, width)
    end
    local pageKey = focus and "account" or model.page
    local nodes = {
        view.column({ key = "chrome", width = "fill", padding = { horizontal = 10, top = 8 },
            children = chromeNodes, gap = 6 }),
        view.scroll({ key = "scroll." .. pageKey, width = "fill", height = "fill", edgeFade = 12,
            children = {
                view.column({ key = "content." .. pageKey, width = "fill", gap = 8, alignItems = "stretch",
                    padding = { horizontal = 10, bottom = 10 }, children = content }),
            } }),
    }
    local status = footer(model, copy, focus and "quota" or model.page)
    if status ~= "" then
        nodes[#nodes + 1] = view.column({ key = "footer-area", width = "fill", padding = { horizontal = 10 },
            children = { text("footer", status, 10, "textSecondary", { height = 19 }) } })
    end
    return view.column({ key = rootKey, width = "fill", height = "fill", gap = 7,
        alignItems = "stretch", children = nodes })
end

function M.details(context, model)
    return surfaceView(context, model, false)
end

function M.bar(context, model)
    if model.barOptionsOpen then return bar.options(context, model) end
    return surfaceView(context, model, false, nil, true)
end

function M.account(context, model, account)
    return surfaceView(context, model, true, account)
end

return M
