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
    }
end

local function drawRipples(model, pane, areas)
    if #model.waves == 0 then return end
    for _, area in ipairs(areas) do
        draw.pushClip(area.x, area.y, area.width, area.height)
        draw.imageFit(model.image, pane.x, pane.y, pane.width, pane.height, "fill")
        draw.popClip()
    end
end

local function render(_, model)
    local width, height = layout.width(), layout.height()
    if width <= 0 or height <= 0 then return end
    local shortest = math.min(width, height)
    local frame = math.min(16, math.max(1, math.floor(shortest * 0.052 + 0.5)), shortest / 4)
    local cropX, cropY, cropWidth, cropHeight = coverCrop(width, height)
    local crop = { x = cropX, y = cropY, width = cropWidth, height = cropHeight }
    draw.imageRegion(lake, crop.x, crop.y, crop.width, crop.height, 0, 0, width, height)

    local waterY = clamp((SHORE_Y - crop.y) / crop.height * height, frame, height - frame)
    local art = { x = frame, y = frame, width = width - frame * 2, height = height - frame * 2 }
    local pane = { x = frame, y = waterY, width = art.width, height = height - frame - waterY }
    local areas = scenery.waterAreas(crop, width, height, pane)
    draw.pushClip(art.x, art.y, art.width, art.height)
    scenery.drawAir(atlas, art, waterY, model.time)
    scenery.drawWaterLight(pane, areas, model.time)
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
    scenery.drawFrame(atlas, width, height, frame)

    model.pane, model.areas = pane, areas
    model.rippleDiameter = math.min(width * 0.36, height * 0.56)
    for index, area in ipairs(areas) do
        interaction.region({
            key = "water." .. area.id,
            shape = { type = "rect", x = area.x, y = area.y, width = area.width, height = area.height },
            cursor = "hand",
            focusable = index == 1,
            tabIndex = 0,
            events = { click = { id = JUMP }, pointerEnter = { id = RIPPLE } },
            accessibility = index == 1 and { role = "button", label = l10n.tr("lua_widget.neon_rain_window.jump") } or nil,
        })
    end
end

local function startRipple(model, x, y, progress)
    model.waves[#model.waves + 1] = { x = x, y = y, start = model.time - progress * ripples.duration }
end

local function uploadRipples(model)
    if #model.areas == 0 then return end
    model.nextUpload = model.time + 0.055
    resource.updateImage(model.image, ripples.pixels(model.field, model.waves, model.time,
        model.pane, model.rippleDiameter))
end

local function event(_, model, value)
    if value.kind == "visibility" then
        if value.visible then animation.requestFrame(FRAME) end
        return
    end
    if value.kind == "action" and (value.id == RIPPLE or value.id == JUMP) then
        local pane = model.pane
        if not pane or #model.areas == 0 then return end
        local x, y, area = value.x, value.y
        if value.source == "keyboard" or type(value.x) ~= "number" or type(value.y) ~= "number" then
            area = model.areas[math.ceil(#model.areas / 2)]
            x, y = area.x + area.width * 0.5, area.y + area.height * 0.5
        else
            area = scenery.waterAt(model.areas, y)
            if not area or x < area.x or x >= area.x + area.width then return end
        end
        local animating = animation.requestFrame(FRAME)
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
            schedule.cancel(CLEAR_SPLASHES)
        else
            schedule.after(CLEAR_SPLASHES, 1200, { whenHidden = "pause" })
        end
        if not animating or model.time >= model.nextUpload then uploadRipples(model) end
        widget.invalidate()
        return
    end
    if value.kind == "schedule" and value.id == CLEAR_SPLASHES then
        model.jumps, model.waves = {}, {}
        widget.invalidate()
        return
    end
    if value.kind ~= "frame" or value.id ~= FRAME then return end

    model.time = model.time + math.min(100, value.deltaMs or 0) * 0.001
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
    animation.requestFrame(FRAME)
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
