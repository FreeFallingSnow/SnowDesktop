local scene = {}
local SIZE, CORNER = 192, 36
local EDGE = SIZE - CORNER
local SPAN = SIZE - CORNER * 2

local lakeLight = {
    { 0, 0x365F66 }, { 0.25, 0x84A8A1 }, { 0.54, 0xEEE9CB },
    { 0.78, 0x9EB3A9 }, { 1, 0x365F66 },
}

function scene.createWaterLight()
    local pixels = {}
    local stop = 1
    for index = 0, 95 do
        local offset = index / 95
        if offset > lakeLight[stop + 1][1] then stop = stop + 1 end
        local left, right = lakeLight[stop], lakeLight[stop + 1]
        local mix = (offset - left[1]) / (right[1] - left[1])
        local function channel(shift)
            local a, b = (left[2] >> shift) & 255, (right[2] >> shift) & 255
            return math.floor(a + (b - a) * mix + 0.5)
        end
        pixels[index + 1] = string.char(channel(16), channel(8), channel(0), 255)
    end
    return resource.createImage(96, 1, table.concat(pixels))
end

-- Clean water in the square artwork, leaving room around overhanging foliage.
-- Each row is { top, bottom, left, right } in source pixels.
local waterBands = {
    { 709, 800, 205, 1102 },
    { 800, 910, 181, 1230 },
    { 910, 995, 181, 1150 },
    { 995, 1075, 257, 1037 },
    { 1075, 1150, 350, 1115 },
    { 1150, 1254, 370, 1090 },
}

function scene.drawFrame(atlas, width, height, frame)
    -- Extend the straight sections under the corner tiles.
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

function scene.drawAir(atlas, pane, shoreline, seconds)
    local skyHeight = math.max(1, shoreline - pane.y)
    local mistHeight = math.min(50, skyHeight * 0.25)
    local mistDrift = math.sin(seconds * 0.23) * 0.12
    draw.imageRegion(atlas, 192, 28, 192, 36, pane.x + pane.width * (0.04 + mistDrift),
        shoreline - mistHeight * 0.86, pane.width * 0.70, mistHeight, 0.54)
    draw.imageRegion(atlas, 192, 28, 192, 36, pane.x + pane.width * (0.48 - mistDrift),
        shoreline - mistHeight * 0.68, pane.width * 0.68, mistHeight, 0.33)

    local birdSize = math.min(30, math.min(pane.width, pane.height) * 0.096)
    local lead = (seconds * 24 + pane.width * 0.72) % (pane.width + birdSize * 6) - birdSize * 2
    for index = 0, 3 do
        local phase = seconds * 6.2 + index * 0.57
        local wing = math.floor(phase) % 4
        local x = pane.x + lead - index * birdSize * 0.98
        local y = pane.y + skyHeight * (0.18 + index * 0.048) + math.sin(phase * 0.38) * birdSize * 0.24
        local size = birdSize * (1 - index * 0.105)
        draw.imageRegion(atlas, 192 + wing * 36, 0, 36, 24, x, y, size, size * 0.66, 0.83)
    end
end

function scene.waterAreas(crop, width, height, pane)
    local areas = {}
    local scaleX, scaleY = width / crop.width, height / crop.height
    for index, band in ipairs(waterBands) do
        local top = math.max(pane.y, (band[1] - crop.y) * scaleY)
        local bottom = math.min(pane.y + pane.height, (band[2] - crop.y) * scaleY)
        local left = math.max(pane.x, (band[3] - crop.x) * scaleX)
        local right = math.min(pane.x + pane.width, (band[4] - crop.x) * scaleX)
        if right > left and bottom > top then
            areas[#areas + 1] = { id = index, x = left, y = top, width = right - left, height = bottom - top }
        end
    end
    return areas
end

function scene.waterAt(areas, y)
    for _, area in ipairs(areas) do
        if y >= area.y and y < area.y + area.height then return area end
    end
end

function scene.waterLights(pane, areas)
    local lights = {}
    for index = 1, 15 do
        local depth = 0.08 + ((index * 37) % 81) / 100
        local y = pane.y + depth * pane.height
        local area = scene.waterAt(areas, y)
        if area then
            lights[#lights + 1] = {
                x = area.x + area.width * (0.09 + ((index * 29) % 68) / 100), y = y,
                drift = area.width * 0.015, length = area.width * (0.037 + depth * 0.090),
                thickness = math.min(0.65 + depth * 0.60, area.y + area.height - y),
                rate = 0.68 + depth * 0.48, phase = index * 1.9, opacity = (0.12 + depth * 0.20) * 0.5,
            }
        end
    end
    return lights
end

function scene.drawWaterLight(image, lights, seconds)
    for index, light in ipairs(lights) do
        local wave = math.sin(seconds * light.rate + light.phase)
        local x, opacity = light.x + light.drift * wave, (1 + wave) * light.opacity
        if index == 1 then
            draw.gradientRect(x, light.y, light.length, light.thickness, lakeLight, "horizontal", 0, opacity)
        else
            draw.imageFit(image, x, light.y, light.length, light.thickness, "fill", "center", opacity)
        end
    end
end

function scene.drawLeaves(atlas, pane, areas, seconds)
    local left, right = pane.x, pane.x + pane.width
    for _, area in ipairs(areas) do
        left, right = math.max(left, area.x), math.min(right, area.x + area.width)
    end
    local width = right - left
    if #areas == 0 or width < 8 then return end
    local size = math.min(width * 0.085, pane.height * 0.20, 22)
    for index = 0, 2 do
        local drift = seconds * (3.6 + index * 1.2)
        local x = left + (width * (0.16 + index * 0.31) + drift) % (width - size)
        local y = pane.y + pane.height * (0.65 + 0.12 * index) + math.sin(seconds + index * 2.6) * size * 0.12
        local leaf = math.floor(seconds * 1.7 + index) % 4
        draw.imageRegion(atlas, 192 + leaf * 20, 70, 20, 12, x, y, size, size * 0.6)
    end
end

function scene.drawFish(art, startX, landX, surfaceY, size, progress)
    if progress <= 0 or progress >= 1 then return end
    local direction = landX >= startX and 1 or -1
    local x = startX + (landX - startX) * progress
    local y = surfaceY - 4 * size * 1.35 * progress * (1 - progress)
    local angle = (progress - 0.5) * 1.9
    local forwardX, forwardY = math.cos(angle) * size * direction, math.sin(angle) * size
    local downX, downY = -math.sin(angle) * size * direction, math.cos(angle) * size
    local function px(u, v) return x + u * forwardX + v * downX end
    local function py(u, v) return y + u * forwardY + v * downY end
    local wag = math.sin(progress * 30) * 0.09

    draw.pushClip(art.x, art.y, art.width, surfaceY - art.y)
    draw.path({
        { op = "move", x = px(-0.37, 0), y = py(-0.37, 0) },
        { op = "line", x = px(-0.69, -0.20 + wag), y = py(-0.69, -0.20 + wag) },
        { op = "line", x = px(-0.64, 0.19 + wag), y = py(-0.64, 0.19 + wag) },
        { op = "close" },
        { op = "move", x = px(-0.28, -0.10), y = py(-0.28, -0.10) },
        { op = "line", x = px(-0.14, -0.30), y = py(-0.14, -0.30) },
        { op = "line", x = px(0.07, -0.14), y = py(0.07, -0.14) },
        { op = "close" },
    }, { fillColor = 0xA95E3B })
    draw.path({
        { op = "move", x = px(-0.44, 0), y = py(-0.44, 0) },
        { op = "cubic", x1 = px(-0.14, -0.25), y1 = py(-0.14, -0.25),
            x2 = px(0.27, -0.25), y2 = py(0.27, -0.25), x = px(0.49, -0.01), y = py(0.49, -0.01) },
        { op = "cubic", x1 = px(0.32, 0.23), y1 = py(0.32, 0.23),
            x2 = px(-0.13, 0.23), y2 = py(-0.13, 0.23), x = px(-0.44, 0), y = py(-0.44, 0) },
        { op = "close" },
    }, { fillColor = 0xD78D53, strokeColor = 0x593C32, thickness = math.max(0.75, size * 0.026) })
    draw.path({
        { op = "move", x = px(-0.28, 0.055), y = py(-0.28, 0.055) },
        { op = "quadratic", x1 = px(0.06, 0.14), y1 = py(0.06, 0.14), x = px(0.37, 0.052), y = py(0.37, 0.052) },
    }, { strokeColor = 0xF2CA88, thickness = math.max(0.70, size * 0.041) })
    draw.circle(px(0.30, -0.063), py(0.30, -0.063), size * 0.043, 0x352925)
    draw.circle(px(0.31, -0.075), py(0.31, -0.075), size * 0.015, 0xF9EDDB)
    draw.popClip()
end

local reedSpacings = { 0, 0.054, 0.119, 0.24, 0.287, 0.44, 0.595 }
local reedHeights = { 0.62, 0.95, 0.54, 0.79, 0.47, 0.66, 0.38 }

local function paintReedBank(pane, bankX, direction, seconds, density)
    local height = math.min(pane.height * 0.82, pane.width * 0.22)
    local ground = pane.y + pane.height + 2
    local stalks, leaves = {}, {}
    for index = 1, density do
        local x = bankX + direction * height * reedSpacings[index]
        local length = height * reedHeights[index]
        local wind = math.sin(seconds * 1.6 + index * 0.64) * 0.10
        local bend = (index % 3 == 0) and -0.13 or 0.22
        local sway = (bend + wind) * length * direction
        local top = ground - length
        stalks[#stalks + 1] = { op = "move", x = x, y = ground }
        stalks[#stalks + 1] = { op = "cubic", x1 = x, y1 = ground - length * 0.36,
            x2 = x + sway * 0.19, y2 = top + length * 0.18, x = x + sway, y = top }
        local lower = ground - length * 0.31
        local upper = ground - length * 0.67
        local bladeDirection = (index % 3 == 1) and direction or -direction
        local tip = x + bladeDirection * length * (0.19 + 0.025 * index)
        leaves[#leaves + 1] = { op = "move", x = x, y = lower }
        leaves[#leaves + 1] = { op = "quadratic", x1 = tip + sway * 0.35, y1 = lower - length * 0.30, x = tip, y = upper }
        leaves[#leaves + 1] = { op = "quadratic", x1 = tip - length * bladeDirection * 0.12,
            y1 = upper + length * 0.23, x = x, y = lower }
        leaves[#leaves + 1] = { op = "close" }
        if index == 2 or index == 4 or index == 6 then
            draw.line(x + sway, top + length * 0.03, x + sway * 1.11, top - length * 0.075,
                math.max(1.25, length * 0.061), 0x6F5940)
        end
    end
    draw.path(leaves, { fillColor = 0x33443A })
    draw.path(stalks, { strokeColor = 0x445745, thickness = math.max(0.8, height * 0.022) })
end

function scene.drawReeds(pane, seconds)
    if pane.width <= 12 or pane.height <= 12 then return end
    paintReedBank(pane, pane.x + pane.width * 0.025, 1, seconds, 7)
    paintReedBank(pane, pane.x + pane.width * 0.98, -1, seconds + 1.3, 6)
end

return scene
