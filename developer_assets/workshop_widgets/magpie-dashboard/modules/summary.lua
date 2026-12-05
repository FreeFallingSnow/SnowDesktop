local controls = module.require("modules/ui.lua")
local readings = module.require("modules/readouts.lua")
local M = {}
local text, row, column, rule = controls.text, controls.row, controls.column, controls.rule

local function quotaCell(key, id, value, labels, colors, width, compact)
    local cell = key .. "." .. id
    local hint = value.tip or labels[id] .. " · " .. value.text
    if compact then
        local align = id == "pace" and "end" or "start"
        return column(cell, {
            text(cell .. ".label", labels[id], 9, colors.muted, { height = 11, textAlign = align }),
            text(cell .. ".value", value.text, id == "remaining" and 17 or 15, value.color,
                { height = 20, textAlign = align, bold = true, tooltip = hint }),
        }, 0)
    end
    return text(cell, value.text, id == "remaining" and 22 or 18, value.color,
        { width = width, height = 46, textAlign = "end", bold = true, tooltip = hint })
end

local function quotaRow(account, model, index, fields, labels, colors, layout, now)
    local key = "summary.account." .. index
    local compact, meterWidth = layout.compact, layout.meterWidth
    local window, used, expected, delta = readings.quota(account, model, now)
    local period = window and readings.windowLabel(window.label)
    local remaining = window and readings.number(window.left, 1) .. "%" or "—"
    local signed = delta and readings.signedPoints(delta)
    local paceHint = delta and l10n.tr("lua_widget.magpie_dashboard.pace_summary",
        readings.number(used, 1) .. "%", readings.number(expected, 1) .. "%")
        .. "\n" .. labels.pace .. " · " .. readings.pointsLabel(signed)
    local balance = account.balance or "—"
    local values = {
        remaining = { text = remaining, color = colors.accent,
            tip = period and l10n.tr("lua_widget.magpie_dashboard.remaining_trend", period) .. " · " .. remaining },
        pace = { text = signed and signed .. " pp" or "—",
            color = delta and (delta > 0 and colors.warning or delta < 0 and colors.positive) or colors.muted,
            tip = paceHint },
        balance = { text = balance:match("^%S+") or balance, color = colors.text, tip = balance },
    }
    local name = text(key .. ".name", account.name .. "  ›", compact and 14 or 16, colors.text,
        { bold = true, height = (compact or layout.spacious) and 23 or 46 })
    if period and layout.spacious then
        local label = text(key .. ".period", period, 10, colors.muted,
            { height = 16, width = compact and 53 or "fill", textAlign = compact and "end" or "start",
                tooltip = period })
        if compact then name = row(key .. ".title", { name, label }, 4)
        else name = column(key .. ".title", { name, label }, 0) end
    end
    local action = { id = "summary.account", value = readings.orderKey(account.id) }
    local accessible = account.user and account.name .. " · " .. account.user or account.name
    local shell = { key = key, width = "fill", events = { click = action },
        hoverStyle = { background = colors.tab, cornerRadius = 6 },
        accessibility = { role = "button", label = accessible } }
    local cells = {}
    if not compact then cells[1] = name end
    if meterWidth > 0 then
        cells[#cells + 1] = view.progressBar({ key = key .. ".meter", width = meterWidth, height = 5,
            value = window and window.left * 0.01 or 0, trackOpacity = 1,
            style = { background = colors.track, foreground = colors.accent },
            accessibility = { label = remaining } })
    end
    for _, id in ipairs(fields) do
        cells[#cells + 1] = quotaCell(key, id, values[id], labels, colors,
            layout.valueWidth, compact)
    end
    if not compact then
        shell.children, shell.gap, shell.alignItems = cells, 9, "center"
        return view.row(shell)
    end
    local lines = { name }
    for first = 1, #cells, 2 do
        local pair = { cells[first] }
        if cells[first + 1] then pair[2] = cells[first + 1] end
        lines[#lines + 1] = row(key .. ".readings." .. first, pair, 3)
    end
    shell.children, shell.gap = lines, 0
    return view.column(shell)
end

local function quotaRows(model, labels, copy, colors, width, height)
    local slot, accounts = model.slots.quota, readings.accounts(model)
    if #accounts == 0 then return { controls.statusCard(copy, colors, slot, copy.noQuota) } end
    local visible = model.overviewFields.quota
    local compact = width < 295 or (#visible > 2 and width < 370)
    local valueWidth = #visible > 2 and 78 or 91
    local meterWidth = 0
    local spanForName = width - #visible * (valueWidth + 9)
    if not compact and spanForName >= 180 then
        for _, id in ipairs(visible) do
            if id == "remaining" then
                meterWidth = math.min(158, spanForName - 137)
                break
            end
        end
    end
    local nodes = {}
    if not compact and #visible > 0 then
        local headings = { text("summary.quota.heading.space", "", 10, colors.muted, { height = 17 }) }
        for _, id in ipairs(visible) do
            headings[#headings + 1] = text("summary.quota.heading." .. id, labels[id], 11, colors.muted,
                { width = valueWidth, height = 17, textAlign = "end", tooltip = labels[id] })
        end
        nodes[#nodes + 1] = row("summary.quota.columns", headings, 9)
    end
    local layout = { compact = compact, valueWidth = valueWidth, meterWidth = meterWidth,
        spacious = height >= 350 and #accounts <= 5 }
    local now = time.now()
    for index, account in ipairs(accounts) do
        if index > 1 then nodes[#nodes + 1] = rule("summary.account.rule." .. index, colors) end
        nodes[#nodes + 1] = quotaRow(account, model, index, visible, labels, colors, layout, now)
    end
    if slot.error then
        nodes[#nodes + 1] = text("summary.quota.stale", copy.stale .. " · " .. copy[slot.error], 11,
            colors.warning, { height = 19 })
    end
    return nodes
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
    local content = model.overviewMode == "quota" and quotaRows(model, labels, copy, colors, width, context.layoutSize.height)
        or readoutRows(model, labels, copy, colors, width)
    return view.column({ key = "summary", width = "fill", height = "fill", gap = 7, children = {
        view.column({ key = "summary.chrome", width = "fill", padding = { left = 10, top = 9, right = 10 },
            children = { header, rule("summary.header.rule", colors) }, gap = 7 }),
        view.scroll({ key = "summary.scroll." .. model.overviewMode, width = "fill", height = "fill", edgeFade = 12,
            children = { view.column({ key = "summary.content." .. model.overviewMode,
                width = "fill", padding = { left = 11, right = 14, bottom = 8 },
                children = content, gap = 3 }) } }),
    } })
end

function M.order(context, model)
    local colors = controls.palette(context, context.theme.mode)
    local accounts, nodes = readings.accounts(model), {}
    local function move(key, accountKey, direction, glyph, enabled, hint)
        return view.iconButton({ key = key, glyph = utf8.char(glyph), iconFont = "fa", fontSize = 11,
            width = 33, height = 30, enabled = enabled, tooltip = hint, accessibility = { label = hint },
            style = { foreground = colors.text, borderWidth = 0, cornerRadius = 7 },
            action = { id = direction, value = accountKey } })
    end
    for index, account in ipairs(accounts) do
        local accountKey = readings.orderKey(account.id)
        local key = "order." .. accountKey
        local name = account.user and (account.name .. " · " .. account.user) or account.name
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
