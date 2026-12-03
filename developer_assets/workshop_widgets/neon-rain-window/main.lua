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
local FRAME = "lake-window.frame"
local RIPPLE = "lake-window.ripple"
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
    draw.pushClip(art.x, art.y, art.width, art.height)
    if pane.height > 0 then
        draw.pushClip(pane.x, pane.y, pane.width, pane.height)
        scenery.drawLake(lake, atlas, crop, width, height, pane, SHORE_Y, model.time)
        if model.pulseStart then
            local centerX = pane.x + pane.width * model.rippleX
            local centerY = pane.y + pane.height * model.rippleY
            local size = math.min(width * 0.36, height * 0.56)
            draw.imageFit(model.image, centerX - size / 2, centerY - size * 0.23,
                size, size * 0.46, "fill")
        end
        draw.popClip()
    end
    scenery.drawAir(atlas, art, waterY, model.time)
    scenery.drawReeds(pane, model.time)
    draw.popClip()
    scenery.drawFrame(atlas, width, height, frame)

    if pane.height > 0 then
        model.pane = pane
        interaction.region({
            key = "water",
            shape = { type = "rect", x = pane.x, y = pane.y, width = pane.width, height = pane.height },
            cursor = "hand",
            focusable = true,
            tabIndex = 0,
            events = { click = { id = RIPPLE }, pointerEnter = { id = RIPPLE } },
            accessibility = { role = "button", label = l10n.tr("lua_widget.neon_rain_window.ripple") },
        })
    else
        model.pane = nil
    end
end

local function event(_, model, value)
    if value.kind == "visibility" then
        if value.visible then animation.requestFrame(FRAME) end
        return
    end
    if value.kind == "action" and value.id == RIPPLE then
        local pane = model.pane
        if not pane then return end
        if value.source == "keyboard" or type(value.x) ~= "number" or type(value.y) ~= "number" then
            model.rippleX, model.rippleY = 0.5, 0.5
        else
            model.rippleX = clamp((value.x - pane.x) / pane.width, 0, 1)
            model.rippleY = clamp((value.y - pane.y) / pane.height, 0, 1)
        end
        local animating = animation.requestFrame(FRAME)
        local progress = animating and 0.12 or 0.36
        model.pulseStart = model.time - progress * RIPPLE_DURATION
        model.nextUpload = model.time + 0.055
        resource.updateImage(model.image, ripplePixels(model, progress))
        if animating then
            schedule.cancel(CLEAR_RIPPLE)
        else
            schedule.after(CLEAR_RIPPLE, 1200, { whenHidden = "pause" })
        end
        widget.invalidate()
        return
    end
    if value.kind == "schedule" and value.id == CLEAR_RIPPLE then
        model.pulseStart = nil
        widget.invalidate()
        return
    end
    if value.kind ~= "frame" or value.id ~= FRAME then return end

    model.time = model.time + math.min(100, value.deltaMs or 0) * 0.001
    if model.time >= model.nextPaint then
        model.nextPaint = model.time + 0.031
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
