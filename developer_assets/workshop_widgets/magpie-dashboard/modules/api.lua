local M = { responseLimit = 512 * 1024 }
local json = module.require("modules/json.lua")

local function object(value)
    return type(value) == "table" and value ~= json.null and value or {}
end

local function number(value)
    if type(value) == "number" or type(value) == "string" then
        local result = tonumber(value)
        if result and result > -math.huge and result < math.huge then return result end
    end
end

local function text(value)
    if type(value) ~= "string" then return nil end
    value = value:gsub("[%c]", " "):match("^%s*(.-)%s*$")
    if #value == 0 then return nil end
    local cutoff = utf8.offset(value, 161)
    return cutoff and value:sub(1, cutoff - 1) or value
end

-- RFC 3339 dates from Go use an explicit offset. Convert to UTC before formatting.
local function timestamp(value)
    if type(value) == "number" and value > 0 then
        return math.floor(value < 1e11 and value * 1000 or value)
    end
    if type(value) ~= "string" then return nil end
    local y, m, d, h, mi, s, fraction, zone =
        value:match("^(%d%d%d%d)%-(%d%d)%-(%d%d)T(%d%d):(%d%d):(%d%d)([%.%d]*)(.+)$")
    if not y then return nil end
    local offset = 0
    if zone ~= "Z" then
        local sign, zh, zm = zone:match("^([+-])(%d%d):(%d%d)$")
        if not sign then return nil end
        offset = (tonumber(zh) * 60 + tonumber(zm)) * (sign == "-" and -1 or 1)
    end
    y, m, d = tonumber(y), tonumber(m), tonumber(d)
    if y < 1970 or m < 1 or m > 12 or d < 1 or d > 31 then return nil end
    if m <= 2 then y = y - 1 end
    local era = math.floor(y / 400)
    local year = y - era * 400
    local month = m + (m > 2 and -3 or 9)
    local days = era * 146097 + year * 365 + math.floor(year / 4) - math.floor(year / 100)
        + math.floor((153 * month + 2) / 5) + d - 1 - 719468
    local seconds = days * 86400 + tonumber(h) * 3600 + (tonumber(mi) - offset) * 60 + tonumber(s)
    local milliseconds = tonumber((fraction:sub(2) .. "000"):sub(1, 3)) or 0
    return seconds * 1000 + milliseconds
end

local function percent(value)
    local n = number(value)
    return n and math.max(0, math.min(100, n))
end

local function masked(value)
    if not value then return nil end
    local first = utf8.offset(value, 2)
    return (first and value:sub(1, first - 1) or value) .. "•••"
end

local function quotaIdentity(provider, user)
    return (provider or "") .. "\n" .. (user or "")
end

local function balanceTrend(raw)
    local trend, points = object(raw), {}
    local samples = object(trend.points)
    local stride = math.max(1, math.ceil((#samples - 1) / 127))
    local function append(rawPoint)
        local point = object(rawPoint)
        local at, value = timestamp(point.at), number(point.amount)
        if at and value then points[#points + 1] = { at = at, value = value } end
    end
    for index = 1, #samples - 1, stride do append(samples[index]) end
    append(samples[#samples])
    if #points > 1 then
        return { points = points, currency = text(trend.currency), emptyAt = timestamp(trend.runsOut) }
    end
end

function M.quota(payload)
    if type(payload.data) ~= "table" or payload.data == json.null then return nil end
    local cards = {}
    for _, raw in ipairs(payload.data) do
        local card = object(raw)
        local provider = text(card.provider)
        local name = text(card.name) or provider
        if name and #cards < 24 then
            local resets = object(card.resets)
            local user = text(card.user)
            local entry = {
                id = quotaIdentity(provider, user),
                name = name, user = masked(user), plan = text(card.plan),
                balance = text(card.balance), resetCount = number(resets.count),
                balanceTrend = balanceTrend(card.balanceTrend),
                resetExpiry = timestamp(resets["until"]),
                windows = {},
            }
            for _, rawWindow in ipairs(object(card.windows)) do
                local window = object(rawWindow)
                local label = text(window.name)
                local left, used = percent(window.remaining), percent(window.used)
                if not left and used then left = 100 - used end
                if label and #entry.windows < 8 then
                    entry.windows[#entry.windows + 1] = {
                        label = label, left = left, reset = timestamp(window.resetsAt),
                    }
                end
            end
            cards[#cards + 1] = entry
        end
    end
    return cards
end

function M.history(payload)
    if type(payload.data) ~= "table" or payload.data == json.null then return nil end
    local result = {}
    for _, raw in ipairs(payload.data) do
        local row = object(raw)
        local windows = {}
        for _, rawLine in ipairs(object(row.lines)) do
            local line = object(rawLine)
            local label = text(line.name)
            if label then
                local points, current = {}, nil
                local samples = object(line.points)
                for index = math.max(1, #samples - 127), #samples do
                    local point = object(samples[index])
                    local left, at = percent(point.left), timestamp(point.at)
                    if at and left then
                        current = { value = left, at = at, reset = timestamp(point.resetsAt) }
                        points[#points + 1] = current
                    end
                end
                if current then
                    local series, earliest = {}, nil
                    for _, point in ipairs(points) do
                        if point.reset == current.reset and (not current.reset or point.at < current.reset) then
                            series[#series + 1] = point
                            if not earliest then earliest = point end
                        end
                    end
                    local emptyAt
                    if earliest and current.reset and current.at - earliest.at >= 600000
                        and earliest.value > current.value and current.value > 0 then
                        local projected = current.at + (current.at - earliest.at) * current.value
                            / (earliest.value - current.value)
                        if projected < current.reset then emptyAt = math.floor(projected) end
                    end
                    windows[label] = { points = series, emptyAt = emptyAt }
                end
            end
        end
        result[quotaIdentity(text(row.provider), text(row.user))] = windows
    end
    return result
end

local function totals(raw)
    local t = object(raw)
    local input, output = number(t.input) or 0, number(t.output) or 0
    local read, write = number(t.cache_read) or 0, number(t.cache_write) or 0
    local prompt = input + read + write
    return {
        input = input, output = output, cache = read + write, tokens = prompt + output,
        hit = prompt > 0 and 100 * read / prompt or nil,
        calls = number(t.calls) or 0, errors = number(t.errors) or 0,
        retried = number(t.retried) or 0, cost = number(t.cost), unpriced = number(t.unpriced) or 0,
    }
end

local function groups(raw)
    local result = {}
    for _, value in ipairs(object(raw)) do
        local group = object(value)
        local id = text(group.id)
        if id then
            local row = totals(group)
            row.id, row.name = id, text(group.name) or id
            result[#result + 1] = row
        end
    end
    return result
end

function M.usage(payload)
    if number(payload.calls) == nil then return nil end
    local result = totals(payload)
    local split = object(payload.by)
    result.providers = groups(split.provider)
    result.models = groups(split.model)
    result.series = {}
    for _, raw in ipairs(object(payload.series)) do
        if #result.series == 120 then break end
        local bucket = totals(raw)
        bucket.label = text(object(raw).label)
        result.series[#result.series + 1] = bucket
    end
    return result
end

function M.route(payload)
    if type(payload.routes) ~= "table" then return nil end
    local routes = {}
    for _, raw in ipairs(payload.routes) do
        local route = object(raw)
        local id = number(route.id)
        if id then
            local last = object(object(route.tries)[#object(route.tries)])
            routes[#routes + 1] = {
                id = id, at = timestamp(route.time), agent = text(route.agent),
                model = text(last.served) or text(last.model) or text(route.sub) or text(route.model),
                provider = text(last.provider) or text(route.provider),
                done = route.done == true, failed = route.failed == true
                    or (number(route.status) or 0) >= 400,
                fallback = #object(route.tries) > 1,
            }
        end
    end
    table.sort(routes, function(a, b) return a.id > b.id end)
    while #routes > 24 do routes[#routes] = nil end
    return routes
end

function M.readResponse(body, reader)
    local ok, advance = pcall(json.parser, body)
    if not ok then return nil end
    return function()
        local parsed, done, decoded = pcall(advance, 900)
        if not parsed then return true, nil end
        if not done then return false end
        if type(decoded) ~= "table" or decoded == json.null then return true, nil end
        local normalized, value = pcall(reader, decoded)
        return true, normalized and value or nil
    end
end

function M.encoded(value)
    return (value:gsub("([^%w%-._~])", function(c) return string.format("%%%02X", c:byte()) end))
end

return M
