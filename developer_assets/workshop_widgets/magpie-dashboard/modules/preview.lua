local M = {}

function M.populate(model, state, api)
    local slots, now = model.slots, time.now()
    if state == "error" or state == "permission" or state == "loading" then
        local slot = slots[model.page == "routing" and "route" or model.page]
        slot.error = state == "error" and "offline" or state == "permission" and "permission" or nil
        return
    end
    if state == "empty" then
        slots.quota.data, slots.route.data = {}, {}
        slots.usage.data, slots.today.data = api.usage({ calls = 0 }), api.usage({ calls = 0 })
        return
    end
    local cycleStart, cycleEnd = now - 5 * 86400000, now + 2 * 86400000
    slots.quota.data = api.quota({ data = {
        { provider = "codex", name = "ChatGPT", plan = "Pro", user = "demo@example.com",
            balance = "12,480.50 credits", resets = { count = 2, ["until"] = now + 432000000 },
            windows = { { name = "7 days", used = 59, resetsAt = cycleEnd } } },
        { provider = "example-plan", name = "OpenCode Go", windows = {
            { name = "5 hours", used = 0 }, { name = "7 days", used = 7, resetsAt = now + 172800000 },
            { name = "Month", used = 14, resetsAt = now + 864000000 },
        } },
    } })
    local points = {}
    for i, left in ipairs({ 99, 89, 76, 76, 64, 52, 48, 41 }) do
        points[i] = { at = cycleStart + (now - cycleStart) * (i - 1) / 7,
            left = left, start = cycleStart, resetsAt = cycleEnd }
    end
    slots.history.data = {
        [slots.quota.data[1].id] = { ["7 days"] = points },
    }
    local factor = ({ today = 1, ["7d"] = 7, ["30d"] = 24, all = 62 })[model.period]
    local usage = { calls = 284 * factor, input = 482000 * factor, output = 388000 * factor,
        cache_read = 6120000 * factor, cost = 8.21 * factor, errors = 3, retried = 1, unpriced = 4,
        series = {}, by = { provider = {
            { id = "session-unknown", calls = 187 * factor, input = 262000 * factor,
                cache_read = 5430000 * factor, cost = 5.82 * factor },
            { id = "example-plan", name = "OpenCode Go", calls = 97 * factor,
                input = 220000 * factor, cache_read = 690000 * factor, cost = 2.39 * factor },
        }, model = {
            { id = "gpt-5.5", calls = 187 * factor, cache_read = 5430000 * factor, cost = 5.82 * factor },
            { id = "example-model", calls = 97 * factor, cache_read = 690000 * factor, cost = 2.39 * factor },
        } } }
    for index, n in ipairs({ 6, 8, 5, 13, 12, 22, 17, 14, 29, 42, 31, 38, 22, 27 }) do
        usage.series[index] = { label = tostring(index), calls = n * factor, input = n * 2100 * factor,
            cache_read = n * 3500 * factor, cost = n * 0.015 * factor }
    end
    slots.usage.data = api.usage(usage)
    model.providerChoices = slots.usage.data.providers
    slots.today.data = api.usage({ calls = 12, input = 32000, output = 18000, cache_read = 102000 })
    slots.route.data = api.route({ routes = {
        { id = 3, agent = "OpenCode", provider = "OpenCode Go", model = "example-model", time = now },
        { id = 2, agent = "Codex", provider = "ChatGPT", model = "gpt-5.5",
            time = now - 125000, done = true, status = 200 },
        { id = 1, agent = "Codex", provider = "ChatGPT", model = "gpt-5.5",
            time = now - 285000, done = true, status = 429 },
    } })
    if state == "stale" then
        slots[model.page == "routing" and "route" or model.page].error = "offline"
    end
end

return M
