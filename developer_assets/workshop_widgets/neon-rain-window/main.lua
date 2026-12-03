-- snowwidget: allow-full-surface-content
local lake = resource.image("lake")
local atlas = resource.image("elements")
local scenery = module.require("modules/scenery.lua")
local ripples = module.require("modules/ripples.lua")

-- Landmarks in the square source image. Revisit them if the artwork changes.
local SOURCE_SIZE = 1254
local RIDGE_Y = 351
local SHORE_Y = 700
local PORTRAIT_FOCUS_X = 593

local JUMP_DURATION = 0.76
local FRAME = "lake-window.frame"
local AMBIENT = "lake-window.ambient"
local RIPPLE = "lake-window.ripple"
local JUMP = "lake-window.jump"
local CLEAR_SPLASHES = "lake-window.clear-splashes"

local function clamp(value, minimum, maximum)
    return math.max(minimum, math.min(maximum, value))
end

local function coverCrop(width, height)
    if width >= height then
        local sourceHeight = clamp(math.floor(SOURCE_SIZE * height / width + 0.5), 1, SOURCE_SIZE)
        -- Keep sky above the ridge and reserve water even in a shallow window.
        local balancedTop = SHORE_Y - sourceHeight * 0.58
        local skyTop = RIDGE_Y - sourceHeight * 0.10
        local waterTop = SHORE_Y - sourceHeight * 0.76
        local top = math.max(waterTop, math.min(skyTop, balancedTop))
        return 0, clamp(math.floor(top + 0.5), 0, SOURCE_SIZE - sourceHeight),
            SOURCE_SIZE, sourceHeight
    end

    local sourceWidth = clamp(math.floor(SOURCE_SIZE * width / height + 0.5), 1, SOURCE_SIZE)
    local left = math.floor(PORTRAIT_FOCUS_X - sourceWidth / 2 + 0.5)
    return clamp(left, 0, SOURCE_SIZE - sourceWidth), 0, sourceWidth, SOURCE_SIZE
end

local function setup()
    local field = ripples.prepare()
    return {
        time = 0,
        nextPaint = 0,
        nextUpload = 0,
        jumps = {},
        waves = {},
        field = field,
        image = resource.createImage(ripples.width, ripples.height, table.concat(field.pixels)),
        waterLight = scenery.createWaterLight(),
    }
end

local function drawRipples(model, pane, areas)
    if #model.waves == 0 or not model.rippleTop then return end
    local top = pane.y + pane.height * model.rippleTop
    local bottom = pane.y + pane.height * model.rippleBottom
    for _, area in ipairs(areas) do
        if top < area.y + area.height and bottom > area.y then
            draw.pushClip(area.x, area.y, area.width, area.height)
            draw.imageFit(model.image, pane.x, pane.y, pane.width, pane.height, "fill")
            draw.popClip()
        end
    end
end

local function resizeScene(width, height)
    local shortest = math.min(width, height)
    local frame = math.min(16, math.max(1, math.floor(shortest * 0.052 + 0.5)), shortest / 4)
    local cropX, cropY, cropWidth, cropHeight = coverCrop(width, height)
    local crop = { x = cropX, y = cropY, width = cropWidth, height = cropHeight }
    local waterY = clamp((SHORE_Y - crop.y) / crop.height * height, frame, height - frame)
    local art = { x = frame, y = frame, width = width - frame * 2, height = height - frame * 2 }
    local pane = { x = frame, y = waterY, width = art.width, height = height - frame - waterY }
    local areas = scenery.waterAreas(crop, width, height, pane)
    local regions = {}
    for index, area in ipairs(areas) do
        regions[index] = {
            key = "water." .. area.id,
            shape = { type = "rect", x = area.x, y = area.y, width = area.width, height = area.height },
            cursor = "hand",
            focusable = index == 1,
            tabIndex = 0,
            events = { click = { id = JUMP }, pointerEnter = { id = RIPPLE } },
        }
    end
    return {
        width = width, height = height, frame = frame, crop = crop, art = art, pane = pane, areas = areas,
        lights = scenery.waterLights(pane, areas), regions = regions,
        rippleDiameter = math.min(width * 0.36, height * 0.56),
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
    local crop, art, pane, areas = geometry.crop, geometry.art, geometry.pane, geometry.areas
    draw.imageRegion(lake, crop.x, crop.y, crop.width, crop.height, 0, 0, width, height)
    draw.pushClip(art.x, art.y, art.width, art.height)
    scenery.drawAir(atlas, art, pane.y, model.time)
    scenery.drawWaterLight(model.waterLight, geometry.lights, model.time)
    drawRipples(model, pane, areas)
    scenery.drawLeaves(atlas, pane, areas, model.time)
    if #areas > 0 then
        for _, jump in ipairs(model.jumps) do
            local surfaceY = pane.y + pane.height * jump.y
            scenery.drawFish(art, pane.x + pane.width * jump.x, pane.x + pane.width * jump.landX,
                surfaceY, jump.size, (model.time - jump.start) / JUMP_DURATION)
        end
    end
    scenery.drawReeds(pane, model.time)
    draw.popClip()
    scenery.drawFrame(atlas, width, height, geometry.frame)

    if geometry.regions[1] then
        local label = l10n.tr("lua_widget.neon_rain_window.jump")
        if label ~= geometry.regionLabel then
            geometry.regionLabel = label
            geometry.regions[1].accessibility = { role = "button", label = label }
        end
    end
    for _, region in ipairs(geometry.regions) do interaction.region(region) end
end

local function startRipple(model, x, y, progress)
    model.waves[#model.waves + 1] = { x = x, y = y, start = model.time - progress * ripples.duration }
end

local function uploadRipples(model)
    local geometry = model.geometry
    if not geometry or #geometry.areas == 0 then return end
    model.nextUpload = model.time + 0.055
    local rgba, top, bottom = ripples.pixels(model.field, model.waves, model.time,
        geometry.pane, geometry.rippleDiameter)
    model.rippleTop, model.rippleBottom = top, bottom
    resource.updateImage(model.image, rgba)
end

local function advanceClock(model, now)
    if model.clockMs then
        model.time = model.time + math.max(0, math.min(1000, now - model.clockMs)) * 0.001
    end
    model.clockMs = now
end

local function interacting(model)
    return #model.jumps > 0 or #model.waves > 0
end

local function startAmbient(context, model)
    local reducedMotion = context.accessibility and context.accessibility.reducedMotion
    if model.visible and not model.ambient and not context.preview and not reducedMotion then
        model.ambient = schedule.every(AMBIENT, 100, { whenHidden = "pause" }) == true
    end
end

local function stopAmbient(model)
    if model.ambient then
        schedule.cancel(AMBIENT)
        model.ambient = false
    end
end

local function event(context, model, value)
    if value.kind == "visibility" then
        model.visible = value.visible
        model.clockMs = value.visible and time.monotonic() or nil
        if not value.visible then
            stopAmbient(model)
        elseif not interacting(model) then
            startAmbient(context, model)
        elseif not animation.requestFrame(FRAME) then
            schedule.after(CLEAR_SPLASHES, 1200, { whenHidden = "pause" })
        end
        return
    end
    if value.kind == "action" and (value.id == RIPPLE or value.id == JUMP) then
        local geometry = model.geometry
        if not geometry or #geometry.areas == 0 then return end
        local pane, areas = geometry.pane, geometry.areas
        local x, y, area = value.x, value.y
        if value.source == "keyboard" or type(value.x) ~= "number" or type(value.y) ~= "number" then
            area = areas[math.ceil(#areas / 2)]
            x, y = area.x + area.width * 0.5, area.y + area.height * 0.5
        else
            area = scenery.waterAt(areas, y)
            if not area or x < area.x or x >= area.x + area.width then return end
        end
        local animating = animation.requestFrame(FRAME)
        advanceClock(model, time.monotonic())
        local localX, localY = (x - pane.x) / pane.width, (y - pane.y) / pane.height
        if value.id == JUMP then
            local size = math.min(36, pane.width * 0.112, pane.height * 0.39)
            local left, right = x - area.x, area.x + area.width - x
            local travel = right >= left and math.min(right * 0.83, size * 2.15)
                or -math.min(left * 0.83, size * 2.15)
            model.jumps[#model.jumps + 1] = { start = model.time - (animating and 0 or JUMP_DURATION / 2),
                x = localX, y = localY, landX = localX + travel / pane.width, size = size }
        end
        startRipple(model, localX, localY, animating and 0.12 or 0.36)
        if animating then
            stopAmbient(model)
            schedule.cancel(CLEAR_SPLASHES)
        else
            schedule.after(CLEAR_SPLASHES, 1200, { whenHidden = "pause" })
        end
        if not animating or model.time >= model.nextUpload then uploadRipples(model) end
        widget.invalidate()
        return
    end
    if value.kind == "schedule" then
        if value.id == AMBIENT and model.ambient then
            if context.accessibility and context.accessibility.reducedMotion then
                stopAmbient(model)
            else
                advanceClock(model, time.monotonic())
                widget.invalidate()
            end
        elseif value.id == CLEAR_SPLASHES then
            model.jumps, model.waves = {}, {}
            startAmbient(context, model)
            widget.invalidate()
        end
        return
    end
    if value.kind ~= "frame" or value.id ~= FRAME then return end

    advanceClock(model, value.now)
    if model.time >= model.nextPaint then
        model.nextPaint = model.time + 0.031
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
            schedule.after(CLEAR_SPLASHES, 1200, { whenHidden = "pause" })
        end
    else
        startAmbient(context, model)
    end
end

return widget.define({
    name = l10n.tr("lua_widget.neon_rain_window.name"),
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
})
