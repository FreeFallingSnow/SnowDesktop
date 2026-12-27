local M = {}
local json = module.require("modules/json.lua")

local function demoDays(now, api)
    local series = {}
    for offset = 370, 0, -1 do
        local index = 370 - offset
        local wave = 0.12 + 0.88 * ((index * 37 + index * index * 3) % 100) / 100
        if offset % 7 == 0 or offset % 7 == 6 then wave = wave * 0.55 end
        local calls = math.floor(wave * 380)
        if (index * 17) % 29 == 0 then calls = 0 end
        local input = calls * (6500 + (index % 5) * 1300)
        local output = calls * (1200 + (index % 7) * 180)
        local cache = calls * (24000 + (index % 9) * 1800)
        series[#series + 1] = {
            time = now - offset * 86400000, calls = calls, input = input, output = output,
            cache_read = cache, cache_write = 0, cost = calls * 0.035, errors = calls % 3, retried = 0,
        }
    end
    return api.dailyUsage({ series = series })
end

local function demoQuota(slots, api, now)
    local cycleStart, cycleEnd = now - 2 * 86400000, now + 5 * 86400000
    local quota = {
        { provider = "codex", name = "ChatGPT", plan = "Pro", user = "demo@example.com",
            balance = "12,480.50 credits", resets = { count = 2, ["until"] = now + 432000000 },
            windows = { { name = "7 days", used = 63, resetsAt = now + 5 * 86400000 } } },
        { provider = "example-plan", name = "OpenCode Go", windows = {
            { name = "5 hours", used = 0, startsAt = now - 9000000, resetsAt = now + 9000000 },
            { name = "7 days", used = 7, resetsAt = now + 488678400 },
            { name = "Month", used = 14, startsAt = now - 12 * 86400000, resetsAt = now + 18 * 86400000 },
        } },
        { provider = "deepseek", name = "DeepSeek", balance = "¥28.60", balanceTrend = {
            points = {
                { at = now - 5 * 86400000, amount = 31.24 }, { at = now - 3 * 86400000, amount = 29.72 },
                { at = now - 2 * 86400000, amount = 31.08 }, { at = now - 3600000, amount = 28.60 },
            },
        } },
    }
    local count = math.max(0, math.min(24, tonumber(storage.get("previewAccounts")) or #quota))
    for index = #quota + 1, count do
        quota[index] = { provider = "example-" .. index, name = "Account " .. index, windows = {
            { name = "7 days", used = (11 * index) % 100, resetsAt = cycleEnd },
        } }
    end
    while #quota > count do quota[#quota] = nil end
    slots.quota.data = api.quota({ data = quota })
    local points = {}
    for i, left in ipairs({ 99, 89, 76, 76, 64, 52, 48, 37 }) do
        points[i] = { at = cycleStart + (now - cycleStart) * (i - 1) / 7,
            left = left, start = cycleStart, resetsAt = cycleEnd }
    end
    slots.history.data = {}
    for _, account in ipairs(slots.quota.data) do
        local history = {}
        for _, window in ipairs(account.windows) do
            if window.reset and window.left ~= nil then
                local start = window.start or window.reset - 7 * 86400000
                local series = {}
                for i = 1, #points do
                    local fraction = (i - 1) / (#points - 1)
                    series[i] = {
                        at = start + (now - start) * fraction, left = 100 + (window.left - 100) * fraction,
                        start = start, resetsAt = window.reset,
                    }
                end
                history[window.historyLabel] = account.id == slots.quota.data[1].id and points or series
            end
        end
        slots.history.data[account.id] = history
    end
end

local function capturedQuota(slots, api, source)
    local advance = json.parser(source)
    local done, capture = advance(16384)
    if not done or type(capture) ~= "table" or capture == json.null
        or type(capture.quota) ~= "table" or capture.quota == json.null then
        error("previewCapture must contain a Magpie quota response")
    end
    local cards = api.quota(capture.quota)
    if not cards then error("previewCapture.quota.data must be an array") end
    slots.quota.data = cards
    if capture.history ~= nil then
        if type(capture.history) ~= "table" or capture.history == json.null then
            error("previewCapture.history must contain a Magpie history response")
        end
        slots.history.data = api.history(capture.history)
        if not slots.history.data then error("previewCapture.history.data must be an array") end
    end
end

function M.populate(model, state, api)
    local slots, now = model.slots, time.now()
    if state == "error" or state == "permission" or state == "loading" then
        local failure = state == "error" and "offline" or state == "permission" and "permission" or nil
        for _, slot in pairs(slots) do slot.error = failure end
        return
    end
    if state == "empty" then
        slots.quota.data, slots.route.data = {}, {}
        slots.usage.data = api.usage({ calls = 0 })
        slots.summary.data, slots.today.data = api.usageTotals({ calls = 0 }), api.usageTotals({ calls = 0 })
        slots.days.data = api.dailyUsage({ series = {} })
        return
    end
    local capture = storage.get("previewCapture")
    if capture then capturedQuota(slots, api, capture)
    else demoQuota(slots, api, now) end

    local factor = ({ today = 1, ["7d"] = 7, ["30d"] = 24, all = 62 })[model.period]
    local goModel = "kimi-k3"
    local usage = { calls = 284 * factor, input = 482000 * factor, output = 388000 * factor,
        cache_read = 6120000 * factor, cost = 8.21 * factor, errors = 3, retried = 1, unpriced = 4,
        series = {}, by = { provider = {
            { id = "session-unknown", calls = 187 * factor, input = 262000 * factor,
                cache_read = 5430000 * factor, cost = 5.82 * factor },
            { id = "example-plan", name = "OpenCode Go", calls = 97 * factor,
                input = 220000 * factor, cache_read = 690000 * factor, cost = 2.39 * factor },
        }, model = {
            { id = "gpt-5.5", calls = 187 * factor, cache_read = 5430000 * factor, cost = 5.82 * factor },
            { id = goModel, calls = 97 * factor, cache_read = 690000 * factor, cost = 2.39 * factor },
        } } }
    for index, n in ipairs({ 6, 8, 5, 13, 12, 22, 17, 14, 29, 42, 31, 38, 22, 27 }) do
        local label = model.period == "today" and string.format("%02d:00", index + 3) or tostring(index)
        usage.series[index] = { label = label, calls = n * factor, input = n * 2100 * factor,
            cache_read = n * 3500 * factor, cost = n * 0.015 * factor }
    end
    slots.usage.data = api.usage(usage)
    slots.summary.data = api.usageTotals({ calls = 284, input = 482000, output = 388000,
        cache_read = 6120000, cost = 8.21, unpriced = 4 })
    model.providerChoices = slots.usage.data.providers
    slots.today.data = api.usage({ calls = 12, input = 32000, output = 18000, cache_read = 102000 })
    slots.route.data = api.route({ routes = {
        { id = 3, agent = "OpenCode", provider = "OpenCode Go", model = goModel, time = now },
        { id = 2, agent = "Codex", provider = "ChatGPT", model = "gpt-5.5",
            time = now - 125000, done = true, status = 200 },
        { id = 1, agent = "Codex", provider = "ChatGPT", model = "gpt-5.5",
            time = now - 285000, done = true, status = 429 },
    } })
    slots.days.data = demoDays(now, api)
    if state == "stale" then
        for _, slot in pairs(slots) do slot.error = "offline" end
    end
end

return M
