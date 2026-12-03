-- snowwidget: allow-full-surface-content
local lake = resource.image("lake")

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

local inwardWood = {
    { 0, 0x3A2B22 }, { 0.12, 0x946B4D }, { 0.64, 0x76533C },
    { 0.86, 0x5C3D2D }, { 1, 0x2A1E18 },
}
local outwardWood = {
    { 0, 0x2A1E18 }, { 0.14, 0x5C3D2D }, { 0.36, 0x76533C },
    { 0.88, 0x946B4D }, { 1, 0x3A2B22 },
}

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

local function drawWindowFrame(width, height, frame)
    draw.gradientRect(0, 0, width, frame, inwardWood, "vertical")
    draw.gradientRect(0, height - frame, width, frame, outwardWood, "vertical")
    draw.gradientRect(0, frame, frame, height - frame * 2, inwardWood, "horizontal")
    draw.gradientRect(width - frame, frame, frame, height - frame * 2, outwardWood, "horizontal")
end

local function drawLakeShimmers(width, waterY, lakeHeight, seconds)
    for index = 1, 12 do
        local depth = 0.08 + ((index * 37) % 81) / 100
        local phase = seconds * (0.68 + depth * 0.48) + index * 1.9
        local x = width * (0.12 + ((index * 29) % 70) / 100) + math.sin(phase) * width * 0.012
        local y = waterY + depth * lakeHeight
        local length = width * (0.019 + depth * 0.038)
        local opacity = (0.5 + 0.5 * math.sin(phase)) * (0.10 + depth * 0.12)
        draw.line(x, y, x + length, y, 0.75, 0xE9ECE0, opacity)
    end
end

local function ripplePixels(model, progress)
    local radius = 3 + progress * 26
    local trail = radius - 5
    local fade = (1 - progress) ^ 0.65
    local values = model.pixelValues
    local colors = model.rippleColors
    for index, distance in ipairs(model.distances) do
        local offset = math.abs(distance - radius)
        local core = math.max(0, 1 - offset / 1.2)
        local halo = math.max(0, 1 - offset / 3.1)
        local echo = math.max(0, 1 - math.abs(distance - trail) / 1.65)
        local alpha = math.floor((175 * core + 42 * halo + 70 * echo) * fade)
        values[index] = colors[math.min(255, alpha)]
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
        model.rippleColors[alpha] = string.char(227, 244, 236, alpha)
    end
    model.image = resource.createImage(RIPPLE_SIZE, RIPPLE_SIZE,
        ripplePixels(model, 0.48 / RIPPLE_DURATION))
    return model
end

local function render(_, model)
    local width, height = layout.width(), layout.height()
    if width <= 0 or height <= 0 then return end
    local frame = math.min(15, math.min(width, height) * 0.046)
    local cropX, cropY, cropWidth, cropHeight = coverCrop(width, height)
    draw.imageRegion(lake, cropX, cropY, cropWidth, cropHeight, 0, 0, width, height)

    local waterY = clamp((SHORE_Y - cropY) / cropHeight * height, frame, height - frame)
    local lakeWidth = width - frame * 2
    local lakeHeight = height - frame - waterY
    if lakeHeight > 0 then
        draw.pushClip(frame, waterY, lakeWidth, lakeHeight)
        drawLakeShimmers(width, waterY, lakeHeight, model.time)
        if model.pulseStart then
            local centerX = frame + lakeWidth * model.rippleX
            local centerY = waterY + lakeHeight * model.rippleY
            local size = math.min(width * 0.34, height * 0.54)
            draw.imageFit(model.image, centerX - size / 2, centerY - size * 0.23,
                size, size * 0.46, "fill")
        end
        draw.popClip()

        model.pane = { x = frame, y = waterY, width = lakeWidth, height = lakeHeight }
        interaction.region({
            key = "water",
            shape = { type = "rect", x = frame, y = waterY, width = lakeWidth, height = lakeHeight },
            cursor = "hand",
            focusable = true,
            tabIndex = 0,
            events = { click = { id = RIPPLE }, pointerEnter = { id = RIPPLE } },
            accessibility = { role = "button", label = l10n.tr("lua_widget.neon_rain_window.ripple") },
        })
    else
        model.pane = nil
    end
    drawWindowFrame(width, height, frame)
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
