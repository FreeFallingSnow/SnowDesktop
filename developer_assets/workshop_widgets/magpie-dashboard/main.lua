local api = module.require("modules/api.lua")
local ui = module.require("modules/dashboard.lua")
local demo = module.require("modules/preview.lua")

local requests = {
    quota = { path = "/v1/magpie/quotas/cards", read = api.quota, interval = 45 },
    history = { path = "/v1/magpie/quotas/history?days=2", read = api.history, interval = 300 },
    usage = { path = "/v1/magpie/usage/requests?limit=1", read = api.usage, interval = 75 },
    route = { path = "/v1/magpie/trace", read = api.route, interval = 4 },
    today = { path = "/v1/magpie/usage?period=today", read = api.usage, interval = 60 },
}
local pageSlots = { quota = { "quota", "history" }, usage = { "usage" }, routing = { "route", "today" } }
local periods = { today = true, ["7d"] = true, ["30d"] = true, all = true }

local function port()
    return math.max(1, math.min(65535, math.floor(tonumber(storage.get("gatewayPort")) or 3425)))
end

local function cardTone()
    return storage.get("cardTone") == "dark" and "dark" or "light"
end

local function newSlots()
    return { quota = {}, history = {}, usage = {}, route = {}, today = {} }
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
end

local function status(error, httpStatus)
    if error == "permissionDenied" or error == "permissionRevoked" then return "permission" end
    if httpStatus or error == "responseTooLarge" then return "unavailable" end
    return "offline"
end

local function refresh(model, force)
    if model.preview then return end
    local allowed = widget.hasPermission("network.internet")
    local now = time.monotonic()
    local dirty = false
    for _, id in ipairs(pageSlots[model.page]) do
        local slot, spec = model.slots[id], requests[id]
        if not allowed then
            stop(model, id)
            if slot.error ~= "permission" then
                model.slots[id] = { error = "permission" }
                dirty = true
            end
        elseif not slot.task and not slot.parse and (force or not slot.attempt
            or now - slot.attempt >= spec.interval * 1000) then
            local path = spec.path
            if id == "usage" then
                path = path .. "&period=" .. model.period
                if model.provider ~= "" then path = path .. "&provider=" .. api.encoded(model.provider) end
            elseif id == "quota" and slot.useKept then
                path = "/v1/magpie/quotas?kept=1"
            end
            local timeout = id == "usage" and 20000 or 5000
            local taskId, error = task.start("network.request", {
                url = "http://127.0.0.1:" .. model.port .. path,
                method = "GET", timeoutMs = timeout, maxBytes = api.responseLimit,
            })
            slot.task, slot.attempt = taskId, now
            slot.error = not taskId and status(error) or nil
            dirty = dirty or not slot.data
        end
    end
    if dirty then widget.invalidate() end
end

local function arm(model)
    if model.preview then return end
    local interval = model.page == "routing" and 4000 or 15000
    schedule.every("refresh", interval, { whenHidden = "pause" })
    refresh(model, false)
end

local function setup(context)
    local initialPage = context.preview and storage.get("previewPage") or "quota"
    local model = {
        preview = context.preview, page = pageSlots[initialPage] and initialPage or "quota",
        port = port(), cardTone = cardTone(), period = "today", provider = "", metric = "tokens",
        group = "providers",
        slots = newSlots(), providerChoices = {},
    }
    if model.preview then demo.populate(model, storage.get("previewState"), api) end
    arm(model)
    return model
end

local function switchPage(model, page)
    if not pageSlots[page] or model.page == page then return end
    for _, id in ipairs(pageSlots[model.page]) do
        if model.slots[id].task or model.slots[id].parse then
            stop(model, id)
            model.slots[id].attempt = nil
        end
    end
    model.page, model.providerOpen = page, false
    arm(model)
    widget.invalidate()
end

local function changeUsage(model)
    if model.preview then
        demo.populate(model, "ready", api)
    else
        stop(model, "usage")
        model.slots.usage = {}
        refresh(model, true)
    end
    widget.invalidate()
end

local function action(model, event)
    local id, value = event.id, event.value
    if id == "page" then
        switchPage(model, value)
    elseif id == "refresh" then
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
        widget.invalidate()
    elseif id == "group" and (value == "providers" or value == "models") then
        model.group = value
        widget.invalidate()
    end
end

local function publish(model, id, data, error)
    local slot = model.slots[id]
    if data then
        slot.data, slot.updated, slot.error = data, time.now(), nil
        if id == "usage" and model.provider == "" then model.providerChoices = data.providers end
    else
        slot.error = error
    end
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
                slot.attempt = nil
                refresh(model, false)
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
        action(model, value)
    elseif value.kind == "task.complete" then
        complete(model, value)
    elseif value.kind == "schedule" then
        if value.id == "refresh" then
            refresh(model, false)
        else
            local id = value.id:match("^parse%.(.+)$")
            if id then parseResponse(model, id) end
        end
    elseif value.kind == "settings.changed" then
        local gatewayPort = port()
        if model.port ~= gatewayPort then
            for id in pairs(model.slots) do stop(model, id) end
            model.slots, model.port = newSlots(), gatewayPort
            model.provider, model.providerChoices = "", {}
            refresh(model, true)
        end
        model.cardTone = cardTone()
        widget.invalidate()
    elseif value.kind == "environment" or (value.kind == "visibility" and value.visible) then
        refresh(model, false)
        widget.invalidate()
    end
end

return widget.define({
    name = l10n.tr("lua_widget.magpie_dashboard.name"),
    followPersonalizationDefault = true,
    useCustomStyle = true,
    bg = 0x151725,
    border = 0x454763,
    alpha = 0.91,
    showTitle = false,
    setup = setup,
    view = ui.build,
    event = event,
    settings = {
        fields = {
            {
                key = "gatewayPort", type = "int", label = l10n.tr("lua_widget.magpie_dashboard.port"),
                default = 3425, min = 1, max = 65535,
                agentDescription = "TCP port of the local Magpie gateway. The widget sends read-only HTTP GET requests to 127.0.0.1 on this port. The default is 3425. Match the gateway address shown in Magpie if its port was changed.",
            },
            {
                key = "cardTone", type = "select", label = l10n.tr("lua_widget.magpie_dashboard.card_tone"),
                default = "light", options = { "light", "dark" },
                optionLabels = {
                    l10n.tr("lua_widget.magpie_dashboard.card_light"),
                    l10n.tr("lua_widget.magpie_dashboard.card_dark"),
                },
                agentDescription = "Color scheme for the inner cards on all three pages. Light is the default, including when SnowDesktop uses a dark theme. Dark applies a dark background and light text inside the cards. The outer widget continues following SnowDesktop personalization.",
            },
        },
    },
})
