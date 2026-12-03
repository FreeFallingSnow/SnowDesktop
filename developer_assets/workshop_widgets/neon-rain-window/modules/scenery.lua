local scene = {}
local CORNER = 36
local EDGE = 192 - CORNER
local SPAN = 192 - CORNER * 2

-- Moving sprites have transparent gutters so fractional draws cannot sample the frame or adjacent poses.
local MOTION_X = 196
local BIRD_Y, BIRD_STRIDE = 4, 20
local MIST_Y, GLINT_Y = 20, 42
local FISH_Y, FISH_STRIDE_X, FISH_STRIDE_Y = 54, 34, 30

local lakeLight = {
    { 0, 0x3A5863 }, { 0.23, 0x3A5863 }, { 0.231, 0x71828A },
    { 0.39, 0x71828A }, { 0.391, 0xA999A6 }, { 0.50, 0xA999A6 },
    { 0.501, 0xE7BDA5 }, { 0.61, 0xE7BDA5 }, { 0.611, 0xA999A6 },
    { 0.75, 0xA999A6 }, { 0.751, 0x71828A }, { 0.87, 0x71828A },
    { 0.871, 0x3A5863 }, { 1, 0x3A5863 },
}

local function snap(value, pixel)
    return math.floor(value / pixel + 0.5) * pixel
end

function scene.drawLandscape(lake, crop, width, height, tileSize, from, to, fade)
    local x = crop.x + ((from - 1) % 2) * tileSize
    local y = crop.y + ((from - 1) // 2) * tileSize
    draw.imageRegion(lake, x, y, crop.width, crop.height, 0, 0, width, height)
    if fade > 0 then
        x = crop.x + ((to - 1) % 2) * tileSize
        y = crop.y + ((to - 1) // 2) * tileSize
        draw.imageRegion(lake, x, y, crop.width, crop.height, 0, 0, width, height, fade)
    end
end

function scene.drawFrame(atlas, width, height, frame)
    -- Extend the straight sections behind the four diagonal corner joints.
    local start = frame - 1
    local spanWidth, spanHeight = width - start * 2, height - start * 2
    draw.imageRegion(atlas, CORNER, 0, SPAN, CORNER, start, 0, spanWidth, frame)
    draw.imageRegion(atlas, CORNER, EDGE, SPAN, CORNER, start, height - frame, spanWidth, frame)
    draw.imageRegion(atlas, 0, CORNER, CORNER, SPAN, 0, start, frame, spanHeight)
    draw.imageRegion(atlas, EDGE, CORNER, CORNER, SPAN, width - frame, start, frame, spanHeight)
    draw.imageRegion(atlas, 0, 0, CORNER, CORNER, 0, 0, frame, frame)
    draw.imageRegion(atlas, EDGE, 0, CORNER, CORNER, width - frame, 0, frame, frame)
    draw.imageRegion(atlas, 0, EDGE, CORNER, CORNER, 0, height - frame, frame, frame)
    draw.imageRegion(atlas, EDGE, EDGE, CORNER, CORNER, width - frame, height - frame, frame, frame)
end

local function drawBirdPair(atlas, x, y, pixel, size, spacingX, spacingY, phase)
    for index = 0, 1 do
        local wingPhase = phase + index * 0.63
        local width = math.max(pixel, snap(size * (1 - index * 0.09), pixel))
        local birdX = snap(x - index * spacingX, pixel)
        local birdY = snap(y + index * spacingY + math.sin(wingPhase * 0.36) * pixel * 2, pixel)
        draw.imageRegion(atlas, MOTION_X + (math.floor(wingPhase) % 4) * BIRD_STRIDE, BIRD_Y, 16, 10,
            birdX, birdY, width, width * 0.625)
    end
end

function scene.drawAir(atlas, art, shoreline, seconds, pixel, flights, light)
    local skyHeight = math.max(1, shoreline - art.y)
    local mistHeight = math.min(16 * pixel, skyHeight * 0.23)
    local mistDrift = math.sin(seconds * 0.19) * 0.12
    draw.imageRegion(atlas, MOTION_X, MIST_Y, 164, 16,
        snap(art.x + art.width * (0.09 + mistDrift), pixel), snap(shoreline - mistHeight * 1.36, pixel),
        art.width * 0.65, mistHeight, 0.62 * light)
    local birdSize = math.min(10 * pixel, math.min(art.width, art.height) * 0.050)
    local spacingY = skyHeight * 0.046
    local patrol = (seconds * 22 + art.width * 0.71) % (art.width + birdSize * 5) - birdSize * 2
    drawBirdPair(atlas, art.x + patrol, art.y + skyHeight * 0.24, pixel,
        birdSize, birdSize * 0.92, spacingY, seconds * 6.2)

    birdSize = birdSize * 1.28
    for _, flight in ipairs(flights) do
        local age = seconds - flight.start
        local progress = math.max(0, math.min(1, age / flight.duration))
        local startX = art.width * flight.x
        local endX = flight.heading > 0 and art.width + birdSize * 3 or -birdSize * 3
        local travel = progress + math.sin(progress * math.pi) * 0.14
        local lead = startX + (endX - startX) * travel
        local altitude = math.max(pixel * 3, math.min(art.height * flight.y, skyHeight * 0.83) - pixel * 2)
        local rise = math.min(skyHeight * 0.27 * flight.lift, altitude - pixel * 2)
        drawBirdPair(atlas, art.x + lead, art.y + altitude - rise * progress * (2 - progress), pixel,
            birdSize, flight.heading * birdSize * 0.92, spacingY, age * 11)
    end
end

function scene.drawWaterLight(atlas, pane, seconds, pixel, light)
    if pane.height < pixel * 8 then return end
    for index = 1, 6 do
        local depth = 0.09 + ((index * 37) % 77) / 100
        local wave = math.sin(seconds * (0.78 + depth * 0.42) + index * 1.9)
        local x = snap(pane.x + pane.width * (0.12 + ((index * 29) % 66) / 100 + wave * 0.018), pixel)
        local y = snap(pane.y + depth * pane.height, pixel)
        local width = math.max(pixel, snap(pane.width * (0.032 + depth * 0.071), pixel))
        local opacity = (1 + wave) * 0.12 * light
        if index == 1 then
            draw.gradientRect(x, y, width, pixel, lakeLight, "horizontal", 0, opacity)
        else
            draw.imageRegion(atlas, MOTION_X, GLINT_Y, 32, 1, x, y, width, pixel, opacity)
        end
    end
end

function scene.drawFish(atlas, art, startX, landX, surfaceY, size, progress, pixel)
    if progress <= 0 or progress >= 1 then return end
    local centerX = startX + (landX - startX) * progress
    local centerY = surfaceY - 4 * size * 1.32 * progress * (1 - progress)
    local pose = math.min(5, math.floor(progress * 6))
    local row = landX >= startX and FISH_Y or FISH_Y + FISH_STRIDE_Y
    local width = math.max(pixel, snap(size * 1.30, pixel))
    local height = width * 26 / 30
    draw.pushClip(art.x, art.y, art.width, surfaceY - art.y)
    draw.imageRegion(atlas, MOTION_X + pose * FISH_STRIDE_X, row, 30, 26,
        snap(centerX - width * 0.5, pixel), snap(centerY - height * 0.47, pixel), width, height)
    draw.popClip()
end

return scene
