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
    local chosen = {}
    for _, field in ipairs(model.overviewFields.quota) do chosen[field] = true end
    local entries, hidden = {}, 0
    if chosen.remaining then
        for _, window in ipairs(account.windows) do
            if window.unlimited or window.left ~= nil then
                if #entries < 3 then entries[#entries + 1] = windowEntry(window, colors, width)
                else hidden = hidden + 1 end
            end
        end
    end
    local balanceOnly = chosen.remaining and #entries == 0
    if chosen.pace then
        local window, used, expected, delta = readings.pace(account, model, now)
        if delta then
            local period = readings.windowTitle(window)
            local signed = readings.signedPoints(delta)
            local hint = period .. " · " .. l10n.tr("lua_widget.magpie_dashboard.pace_summary",
                readings.number(used, 1) .. "%", readings.number(expected, 1) .. "%")
                .. "\n" .. labels.pace .. " · " .. readings.pointsLabel(signed)
            entries[#entries + 1] = {
                label = #account.windows > 1 and (readings.windowLabel(window.label) .. " · " .. labels.pace) or labels.pace,
                value = signed .. " pp", hint = hint, pace = true,
                tone = delta > 0 and colors.warning or (delta < 0 and colors.positive or colors.text),
            }
        end
    end
    if account.balance and (chosen.balance or balanceOnly) then
        local amount, unit, compact = readings.balanceValue(account.balance)
        entries[#entries + 1] = {
            label = labels.balance .. (unit or ""), value = amount, compact = compact,
            hint = account.balance, tone = colors.text, balance = true,
        }
    end
    return entries, hidden
end

local function quotaCell(key, entry, compact, width, solo, colors)
    local amount = entry.value
    local size = compact and (width < 57 and 14 or 16) or 18
    local align = solo and "start" or "end"
    if solo and width >= 66 then size = width >= 95 and 28 or 22 end
    if entry.pace then size = math.min(size, width >= 95 and 21 or 15) end
    if entry.balance and utf8.len(amount) > math.floor(width / (size * 0.58)) then
        amount = entry.compact or amount
        size = math.max(10, math.min(size, math.floor((width - 1) / (utf8.len(amount) * 0.64))))
    end
    local hint = entry.hint or entry.label .. " · " .. amount
    local children = {
        text(key .. ".caption", entry.label, solo and 11 or 10, colors.muted,
            { height = solo and 18 or 15, textAlign = align, tooltip = entry.hint or entry.label }),
        text(key .. ".value", amount, size, entry.tone,
            { height = size + (solo and 8 or 6), textAlign = align, bold = true, tooltip = hint }),
    }
    if solo and entry.progress then
        children[#children + 1] = view.progressBar({ key = key .. ".meter", width = "fill", height = 3,
            value = entry.progress, trackOpacity = 1, style = { background = colors.track, foreground = entry.tone },
            accessibility = { label = hint } })
    end
    return view.column({ key = key, width = width, children = children, gap = solo and 3 or 0 })
end

local function quotaRow(account, model, index, labels, colors, layout, now)
    local key = "summary.account." .. index
    local width, solo = layout.width, layout.solo
    local entries, hidden = accountEntries(account, model, labels, colors, width, now)
    local compact = width < 285
    local stacked = compact or solo
    local nameWidth = stacked and width or math.max(126, math.min(174, width * 0.32))
    local metricsWidth = stacked and width or width - nameWidth - 9
    local columns = compact and 3 or math.max(1, math.min(4, math.floor((metricsWidth + 8) / 76)))
    local heading = layout.name
    local accessible = account.user and heading .. " · " .. account.user or heading
    local name = text(key .. ".name", heading .. (compact and "" or " ›"), solo and 17 or (compact and 13 or 15),
        colors.text, { width = stacked and "fill" or nameWidth, bold = true,
            height = solo and 31 or (compact and 22 or 29), tooltip = accessible })
    local spec = { key = key, width = "fill", events = { click = {
            id = "summary.account", value = readings.orderKey(account.id) } },
        hoverStyle = { background = colors.tab, cornerRadius = 6 },
        accessibility = { role = "button", label = accessible } }

    local inlineReading = false
    if compact and not solo then
        for position, entry in ipairs(entries) do
            if entry.pace or (#entries == 1 and entry.balance) then
                local widthForValue = entry.pace and 68 or 79
                name = row(key .. ".title", {
                    name,
                    text(key .. ".titleReading", entry.compact or entry.value, entry.balance and 16 or 12, entry.tone,
                        { width = widthForValue, height = 22, bold = true, textAlign = "end",
                            tooltip = entry.hint or entry.label }),
                }, 4)
                inlineReading = true
                table.remove(entries, position)
                break
            end
        end
    end
    local lines = {}
    if #entries == 0 and not inlineReading and #model.overviewFields.quota > 0 then
        lines[1] = text(key .. ".empty", l10n.tr("lua_widget.magpie_dashboard.no_readings"), 11, colors.muted,
            { height = 21, textAlign = compact and "start" or "end" })
    else
        for first = 1, #entries, columns do
            local last = math.min(#entries, first + columns - 1)
            local count = last - first + 1
            local cellWidth = math.min(count == 1 and 152 or 116, (metricsWidth - (count - 1) * 8) / count)
            local cells = {}
            if not solo then
                cells[#cells + 1] = view.box({ key = key .. ".space." .. first, width = "fill", height = 1 })
            end
            for i = first, last do
                cells[#cells + 1] = quotaCell(key .. ".metric." .. i, entries[i], compact, cellWidth, solo, colors)
            end
            lines[#lines + 1] = row(key .. ".metrics." .. first, cells, 8)
        end
    end
    if hidden > 0 then
        local label = l10n.tr("lua_widget.magpie_dashboard.more_windows", readings.number(hidden))
        lines[#lines + 1] = text(key .. ".more", label, 10, colors.muted, { height = 15, textAlign = "end" })
    end
    if entries[1] and entries[1].progress and not stacked and not (entries[2] and entries[2].progress) then
        local track = view.progressBar({ key = key .. ".meter", width = "fill", height = 3,
            value = entries[1].progress, trackOpacity = 1, style = { background = colors.track, foreground = entries[1].tone },
            accessibility = { label = entries[1].hint } })
        name = view.column({ key = key .. ".title", width = nameWidth, children = { name, track }, gap = 0 })
    end
    if stacked then
        table.insert(lines, 1, name)
        spec.children, spec.gap = lines, solo and 5 or 1
        return view.column(spec)
    end
    spec.children, spec.gap, spec.alignItems = { name, column(key .. ".readings", lines, 3) }, 9, "center"
    return view.row(spec)
end

local function quotaRows(model, labels, copy, colors, width)
    local slot = model.slots.quota
    local accounts, first, last, count = readings.accountPage(model, model.overviewAccountPage or 1, 12)
    if #accounts == 0 then return { controls.statusCard(copy, colors, slot, copy.noQuota) } end
    local nodes, names, now = {}, readings.accountNames(model), time.now()
    for index, account in ipairs(accounts) do
        if index > 1 then nodes[#nodes + 1] = rule("summary.account.rule." .. index, colors) end
        nodes[#nodes + 1] = quotaRow(account, model, index, labels, colors,
            { width = width, solo = count == 1, name = names[account.id] }, now)
    end
    if slot.error then
        nodes[#nodes + 1] = text("summary.quota.stale", copy.stale .. " · " .. copy[slot.error], 11,
            colors.warning, { height = 19 })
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

local function readoutRows(model, labels, copy, colors, width)
    local fields = model.overviewFields[model.overviewMode]
    if #fields == 0 then
        return { text("summary.empty", l10n.tr("lua_widget.magpie_dashboard.configure_readouts"), 12,
            colors.muted, { height = 38, textWrap = "wrap" }) }
    end
    local nodes, now = {}, time.now()
    for _, id in ipairs(fields) do
        local key = "summary.readout." .. id
        local reading = readings.get(id, model, labels[id], now)
        local note = reading.note
        if reading.error then
            note = reading.data and copy.stale .. " · " .. copy[reading.error] or copy[reading.error]
        elseif not reading.data then
            note = copy.loading
        end
        local color = colors[reading.tone] or colors.text
        local display = width < 295 and id ~= "route" and reading.short or reading.value
        if id == "route" and reading.data and not reading.error and not reading.note then display = copy.noRoutes end
        if #nodes > 0 then nodes[#nodes + 1] = rule(key .. ".rule", colors) end
        local title = text(key .. ".label", reading.label, 12, colors.muted,
            { height = 20, tooltip = reading.label })
        local value = text(key .. ".value", display, id == "route" and 14 or 22, color,
            { height = 29, bold = true, textAlign = width < 250 and "start" or "end", tooltip = reading.tooltip })
        local lines = width < 250 and { title, value } or { row(key .. ".row", { title, value }) }
        if note then
            lines[#lines + 1] = text(key .. ".note", note, 10, reading.error and colors.warning or colors.muted,
                { height = 15, textAlign = width < 250 and "start" or "end", tooltip = note })
        end
        nodes[#nodes + 1] = column(key, lines, 1)
    end
    return nodes
end

function M.build(context, model)
    local labels, copy = readings.labels(), controls.labels()
    local colors = controls.palette(context, context.theme.mode)
    local width = context.layoutSize.width - 24
    local options = {}
    for index, mode in ipairs(readings.modes) do
        options[index] = { key = mode, label = labels[mode], value = mode }
    end
    local wide = width >= 260
    local mode = view.select({ key = "summary.mode", width = wide and 118 or "fill", height = 28, options = options,
        selectedValue = model.overviewMode, expanded = model.overviewOpen == true, fontSize = 12,
        style = { foreground = colors.text, background = colors.card, cornerRadius = 7 },
        events = { click = { id = "summary.mode.open" }, change = { id = "summary.mode" } },
        accessibility = { label = l10n.tr("lua_widget.magpie_dashboard.overview_mode") } })
    local needsOrder = model.overviewMode == "quota" and #(model.slots.quota.data or {}) > 1
    local config = needsOrder and controls.iconButton("summary.order", 0xF0DC,
        l10n.tr("lua_widget.magpie_dashboard.account_order"), colors)
        or controls.iconButton("summary.settings", 0xF013,
            l10n.tr("lua_widget.magpie_dashboard.display_settings"), colors)
    local tools = { mode }
    if wide then tools[#tools + 1] = view.box({ key = "summary.spacer", width = "fill", height = 1 }) end
    tools[#tools + 1] = config
    tools[#tools + 1] = controls.button("details", copy.details, "details", nil, false, colors, "auto", 28)
    local header = row("summary.header", tools, 6)
    local content, navigation
    if model.overviewMode == "quota" then content, navigation = quotaRows(model, labels, copy, colors, width)
    else content = readoutRows(model, labels, copy, colors, width) end
    local headerItems = { header, rule("summary.header.rule", colors) }
    if navigation then headerItems[#headerItems + 1] = navigation end
    local scrollKey = model.overviewMode .. "." .. (model.overviewMode == "quota" and (model.overviewAccountPage or 1) or 1)
    return view.column({ key = "summary", width = "fill", height = "fill", gap = 7, children = {
        view.column({ key = "summary.chrome", width = "fill", padding = { left = 10, top = 9, right = 10 },
            children = headerItems, gap = 5 }),
        view.scroll({ key = "summary.scroll." .. scrollKey, width = "fill", height = "fill", edgeFade = 12,
            children = { view.column({ key = "summary.content." .. scrollKey,
                width = "fill", padding = { left = 11, right = 14, bottom = 8 },
                children = content, gap = 5 }) } }),
    } })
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
        if account.user then name = name .. " · " .. account.user end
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
        controls.button("order.settings", l10n.tr("lua_widget.magpie_dashboard.display_settings"),
            "summary.settings", nil, false, colors),
    }, 6)
    return view.column({ key = "order", width = "fill", height = "fill", gap = 6, children = {
        view.column({ key = "order.top", width = "fill", padding = { horizontal = 10, top = 8 },
            children = { header } }),
        view.scroll({ key = "order.scroll", width = "fill", height = "fill", edgeFade = 12, children = {
            view.column({ key = "order.list", width = "fill", padding = { left = 10, right = 14 },
                children = nodes, gap = 5 }),
        } }),
        view.column({ key = "order.bottom", width = "fill", padding = { horizontal = 10, bottom = 9 },
            children = { actions } }),
    } })
end

return M
