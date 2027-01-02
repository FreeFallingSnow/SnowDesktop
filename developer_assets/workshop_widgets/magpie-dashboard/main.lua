local api = module.require("modules/api.lua")
local usageCache = module.require("modules/usage_cache.lua")
local detail = module.require("modules/dashboard.lua")
local demo = module.require("modules/preview.lua")
local quotaCurve = module.require("modules/quota_curve.lua")
local heatmap = module.require("modules/heatmap.lua")
local bar = module.require("modules/bar.lua")
local summary = module.require("modules/summary.lua")
local readings = module.require("modules/readouts.lua")
local display = module.require("modules/display_settings.lua")
local panelOptions = { showHeader = false }

local requests = {
    quota = { path = "/v1/magpie/quotas/cards", read = api.quota, interval = 45 },
    history = { path = "/v1/magpie/quotas/history", read = api.history, interval = 300 },
    usage = { path = "/v1/magpie/usage/requests?limit=1", read = api.usage, interval = 75 },
    route = { path = "/v1/magpie/trace", read = api.route, interval = 4 },
    today = { path = "/v1/magpie/usage?period=today", read = api.usageTotals, interval = 60 },
    summary = { path = "/v1/magpie/usage/requests?limit=1&period=today", read = api.usage, interval = 60 },
    days = { read = api.dailyUsage, interval = 300 },
}
local pageSlots = { quota = { "quota", "history" }, usage = { "usage", "days" }, routing = { "route", "today" } }
local requestPriority = { usage = 0, quota = 1, route = 1, summary = 2, today = 2, history = 3, days = 4 }
local totalFields = { "input", "output", "cache", "tokens", "hit", "calls", "errors", "retried", "cost", "unpriced" }

local periods = { today = true, ["7d"] = true, ["30d"] = true, all = true }
local historyDays = { 45, 7, 2 }
local curveSlots = 16

local function port()
    return math.max(1, math.min(65535, math.floor(tonumber(storage.get("gatewayPort")) or 3425)))
end

local function cardTone()
    local tone = storage.get("cardTone")
    if tone == "light" or tone == "dark" then return tone end
    return "follow"
end

local function newSlots()
    return { quota = {}, history = {}, usage = {}, previousUsage = {}, route = {}, today = {}, summary = {}, days = {} }
end

local function cancelParse(id)
    schedule.cancel("parse." .. id)
    animation.cancelFrame("parse." .. id)
end

local function continueParse(id)
    local name = "parse." .. id
    -- Keep the timer as a fallback if frames are suppressed or lost on hide.
    schedule.after(name, 100, { whenHidden = "pause" })
    if id == "usage" or id == "previousUsage" or id == "summary" or id == "days" then
        animation.requestFrame(name)
    end
end

local function stop(model, id)
    local slot = model.slots[id]
    if slot.task then
        task.cancel(slot.task)
        slot.task = nil
    end
    if slot.parse then
        cancelParse(id)
        slot.parse = nil
    end
    slot.pendingKey, slot.pendingDepth, slot.pendingPeriod = nil, nil, nil
    if id == "days" then
        slot.phase, slot.staging, slot.next, slot.chunkEnd = nil, nil, nil, nil
    end
end

local function status(error, httpStatus)
    if error == "permissionDenied" or error == "permissionRevoked" then return "permission" end
    if httpStatus or error == "responseTooLarge" then return "unavailable" end
    return "offline"
end

local function isoDate(parts)
    return string.format("%04d-%02d-%02d", parts.year, parts.month, parts.day)
end

local function todayDate()
    return isoDate(time.parts(time.now()))
end

local function putDay(days, row)
    if type(row) ~= "table" or type(row.at) ~= "number" then return end
    local at = row.at
    if at ~= at or at == math.huge or at == -math.huge then return end
    days[isoDate(time.parts(at))] = {
        at = at, calls = tonumber(row.calls) or 0, tokens = tonumber(row.tokens) or 0,
        cost = tonumber(row.cost) or 0,
    }
end

local function mergeDays(days, rows)
    for _, row in ipairs(rows or {}) do putDay(days, row) end
end

local function orderedDays(days)
    local dates = {}
    for date in pairs(days) do dates[#dates + 1] = date end
    table.sort(dates)
    local series = {}
    for _, date in ipairs(dates) do series[#series + 1] = days[date] end
    return series
end

local function validDate(value)
    if type(value) ~= "string" or not value:match("^%d%d%d%d%-%d%d%-%d%d$") then return false end
    local ok, info = pcall(calendar.dateInfo, value)
    return ok and type(info) == "table"
end

local function cacheDays(model, series, coverageStart, coverageEnd)
    local rows = {}
    for _, row in ipairs(series or {}) do
        local at = type(row.at) == "number" and row.at or nil
        if at and at == at and at ~= math.huge and at ~= -math.huge then
            rows[#rows + 1] = string.format("%.0f,%.0f,%.0f,%.12g",
                at, tonumber(row.calls) or 0, tonumber(row.tokens) or 0, tonumber(row.cost) or 0)
        end
    end
    local cache = "2|" .. model.port .. "|" .. coverageStart .. "|" .. coverageEnd .. "|" ..
        table.concat(rows, ";")
    local ok = pcall(storage.set, "usageDaysCache", cache)
    if not ok then pcall(storage.remove, "usageDaysCache") end
end

local function loadDaysCache(model)
    local cache = storage.get("usageDaysCache")
    if type(cache) ~= "string" then return nil end
    local version, cachePort, rest = cache:match("^(%d+)|(%d+)|(.*)$")
    if not version or tonumber(cachePort) ~= model.port then return nil end
    local windowStart, today = heatmap.windowStart(time.now()), todayDate()
    local coverageStart, coverageEnd, rows
    if version == "1" then
        rows = rest
    elseif version == "2" then
        local startDate, endDate
        startDate, endDate, rows = rest:match("^([^|]*)|([^|]*)|(.*)$")
        if not validDate(startDate) or not validDate(endDate)
            or startDate > windowStart or endDate < windowStart or endDate > today then
            return nil
        end
        coverageStart, coverageEnd = startDate, endDate
    else
        return nil
    end
    if rows ~= "" and (rows:sub(1, 1) == ";" or rows:sub(-1) == ";"
        or rows:find(";;", 1, true)) then return nil end
    local days = {}
    for line in rows:gmatch("[^;]+") do
        local at, calls, tokens, cost = line:match("^(%d+),([^,]+),([^,]+),([^,]+)$")
        at, calls, tokens, cost = tonumber(at), tonumber(calls), tonumber(tokens), tonumber(cost)
        if not at or not calls or not tokens or not cost
            or at ~= at or calls ~= calls or tokens ~= tokens or cost ~= cost then
            return nil
        end
        local date = isoDate(time.parts(at))
        if date >= windowStart and date <= today then
            putDay(days, { at = at, calls = calls, tokens = tokens, cost = cost })
        end
    end
    local series = orderedDays(days)
    if version == "1" then
        if #series == 0 or isoDate(time.parts(series[1].at)) ~= windowStart then return nil end
        return { series = series }
    end
    return { series = series }, coverageStart, coverageEnd
end

local function ledgerKey(cachePort, period, provider)
    return "ledger|" .. cachePort .. "|" .. period .. "|" .. todayDate() .. "|" ..
        (provider and provider ~= "" and provider or "*")
end

local function ledgerSlotKey(model, id)
    if id == "summary" then return ledgerKey(model.port, "today", "") end
    if id == "usage" then return ledgerKey(model.port, model.period, model.provider) end
end

local function historyKey(model, depth)
    return "history|" .. model.port .. "|" .. depth
end

local function daysKey(model)
    return "days|" .. model.port .. "|" .. heatmap.windowStart(time.now()) .. "|" .. todayDate()
end

local function recordFailure(model, key, error)
    if not key then return end
    local count = 0
    for _ in pairs(model.failures) do count = count + 1 end
    if count >= 32 and not model.failures[key] then
        local oldestKey, oldestAt
        for candidate, failure in pairs(model.failures) do
            if not oldestAt or failure.at < oldestAt then
                oldestKey, oldestAt = candidate, failure.at
            end
        end
        if oldestKey then model.failures[oldestKey] = nil end
    end
    model.failures[key] = { at = time.monotonic(), error = error }
    -- The overview and the unfiltered Today tab may share one request.
    if key == ledgerSlotKey(model, "usage") then model.slots.usage.error = error end
    if key == ledgerSlotKey(model, "summary") then model.slots.summary.error = error end
end

local function clearFailure(model, key)
    if key then model.failures[key] = nil end
end

local function storeLedger(model, key, entry)
    local count = 0
    for _ in pairs(model.ledgerCache) do count = count + 1 end
    if count >= 16 and not model.ledgerCache[key] then
        local oldestKey, oldestAt
        for candidate, cached in pairs(model.ledgerCache) do
            if not oldestAt or cached.updatedAt < oldestAt then
                oldestKey, oldestAt = candidate, cached.updatedAt
            end
        end
        if oldestKey then model.ledgerCache[oldestKey] = nil end
    end
    model.ledgerCache[key] = entry
end

local function restoreUsage(model)
    local key = ledgerSlotKey(model, "usage")
    local entry = model.ledgerCache[key]
    if not entry and model.provider == "" then
        local ok, saved = pcall(usageCache.load, model.period, key)
        if ok and saved then
            entry = saved
            storeLedger(model, key, entry)
        end
    end
    local slot = model.slots.usage
    slot.data, slot.updatedAt = entry and entry.data, entry and entry.updatedAt
    local failure = model.failures[key]
    slot.key, slot.error, slot.attempt = key, failure and failure.error, nil
    local catalogKey = ledgerKey(model.port, model.period, "")
    if entry and entry.providers then model.providerCatalog[catalogKey] = entry.providers end
    model.providerChoices = model.providerCatalog[catalogKey] or {}
end

local function snapshotTotals(data)
    local snapshot = {}
    for _, key in ipairs(totalFields) do
        local value = data and data[key]
        if type(value) == "number" and value == value
            and value ~= math.huge and value ~= -math.huge then
            snapshot[key] = value
        end
    end
    return snapshot
end

local function cacheTotals(model, key, data)
    local snapshot = snapshotTotals(data)
    if next(snapshot) then
        local ok = pcall(storage.set, key, {
            version = 2, port = model.port, day = todayDate(), data = snapshot,
        })
        if not ok then pcall(storage.remove, key) end
    end
end

local function loadTotalsCache(model, key)
    local cache = storage.get(key)
    if type(cache) ~= "table" or cache.version ~= 2 or cache.port ~= model.port
        or cache.day ~= todayDate()
        or type(cache.data) ~= "table" then return nil end
    local snapshot = snapshotTotals(cache.data)
    return next(snapshot) and snapshot or nil
end

local function encodeText(value)
    if type(value) ~= "string" or value == "" then return "" end
    return (value:gsub(".", function(char)
        return string.format("%02x", string.byte(char))
    end))
end

local function decodeText(value)
    if value == "" then return true, nil end
    if #value % 2 ~= 0 then return false end
    local chars = {}
    for pair in value:gmatch("..") do
        local byte = tonumber(pair, 16)
        if not byte then return false end
        chars[#chars + 1] = string.char(byte)
    end
    return true, table.concat(chars)
end

local function encodeNumber(value)
    if type(value) ~= "number" or value ~= value
        or value == math.huge or value == -math.huge then return "" end
    return string.format("%.17g", value)
end

local function decodeNumber(value)
    if value == "" then return true, nil end
    local parsed = tonumber(value)
    if not parsed or parsed ~= parsed or parsed == math.huge or parsed == -math.huge then
        return false
    end
    return true, parsed
end

local function decodeBoolean(value)
    if value == "1" then return true, true end
    if value == "0" then return true, false end
    return false
end

local function encodeQuotaCards(model, data)
    local cards = {}
    for _, account in ipairs(data) do
        local windows = {}
        for _, window in ipairs(account.windows or {}) do
            windows[#windows + 1] = table.concat({
                encodeText(window.label), encodeNumber(window.left), encodeNumber(window.reset),
                encodeNumber(window.start), encodeText(window.family), encodeText(window.pool),
                window.unlimited == true and "1" or "0", encodeText(window.historyLabel),
                window.chartable == true and "1" or "0",
            }, "~")
        end
        cards[#cards + 1] = table.concat({
            encodeText(account.id), encodeText(account.historyId), encodeText(account.name),
            encodeText(account.plan), encodeText(account.balance),
            encodeNumber(account.resetCount), encodeNumber(account.resetExpiry),
            table.concat(windows, "!"),
        }, "|")
    end
    return "2|" .. model.port .. "|" .. table.concat(cards, ";")
end

local function decodeQuotaWindow(value)
    local labelHex, leftValue, resetValue, startValue, familyHex, poolHex, unlimitedValue,
        historyHex, chartableValue = value:match(
            "^([^~]*)~([^~]*)~([^~]*)~([^~]*)~([^~]*)~([^~]*)~([^~]*)~([^~]*)~([^~]*)$")
    if not chartableValue then return nil end
    local labelOk, label = decodeText(labelHex)
    local leftOk, left = decodeNumber(leftValue)
    local resetOk, reset = decodeNumber(resetValue)
    local startOk, start = decodeNumber(startValue)
    local familyOk, family = decodeText(familyHex)
    local poolOk, pool = decodeText(poolHex)
    local unlimitedOk, unlimited = decodeBoolean(unlimitedValue)
    local historyOk, historyLabel = decodeText(historyHex)
    local chartableOk, chartable = decodeBoolean(chartableValue)
    if not (labelOk and leftOk and resetOk and startOk and familyOk and poolOk
        and unlimitedOk and historyOk and chartableOk and label and historyLabel) then
        return nil
    end
    return {
        label = label, left = left, reset = reset, start = start, family = family, pool = pool,
        unlimited = unlimited, historyLabel = historyLabel, chartable = chartable,
    }
end

local function decodeQuotaCards(model, cache)
    local version, cachePort, rows = cache:match("^(%d+)|(%d+)|(.*)$")
    if version ~= "2" or tonumber(cachePort) ~= model.port then return nil end
    if rows ~= "" and (rows:sub(1, 1) == ";" or rows:sub(-1) == ";"
        or rows:find(";;", 1, true)) then return nil end
    local cards = {}
    if rows == "" then return cards end
    for cardValue in rows:gmatch("[^;]+") do
        local idHex, historyHex, nameHex, planHex, balanceHex, resetCountValue, resetExpiryValue,
            windowRows = cardValue:match(
                "^([^|]*)|([^|]*)|([^|]*)|([^|]*)|([^|]*)|([^|]*)|([^|]*)|([^|]*)$")
        if not windowRows then return nil end
        local idOk, id = decodeText(idHex)
        local historyOk, historyId = decodeText(historyHex)
        local nameOk, name = decodeText(nameHex)
        local planOk, plan = decodeText(planHex)
        local balanceOk, balance = decodeText(balanceHex)
        local countOk, resetCount = decodeNumber(resetCountValue)
        local expiryOk, resetExpiry = decodeNumber(resetExpiryValue)
        if not (idOk and historyOk and nameOk and planOk and balanceOk
            and countOk and expiryOk and id and name) then return nil end
        local windows = {}
        if windowRows ~= "" then
            for windowValue in windowRows:gmatch("[^!]+") do
                local window = decodeQuotaWindow(windowValue)
                if not window then return nil end
                windows[#windows + 1] = window
            end
        end
        cards[#cards + 1] = {
            id = id, historyId = historyId or id, name = name, plan = plan, balance = balance,
            resetCount = resetCount, resetExpiry = resetExpiry, windows = windows,
        }
    end
    return cards
end

local function cacheQuota(model, data)
    if type(data) ~= "table" then return end
    local encodedOk, encoded = pcall(encodeQuotaCards, model, data)
    if not encodedOk then
        pcall(storage.remove, "quotaCardsCache")
        return
    end
    local written = pcall(storage.set, "quotaCardsCache", encoded)
    if not written then pcall(storage.remove, "quotaCardsCache") end
end

local function loadQuotaCache(model)
    local cache = storage.get("quotaCardsCache")
    if type(cache) ~= "string" then return nil end
    local decodedOk, cards = pcall(decodeQuotaCards, model, cache)
    if not decodedOk then return nil end
    return cards
end

local function beginDays(model, slot)
    local today = todayDate()
    local windowStart = heatmap.windowStart(time.now())
    local full = slot.rebuildRequested or not slot.coverageStart or not slot.coverageEnd
        or slot.coverageStart > windowStart or slot.coverageEnd < windowStart
        or slot.coverageEnd > today
    if full then
        slot.rebuildRequested = true
        slot.phase = "chunk"
        slot.staging = {}
        slot.next = windowStart
        slot.coverageStart, slot.coverageEnd = windowStart, nil
    else
        local firstDate = slot.coverageEnd
        if firstDate >= today then firstDate = calendar.addDays(today, -1) end
        if firstDate < windowStart then firstDate = windowStart end
        slot.phase = "tail"
        slot.staging = {}
        slot.next = firstDate
    end
    slot.chunkEnd = nil
end

local function requestDays(model, slot, requestKey)
    local last = calendar.addDays(slot.next, 59)
    local today = todayDate()
    if last > today then last = today end
    local first = slot.next
    if first == last then first = calendar.addDays(last, -1) end
    slot.chunkEnd = last
    local path = "/v1/magpie/usage/requests?period=" .. first .. ".." .. last .. "&limit=1"
    local taskId, error = task.start("network.request", {
        url = "http://127.0.0.1:" .. model.port .. path,
        method = "GET", timeoutMs = 20000, maxBytes = api.responseLimit,
    })
    slot.attempt = time.monotonic()
    if taskId then
        slot.task, slot.pendingKey = taskId, requestKey
    else
        slot.task, slot.phase, slot.staging, slot.next, slot.chunkEnd = nil, nil, nil, nil, nil
        slot.error = status(error)
        slot.updatedAt = nil
        recordFailure(model, requestKey, slot.error)
    end
    return taskId
end

local function armBar(model)
    if model.preview then return end
    local seconds = #model.barItems > 1 and model.barSeconds or nil
    if model.barTimer == seconds then return end
    model.barTimer = seconds
    if seconds then
        schedule.every("bar.cycle", seconds * 1000, { whenHidden = "pause" })
    else
        schedule.cancel("bar.cycle")
    end
end

local function detailNeedsCurves(model)
    return model.detailOpen and (model.popupKind == "account" or model.page == "quota")
end

local function refreshSoon(model)
    if model.preview or model.visible == false or #model.needs == 0 then return end
    schedule.after("refresh.now", 1, { whenHidden = "pause" })
end

local function refresh(model, force)
    if model.preview or model.visible == false then return end
    local allowed = widget.hasPermission("network.internet")
    if not allowed then stop(model, "previousUsage") end
    local now = time.monotonic()
    local dirty = false
    local pending = 0
    for _, slot in pairs(model.slots) do
        if slot.task then pending = pending + 1 end
    end
    for _, id in ipairs(model.needs) do
        local slot, spec = model.slots[id], requests[id]
        if not allowed then
            stop(model, id)
            if slot.error ~= "permission" then
                model.slots[id] = { error = "permission" }
                if id == "quota" then
                    bar.rebuild(model)
                    armBar(model)
                end
                dirty = true
            end
        elseif pending < 2 and not slot.task and not slot.parse then
            local continuing = id == "days" and slot.phase ~= nil
            local desiredDepth
            if id == "history" then
                desiredDepth = detailNeedsCurves(model) and historyDays[slot.historyDepth or 1] or 1
            end
            local targetKey
            if id == "usage" or id == "summary" then
                targetKey = ledgerSlotKey(model, id)
            elseif id == "today" then
                targetKey = ledgerKey(model.port, "gateway-today", "")
            end
            local keyMismatch = targetKey ~= nil and slot.key ~= targetKey
            local depthInsufficient = id == "history" and (not slot.depth or slot.depth < desiredDepth)
            local rebuild = id == "days" and slot.rebuildRequested
            local requestKey
            if id == "history" then requestKey = historyKey(model, desiredDepth)
            elseif id == "days" then requestKey = daysKey(model)
            else requestKey = targetKey or id end
            local duplicate = false
            if targetKey then
                local other = model.slots[id == "summary" and "usage" or "summary"]
                duplicate = other.pendingKey == targetKey or model.slots.previousUsage.pendingKey == targetKey
            end
            local intervalMs = spec.interval * 1000
            local failure = model.failures[requestKey]
            local stale = force or keyMismatch or depthInsufficient or rebuild or continuing
                or not slot.data or not slot.updatedAt or now - slot.updatedAt >= intervalMs
            local ready = force or not failure
                or now - failure.at >= math.min(intervalMs, 10000)
            if stale and ready and not duplicate then
                if id == "days" then
                    if not slot.phase then beginDays(model, slot) end
                    local taskId = requestDays(model, slot, requestKey)
                    if taskId then pending = pending + 1 end
                    dirty = dirty or not slot.data or not taskId
                else
                    local path, timeout = spec.path, 5000
                    if id == "quota" then
                        if slot.useKept then path = "/v1/magpie/quotas?kept=1" end
                    elseif id == "history" then
                        path = "/v1/magpie/quotas/history?days=" .. desiredDepth
                    elseif id == "usage" then
                        path = "/v1/magpie/usage/requests?limit=1&period=" .. model.period
                        if model.provider ~= "" then
                            path = path .. "&provider=" .. api.encoded(model.provider)
                        end
                        timeout = 20000
                    elseif id == "summary" then
                        timeout = 20000
                    end
                    local taskId, error = task.start("network.request", {
                        url = "http://127.0.0.1:" .. model.port .. path,
                        method = "GET", timeoutMs = timeout, maxBytes = api.responseLimit,
                    })
                    slot.task, slot.attempt = taskId, now
                    if taskId then
                        slot.pendingKey, slot.pendingDepth = requestKey, desiredDepth
                        if id == "summary" then slot.pendingPeriod = "today"
                        elseif id == "usage" and model.provider == "" then slot.pendingPeriod = model.period end
                        pending = pending + 1
                    else
                        slot.error = status(error)
                        recordFailure(model, requestKey, slot.error)
                    end
                    dirty = dirty or not slot.data or not taskId
                end
            end
        end
    end
    if dirty then widget.invalidate() end
end

local function arm(model)
    if model.preview then return end
    local needs, present = {}, {}
    local function add(id)
        if not present[id] then
            needs[#needs + 1], present[id] = id, true
        end
    end
    if model.popupKind == "order" then add("quota") end
    if model.detailOpen then
        local page = model.popupKind == "account" and "quota" or model.page
        for _, id in ipairs(pageSlots[page]) do add(id) end
    end
    if model.overviewMode == "quota" then
        add("quota")
        add("history")
    else
        for _, id in ipairs(readings.groups[model.overviewMode]) do add(readings.sources[id]) end
    end
    if model.overviewMode == "usage" then add("days") end
    add("quota")
    local order = {}
    for index, id in ipairs(needs) do order[id] = index end
    table.sort(needs, function(a, b)
        local left, right = requestPriority[a] or 9, requestPriority[b] or 9
        return left == right and order[a] < order[b] or left < right
    end)
    model.needs = needs
    present.previousUsage = present.usage
    for id, slot in pairs(model.slots) do
        if not present[id] and (slot.task or slot.parse) then
            stop(model, id)
            slot.attempt = nil
        end
    end
    if not detailNeedsCurves(model) then schedule.cancel("quota.curve") end
    local interval = present.route and 4000 or 10000
    if #needs > 0 then schedule.every("refresh", interval, { whenHidden = "pause" })
    else schedule.cancel("refresh") end
    refreshSoon(model)
end

local function updateNextCurve(model)
    local queue, history = model.curveQueue, model.slots.history.data
    if not detailNeedsCurves(model) or not queue or not history then return end
    local accountIndex, windowIndex = model.curveAccountIndex or 1, model.curveWindowIndex or 1
    local account = queue[accountIndex]
    while account and windowIndex > #account.windows do
        accountIndex, windowIndex = accountIndex + 1, 1
        account = queue[accountIndex]
    end
    model.curveAccountIndex, model.curveWindowIndex = accountIndex, windowIndex
    if not account then return end
    local window = account.windows[windowIndex]
    local windows = history[account.historyId or account.id]
    local records = windows and windows[window.historyLabel]
    local curve
    if window.chartable and not window.unlimited and window.left ~= nil and records then
        curve = quotaCurve.prepare(window, records, time.now(), api.quotaPoint)
    end
    local curves = model.curves[account.id]
    if type(curves) ~= "table" then
        curves = {}
        model.curves[account.id] = curves
    end
    if curve then
        local existing = curves[windowIndex]
        local slot = existing and existing.slot
        if not slot then
            local used = {}
            for _, entries in pairs(model.curves) do
                if type(entries) == "table" then
                    for _, entry in pairs(entries) do
                        if entry.slot then used[entry.slot] = true end
                    end
                end
            end
            for candidate = 1, curveSlots do
                if not used[candidate] then slot = candidate break end
            end
        end
        local image
        if slot then
            local bytes = quotaCurve.rgba(curve)
            image = model.curveImages[slot]
            if image then
                if not pcall(resource.updateImage, image, bytes) then
                    image = nil
                    model.curveImages[slot] = nil
                end
            end
            if not image then
                local created, handle = pcall(resource.createImage, quotaCurve.width, quotaCurve.height, bytes)
                if created then
                    image = handle
                    model.curveImages[slot] = image
                end
            end
        end
        if image then
            curve.image, curve.window, curve.slot = image, window, slot
        else
            curve = nil
        end
    end
    curves[windowIndex] = curve
    windowIndex = windowIndex + 1
    if windowIndex > #account.windows then
        accountIndex, windowIndex = accountIndex + 1, 1
    end
    model.curveAccountIndex, model.curveWindowIndex = accountIndex, windowIndex
    if not model.preview then
        widget.invalidate()
        if queue[accountIndex] then schedule.after("quota.curve", 120, { whenHidden = "pause" }) end
    end
end

local function requestCurves(model)
    if not detailNeedsCurves(model) or not model.slots.history.data or not model.slots.quota.data then return end
    model.curveQueue = {}
    if model.popupKind == "account" or model.expandedQuota then
        local account = readings.selectedAccount(model, model.expandedQuota or model.accountKey)
        if account then model.curveQueue[1] = account end
    else
        local accounts = readings.accounts(model)
        if not readings.compactQuotas(accounts) then model.curveQueue = accounts end
    end
    local wanted = {}
    for _, account in ipairs(model.curveQueue) do
        wanted[account.id] = true
        local curves = model.curves[account.id]
        if type(curves) == "table" then
            for index, curve in pairs(curves) do
                local window = account.windows[index]
                if not window or window.historyLabel ~= curve.window.historyLabel
                    or window.family ~= curve.window.family or not window.chartable
                    or window.unlimited or window.left == nil then
                    curves[index] = nil
                end
            end
        end
    end
    for id in pairs(model.curves) do
        if not wanted[id] then model.curves[id] = nil end
    end
    model.curveAccountIndex, model.curveWindowIndex = 1, 1
    if model.preview then
        while model.curveQueue[model.curveAccountIndex] do updateNextCurve(model) end
    else
        schedule.after("quota.curve", 100, { whenHidden = "pause" })
    end
end

local function setup(context)
    local initialPage = context.preview and storage.get("previewPage") or "quota"
    local model = {
        preview = context.preview, page = pageSlots[initialPage] and initialPage or "quota",
        port = port(), cardTone = cardTone(), period = "today", provider = "", metric = "tokens",
        group = "providers", slots = newSlots(), providerChoices = {}, needs = {},
        curves = {}, curveImages = {}, barIndex = 1, curveAccountIndex = 1, curveWindowIndex = 1,
        ledgerCache = {}, failures = {}, providerCatalog = {}, visible = context.visible == true,
    }
    display.read(model)
    if not model.preview then
        local cacheOk, cached, coverageStart, coverageEnd = pcall(loadDaysCache, model)
        if cacheOk and cached then
            model.slots.days.data = cached
            model.slots.days.coverageStart, model.slots.days.coverageEnd = coverageStart, coverageEnd
        end
        cached = loadQuotaCache(model)
        if cached then model.slots.quota.data = cached end
        restoreUsage(model)
        local usage, summarySlot = model.slots.usage, model.slots.summary
        if usage.data then
            summarySlot.data, summarySlot.key, summarySlot.updatedAt = usage.data, usage.key, usage.updatedAt
        else
            summarySlot.data = loadTotalsCache(model, "summaryUsageCache")
        end
        cached = loadTotalsCache(model, "todayUsageCache")
        if cached then model.slots.today.data = cached end
    end
    if model.preview then
        demo.populate(model, storage.get("previewState"), api)
        if storage.get("previewPage") then
            model.detailOpen = true
            requestCurves(model)
        end
        if storage.get("previewOrder") == "true" then
            model.detailsOrderOpen = true
            model.detailOpen = true
        end
    end
    local function updateHeatmap()
        local days = model.slots.days and model.slots.days.data
        model.heatmapGrid = heatmap.build(days and days.series or {}, model.metric, time.now())
    end
    model.updateHeatmap = updateHeatmap
    updateHeatmap()
    model.barOptionsOpen = model.preview and storage.get("previewBarOptions") == "true"
    bar.rebuild(model)
    arm(model)
    armBar(model)
    return model
end

local function switchPage(model, page)
    if not pageSlots[page] or model.page == page then return end
    model.page, model.providerOpen = page, false
    arm(model)
    requestCurves(model)
    widget.invalidate()
end

local function setAccountOrder(model, selected, offset)
    local accounts = readings.accounts(model)
    local index
    for position, account in ipairs(accounts) do
        if readings.orderKey(account.id) == selected then
            index = position
            break
        end
    end
    local target = index and index + offset
    if not target or not accounts[index] or not accounts[target] then return end
    local order, seen = {}, {}
    for position, account in ipairs(accounts) do
        local key = readings.orderKey(account.id)
        order[position], seen[key] = key, true
    end
    order[index], order[target] = order[target], order[index]
    for _, key in ipairs(model.accountOrder) do
        if not seen[key] and #order < 72 then order[#order + 1] = key end
    end
    storage.set("accountOrder", order)
    model.accountOrder = order
    bar.rebuild(model)
    widget.invalidate()
end

local function dockPanelOptions()
    return { title = l10n.tr("lua_widget.magpie_dashboard.name"),
        width = 456, height = 510, showHeader = panelOptions.showHeader }
end

local function popoverOptions(kind, key)
    local width, height = 456, 510
    if kind == "account" then width, height = 416, 400
    elseif kind == "order" then width, height = 315, 295 end
    return { anchorKey = key, width = width, height = height, placement = "auto" }
end

local function openPopover(model, kind, key, accountKey)
    if type(key) ~= "string" then return end
    if model.activePopoverKey == key then return end
    local pending = model.nextPopover
    if not widget.openSurface("popover", kind or "details", { key = key, accountKey = accountKey }) then
        model.nextPopover = pending
    end
end

local function changeUsage(model)
    if model.preview then
        demo.populate(model, "ready", api)
        bar.rebuild(model)
    else
        -- Keep at most one previous range in flight. A quick switch back
        -- resumes the same request or decoder, including provider filters.
        local slots, key = model.slots, ledgerSlotKey(model, "usage")
        local current, previous = slots.usage, slots.previousUsage
        if current.pendingKey or previous.pendingKey == key then
            if previous.pendingKey ~= key then stop(model, "previousUsage") end
            if current.parse then cancelParse("usage") end
            if previous.parse then cancelParse("previousUsage") end
            slots.usage, slots.previousUsage = previous, current
            if current.parse then continueParse("previousUsage") end
            if previous.parse then continueParse("usage") end
        end
        restoreUsage(model)
        refresh(model, false)
    end
    widget.invalidate()
end

local function action(context, model, event)
    local id, value = event.id, event.value
    if id == "page" then
        switchPage(model, value)
    elseif id == "quota.expand" or id == "quota.back" then
        model.expandedQuota = id == "quota.expand" and value or nil
        requestCurves(model)
        widget.invalidate()
    elseif id == "summary.prev" or id == "summary.next" then
        local _, first, last, total = readings.accountPage(model, model.overviewAccountPage or 1, 12)
        local page = math.floor((first - 1) / 12) + 1
        if id == "summary.prev" and first > 1 then model.overviewAccountPage = page - 1
        elseif id == "summary.next" and last < total then model.overviewAccountPage = page + 1 end
        widget.invalidate()
    elseif id == "summary.mode.open" then
        model.overviewOpen = event.expanded == true
        widget.invalidate()
    elseif id == "summary.mode" then
        local mode = event.selection
        model.overviewOpen = false
        if readings.groups[mode] and model.overviewMode ~= mode then
            storage.set("overviewMode", mode)
            model.overviewMode = mode
            arm(model)
        end
        widget.invalidate()
    elseif id == "summary.account" then
        openPopover(model, "account", event.targetKey, value)
    elseif id == "summary.order" then
        model.detailsOrderOpen = false
        openPopover(model, "order", "summary.order")
    elseif id == "details.order" then
        model.detailsOrderOpen = true
        widget.invalidate()
    elseif id == "order.back" then
        model.detailsOrderOpen = false
        widget.invalidate()
    elseif id == "order.up" or id == "order.down" then
        setAccountOrder(model, value, id == "order.up" and -1 or 1)
    elseif id == "order.reset" then
        storage.remove("accountOrder")
        model.accountOrder = {}
        bar.rebuild(model)
        widget.invalidate()
    elseif id == "details" then
        openPopover(model, nil, "details")
    elseif id == "details.dock" then
        local pending = model.nextPopover
        if not widget.openSurface(context.orientation == "vertical" and "dock-panel-vertical" or "dock-panel") then
            model.nextPopover = pending
        end
    elseif id == "bar.options" then
        if model.barUsesNativeSettings then widget.openSettings()
        else
            model.barOptionsOpen = not model.barOptionsOpen
            widget.invalidate()
        end
    elseif id == "bar.account" and bar.check(model, value, event.checked) then
        armBar(model)
        widget.invalidate()
    elseif id == "bar.hideName" and model.barSelectionCount == 1 then
        model.barHideName = event.checked == true
        storage.set("barHideName", model.barHideName and "1" or "0")
        widget.invalidate()
    elseif id == "details.close" then
        if context.surface == "popover" then widget.closePopover()
        else widget.closePanel() end
    elseif id == "refresh" then
        local slot = model.slots.days
        stop(model, "days")
        slot.phase, slot.staging, slot.next, slot.chunkEnd = nil, nil, nil, nil
        slot.rebuildRequested = true
        clearFailure(model, daysKey(model))
        refresh(model, true)
    elseif id == "period" and periods[value] and model.period ~= value then
        model.period = value
        changeUsage(model)
    elseif id == "provider.open" then
        model.providerOpen = event.expanded == true
        widget.invalidate()
    elseif id == "provider" then
        local selection = event.selection
        if selection == "@all" then selection = "" end
        model.providerOpen = false
        if type(selection) == "string" and selection ~= model.provider then
            model.provider = selection
            changeUsage(model)
        else
            widget.invalidate()
        end
    elseif id == "metric" and (value == "tokens" or value == "cost" or value == "calls") then
        model.metric = value
        if model.updateHeatmap then model.updateHeatmap() end
        widget.invalidate()
    elseif id == "group" and (value == "providers" or value == "models") then
        model.group = value
        widget.invalidate()
    end
end

local function publish(model, id, data, error)
    local slot = model.slots[id]
    if id == "days" then
        if not data then
            slot.phase, slot.staging, slot.next, slot.chunkEnd = nil, nil, nil, nil
            slot.error = error
            slot.updatedAt = nil
            recordFailure(model, slot.pendingKey, error)
        else
            local today = todayDate()
            local windowStart = heatmap.windowStart(time.now())
            mergeDays(slot.staging, data.series)
            if slot.chunkEnd == today then
                local merged = {}
                if slot.phase == "tail" then
                    for _, row in ipairs(slot.data and slot.data.series or {}) do
                        local date = isoDate(time.parts(row.at))
                        if date >= windowStart and date <= today then putDay(merged, row) end
                    end
                end
                for _, row in pairs(slot.staging) do putDay(merged, row) end
                local series = orderedDays(merged)
                slot.data, slot.error = { series = series }, nil
                slot.updatedAt = time.monotonic()
                local coverageStart = slot.coverageStart or windowStart
                if coverageStart < windowStart then coverageStart = windowStart end
                slot.coverageStart, slot.coverageEnd = coverageStart, today
                slot.rebuildRequested = nil
                clearFailure(model, slot.pendingKey)
                cacheDays(model, series, coverageStart, today)
                if model.updateHeatmap then model.updateHeatmap() end
                slot.phase, slot.staging, slot.next, slot.chunkEnd = nil, nil, nil, nil
            else
                slot.next = calendar.addDays(slot.chunkEnd, 1)
                schedule.after("refresh.now", 1, { whenHidden = "pause" })
            end
        end
        slot.pendingKey = nil
        widget.invalidate()
        return
    end
    local requestKey = slot.pendingKey
    if data then
        local updatedAt = time.monotonic()
        if id == "usage" or id == "summary" or id == "previousUsage" then
            local key = requestKey or ledgerSlotKey(model, id)
            local catalogKey = slot.pendingPeriod and key
            if catalogKey then
                model.providerCatalog[catalogKey] = data.providers or {}
                if key == ledgerKey(model.port, slot.pendingPeriod, "") then
                    pcall(usageCache.save, slot.pendingPeriod, key, snapshotTotals(data), data)
                end
            end
            storeLedger(model, key, {
                data = data, updatedAt = updatedAt,
                providers = catalogKey and data.providers or nil,
            })
            for _, targetId in ipairs({ "summary", "usage" }) do
                local target = model.slots[targetId]
                if target and ledgerSlotKey(model, targetId) == key then
                    target.data, target.updatedAt, target.error = data, updatedAt, nil
                    target.key = key
                end
            end
            model.providerChoices = model.providerCatalog[
                ledgerKey(model.port, model.period, "")] or {}
            if key == ledgerKey(model.port, "today", "") then
                cacheTotals(model, "summaryUsageCache", data)
            end
        else
            if id == "today" and requestKey and requestKey ~=
                ledgerKey(model.port, "gateway-today", "") then
                clearFailure(model, requestKey)
                slot.pendingKey, slot.pendingDepth = nil, nil
                schedule.after("refresh.now", 1, { whenHidden = "pause" })
                widget.invalidate()
                return
            end
            slot.data, slot.error, slot.updatedAt = data, nil, updatedAt
            if id == "today" then
                slot.key = ledgerKey(model.port, "gateway-today", "")
            end
        end
        if id == "history" then slot.depth = slot.pendingDepth end
        if id == "quota" then
            cacheQuota(model, data)
            bar.rebuild(model)
            armBar(model)
        elseif id == "today" then
            cacheTotals(model, "todayUsageCache", data)
        end
        if id == "quota" or id == "history" then requestCurves(model) end
        clearFailure(model, requestKey)
    else
        slot.error = error
        recordFailure(model, requestKey, error)
    end
    slot.pendingKey, slot.pendingDepth, slot.pendingPeriod = nil, nil, nil
    widget.invalidate()
end

local function parseResponse(model, id)
    local slot = model.slots[id]
    if not slot or not slot.parse then return end
    local finished, data = slot.parse()
    if finished then
        slot.parse = nil
        publish(model, id, data, "unavailable")
    else
        continueParse(id)
    end
end

local function complete(model, event)
    for id, slot in pairs(model.slots) do
        if slot.task and slot.task == event.taskId then
            slot.task = nil
            local httpStatus = event.status
            if id == "quota" and not slot.useKept and (httpStatus == 404 or httpStatus == 405) then
                slot.useKept = true
                slot.attempt, slot.updatedAt = nil, nil
                refreshSoon(model)
                return
            end
            if id == "history" and event.error == "responseTooLarge"
                and detailNeedsCurves(model)
                and (slot.historyDepth or 1) < #historyDays then
                slot.historyDepth = (slot.historyDepth or 1) + 1
                slot.attempt, slot.depth = nil, nil
                refreshSoon(model)
                return
            end
            if event.ok and event.value then
                local spec = requests[id == "previousUsage" and "usage" or id]
                slot.parse = api.readResponse(event.value.body, spec.read)
                if slot.parse then parseResponse(model, id)
                else publish(model, id, nil, "unavailable") end
            else
                publish(model, id, nil, status(event.error, httpStatus))
            end
            return
        end
    end
end

local function event(context, model, value)
    if value.kind == "action" then
        action(context, model, value)
    elseif value.kind == "panel" or value.kind == "popover" then
        if value.action == "opened" then
            local selected = value.kind == "popover" and model.nextPopover
            model.nextPopover = nil
            model.activePopoverKey = selected and selected.key or nil
            model.popupKind = selected and selected.kind or nil
            model.accountKey = selected and selected.accountKey or nil
            model.detailOpen = model.popupKind ~= "order"
            schedule.after("panel.sync", 100, { whenHidden = "pause" })
        elseif value.action == "closed" then
            model.detailOpen, model.popupKind, model.accountKey, model.activePopoverKey = false, nil, nil, nil
            model.expandedQuota = nil
            model.detailsOrderOpen = false
            model.providerOpen, model.barOptionsOpen = false, false
            schedule.after("panel.sync", 100, { whenHidden = "pause" })
        end
    elseif value.kind == "task.complete" then
        complete(model, value)
        refreshSoon(model)
    elseif value.kind == "frame" or value.kind == "schedule" then
        if value.id == "refresh" or value.id == "refresh.now" then
            refresh(model, false)
        elseif value.id == "quota.curve" then
            updateNextCurve(model)
        elseif value.id == "panel.sync" then
            arm(model)
            requestCurves(model)
        elseif value.id == "bar.cycle" then
            if bar.advance(model) then widget.invalidate() end
        else
            local id = value.id:match("^parse%.(.+)$")
            if id and model.slots[id] and model.slots[id].parse then
                cancelParse(id)
                parseResponse(model, id)
            end
        end
    elseif value.kind == "settings.changed" then
        local gatewayPort = port()
        if model.port ~= gatewayPort then
            for id in pairs(model.slots) do stop(model, id) end
            model.slots, model.port = newSlots(), gatewayPort
            model.ledgerCache, model.failures, model.providerCatalog = {}, {}, {}
            model.provider, model.providerChoices, model.curves = "", {}, {}
            model.curveQueue = nil
            model.curveAccountIndex, model.curveWindowIndex = 1, 1
            model.providerOpen = false
            schedule.cancel("quota.curve")
            schedule.cancel("refresh.now")
            if model.updateHeatmap then model.updateHeatmap() end
        end
        display.read(model)
        model.cardTone = cardTone()
        bar.rebuild(model)
        arm(model)
        armBar(model)
        widget.invalidate()
    elseif value.kind == "visibility" then
        model.visible = value.visible
        if value.visible then
            schedule.cancel("refresh.now")
            refreshSoon(model)
            widget.invalidate()
        end
    elseif value.kind == "environment" then
        refreshSoon(model)
        widget.invalidate()
    end
end

local function popup(context, model)
    -- The host captures the opening frame before sending the opened event.
    -- An active popover still needs its own content for the closing frame.
    local opening = not model.activePopoverKey and model.nextPopover
    local kind = opening and opening.kind or model.popupKind
    if kind == "order" then return summary.order(context, model) end
    if kind == "account" then
        local key = opening and opening.accountKey or model.accountKey
        return detail.account(context, model, readings.selectedAccount(model, key))
    end
    return detail.details(context, model)
end

local function surfaceOptions(_, model, surface, variant, payload)
    local dock = surface == "dock-panel" or surface == "dock-panel-vertical"
    if not dock and surface ~= "popover" then return nil end
    local kind, key, accountKey = nil, "details", nil
    if variant == "account" or variant == "order" then
        if dock or model.overviewMode ~= "quota" then return nil end
        kind = variant
        if payload then
            key, accountKey = payload.key, payload.accountKey
        else
            local accounts = readings.accountPage(model, model.overviewAccountPage or 1, 12)
            if variant == "order" then
                if #accounts < 2 then return nil end
                key = "summary.order"
            else
                local index = tonumber(storage.get("previewAccount")) or 1
                local account = accounts[index]
                if not account then return nil end
                key, accountKey = "summary.account." .. index, readings.orderKey(account.id)
            end
        end
    elseif pageSlots[variant] then
        model.page = variant
    elseif variant and variant ~= "details" then
        return nil
    end
    if model.preview then
        model.popupKind, model.accountKey = kind, accountKey
        model.detailOpen = kind ~= "order"
        requestCurves(model)
        if not dock then model.activePopoverKey = key end
    elseif dock then
        model.nextPopover = nil
    else
        model.nextPopover = { key = key, kind = kind, accountKey = accountKey }
    end
    if dock then return dockPanelOptions() end
    return popoverOptions(kind, key)
end

local fields, groups = display.fields()
local advanced = "advanced"
fields[#fields + 1] = {
    key = "gatewayPort", type = "int", group = advanced, label = l10n.tr("lua_widget.magpie_dashboard.port"),
    default = 3425, min = 1, max = 65535,
    agentDescription = "TCP port of the local Magpie gateway. The widget sends read-only HTTP GET requests to 127.0.0.1 on this port. The default is 3425. Match the gateway address shown in Magpie if its port was changed.",
}
fields[#fields + 1] = {
    key = "cardTone", type = "select", group = advanced, label = l10n.tr("lua_widget.magpie_dashboard.card_tone"),
    default = "follow", options = { "follow", "light", "dark" },
    optionLabels = {
        l10n.tr("lua_widget.magpie_dashboard.card_follow"),
        l10n.tr("lua_widget.magpie_dashboard.card_light"),
        l10n.tr("lua_widget.magpie_dashboard.card_dark"),
    },
    agentDescription = "Color scheme of the inner cards on all three detail pages and the account popup. Follow uses the widget's resolved light or dark theme. Light and Dark override the cards' backgrounds and text colors. The outer widget follows SnowDesktop personalization.",
}

return widget.define({
    name = l10n.tr("lua_widget.magpie_dashboard.name"),
    followPersonalizationDefault = true,
    useCustomStyle = true,
    bg = 0x151725,
    border = 0x454763,
    alpha = 0.91,
    showTitle = false,
    setup = setup,
    view = summary.build,
    popover = popup,
    panel = detail.bar,
    surfaceOptions = surfaceOptions,
    statusBar = {
        mode = "both", size = bar.size, render = bar.render,
        panelWidth = 456, panelHeight = 510, panelOptions = panelOptions, panel = detail.bar,
    },
    dock = { mode = "both", size = bar.size, render = bar.render },
    event = event,
    settings = { fields = fields, groups = groups },
})
