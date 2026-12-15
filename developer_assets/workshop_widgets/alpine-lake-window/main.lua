-- snowwidget: allow-full-surface-content
local lake = resource.image("lake")
local atlas = resource.image("elements")
local scenery = module.require("modules/scenery.lua")
local ripples = module.require("modules/ripples.lua")
local daylight = module.require("modules/daylight.lua")
local random = math.random

-- Landmarks in the square source image. Revisit them if the artwork changes.
local SOURCE_SIZE = 320
local SHORE_Y = 196
local PORTRAIT_FOCUS_X = 165
local SKY_SECTIONS = {
    { left = 0, right = 117, bottom = 142 },
    { left = 117, right = 247, bottom = 149 },
    { left = 247, right = SOURCE_SIZE, bottom = 148 },
}

local JUMP_DURATION = 0.76
local FRAME = "lake-window.frame"
local AMBIENT = "lake-window.ambient"
local JUMP = "lake-window.jump"
local BIRDS = "lake-window.birds"
local CLEAR_EFFECTS = "lake-window.clear-effects"
local REAL_TIME = "syncRealTime"
local FIXED_TIME_ENABLED = "fixedTimeEnabled"
local FIXED_TIME = "fixedTime"
local DEFAULT_FIXED_TIME = "18:00"
local DEFAULT_FIXED_MINUTE = daylight.clockMinute(DEFAULT_FIXED_TIME)

local function clamp(value, minimum, maximum)
    return math.max(minimum, math.min(maximum, value))
end

local function coverCrop(width, height)
    if width >= height then
        local sourceHeight = clamp(math.floor(SOURCE_SIZE * height / width + 0.5), 1, SOURCE_SIZE)
        -- Hold the distant shore near three fifths of the way down the window.
        local top = SHORE_Y - sourceHeight * 0.61
        return 0, clamp(math.floor(top + 0.5), 0, SOURCE_SIZE - sourceHeight),
            SOURCE_SIZE, sourceHeight
    end

    local sourceWidth = clamp(math.floor(SOURCE_SIZE * width / height + 0.5), 1, SOURCE_SIZE)
    local left = math.floor(PORTRAIT_FOCUS_X - sourceWidth / 2 + 0.5)
    return clamp(left, 0, SOURCE_SIZE - sourceWidth), 0, sourceWidth, SOURCE_SIZE
end

local function settingEnabled(key)
    local value = storage.get(key)
    return value == true or value == "1" or value == "true"
end

local function loadTimeSettings(model)
    model.syncRealTime = settingEnabled(REAL_TIME)
    model.fixedMinute = nil
    if settingEnabled(FIXED_TIME_ENABLED) then
        model.fixedMinute = daylight.clockMinute(storage.get(FIXED_TIME)) or DEFAULT_FIXED_MINUTE
    end
    model.wallSecond = nil
end

local function setup()
    local model = {
        time = 0,
        dayStart = time.monotonic(),
        nextPaint = 0,
        nextUpload = 0,
        jumps = {},
        waves = {},
        flights = {},
    }
    loadTimeSettings(model)
    return model
end

local function landscapeMinute(model)
    if model.fixedMinute ~= nil then return model.fixedMinute end
    if not model.syncRealTime then return daylight.cycleMinute(time.monotonic() - model.dayStart) end
    local now = time.now()
    local second = now // 1000
    if model.wallSecond ~= second then
        model.wallSecond = second
        model.wallMinute = daylight.localMinute(time.parts(now, "local"))
    end
    return model.wallMinute
end

local function fishSize(geometry, depth)
    return geometry.fishScale * (0.66 + 0.34 * depth)
end

local function skyRegions(crop, width, height, art)
    local regions = {}
    local scaleX, scaleY = width / crop.width, height / crop.height
    for index, section in ipairs(SKY_SECTIONS) do
        local left = math.max(art.x, (section.left - crop.x) * scaleX)
        local right = math.min(art.x + art.width, (section.right - crop.x) * scaleX)
        local bottom = math.min(art.y + art.height, (section.bottom - crop.y) * scaleY)
        if right > left and bottom > art.y then
            regions[#regions + 1] = {
                key = "sky." .. index,
                shape = { type = "rect", x = left, y = art.y, width = right - left, height = bottom - art.y },
                cursor = "hand",
                focusable = false,
                events = { click = { id = BIRDS } },
            }
        end
    end
    local primary = regions[math.ceil(#regions / 2)]
    if primary then
        primary.focusable = true
        primary.tabIndex = 1
    end
    return regions, primary
end

local function resizeScene(width, height)
    local shortest = math.min(width, height)
    local frame = math.min(15, math.max(1, math.floor(shortest * 0.044 + 0.5)), shortest / 4)
    local cropX, cropY, cropWidth, cropHeight = coverCrop(width, height)
    local crop = { x = cropX, y = cropY, width = cropWidth, height = cropHeight }
    local waterY = clamp((SHORE_Y - crop.y) / crop.height * height, frame, height - frame)
    local art = { x = frame, y = frame, width = width - frame * 2, height = height - frame * 2 }
    local pane = { x = frame, y = waterY, width = art.width, height = height - frame - waterY }
    local region
    if pane.height > 0 then
        region = {
            key = "water",
            shape = { type = "rect", x = pane.x, y = pane.y, width = pane.width, height = pane.height },
            cursor = "hand",
            focusable = true,
            tabIndex = 0,
            events = { click = { id = JUMP } },
        }
    end
    local regions, primarySky = skyRegions(crop, width, height, art)
    return {
        width = width, height = height, frame = frame, crop = crop, art = art, pane = pane, region = region,
        skyRegions = regions, primarySky = primarySky,
        pixel = width / cropWidth,
        fishScale = math.min(pane.width * 0.12, math.sqrt(pane.width * pane.height) * 0.19, pane.height * 0.54),
        rippleDiameter = math.min(width * 0.28, height * 0.44),
    }
end

local function render(_, model)
    local width, height = layout.width(), layout.height()
    if width <= 0 or height <= 0 then return end
    local geometry = model.geometry
    if not geometry or geometry.width ~= width or geometry.height ~= height then
        geometry = resizeScene(width, height)
        model.geometry = geometry
        model.nextUpload = 0
    end
    local crop, art, pane, pixel = geometry.crop, geometry.art, geometry.pane, geometry.pixel
    local from, to, fade, light = daylight.appearance(landscapeMinute(model))
    scenery.drawLandscape(lake, crop, width, height, SOURCE_SIZE, from, to, fade)
    draw.pushClip(art.x, art.y, art.width, art.height)
    scenery.drawAir(atlas, art, pane.y, model.time, pixel, model.flights, light)
    if geometry.region then
        draw.pushClip(pane.x, pane.y, pane.width, pane.height)
        scenery.drawWaterLight(atlas, pane, model.time, pixel, light)
        if model.image and #model.waves > 0 then
            draw.imageFit(model.image, pane.x, pane.y, pane.width, pane.height, "fill", "center",
                math.min(1, 0.52 + light * 0.48), "nearest")
        end
        draw.popClip()
        for _, jump in ipairs(model.jumps) do
            local surfaceY = pane.y + pane.height * jump.y
            scenery.drawFish(atlas, art, pane.x + pane.width * jump.x, pane.x + pane.width * jump.landX,
                surfaceY, fishSize(geometry, jump.y), (model.time - jump.start) / JUMP_DURATION, pixel)
        end
    end
    draw.popClip()
    scenery.drawFrame(atlas, width, height, geometry.frame)

    if geometry.region then
        local label = l10n.tr("lua_widget.alpine_lake_window.jump")
        if label ~= geometry.regionLabel then
            geometry.regionLabel = label
            geometry.region.accessibility = { role = "button", label = label }
        end
        interaction.region(geometry.region)
    end
    if geometry.primarySky then
        local label = l10n.tr("lua_widget.alpine_lake_window.birds")
        if label ~= geometry.skyLabel then
            geometry.skyLabel = label
            geometry.primarySky.accessibility = { role = "button", label = label }
        end
        for _, region in ipairs(geometry.skyRegions) do interaction.region(region) end
    end
end

local function startRipple(model, x, y, progress)
    model.waves[#model.waves + 1] = { x = x, y = y, start = model.time - progress * ripples.duration }
end

local function uploadRipples(model)
    local geometry = model.geometry
    if not geometry or not geometry.region then return end
    model.nextUpload = model.time + 0.055
    -- The host can evaluate setup during the first draw.
    model.field = model.field or ripples.prepare()
    local rgba = ripples.pixels(model.field, model.waves, model.time,
        geometry.pane, geometry.rippleDiameter)
    if model.image then
        resource.updateImage(model.image, rgba)
    else
        model.image = resource.createImage(ripples.width, ripples.height, rgba)
    end
end

local function advanceClock(model, now)
    if model.clockMs then
        model.time = model.time + math.max(0, math.min(1000, now - model.clockMs)) * 0.001
    end
    model.clockMs = now
end

local function interacting(model)
    return #model.flights > 0 or #model.jumps > 0 or #model.waves > 0
end

local function removeFinishedFlights(model)
    for index = #model.flights, 1, -1 do
        local flight = model.flights[index]
        if model.time - flight.start >= flight.duration then table.remove(model.flights, index) end
    end
end

local function stopAmbient(model)
    if model.ambient then
        schedule.cancel(AMBIENT)
        model.ambient = nil
    end
end

local function startAmbient(context, model)
    if not model.visible or context.preview then return end
    local reducedMotion = context.accessibility and context.accessibility.reducedMotion
    if reducedMotion and model.fixedMinute ~= nil then
        stopAmbient(model)
        return
    end
    local interval = reducedMotion and 1000 or 100
    if model.ambient ~= interval and schedule.every(AMBIENT, interval, { whenHidden = "pause" }) then
        model.ambient = interval
    end
end

local function beginInteraction(model)
    local animating = animation.requestFrame(FRAME)
    advanceClock(model, time.monotonic())
    if animating then
        stopAmbient(model)
        schedule.cancel(CLEAR_EFFECTS)
    else
        schedule.after(CLEAR_EFFECTS, 1200, { whenHidden = "pause" })
    end
    return animating
end

local function skyPoint(geometry, value)
    if not geometry.primarySky then return end
    local x, y = value.x, value.y
    if value.source == "keyboard" or type(x) ~= "number" or type(y) ~= "number" then
        local shape = geometry.primarySky.shape
        return shape.x + shape.width * 0.5, shape.y + shape.height * 0.5
    end
    for _, region in ipairs(geometry.skyRegions) do
        local shape = region.shape
        if x >= shape.x and x < shape.x + shape.width and y >= shape.y and y < shape.y + shape.height then
            return x, y
        end
    end
end

local function event(context, model, value)
    if value.kind == "settings.changed" then
        loadTimeSettings(model)
        if not interacting(model) then startAmbient(context, model) end
        widget.invalidate()
        return
    end
    if value.kind == "visibility" then
        model.visible = value.visible
        model.clockMs = value.visible and time.monotonic() or nil
        if not value.visible then
            stopAmbient(model)
        elseif not interacting(model) then
            startAmbient(context, model)
        elseif not animation.requestFrame(FRAME) then
            schedule.after(CLEAR_EFFECTS, 1200, { whenHidden = "pause" })
        end
        return
    end
    if value.kind == "action" and value.id == JUMP then
        local geometry = model.geometry
        if not geometry or not geometry.region then return end
        local pane = geometry.pane
        local x, y = value.x, value.y
        if value.source == "keyboard" or type(value.x) ~= "number" or type(value.y) ~= "number" then
            x, y = pane.x + pane.width * 0.5, pane.y + pane.height * 0.5
        elseif x < pane.x or x >= pane.x + pane.width or y < pane.y or y >= pane.y + pane.height then
            return
        end
        local animating = beginInteraction(model)
        local localX, localY = (x - pane.x) / pane.width, (y - pane.y) / pane.height
        local size = fishSize(geometry, localY)
        local left, right = x - pane.x, pane.x + pane.width - x
        local travel = right >= left and math.min(right * 0.83, size * 2.15)
            or -math.min(left * 0.83, size * 2.15)
        model.jumps[#model.jumps + 1] = { start = model.time - (animating and 0 or JUMP_DURATION / 2),
            x = localX, y = localY, landX = localX + travel / pane.width }
        startRipple(model, localX, localY, animating and 0.12 or 0.36)
        if not animating or model.time >= model.nextUpload then uploadRipples(model) end
        widget.invalidate()
        return
    end
    if value.kind == "action" and value.id == BIRDS then
        local geometry = model.geometry
        if not geometry then return end
        local x, y = skyPoint(geometry, value)
        if not x then return end
        local animating = beginInteraction(model)
        local art = geometry.art
        local origin = clamp((x - art.x) / art.width, 0.055, 0.945)
        local heading = random(2) == 1 and -1 or 1
        local distance = heading > 0 and 1 - origin or origin
        local duration = 0.47 + (distance + 0.23) * (1.45 + random() * 0.8)
        removeFinishedFlights(model)
        model.flights[#model.flights + 1] = {
            x = origin, y = (y - art.y) / art.height, heading = heading,
            duration = duration, lift = 0.65 + random() * 0.65,
            start = model.time - (animating and 0 or duration * 0.17),
        }
        widget.invalidate()
        return
    end
    if value.kind == "schedule" then
        if value.id == AMBIENT and model.ambient then
            local now = time.monotonic()
            if context.accessibility and context.accessibility.reducedMotion then
                model.clockMs = now
            else
                advanceClock(model, now)
            end
            startAmbient(context, model)
            widget.invalidate()
        elseif value.id == CLEAR_EFFECTS then
            model.flights, model.jumps, model.waves = {}, {}, {}
            startAmbient(context, model)
            widget.invalidate()
        end
        return
    end
    if value.kind ~= "frame" or value.id ~= FRAME then return end

    advanceClock(model, value.now)
    if model.time >= model.nextPaint then
        model.nextPaint = model.time + 0.031
        removeFinishedFlights(model)
        for index = #model.jumps, 1, -1 do
            local jump = model.jumps[index]
            if model.time - jump.start >= JUMP_DURATION then
                table.remove(model.jumps, index)
                startRipple(model, jump.landX, jump.y, 0.10)
            end
        end
        for index = #model.waves, 1, -1 do
            if model.time - model.waves[index].start >= ripples.duration then
                table.remove(model.waves, index)
            end
        end
        if #model.waves > 0 and model.time >= model.nextUpload then uploadRipples(model) end
        widget.invalidate()
    end
    if interacting(model) then
        if not animation.requestFrame(FRAME) then
            schedule.after(CLEAR_EFFECTS, 1200, { whenHidden = "pause" })
        end
    else
        startAmbient(context, model)
    end
end

return widget.define({
    name = l10n.tr("lua_widget.alpine_lake_window.name"),
    showTitle = false,
    outline = {
        path = {
            { op = "move", x = 0, y = 0 },
            { op = "line", x = 1, y = 0 },
            { op = "line", x = 1, y = 1 },
            { op = "line", x = 0, y = 1 },
            { op = "close" },
        },
    },
    setup = setup,
    render = render,
    event = event,
    settings = {
        fields = {
            {
                key = FIXED_TIME_ENABLED,
                label = l10n.tr("lua_widget.alpine_lake_window.fixed_time_enabled"),
                type = "bool",
                default = false,
                agentDescription = "Keeps the lake and sky lighting at the selected fixed time. Turning this off resumes the previous local-time or 20-minute cycle preference and keeps the selected time for later use. Fish, bird and ripple animations continue at their normal pace.",
            },
            {
                key = FIXED_TIME,
                label = l10n.tr("lua_widget.alpine_lake_window.fixed_time"),
                type = "time",
                default = DEFAULT_FIXED_TIME,
                showWhen = { key = FIXED_TIME_ENABLED, operator = "truthy" },
                agentDescription = "Sets the fixed lighting time as HH:MM on a 24-hour clock. Changes take effect immediately while Fixed Time is enabled. The default and fallback for an empty time are 18:00, which shows dusk.",
            },
            {
                key = REAL_TIME,
                label = l10n.tr("lua_widget.alpine_lake_window.sync_real_time"),
                type = "bool",
                default = false,
                showWhen = { key = FIXED_TIME_ENABLED, operator = "falsy" },
                agentDescription = "Controls the lake and sky lighting while Fixed Time is disabled. When enabled, the scene follows the computer's local time. When disabled, one scenic day lasts 20 minutes and starts at dusk when the widget loads.",
            },
        },
    },
})
