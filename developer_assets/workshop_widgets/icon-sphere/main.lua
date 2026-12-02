local FRAME = "sphere.spin"
local GOLDEN_ANGLE = math.pi * (3 - math.sqrt(5))
local colors = { 0x277CC1, 0xBB6953, 0x437E73, 0x7965A2, 0x437B9E, 0x986232 }
local glyphs = { 0xF07B, 0xF15C, 0xF001, 0xF03E, 0xF0AC, 0xF073 }

local function readCollection(model, preview)
    local items = model.collection:items()
    local count = preview and #items == 0 and 23 or #items
    model.points = {}
    for i = 1, count do
        local y = 1 - 2 * (i - 0.5) / count
        local ring = math.sqrt(1 - y * y)
        local angle = (i - 1) * GOLDEN_ANGLE
        model.points[i] = {
            item = items[i], index = i,
            x = count == 1 and 0 or ring * math.sin(angle), y = y,
            z = count == 1 and 1 or ring * math.cos(angle),
        }
    end
end

local function setup(context)
    local model = { collection = slots.collection("favorites"), yaw = 0, pitch = 0,
        speedX = 0, speedY = 0, projected = {}, preview = context.preview }
    readCollection(model, context.preview)
    return model
end

local function project(model, cx, cy, radius)
    local sy, cyaw = math.sin(model.yaw), math.cos(model.yaw)
    local sp, cp = math.sin(model.pitch), math.cos(model.pitch)
    local result = {}
    for _, p in ipairs(model.points) do
        local x = p.x * cyaw + p.z * sy
        local z = p.z * cyaw - p.x * sy
        local y, depth = p.y * cp - z * sp, z * cp + p.y * sp
        local perspective = 3.5 / (3.5 - depth)
        local base = math.min(0.52, 1.76 / math.sqrt(#model.points))
        result[#result + 1] = { point = p, depth = depth, x = cx + x * radius * perspective,
            y = cy + y * radius * perspective, size = radius * base * perspective }
    end
    table.sort(result, function(a, b)
        if a.depth == b.depth then return a.point.index < b.point.index end
        return a.depth < b.depth
    end)
    model.projected = result
end

local function iconAt(model, x, y)
    for i = #model.projected, 1, -1 do
        local p = model.projected[i]
        if math.abs(x - p.x) <= p.size / 2 and math.abs(y - p.y) <= p.size / 2 then
            return p.point.item
        end
    end
end

local function render(_, model)
    local w, h = layout.width(), layout.height()
    local short = math.min(w, h)
    if short < 2 then return end
    local fg = widget.theme().contentTheme == 1 and 0x182E43 or 0xF5FAFF
    local footer = math.min(h * 0.25, short * 0.18)
    local cx, cy = w / 2, (h - footer) * 0.50
    local radius = math.min(w * 0.39, (h - footer) * 0.39)
    model.radius = radius
    project(model, cx, cy, radius)
    if #model.projected == 0 then
        draw.text(cx, cy, l10n.tr("lua_widget.icon_sphere.drop"), short * 0.066, fg,
            w * 0.9, true, true, h * 0.3, 1, nil, {x="center", y="center"})
    end
    for _, p in ipairs(model.projected) do
        local item = p.point.item
        local alpha = 0.24 + (p.depth + 1) * 0.38
        local size = p.size
        local left, top = p.x - size / 2, p.y - size / 2
        if item and item.availability == "unavailable" then alpha = alpha * 0.45 end
        if item then
            draw.icon(item.reference, left, top, size, alpha)
        else
            local index = (p.point.index - 1) % #colors + 1
            draw.rect(left, top, size, size, colors[index], size * 0.23, alpha)
            draw.glyph(utf8.char(glyphs[index]), p.x, p.y, size * 0.58, 0xFFFFFF, "fa", alpha)
        end
    end
    local openLabel = l10n.tr("lua_widget.icon_sphere.open")
    if interaction.isHovered("globe") or interaction.isHovered("collection") then
        draw.text(cx, h - footer * 0.55, openLabel, short * 0.07, fg, w * 0.95,
            false, true, footer, 1, nil, {x="center", y="center"})
    end
    interaction.region({
        key = "globe", shape = {type="rect", x=0, y=0, width=w, height=h-footer},
        cursor = "hand", capturePointer = true,
        events = { pointerEnter={id="hover"}, pointerLeave={id="hover"},
            pointerDown={id="down"}, pointerMove={id="move"}, pointerUp={id="up"},
            wheel={id="wheel"}, click={id="select"} },
        accessibility = { role="button", label=l10n.tr("lua_widget.icon_sphere.name") },
    })
    interaction.region({
        key="collection", shape={type="rect", x=0, y=h-footer, width=w, height=footer},
        cursor="hand", events={pointerEnter={id="hover"}, pointerLeave={id="hover"},
            click={id="expand"}}, focusable=true,
        accessibility={role="button", label=openLabel},
    })
end

local function stop(model)
    model.speedX, model.speedY = 0, 0
    animation.cancelFrame(FRAME)
end

local function event(_, model, e)
    if e.kind == "slot.changed" then
        readCollection(model, model.preview)
        widget.invalidate()
    elseif e.kind == "frame" and e.id == FRAME then
        local dt = math.min(50, e.deltaMs or 0)
        model.yaw = model.yaw + model.speedX * dt
        model.pitch = model.pitch + model.speedY * dt
        local decay = math.exp(-dt / 180)
        model.speedX, model.speedY = model.speedX * decay, model.speedY * decay
        widget.invalidate()
        if math.abs(model.speedX) + math.abs(model.speedY) > 0.00006 then animation.requestFrame(FRAME) end
    elseif e.kind == "action" then
        if e.id == "hover" then
            widget.invalidate()
        elseif e.id == "expand" then
            model.collection:open()
        elseif e.id == "down" then
            stop(model)
            model.drag = {x=e.x, y=e.y, startX=e.x, startY=e.y, last=time.monotonic()}
            model.moved = false
        elseif e.id == "move" and model.drag then
            if not interaction.isPressed("globe") then
                model.drag = nil
                return
            end
            local drag = model.drag
            local now = time.monotonic()
            local dx, dy = e.x - drag.x, e.y - drag.y
            if math.abs(e.x - drag.startX) + math.abs(e.y - drag.startY) < 4 and not model.moved then return end
            model.moved = true
            local scale = 1 / math.max(1, model.radius)
            model.yaw, model.pitch = model.yaw + dx * scale, model.pitch - dy * scale
            local dt = math.max(10, now - drag.last)
            model.speedX = math.max(-0.012, math.min(0.012, dx * scale / dt))
            model.speedY = math.max(-0.012, math.min(0.012, -dy * scale / dt))
            drag.x, drag.y, drag.last = e.x, e.y, now
            widget.invalidate()
        elseif e.id == "up" then
            if model.drag and model.moved and time.monotonic() - model.drag.last < 100 then
                animation.requestFrame(FRAME)
            end
            model.drag = nil
        elseif e.id == "wheel" then
            local step = math.max(-1, math.min(1, (e.delta or 0) / 120)) * 0.28
            model.yaw = model.yaw + step
            model.speedX, model.speedY = step / 90, 0
            animation.requestFrame(FRAME)
            widget.invalidate()
        elseif e.id == "select" then
            if model.moved and e.source ~= "keyboard" then return end
            local item = e.source ~= "keyboard" and iconAt(model, e.x, e.y)
            if item and item.availability == "available" then
                local name = item.kind == "app.reference" and "app.launch" or "shell.openItem"
                task.start(name, {ref=item.reference})
            else
                model.collection:open()
            end
        end
    end
end

return widget.define({
    name = l10n.tr("lua_widget.icon_sphere.name"), useCustomStyle = true,
    followPersonalizationDefault = false, showTitle = false, bg = 0, border = 0,
    alpha = 0, borderAlpha = 0, gradientEndA = 0, glassEnabled = false, acrylicEnabled = false,
    settings = { presets = {{
        id = "transparent", label = l10n.tr("lua_widget.icon_sphere.transparent"), default = true,
        values = {followPersonalization=false, bg=0, border=0, alpha=0, borderAlpha=0,
            gradientEndA=0, glassEnabled=false, acrylicEnabled=false, __contentTheme=0},
    }} },
    setup = setup, render = render, event = event,
})
