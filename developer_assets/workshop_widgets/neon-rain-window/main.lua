-- snowwidget: allow-full-surface-content
local lake = resource.image("lake")
local atlas = resource.image("elements")
local scenery = module.require("modules/scenery.lua")

-- Landmarks in the square source image. Revisit them if the artwork changes.
local SOURCE_SIZE = 1254
local RIDGE_Y = 351
local SHORE_Y = 700
local PORTRAIT_FOCUS_X = 593

local RIPPLE_SIZE = 64
local RIPPLE_DURATION = 1.32
local JUMP_DURATION = 0.76
local FRAME = "lake-window.frame"
local RIPPLE = "lake-window.ripple"
local JUMP = "lake-window.jump"
local CLEAR_RIPPLE = "lake-window.clear-ripple"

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

local function ripplePixels(model, progress)
    local radius = 3 + progress * 26
    local trail = radius - 5
    local fade = (1 - progress) ^ 0.65
    local values = model.pixelValues
    local highlights, shadows = model.rippleColors, model.rippleShadows
    for index, distance in ipairs(model.distances) do
        local offset = distance - radius
        local crest = 151 * math.max(0, 1 - math.abs(offset) / 1.25)
        local echo = 64 * math.max(0, 1 - math.abs(distance - trail) / 1.65)
        local trough = 96 * math.max(0, 1 - math.abs(offset + 1.55) / 1.4)
        local light = crest + echo - trough
        if light >= 0 then
            values[index] = highlights[math.floor(light * fade)]
        else
            values[index] = shadows[math.floor(-light * fade)]
        end
    end
    return table.concat(values)
end

local function setup()
    local model = {
        time = 0,
        nextPaint = 0,
        nextUpload = 0,
        rippleX = 0.60,
        rippleY = 0.56,
        pulseStart = -0.48,
        distances = {},
        rippleColors = {},
        rippleShadows = {},
        pixelValues = {},
        pane = nil,
    }
    local center = (RIPPLE_SIZE - 1) * 0.5
    for y = 0, RIPPLE_SIZE - 1 do
        for x = 0, RIPPLE_SIZE - 1 do
            model.distances[#model.distances + 1] =
                math.sqrt((x - center) ^ 2 + (y - center) ^ 2)
        end
    end
    for alpha = 0, 255 do
        model.rippleColors[alpha] = string.char(241, 244, 222, alpha)
        model.rippleShadows[alpha] = string.char(29, 68, 71, alpha)
    end
    model.image = resource.createImage(RIPPLE_SIZE, RIPPLE_SIZE,
        ripplePixels(model, 0.48 / RIPPLE_DURATION))
    return model
end

local function drawRipple(model, pane, areas, size)
    if not model.pulseStart then return end
    local x = pane.x + pane.width * model.rippleX - size / 2
    local y = pane.y + pane.height * model.rippleY - size * 0.23
    local height = size * 0.46
    for _, area in ipairs(areas) do
        if x < area.x + area.width and x + size > area.x and y < area.y + area.height and y + height > area.y then
            draw.pushClip(area.x, area.y, area.width, area.height)
            draw.imageFit(model.image, x, y, size, height, "fill")
            draw.popClip()
        end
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
    drawRipple(model, pane, areas, math.min(width * 0.36, height * 0.56))
    scenery.drawLeaves(atlas, pane, areas, model.time)
    local jump = model.jump
    if jump and #areas > 0 then
        local surfaceY = pane.y + pane.height * jump.y
        scenery.drawFish(art, pane.x + pane.width * jump.x, pane.x + pane.width * jump.landX,
            surfaceY, jump.size, (model.time - jump.start) / JUMP_DURATION)
    end
    scenery.drawReeds(pane, model.time)
    draw.popClip()
    scenery.drawFrame(atlas, width, height, frame)

    model.pane, model.areas = pane, areas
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
    model.rippleX, model.rippleY = x, y
    model.pulseStart = model.time - progress * RIPPLE_DURATION
    model.nextUpload = model.time + 0.055
    resource.updateImage(model.image, ripplePixels(model, progress))
end

local function event(_, model, value)
    if value.kind == "visibility" then
        if value.visible then animation.requestFrame(FRAME) end
        return
    end
    if value.kind == "action" and (value.id == RIPPLE or value.id == JUMP) then
        local pane = model.pane
        if not pane or #model.areas == 0 or (value.id == RIPPLE and model.jump) then return end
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
            model.jump = { start = model.time - (animating and 0 or JUMP_DURATION / 2),
                x = localX, y = localY, landX = localX + travel / pane.width, size = size }
        end
        startRipple(model, localX, localY, animating and 0.12 or 0.36)
        if animating then
            schedule.cancel(CLEAR_RIPPLE)
        else
            schedule.after(CLEAR_RIPPLE, 1200, { whenHidden = "pause" })
        end
        widget.invalidate()
        return
    end
    if value.kind == "schedule" and value.id == CLEAR_RIPPLE then
        model.pulseStart, model.jump = nil, nil
        widget.invalidate()
        return
    end
    if value.kind ~= "frame" or value.id ~= FRAME then return end

    model.time = model.time + math.min(100, value.deltaMs or 0) * 0.001
    if model.time >= model.nextPaint then
        model.nextPaint = model.time + 0.031
        local jump = model.jump
        if jump and model.time - jump.start >= JUMP_DURATION then
            model.jump = nil
            startRipple(model, jump.landX, jump.y, 0.10)
        end
        if model.pulseStart then
            local progress = (model.time - model.pulseStart) / RIPPLE_DURATION
            if progress >= 1 then
                model.pulseStart = nil
            elseif model.time >= model.nextUpload then
                model.nextUpload = model.time + 0.055
                resource.updateImage(model.image, ripplePixels(model, progress))
            end
        end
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
