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
        heatmap_title = l10n.tr("lua_widget.magpie_dashboard.heatmap_title"),
        heatmap_less = l10n.tr("lua_widget.magpie_dashboard.heatmap_less"),
        heatmap_more = l10n.tr("lua_widget.magpie_dashboard.heatmap_more"),
    }
end

local function palette(context, tone)
    local opacity = context.accessibility.highContrast and 1 or 0.76
    if tone == "light" then
        return { card = 0xF7FAFE, line = 0xBECBDD, tab = 0xE2ECFD, accent = 0x174BC4,
            positive = 0x166446, warning = 0xA63E27, track = 0xC7D5E9, cardOpacity = opacity,
            text = 0x172436, muted = 0x40536A,
            heat = { 0xEEF1FF, 0xD3D8FF, 0xADB6FF, 0x7F89FF, 0x4F56E5 } }
    end
    return { card = 0x343E4F, line = 0x56677B, tab = 0x294364, accent = 0xA6C6FF,
        positive = 0x8DE0BC, warning = 0xFFAD9F, track = 0x48617D, cardOpacity = opacity,
        text = 0xF2F7FF, muted = 0xB5C7DF,
        heat = { 0x343B50, 0x4B5686, 0x6472C4, 0x8897F2, 0xB9C4FF } }
end

-- View nodes use local pixels. Leave regular weight to the same host setting
-- as the rendered label. The bar converts its logical size before calling.
local function textWidth(value, size, bold)
    local bounds = draw.measureText(value, {
        fontSize = size, singleLine = true, weight = bold and 700 or nil,
    })
    return math.max(bounds.width, bounds.ink and bounds.ink.width or 0)
end

local function fitAmount(value, size, width, minimum)
    if not width then return size end
    local measured = textWidth(value, size, true)
    if measured <= width or measured == 0 then return size, measured end
    return math.min(size, math.max(minimum, size * width / measured))
end

local function text(key, value, size, color, options)
    local p = options or {}
    p.key, p.text, p.fontSize = key, value, size
    p.width, p.height = p.width or "fill", p.height or math.ceil(size * 1.5)
    p.style = { foreground = color or "textPrimary" }
    p.textInkAligned = true
    return view.text(p)
end

local function column(key, children, gap)
    return view.column({ key = key, width = "fill", gap = gap or 6, alignItems = "stretch",
        children = children })
end

local function row(key, children, gap)
    return view.row({ key = key, width = "fill", gap = gap or 6, alignItems = "center", children = children })
end

local function card(key, colors, children)
    return view.column({ key = key, width = "fill", padding = 12,
        gap = 8, alignItems = "stretch",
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

return {
    labels = labels, palette = palette, text = text, column = column, row = row,
    card = card, rule = rule, button = button, iconButton = iconButton, buttons = buttons,
    statusCard = statusCard, textWidth = textWidth, fitAmount = fitAmount,
}
