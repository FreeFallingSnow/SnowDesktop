local api = module.require("modules/api.lua")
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
local requestPriority = { quota = 1, route = 1, summary = 2, today = 2, usage = 3, history = 3, days = 4 }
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
    return { quota = {}, history = {}, usage = {}, route = {}, today = {}, summary = {}, days = {} }
end

local function stop(model, id)
    local slot = model.slots[id]
    if slot.task then
        task.cancel(slot.task)
        slot.task = nil
    end
    if slot.parse then
        schedule.cancel("parse." .. id)
        slot.parse = nil
    end
    slot.pendingKey, slot.pendingDepth = nil, nil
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

local function cacheDays(model, series)
    local rows = { "1|" .. model.port .. "|" }
    for _, row in ipairs(series or {}) do
        local at = type(row.at) == "number" and row.at or nil
        if at and at == at and at ~= math.huge and at ~= -math.huge then
            rows[#rows + 1] = string.format("%.0f,%.0f,%.0f,%.12g",
                at, tonumber(row.calls) or 0, tonumber(row.tokens) or 0, tonumber(row.cost) or 0)
        end
    end
    pcall(storage.set, "usageDaysCache", table.concat(rows, ";"))
end

local function loadDaysCache(model)
    local cache = storage.get("usageDaysCache")
    if type(cache) ~= "string" then return nil end
    local version, cachePort, rows = cache:match("^(%d+)|(%d+)|(.*)$")
    if tonumber(version) ~= 1 or tonumber(cachePort) ~= model.port then return nil end
    local windowStart, today = heatmap.windowStart(time.now()), todayDate()
    local days = {}
    for line in rows:gmatch("[^;]+") do
        local at, calls, tokens, cost = line:match("^(%d+),([^,]+),([^,]+),([^,]+)$")
        at, calls, tokens, cost = tonumber(at), tonumber(calls), tonumber(tokens), tonumber(cost)
        if at and calls and tokens and cost then
            local date = isoDate(time.parts(at))
            if date >= windowStart and date <= today then
                putDay(days, { at = at, calls = calls, tokens = tokens, cost = cost })
            end
        end
    end
    local series = orderedDays(days)
    if #series == 0 or isoDate(time.parts(series[1].at)) ~= windowStart then return nil end
    return { series = series }
end

local function ledgerKey(period, provider)
    return "ledger|" .. period .. "|" .. (provider and provider ~= "" and provider or "*")
end

local function ledgerSlotKey(model, id)
    if id == "summary" then return ledgerKey("today", "") end
    if id == "usage" then return ledgerKey(model.period, model.provider) end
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
        pcall(storage.set, key, { version = 1, port = model.port, data = snapshot })
    end
end

local function loadTotalsCache(model, key)
    local cache = storage.get(key)
    if type(cache) ~= "table" or cache.version ~= 1 or cache.port ~= model.port
        or type(cache.data) ~= "table" then return nil end
    local snapshot = snapshotTotals(cache.data)
    return next(snapshot) and snapshot or nil
end

local function cacheQuota(model, data)
    if type(data) == "table" and #data > 0 then
        pcall(storage.set, "quotaCardsCache", { version = 1, port = model.port, data = data })
    end
end

local function loadQuotaCache(model)
    local cache = storage.get("quotaCardsCache")
    if type(cache) ~= "table" or cache.version ~= 1 or cache.port ~= model.port
        or type(cache.data) ~= "table" or #cache.data == 0 then return nil end
    return cache.data
end

local function beginDays(model, slot)
    local today = todayDate()
    local windowStart = heatmap.windowStart(time.now())
    local cached = slot.data and slot.data.series or {}
    local lastAt
    for _, row in ipairs(cached) do
        if type(row.at) == "number" and (not lastAt or row.at > lastAt) then lastAt = row.at end
    end
    local firstDate = windowStart
    if not slot.rebuildDays and lastAt then
        local lastDate = isoDate(time.parts(lastAt))
        if lastDate >= windowStart and lastDate <= today then
            firstDate = lastDate
            if firstDate >= today then firstDate = calendar.addDays(today, -1) end
            if firstDate < windowStart then firstDate = windowStart end
            slot.phase = "tail"
        else
            slot.phase = "chunk"
        end
    else
        slot.phase = "chunk"
    end
    slot.rebuildDays, slot.staging, slot.next = nil, {}, firstDate
end

local function requestDays(model, slot)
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
        slot.task = taskId
    else
        slot.task, slot.phase, slot.staging = nil, nil, nil
        slot.error = status(error)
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
            local targetKey = (id == "usage" or id == "summary") and ledgerSlotKey(model, id) or nil
            local keyMismatch = targetKey ~= nil and slot.key ~= targetKey
            local depthInsufficient = id == "history" and (not slot.depth or slot.depth < desiredDepth)
            local rebuild = id == "days" and slot.rebuildDays
            local duplicate = false
            if targetKey then
                local other = model.slots[id == "summary" and "usage" or "summary"]
                if other and other.pendingKey == targetKey and (other.task or other.parse) then
                    duplicate = true
                end
            end
            local intervalMs = spec.interval * 1000
            local stale = force or keyMismatch or depthInsufficient or rebuild or continuing
                or not slot.data or not slot.updatedAt or now - slot.updatedAt >= intervalMs
            local ready = force or keyMismatch or depthInsufficient or rebuild or continuing
                or not slot.attempt or now - slot.attempt >=
                    (slot.error and math.min(intervalMs, 10000) or intervalMs)
            if stale and ready and not duplicate then
                if id == "days" then
                    if not slot.phase then beginDays(model, slot) end
                    local taskId = requestDays(model, slot)
                    if taskId then pending = pending + 1 end
                    dirty = dirty or not slot.data or not taskId
                else
                    local path, timeout, pendingKey = spec.path, 5000, id
                    if id == "quota" then
                        if slot.useKept then path = "/v1/magpie/quotas?kept=1" end
                    elseif id == "history" then
                        path = "/v1/magpie/quotas/history?days=" .. desiredDepth
                        pendingKey = "history:" .. desiredDepth
                    elseif id == "usage" then
                        path = "/v1/magpie/usage/requests?limit=1&period=" .. model.period
                        if model.provider ~= "" then
                            path = path .. "&provider=" .. api.encoded(model.provider)
                        end
                        timeout, pendingKey = 20000, targetKey
                    elseif id == "summary" then
                        timeout, pendingKey = 20000, targetKey
                    end
                    local taskId, error = task.start("network.request", {
                        url = "http://127.0.0.1:" .. model.port .. path,
                        method = "GET", timeoutMs = timeout, maxBytes = api.responseLimit,
                    })
                    slot.task, slot.attempt = taskId, now
                    if taskId then
                        slot.pendingKey, slot.pendingDepth = pendingKey, desiredDepth
                        pending = pending + 1
                    else
                        slot.error = status(error)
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

local function selectedAccount(model, key)
    if not key then return nil end
    for _, account in ipairs(model.slots.quota.data or {}) do
        if readings.orderKey(account.id) == key then return account end
    end
end

local function requestCurves(model)
    if not detailNeedsCurves(model) or not model.slots.history.data or not model.slots.quota.data then return end
    model.curveQueue = {}
    if model.popupKind == "account" then
        local account = selectedAccount(model, model.accountKey)
        if account then model.curveQueue[1] = account end
    else
        model.curveQueue = readings.accountPage(model)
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
    local previewDetails = context.preview and storage.get("previewDetails")
    local model = {
        preview = context.preview, page = pageSlots[initialPage] and initialPage or "quota",
        previewDetails = previewDetails == true or previewDetails == "true",
        port = port(), cardTone = cardTone(), period = "today", provider = "", metric = "tokens",
        group = "providers", quotaGroup = 1, slots = newSlots(), providerChoices = {}, needs = {},
        curves = {}, curveImages = {}, barIndex = 1, curveAccountIndex = 1, curveWindowIndex = 1,
        ledgerCache = {}, visible = context.visible == true,
    }
    display.read(model)
    if not model.preview then
        local cached = loadDaysCache(model)
        if cached then model.slots.days.data = cached end
        cached = loadQuotaCache(model)
        if cached then model.slots.quota.data = cached end
        cached = loadTotalsCache(model, "summaryUsageCache")
        if cached then model.slots.summary.data = cached end
        cached = loadTotalsCache(model, "todayUsageCache")
        if cached then model.slots.today.data = cached end
    end
    if model.preview then
        demo.populate(model, storage.get("previewState"), api)
        local accountPreview = tonumber(storage.get("previewAccount"))
        local account = accountPreview and model.slots.quota.data and model.slots.quota.data[accountPreview]
        if account then
            model.popupKind, model.accountKey = "account", readings.orderKey(account.id)
            model.previewDetails = true
        end
        if model.previewDetails or storage.get("previewPage") then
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

local function openPopover(model, kind, key, accountKey)
    if type(key) ~= "string" then return end
    if model.activePopoverKey == key then return end
    local pending = model.nextPopover
    model.nextPopover = { key = key, kind = kind, accountKey = accountKey }
    local width, height = 456, 510
    if kind == "account" then width, height = 416, 400
    elseif kind == "order" then width, height = 315, 295 end
    if not widget.openPopover({ anchorKey = key, width = width, height = height, placement = "auto" }) then
        model.nextPopover = pending
    end
end

local function changeUsage(model)
    if model.preview then
        demo.populate(model, "ready", api)
        bar.rebuild(model)
    else
        stop(model, "usage")
        local slot = model.slots.usage
        local key = ledgerKey(model.period, model.provider)
        local entry = model.ledgerCache[key]
        if entry then
            slot.data, slot.updatedAt, slot.error, slot.key =
                entry.data, entry.updatedAt, nil, key
        else
            slot.data, slot.updatedAt, slot.error, slot.key = nil, nil, nil, nil
        end
        slot.attempt = nil
        refreshSoon(model)
    end
    widget.invalidate()
end

local function action(context, model, event)
    local id, value = event.id, event.value
    if id == "page" then
        switchPage(model, value)
    elseif id == "quota.prev" or id == "quota.next" then
        local _, first, last, total = readings.accountPage(model)
        local current = math.floor((first - 1) / 5) + 1
        if id == "quota.prev" and first > 1 then model.quotaGroup = current - 1
        elseif id == "quota.next" and last < total then model.quotaGroup = current + 1 end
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
        model.nextPopover = nil
        widget.openPanel({ title = l10n.tr("lua_widget.magpie_dashboard.name"),
            width = 456, height = 510, showHeader = panelOptions and panelOptions.showHeader })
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
        model.slots.days.rebuildDays = true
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
        else
            local today = todayDate()
            mergeDays(slot.staging, data.series)
            if slot.chunkEnd == today then
                local merged = {}
                if slot.phase == "tail" then
                    local windowStart = heatmap.windowStart(time.now())
                    for _, row in ipairs(slot.data and slot.data.series or {}) do
                        local date = isoDate(time.parts(row.at))
                        if date >= windowStart and date <= today then putDay(merged, row) end
                    end
                end
                for _, row in pairs(slot.staging) do putDay(merged, row) end
                local series = orderedDays(merged)
                slot.data, slot.error = { series = series }, nil
                slot.updatedAt = time.monotonic()
                cacheDays(model, series)
                if model.updateHeatmap then model.updateHeatmap() end
                slot.phase, slot.staging, slot.next, slot.chunkEnd = nil, nil, nil, nil
            else
                slot.next = calendar.addDays(slot.chunkEnd, 1)
                schedule.after("refresh.now", 1, { whenHidden = "pause" })
            end
        end
        widget.invalidate()
        return
    end
    if data then
        local updatedAt = time.monotonic()
        if id == "usage" or id == "summary" then
            local key = slot.pendingKey or ledgerSlotKey(model, id)
            storeLedger(model, key, { data = data, updatedAt = updatedAt })
            for _, targetId in ipairs({ "summary", "usage" }) do
                local target = model.slots[targetId]
                if target and ledgerSlotKey(model, targetId) == key then
                    target.data, target.updatedAt, target.error = data, updatedAt, nil
                    target.key = key
                end
            end
            if data.providers and #data.providers > 0 and (id == "summary" or model.provider == "") then
                model.providerChoices = data.providers
            end
            if key == ledgerKey("today", "") then
                cacheTotals(model, "summaryUsageCache", data)
            end
        else
            slot.data, slot.error, slot.updatedAt = data, nil, updatedAt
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
    else
        slot.error = error
    end
    slot.pendingKey, slot.pendingDepth = nil, nil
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
        schedule.after("parse." .. id, 100, { whenHidden = "pause" })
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
                slot.parse = api.readResponse(event.value.body, requests[id].read)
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
            model.detailsOrderOpen = false
            model.providerOpen, model.barOptionsOpen = false, false
            schedule.after("panel.sync", 100, { whenHidden = "pause" })
        end
    elseif value.kind == "task.complete" then
        complete(model, value)
        refreshSoon(model)
    elseif value.kind == "schedule" then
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
            if id then parseResponse(model, id) end
        end
    elseif value.kind == "settings.changed" then
        local gatewayPort = port()
        if model.port ~= gatewayPort then
            for id in pairs(model.slots) do stop(model, id) end
            model.slots, model.port = newSlots(), gatewayPort
            model.provider, model.providerChoices, model.curves = "", {}, {}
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
        return detail.account(context, model, selectedAccount(model, key))
    end
    return detail.details(context, model)
end

local function desktop(context, model)
    if model.previewDetails then return popup(context, model) end
    return summary.build(context, model)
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
    view = desktop,
    popover = popup,
    panel = detail.bar,
    statusBar = {
        mode = "placement", size = bar.size, render = bar.render,
        panelWidth = 456, panelHeight = 510, panelOptions = panelOptions, panel = detail.bar,
    },
    dock = { size = bar.size, render = bar.render },
    event = event,
    settings = { fields = fields, groups = groups },
})
