local api = module.require("modules/api.lua")
local quotaCurve = module.require("modules/quota_curve.lua")

local M = {
    groups = {
        quota = { "remaining", "pace", "balance" },
        usage = { "tokens", "calls", "cost", "cache" },
        routing = { "route", "routeCalls", "routeTokens" },
    },
    defaults = {
        quota = { "remaining", "pace" },
        usage = { "tokens", "calls", "cost" },
        routing = { "route", "routeCalls" },
    },
    sources = {
        remaining = "quota", pace = "quota", balance = "quota",
        tokens = "summary", calls = "summary", cost = "summary", cache = "summary",
        route = "route", routeCalls = "today", routeTokens = "today",
    },
    modes = { "quota", "usage", "routing" },
}

function M.labels()
    return {
        quota = l10n.tr("lua_widget.magpie_dashboard.quota"),
        usage = l10n.tr("lua_widget.magpie_dashboard.usage"),
        routing = l10n.tr("lua_widget.magpie_dashboard.routing"),
        remaining = l10n.tr("lua_widget.magpie_dashboard.readout_remaining"),
        pace = l10n.tr("lua_widget.magpie_dashboard.pace_delta"),
        balance = l10n.tr("lua_widget.magpie_dashboard.balance"),
        tokens = l10n.tr("lua_widget.magpie_dashboard.readout_tokens"),
        calls = l10n.tr("lua_widget.magpie_dashboard.readout_calls"),
        cost = l10n.tr("lua_widget.magpie_dashboard.readout_cost"),
        cache = l10n.tr("lua_widget.magpie_dashboard.cache"),
        route = l10n.tr("lua_widget.magpie_dashboard.readout_route"),
        routeCalls = l10n.tr("lua_widget.magpie_dashboard.route_calls"),
        routeTokens = l10n.tr("lua_widget.magpie_dashboard.route_tokens"),
    }
end

function M.number(value, precision)
    return l10n.formatNumber(value, { maximumFractionDigits = precision or 0 })
end

function M.compact(value)
    if value >= 1e12 then return M.number(value / 1e12, 1) .. "T" end
    if value >= 1e9 then return M.number(value / 1e9, 1) .. "B" end
    if value >= 1e6 then return M.number(value / 1e6, 1) .. "M" end
    if value >= 1e3 then return M.number(value / 1e3, 1) .. "K" end
    return M.number(value)
end

function M.money(value, unpriced)
    if value == nil then return "—" end
    return "$" .. M.number(value, 2) .. ((unpriced or 0) > 0 and "+" or "")
end

function M.windowLabel(label)
    local hours = label:match("^(%d+)%s+[Hh]ours?$")
    if hours then return l10n.tr("lua_widget.magpie_dashboard.hour_window", hours) end
    local days = label:match("^(%d+)%s+[Dd]ays?$")
    if days then return l10n.tr("lua_widget.magpie_dashboard.day_window", days) end
    if label:lower() == "month" then return l10n.tr("lua_widget.magpie_dashboard.month_window") end
    return label
end

function M.signedPoints(value)
    local magnitude = math.floor(math.abs(value) * 10 + 0.5) / 10
    local sign = magnitude == 0 and "" or (value < 0 and "−" or "+")
    return sign .. M.number(magnitude, 1)
end

function M.pointsLabel(signed)
    return l10n.tr("lua_widget.magpie_dashboard.points_value", signed)
end

function M.routeStatus(route)
    if not route.done then return l10n.tr("lua_widget.magpie_dashboard.active"), "accent" end
    if route.failed then return l10n.tr("lua_widget.magpie_dashboard.failed"), "warning" end
    return l10n.tr("lua_widget.magpie_dashboard.done"), "positive"
end

function M.orderKey(id)
    local hash = 0xcbf29ce484222325
    for index = 1, #id do
        hash = (hash ~ id:byte(index)) * 0x100000001b3
    end
    return string.format("%016x", hash)
end

function M.accounts(model)
    local accounts = model.slots.quota.data or {}
    if #model.accountOrder == 0 then return accounts end
    local ordered, used = {}, {}
    local byKey = {}
    for _, account in ipairs(accounts) do byKey[M.orderKey(account.id)] = account end
    for _, key in ipairs(model.accountOrder) do
        local account = byKey[key]
        if account and not used[account] then
            ordered[#ordered + 1], used[account] = account, true
        end
    end
    for _, account in ipairs(accounts) do
        if not used[account] then ordered[#ordered + 1] = account end
    end
    return ordered
end

function M.accountNames(model)
    local accounts, ranks, counts, names = model.slots.quota.data or {}, {}, {}, {}
    for _, account in ipairs(accounts) do counts[account.name] = (counts[account.name] or 0) + 1 end
    for _, account in ipairs(accounts) do
        local name = account.name
        ranks[name] = (ranks[name] or 0) + 1
        names[account.id] = counts[name] > 1 and (name .. " · " .. M.number(ranks[name])) or name
    end
    return names
end

function M.accountPage(model, requested, size)
    local accounts = M.accounts(model)
    size = size or 5
    local group = math.max(1, math.min(requested or model.quotaGroup, math.ceil(#accounts / size)))
    local first, last = (group - 1) * size + 1, math.min(group * size, #accounts)
    local page = {}
    for index = first, last do page[#page + 1] = accounts[index] end
    return page, first, last, #accounts
end

function M.window(account)
    for _, item in ipairs(account.windows) do
        if item.chartable and item.left ~= nil then return item end
    end
end

function M.quota(account, model, now, window)
    window = window or M.window(account)
    if not window or window.left == nil or not window.chartable then return nil end
    local prepared = model.curves[account.id]
    local history = model.slots.history.data
    local windows = history and history[account.historyId or account.id]
    local records = windows and windows[window.historyLabel]
    local last = records and api.quotaPoint(records[#records])
    local reset, start = last and last.reset, last and last.start
    if prepared and prepared.window.historyLabel == window.historyLabel
        and prepared.reset == (window.reset or reset) then
        reset, start = prepared.reset, prepared.start
    end
    local expected = quotaCurve.evenUsage(window, now, reset, start)
    local used = 100 - window.left
    return window, used, expected, expected and used - expected
end

function M.pace(account, model, now)
    for _, window in ipairs(account.windows) do
        local _, used, even, delta = M.quota(account, model, now, window)
        if delta then return window, used, even, delta end
    end
end

function M.windowTitle(window)
    local period = M.windowLabel(window.label)
    local scope = window.pool or window.family
    return scope and (scope .. " · " .. period) or period
end

function M.balanceValue(balance)
    local symbol, amount, unit = balance:match("^([^%d%-]*)(%-?[%d,]+%.?%d*)%s*(.-)$")
    if not amount then return balance end
    local value = tonumber((amount:gsub(",", "")))
    if not value then return balance end
    local compact = math.abs(value) >= 10000
        and ((value < 0 and "−" or "") .. M.compact(math.abs(value))) or amount
    local suffix = unit ~= "" and (" " .. unit) or ""
    return symbol .. amount, suffix, symbol .. compact
end

local function quotaMetric(id, model, result, now, selectedAccount)
    local accounts = selectedAccount and { selectedAccount } or M.accounts(model)
    for _, account in ipairs(accounts) do
        if id == "balance" and account.balance then
            result.value = account.balance
            local amount, _, compact = M.balanceValue(account.balance)
            result.short = compact or amount
            result.note, result.accountName = account.name, account.name
            return
        elseif id ~= "balance" then
            local window, used, expected, delta
            if id == "pace" then window, used, expected, delta = M.pace(account, model, now)
            else window = M.window(account) end
            if window and id == "remaining" then
                result.value = M.number(window.left, 1) .. "%"
                result.short = M.number(window.left) .. "%"
                result.progress = window.left / 100
                result.tone = window.left < 20 and "warning" or "accent"
                result.note = account.name .. " · " .. M.windowLabel(window.label)
                result.accountName = account.name
                return
            elseif delta then
                result.short = M.signedPoints(delta)
                result.value = M.pointsLabel(result.short)
                result.tone = delta > 0 and "warning" or (delta < 0 and "positive" or nil)
                result.note = account.name .. " · " .. M.windowTitle(window) .. "\n"
                    .. l10n.tr("lua_widget.magpie_dashboard.pace_summary",
                    M.number(used, 1) .. "%", M.number(expected, 1) .. "%")
                result.accountName = account.name
                return
            end
        end
    end
    if id == "remaining" then
        for _, account in ipairs(accounts) do
            if account.balance then
                local amount, _, compact = M.balanceValue(account.balance)
                result.value, result.short = account.balance, compact or amount
                result.label = l10n.tr("lua_widget.magpie_dashboard.balance")
                result.note, result.accountName = account.name, account.name
                return
            end
        end
    end
end

function M.get(id, model, label, now, account)
    local source = M.sources[id]
    local slot = model.slots[source]
    local result = { label = label, value = "—", error = slot.error, data = slot.data ~= nil }
    if source == "quota" then
        quotaMetric(id, model, result, now, account)
    elseif source == "route" then
        local route = slot.data and slot.data[1]
        if route then
            local status
            status, result.tone = M.routeStatus(route)
            result.value, result.short = route.model or route.provider or route.agent or status, status
            local at = route.at and time.parts(route.at)
            result.note = at and (status .. " · " .. string.format("%02d:%02d", at.hour, at.min)) or status
        elseif slot.data then
            result.value = l10n.tr("lua_widget.magpie_dashboard.no_routes")
            result.short = "—"
        end
    elseif slot.data then
        local total = slot.data
        if id == "cost" then
            result.value = M.money(total.cost, total.unpriced)
            if total.cost and total.cost >= 1000 then
                result.short = "$" .. M.compact(total.cost) .. (total.unpriced > 0 and "+" or "")
            end
        elseif id == "cache" then
            if total.hit then
                result.value, result.short = M.number(total.hit, 1) .. "%", M.number(total.hit) .. "%"
                result.progress = math.max(0, math.min(1, total.hit / 100))
            end
        else
            local amount = (id == "tokens" or id == "routeTokens") and total.tokens or total.calls
            result.value, result.short = M.number(amount), M.compact(amount)
        end
    end
    result.short = result.short or result.value
    result.tooltip = result.label .. " · " .. result.value
    if result.note then result.tooltip = result.tooltip .. "\n" .. result.note end
    return result
end

return M
