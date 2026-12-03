local atlas = resource.image("scene")
local WIDTH, HEIGHT = 480, 288
local RIPPLE_SIZE = 64
local RIPPLE_DURATION = 1.24
local FRAME = "rain-window.frame"
local RIPPLE = "rain-window.ripple"
local CLEAR_RIPPLE = "rain-window.clear-ripple"

local night = { 0x080E27, 0x121D40, 0x353758, 0x69405D, 0x3E2F51, 0x131C31, 0x080E1A }
local dusk = { 0x17122E, 0x2C2849, 0x624765, 0x9A526A, 0x583958, 0x241B36, 0x100E1F }
local offsets = { 0, 0.23, 0.42, 0.54, 0.63, 0.82, 1 }
local rain = {}
for index = 1, 45 do
    rain[index] = {
        x = (index * 137) % 491,
        y = (index * 91) % 303,
        speed = 94 + (index * 31) % 120,
        size = 12 + (index * 17) % 21,
        frame = index % 8,
        opacity = 0.24 + (index % 7) * 0.09,
    }
end

local function mixColor(a, b, t)
    local r = math.floor(((a >> 16) & 255) * (1 - t) + ((b >> 16) & 255) * t + 0.5)
    local g = math.floor(((a >> 8) & 255) * (1 - t) + ((b >> 8) & 255) * t + 0.5)
    local blue = math.floor((a & 255) * (1 - t) + (b & 255) * t + 0.5)
    return (r << 16) | (g << 8) | blue
end

local function skyStops(seconds)
    local blend = (1 - math.cos(seconds * math.pi / 13)) * 0.5
    local stops = {}
    for index, position in ipairs(offsets) do
        stops[index] = { position, mixColor(night[index], dusk[index], blend) }
    end
    return stops
end

local function ripplePixels(model, progress)
    local radius = 3 + progress * 26
    local trail = radius - 5
    local fade = (1 - progress) ^ 0.65
    local values = model.pixelValues
    local colors = model.rippleColors
    for index, distance in ipairs(model.distances) do
        local offset = math.abs(distance - radius)
        local core = math.max(0, 1 - offset / 1.4)
        local halo = math.max(0, 1 - offset / 4)
        local echo = math.max(0, 1 - math.abs(distance - trail) / 2.1)
        local alpha = math.floor((165 * core + 64 * halo + 83 * echo) * fade)
        values[index] = colors[math.min(255, alpha)]
    end
    return table.concat(values)
end

local function setup()
    local model = {
        time = 0,
        nextPaint = 0,
        nextUpload = 0,
        rippleX = 285,
        rippleY = 222,
        pulseStart = -0.44,
        distances = {},
        rippleColors = {},
        pixelValues = {},
        geometry = { x = 0, y = 0, scale = 1 },
    }
    local center = (RIPPLE_SIZE - 1) * 0.5
    for y = 0, RIPPLE_SIZE - 1 do
        for x = 0, RIPPLE_SIZE - 1 do
            model.distances[#model.distances + 1] =
                math.sqrt((x - center) ^ 2 + (y - center) ^ 2)
        end
    end
    for alpha = 0, 255 do
        model.rippleColors[alpha] = string.char(105, 236, 255, alpha)
    end
    model.image = resource.createImage(RIPPLE_SIZE, RIPPLE_SIZE,
        ripplePixels(model, 0.44 / RIPPLE_DURATION))
    return model
end

local function render(_, model)
    local width, height = layout.contentWidth(), layout.contentHeight()
    local scale = math.min((width - 8) / WIDTH, (height - 8) / HEIGHT)
    if scale <= 0 then return end
    local x = (width - WIDTH * scale) / 2
    local y = (height - HEIGHT * scale) / 2
    model.geometry.x, model.geometry.y, model.geometry.scale = x, y, scale

    draw.gradientRect(x, y, WIDTH * scale, HEIGHT * scale, skyStops(model.time),
        "vertical", 17 * scale, 0.92)

    draw.pushClip(x + 7 * scale, y + 7 * scale, (WIDTH - 14) * scale, (HEIGHT - 14) * scale)
    draw.imageRegion(atlas, 0, 0, WIDTH, HEIGHT, x, y, WIDTH * scale, HEIGHT * scale)

    local transitX = (model.time * 64 + 143) % 550 - 35
    local transitFrame = math.floor(model.time * 12) % 8
    draw.imageRegion(atlas, WIDTH + transitFrame * 52, 48, 52, 24,
        x + transitX * scale, y + 150 * scale, 60 * scale, 16 * scale, 0.82)

    if model.pulseStart then
        draw.imageFit(model.image,
            x + (model.rippleX - 69) * scale, y + (model.rippleY - 46) * scale,
            138 * scale, 92 * scale, "fill")
    end

    local rainFrame = math.floor(model.time * 12)
    for _, drop in ipairs(rain) do
        local travel = model.time * drop.speed + drop.y
        local rainX = (drop.x - travel * 0.28) % 510 - 15
        local rainY = travel % 316 - 14
        local sprite = (drop.frame + rainFrame) % 8
        draw.imageRegion(atlas, WIDTH + sprite * 52, 0, 52, 48,
            x + rainX * scale, y + rainY * scale, drop.size * scale, drop.size * scale, drop.opacity)
    end
    draw.popClip()

    draw.strokeRect(x + scale, y + scale, (WIDTH - 2) * scale, (HEIGHT - 2) * scale,
        0x829FC8, 16 * scale, 1.2 * scale, 0.47)
    draw.strokeRect(x + 5 * scale, y + 5 * scale, (WIDTH - 10) * scale, (HEIGHT - 10) * scale,
        0x739BC8, 13 * scale, scale, 0.17)
    draw.line(x + 21 * scale, y + 5 * scale, x + 128 * scale, y + 5 * scale,
        1.15 * scale, 0xC0E9FF, 0.50)
    draw.line(x + 352 * scale, y + (HEIGHT - 5) * scale,
        x + 459 * scale, y + (HEIGHT - 5) * scale, 1.15 * scale, 0xE4A3DD, 0.47)

    interaction.region({
        key = "window",
        shape = { type = "roundedRect", x = x, y = y,
            width = WIDTH * scale, height = HEIGHT * scale, radius = 17 * scale },
        cursor = "hand",
        focusable = true,
        tabIndex = 0,
        events = {
            click = { id = RIPPLE },
            pointerEnter = { id = RIPPLE },
        },
        accessibility = { role = "button", label = l10n.tr("lua_widget.neon_rain_window.ripple") },
    })
end

local function event(_, model, value)
    if value.kind == "visibility" then
        if value.visible then animation.requestFrame(FRAME) end
        return
    end
    if value.kind == "action" and value.id == RIPPLE then
        local geometry = model.geometry
        if value.source == "keyboard" or type(value.x) ~= "number" or type(value.y) ~= "number" then
            model.rippleX, model.rippleY = WIDTH / 2, HEIGHT / 2
        else
            model.rippleX = math.max(12, math.min(WIDTH - 12, (value.x - geometry.x) / geometry.scale))
            model.rippleY = math.max(12, math.min(HEIGHT - 12, (value.y - geometry.y) / geometry.scale))
        end
        local animating = animation.requestFrame(FRAME)
        local progress = animating and 0.12 or 0.34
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
    setup = setup,
    render = render,
    event = event,
})
