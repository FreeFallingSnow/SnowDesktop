local FRAME = "sphere.spin"
local LAUNCH_FRAME = "sphere.launch"
local launchKeyframes = {
    {time=0, scale=0.96},
    {time=36, scale=0.86}, {time=148, scale=1},
    {time=178, scale=0.91}, {time=260, scale=1},
    {time=285, scale=0.95}, {time=350, scale=1},
}
local LAUNCH_MS = launchKeyframes[#launchKeyframes].time
local GROUP_SCROLL = "group.scroll"
local GROUP_TRANSITION_MS = 210
local GROUP_CONFIRM_TIMEOUT_MS = 2000
local CAMERA_DISTANCE = 3.5
local WHEEL_ANGLE = math.rad(28) -- travel supplied by one wheel detent
local WHEEL_MAX_BUFFER = 3 * WHEEL_ANGLE
local WHEEL_PASS_ANGLE = math.rad(11)
local colors = { 0x277CC1, 0xBB6953, 0x437E73, 0x7965A2, 0x437B9E, 0x986232 }
local glyphs = { 0xF07B, 0xF15C, 0xF001, 0xF03E, 0xF0AC, 0xF073 }
local MIN_ICON_SIZE, MAX_ICON_SIZE = 50, 200
local sizePresets = {50, 75, 100, 125, 150, 200}
local desktopAppearance = {desktopAppearance = true}
local rearAppearance = {desktopAppearance = true, backdropPass = "rear"}
local sampleAppearance = {desktopAppearance = true, backdropPass = "sample"}
local depthAppearance = {desktopAppearance = true, backdropPass = "depth"}

local function iconSizePercent()
    local saved = tonumber(storage.get("iconSizePercent")) or 100
    return math.max(MIN_ICON_SIZE, math.min(MAX_ICON_SIZE, math.floor(saved/5 + 0.5)*5))
end

local function refreshIconSize(model)
    local percent = iconSizePercent()
    if model.iconSizePercent == percent then return end
    model.iconSizePercent = percent
    model.projectionDirty = true
    widget.invalidate()
end

local function iconAppearanceOptions(model)
    if not model.canBeautify then return end
    local value = storage.get("nativeIconAppearance")
    if value ~= "0" and value ~= false then return desktopAppearance end
end

local function refreshIconAppearance(model)
    local appearance = iconAppearanceOptions(model)
    if model.iconAppearance == appearance then return end
    model.iconAppearance = appearance
    widget.invalidate()
end

local function orderedPosition(i, count, outward, twist)
    if count == 1 then return 0, 0, 1 end
    if count <= 6 then
        -- A single tilted ring leaves even two entries separately visible.
        local angle = 2*math.pi*(i-1)/count
        local along = math.sqrt(0.84)*math.cos(angle)
        return math.sqrt(0.84)*math.sin(angle), 0.6*along-0.32, 0.8*along+0.24
    end
    -- Two interleaved spirals join at the poles to make a closed walk.
    local returning = i > outward
    local t = returning and (count-i+1)/(count-outward) or (i-1)/outward
    local z = 1-2*t
    local ring = math.sqrt(1-z*z)
    local angle = twist*math.acos(z) + (returning and math.pi or 0)
    return ring*math.cos(angle), ring*math.sin(angle), z
end

local function readCollection(model, preview)
    local revision, items = widget.collectionItems(model.revision)
    if not items then return end
    model.revision = revision
    model.wheel = nil
    local count = preview and #items == 0 and 23 or #items
    model.points, model.projected = {}, {}
    model.projectionDirty = true
    model.iconScale = count > 0 and math.min(0.52, 1.76 / math.sqrt(count)) or 0
    local outward = math.ceil(count/2)
    local twist = math.sqrt(math.pi*count)/2
    local keepSelection = false
    for i = 1, count do
        if items[i] and items[i].reference == model.selectedRef then keepSelection = true end
        local x, y, z = orderedPosition(i, count, outward, twist)
        model.points[i] = {
            item = items[i], index = i,
            x = x, y = y, z = z,
        }
        model.projected[i] = {point=model.points[i]}
    end
    if not keepSelection then model.selectedRef, model.clickedRef = nil, nil end
    return true
end

local function setup(context)
    local model = { axes = {{x=1,y=0,z=0}, {x=0,y=1,z=0}, {x=0,y=0,z=1}},
        points = {}, projected = {}, preview = context.preview, iconScale = 0, iconSizePercent = iconSizePercent(),
        canShowTooltip = not context.preview and widget.hasFeature("interaction.tooltip"),
        canAnchorTooltip = widget.hasFeature("interaction.tooltip.anchor"),
        canSwitchGroup = not context.preview and widget.hasFeature("collection.renderer.groupSources"),
        canBeautify = not context.preview and widget.hasFeature("draw.icon.desktopAppearance"),
        canSampleRear = not context.preview and widget.hasFeature("draw.icon.sceneBackdrop"),
        canSampleDepth = not context.preview and widget.hasFeature("draw.icon.depthBackdrop") }
    model.iconAppearance = iconAppearanceOptions(model)
    return model
end

local function rotate(model, axis, angle)
    model.projectionDirty = true
    local c, s = math.cos(angle), math.sin(angle)
    for _, v in ipairs(model.axes) do
        local parallel = (axis.x*v.x + axis.y*v.y + axis.z*v.z) * (1-c)
        v.x, v.y, v.z =
            c*v.x + s*(axis.y*v.z - axis.z*v.y) + parallel*axis.x,
            c*v.y + s*(axis.z*v.x - axis.x*v.z) + parallel*axis.y,
            c*v.z + s*(axis.x*v.y - axis.y*v.x) + parallel*axis.z
    end
end

local function position(p, a, b, c)
    return p.x*a.x + p.y*b.x + p.z*c.x, p.x*a.y + p.y*b.y + p.z*c.y, p.x*a.z + p.y*b.z + p.z*c.z
end

local function depthOrder(a, b)
    if a.depth == b.depth then return a.point.index < b.point.index end
    return a.depth < b.depth
end

local function project(model, cx, cy, radius, iconSize, yaw)
    if not model.projectionDirty and cx == model.cx and cy == model.cy and radius == model.radius and yaw == model.yaw then
        return
    end
    model.cx, model.cy, model.radius, model.yaw = cx, cy, radius, yaw
    local a, b, c = table.unpack(model.axes)
    local cosine, sine = math.cos(yaw), math.sin(yaw)
    for _, row in ipairs(model.projected) do
        local x, y, depth = position(row.point, a, b, c)
        x, depth = cosine*x + sine*depth, cosine*depth - sine*x
        local perspective = CAMERA_DISTANCE / (CAMERA_DISTANCE - depth)
        row.x, row.y = cx + x*radius*perspective, cy + y*radius*perspective
        row.depth, row.size = depth, iconSize*perspective
    end
    table.sort(model.projected, depthOrder)
    model.projectionDirty = false
end

local function iconAt(model, x, y)
    for i = #model.projected, 1, -1 do
        local p = model.projected[i]
        local dx, dy = x - p.x, y - p.y
        local hitRadius = p.size * 0.40
        if dx*dx + dy*dy <= hitRadius*hitRadius then
            return p
        end
    end
end

local function sphereMoving(model)
    return model.groupTransition or (model.drag and model.moved) or model.spin or
        (model.wheel and model.wheel.travel > 0)
end

local function hideTooltip(model)
    if model.tooltip then
        model.tooltip = nil
        widget.invalidate()
    end
end

local function hoveredItem(model)
    if not model.canShowTooltip or not model.hoverX or sphereMoving(model) then return end
    if not interaction.isHovered("globe") then return end
    local hit = iconAt(model, model.hoverX, model.hoverY)
    local item = hit and hit.point.item
    if item and item.title and item.title ~= "" then return hit end
end

local function trackHover(model, x, y)
    if not model.canShowTooltip then return end
    model.hoverX, model.hoverY = x, y
    local hovered = hoveredItem(model)
    if hovered == model.tooltip then return end
    model.tooltip = hovered
    widget.invalidate()
end

-- Intersect the pointer's camera ray with the sphere used by project().
-- Beyond its silhouette the grabbed point stays on the nearest rim.
local function surfacePoint(model, x, y)
    local d = CAMERA_DISTANCE
    local u, v = (x-model.cx)/model.radius, (y-model.cy)/model.radius
    local squared = u*u + v*v
    local rimSquared = d*d/(d*d-1)
    if squared > rimSquared then
        local scale = math.sqrt(rimSquared/squared)
        u, v, squared = u*scale, v*scale, rimSquared
    end
    local root = math.sqrt(math.max(0, d*d - (d*d-1)*squared))
    local t = (d*d-1) / (d*d + root)
    return {x=u*t, y=v*t, z=d*(1-t)}
end

local function rotationBetween(from, to)
    local x = from.y*to.z - from.z*to.y
    local y = from.z*to.x - from.x*to.z
    local z = from.x*to.y - from.y*to.x
    local sine = math.sqrt(x*x + y*y + z*z)
    local cosine = from.x*to.x + from.y*to.y + from.z*to.z
    local angle = math.atan(sine, cosine)
    if sine < 1e-8 then
        if cosine > 0 then return nil, 0 end
        -- At opposite points any perpendicular axis carries the grab across.
        x, y, z = -from.y, from.x, 0
        if x*x + y*y < 1e-12 then x, y, z = 0, -from.z, from.y end
        sine = math.sqrt(x*x + y*y + z*z)
    end
    return {x=x/sine, y=y/sine, z=z/sine}, angle
end

local function nearestIndex(model, x, y)
    local hit = iconAt(model, x, y)
    if hit and hit.depth >= 1/CAMERA_DISTANCE then return hit.point.index end
    local target = surfacePoint(model, x, y)
    local index, closest = 1, -math.huge
    local a, b, c = table.unpack(model.axes)
    for _, p in ipairs(model.points) do
        local px, py, pz = position(p,a,b,c)
        local dot = px*target.x + py*target.y + pz*target.z
        if dot > closest then index, closest = p.index, dot end
    end
    return index
end

local function applyDrag(model)
    local drag = model.drag
    if not drag or not drag.pending then return end
    drag.pending = false
    local anchor = surfacePoint(model, drag.x, drag.y)
    local axis, angle = rotationBetween(drag.anchor, anchor)
    if axis then
        rotate(model, axis, angle)
        model.spin = {axis=axis, speed=math.min(0.012, angle/math.max(1, drag.sampleTime-drag.last))}
    else
        model.spin = nil
    end
    drag.anchor, drag.last = anchor, drag.sampleTime
end

local function sampleDrag(model, x, y, now)
    local drag = model.drag
    if x == drag.x and y == drag.y then return end
    if not model.moved and math.abs(x-drag.startX)+math.abs(y-drag.startY) < 4 then return end
    model.moved = true
    drag.x, drag.y, drag.sampleTime = x, y, now
    if not drag.pending then
        drag.pending = true
        widget.invalidate()
    end
end

local function scroll(model, e)
    if model.groupTransition then return end
    model.hoverX, model.hoverY = e.x, e.y
    local delta = e.delta or 0
    local count = #model.points
    if model.drag or count == 0 or delta == 0 then return end
    local direction = delta < 0 and 1 or -1
    local wheel = model.wheel
    if not wheel or (wheel.travel == 0 and math.abs(e.x-wheel.x) + math.abs(e.y-wheel.y) > 4) then
        wheel = {index=nearestIndex(model, e.x, e.y), travel=0,
            passAngle=math.min(WHEEL_PASS_ANGLE, 0.95 / math.sqrt(count))}
        model.wheel = wheel
    end
    if wheel.direction ~= direction then
        wheel.index = (wheel.index - 1 + direction) % count + 1
        wheel.travel = 0
    end
    wheel.direction = direction
    wheel.x, wheel.y = e.x, e.y
    wheel.travel = math.min(WHEEL_MAX_BUFFER, wheel.travel + math.abs(delta)/120 * WHEEL_ANGLE)
    model.spin = nil
    animation.requestFrame(FRAME)
    hideTooltip(model)
end

local function advanceWheel(model, wheel, dt)
    local count = #model.points
    local target = surfacePoint(model, wheel.x, wheel.y)
    local needsPaint = false
    local remaining = math.min(wheel.travel * (1 - math.exp(-dt/55)), dt*0.0050)
    -- Carry the frame's travel across each ordered member we pass.
    for _ = 1, count do
        if remaining <= 0.00001 then break end
        local x, y, z = position(model.points[wheel.index], table.unpack(model.axes))
        local axis, angle = rotationBetween({x=x,y=y,z=z}, target)
        if angle > wheel.passAngle + 0.0001 then
            local step = math.min(remaining, angle-wheel.passAngle)
            rotate(model, axis, step)
            remaining = remaining - step
            wheel.travel = wheel.travel - step
            needsPaint = true
            if remaining <= 0.00001 then break end
        end
        if count == 1 then wheel.travel = 0; break end
        wheel.index = (wheel.index - 1 + wheel.direction) % count + 1
    end
    if wheel.travel > 0.001 then
        animation.requestFrame(FRAME)
    else
        wheel.travel = 0
        needsPaint = needsPaint or model.hoverX ~= nil
    end
    if needsPaint then widget.invalidate() end
end

local function groupButton(key, x, y, diameter, label, symbol, accent, theme, selected, action, value, opacity, acceptsWheel)
    local half = diameter/2
    opacity = opacity or 1
    local hot = interaction.isHovered(key)
    local light = theme.contentTheme == 1
    local fill = light and 0xF7FAFF or 0x172436
    local ink = light and 0x20364C or 0xF5FAFF
    draw.circle(x, y, half, fill, opacity*(hot and 0.82 or 0.42))
    if selected then
        draw.arc(x, y, half-0.7, 0, 360, 1.4, accent, opacity*0.95)
    end
    if type(symbol) == "number" then
        draw.glyph(utf8.char(symbol), x, y, diameter*0.46, ink, "fa", opacity)
    else
        draw.text(x, y, symbol, diameter*0.55, ink, diameter, true, false, diameter, opacity, nil,
            {x="center", y="center"})
    end
    local shape = {type="circle", x=x, y=y, radius=half}
    interaction.region({key=key, shape=shape, cursor="hand", focusable=true,
        events={click={id=action,value=value},pointerEnter={id="group.hover"},pointerLeave={id="group.leave"},
            wheel=acceptsWheel and {id=GROUP_SCROLL} or nil},
        accessibility={role="button",label=label}})
    return hot and {left=x-half,y=y,size=diameter,label=label} or nil
end

local function drawGroupList(model, w, h, cx, cy, orbit, diameter, theme)
    local margin = math.max(3, diameter*0.16)
    local accent = theme.accentColor or 0x5099DB
    local switchLabel = l10n.tr("lua_widget.icon_sphere.switch_group")
    local activeIndex = 1
    for i, source in ipairs(model.groups) do
        if source.active then activeIndex = i break end
    end
    local title = model.groups[activeIndex].title
    local hint = groupButton("group.toggle", cx, cy+orbit, diameter, title ~= "" and title or switchLabel,
        model.groupOpen and 0xF00D or 0xF0C9, accent, theme, model.groupOpen, "group.toggle",
        nil, nil, model.groupOpen)
    if model.groupOpen then
        local half = diameter/2
        local step = 2*math.asin((diameter+margin)/(2*orbit))
        local count = math.min(#model.groups, math.max(1, math.floor(math.rad(78)/step)))
        -- Seat the nearest choice one step from the toggle. Any unused arc
        -- is beyond the furthest choice, where it cannot open a gap here.
        local finish = math.pi/2-step
        local start = math.pi/2-count*step
        local left = math.max(0, math.floor(cx+orbit*math.cos(finish)-half))
        local right = math.min(w, math.ceil(cx+orbit*math.cos(start)+half))
        local top = math.floor(cy+orbit*math.sin(start)-half)
        local bottom = math.ceil(cy+orbit*math.sin(finish)+half)
        local maximum = #model.groups-count
        local offset = math.min(model.groupOffset or 0, maximum)
        -- Use this rectangle only for wheel routing. The gaps belong to the
        -- globe's pointer region so clicks and captured drags stay on it.
        model.groupWheelBounds = {left=left, top=top, right=right, bottom=bottom}
        local first = math.floor(offset+0.5)+1
        if model.revealActiveGroup then
            model.revealActiveGroup = nil
            if activeIndex < first or activeIndex >= first+count then
                offset = math.max(0, math.min(maximum, activeIndex-1-math.floor(count/2)))
                first = offset+1
            end
        end
        model.groupOffset, model.groupMaximum = offset, maximum
        local last = first+count-1
        for i = first, last do
            local source = model.groups[i]
            local opacity = 1
            if first > 1 then opacity = math.min(opacity, 0.58+0.25*(i-first)) end
            if last < #model.groups then opacity = math.min(opacity, 0.58+0.25*(last-i)) end
            local angle = finish-(last-i)*step
            local x, y = cx+orbit*math.cos(angle), cy+orbit*math.sin(angle)
            local symbol = source.title ~= "" and utf8.char(utf8.codepoint(source.title)) or 0xF07B
            hint = groupButton("group.source." .. source.reference, x, y, diameter,
                source.title ~= "" and source.title or switchLabel, symbol,
                accent, theme, source.active, "group.choose", source.reference, opacity, true) or hint
        end
    end
    if hint then
        local unit = math.max(17, hint.size*0.86)
        local font = unit*0.62
        local pad = font*0.60
        local edge = hint.left-math.max(4, hint.size*0.14)
        local width = math.min(edge-margin, math.ceil(draw.measureText(hint.label, font, 0, true).width+2*pad))
        if width > 2*pad then
            local y = math.max(unit/2, math.min(h-unit/2, hint.y))
            local light = theme.contentTheme == 1
            draw.rect(edge-width, y-unit/2, width, unit, light and 0xF7FAFF or 0x172436, unit*0.25, 0.94)
            draw.text(edge-width/2, y, hint.label, font, light and 0x20364C or 0xF5FAFF,
                width-2*pad, true, false, unit, 1, nil, {x="center", y="center"})
        end
    end
end

local function pointOpacity(p)
    local alpha = 0.24 + (p.depth + 1) * 0.38
    local item = p.point.item
    return item and item.availability == "unavailable" and alpha * 0.45 or alpha
end

local function drawSpherePoint(p, size, options, selectedRef, short, accent, opacity)
    local item = p.point.item
    local alpha = pointOpacity(p)*opacity
    local left, top = p.x-size/2, p.y-size/2
    if item then
        if item.reference == selectedRef then
            local pad = math.max(math.min(2, short * 0.04), size * 0.08)
            local side = size + 2 * pad
            draw.rect(left-pad, top-pad, side, side, accent, side*0.22, alpha*0.24)
            draw.strokeRect(left-pad, top-pad, side, side, accent, side*0.22, math.min(1.5, short * 0.04), alpha*0.9)
        end
        draw.icon(item.reference, left, top, size, alpha, options)
    else
        local index = (p.point.index - 1) % #colors + 1
        draw.rect(left, top, size, size, colors[index], size * 0.23, alpha)
        draw.glyph(utf8.char(glyphs[index]), p.x, p.y, size * 0.58, 0xFFFFFF, "fa", alpha)
    end
end

local function launchScale(elapsed)
    for i = 2, #launchKeyframes do
        local target = launchKeyframes[i]
        if elapsed < target.time then
            local start = launchKeyframes[i-1]
            local progress = (elapsed - start.time) / (target.time - start.time)
            local eased = progress * progress * (3 - 2 * progress)
            return start.scale + (target.scale - start.scale) * eased
        end
    end
    return 1
end

local function launchVisual(model)
    local pulse = model.launchPulse
    if not pulse then return end
    for _, p in ipairs(model.projected) do
        local item = p.point.item
        if item and item.reference == pulse.reference then
            return p, p.size * launchScale(pulse.elapsed)
        end
    end
end

local function refreshGroups(model, itemsChanged)
    local pending = model.pendingGroup
    if not model.canSwitchGroup or (not itemsChanged and model.groups and not pending) then return end
    model.groups = widget.collectionSources() or {}
    if not pending then return end
    for _, source in ipairs(model.groups) do
        if source.reference == pending.reference then
            if not source.active and time.monotonic() < pending.expiresAt then return end
            -- Start the animation on the first render with the new source.
            if source.active and not model.drag and animation.requestFrame(FRAME) then
                model.groupTransition = {elapsed=0, direction=pending.direction}
            end
            break
        end
    end
    model.pendingGroup = nil
end

local function render(context, model)
    model.groupWheelBounds = nil
    refreshGroups(model, readCollection(model, model.preview))
    local transition = model.groupTransition
    if context.selected == false then model.selectedRef, model.clickedRef = nil, nil end
    local w, h = layout.width(), layout.height()
    local cx, cy = w/2, h/2
    local short = math.min(w,h)
    local hasGroups = model.groups and #model.groups > 1 and short >= 68
    local diameter, orbit
    if hasGroups then
        diameter = math.min(46, short*0.155)
        local margin = math.max(3, diameter*0.16)
        -- The titleless host keeps its move/resize handles in the two corners.
        -- Reserve the lower centre for the toggle and keep the sphere centred.
        orbit = short/2-diameter/2-margin
        short = math.min(short, 2*(orbit-diameter*0.66-4))
    end
    if short < 2 then return end
    local theme = widget.theme()
    local fg = theme.contentTheme == 1 and 0x182E43 or 0xF5FAFF
    local baseRadius = short * 0.39
    local iconSize = baseRadius * model.iconScale * model.iconSizePercent / 100
    -- Fit the furthest projected side at every depth, including the selection
    -- outline. Keep the icon size fixed and move the orbit inward only as needed.
    local available = short / 2 - math.min(4, short * 0.08)
    local halfSide = iconSize * 0.58
    local radius = math.min(baseRadius, math.sqrt((available-halfSide)^2 - (available/CAMERA_DISTANCE)^2))
    applyDrag(model)
    local progress = transition and math.min(1, transition.elapsed/GROUP_TRANSITION_MS) or 1
    local arrival = 1-(1-progress)^3
    local opacity = 0.48 + 0.52*arrival
    local direction = transition and transition.direction or 0
    local yaw = direction*0.48*(1-arrival)
    project(model, cx, cy, radius, iconSize, yaw)
    if #model.projected == 0 then
        draw.text(cx, cy, l10n.tr("lua_widget.icon_sphere.drop"), short * 0.066, fg,
            w * 0.9, true, true, h * 0.3, opacity, nil, {x="center", y="center"})
    end
    local accent = theme.accentColor or 0x5099DB
    local front = 1
    local appearance = model.iconAppearance
    local launchPoint, launchSize = launchVisual(model)
    if appearance and model.canSampleDepth then
        appearance = depthAppearance
    elseif appearance and model.canSampleRear then
        for i, p in ipairs(model.projected) do
            if p.depth >= 0 then break end
            drawSpherePoint(p, p == launchPoint and launchSize or p.size,
                rearAppearance, model.selectedRef, short, accent, opacity)
            front = i+1
        end
        if front > 1 then
            for i = front, #model.projected do
                local p = model.projected[i]
                if p.point.item then
                    local size = p == launchPoint and launchSize or p.size
                    draw.icon(p.point.item.reference, p.x-size/2, p.y-size/2, size,
                        pointOpacity(p)*opacity, sampleAppearance)
                end
            end
        end
    end
    for i = front, #model.projected do
        local p = model.projected[i]
        drawSpherePoint(p, p == launchPoint and launchSize or p.size,
            appearance, model.selectedRef, short, accent, opacity)
    end
    local hovered = hoveredItem(model)
    model.tooltip = hovered
    local tooltip = hovered and hovered.point.item.title or nil
    local anchor = hovered and model.canAnchorTooltip and {
        x=hovered.x-hovered.size/2, y=hovered.y-hovered.size/2,
        width=hovered.size, height=hovered.size,
    } or nil
    interaction.region({
        key = "globe", shape = {type="rect", x=0, y=0, width=w, height=h},
        cursor = "hand", capturePointer = true, focusable = true,
        tooltip = tooltip, tooltipAnchor = anchor,
        events = {pointerDown={id="down"}, pointerEnter={id="move"}, pointerMove={id="move"},
            pointerLeave={id="leave"}, pointerUp={id="up"},
            wheel={id="wheel"}, click={id="select"}, doubleClick={id="activate"},
            contextMenu={id="globe.menu", scope="component"}},
        accessibility = {role="button", label=l10n.tr("lua_widget.icon_sphere.open")},
    })
    if hasGroups and (interaction.isHovered("globe") or interaction.isHovered("group.toggle") or
        (model.hoveredGroup and interaction.isHovered(model.hoveredGroup))) then
        drawGroupList(model, w, h, cx, cy, orbit, diameter, theme)
    end
end

local function stop(model)
    model.spin = nil
    model.wheel = nil
    animation.cancelFrame(FRAME)
end

local function scrollGroups(model, delta)
    if not model.groupOpen or not model.groupMaximum then return false end
    local previous = model.groupOffset
    local offset = math.max(0, math.min(model.groupMaximum, previous-(delta or 0)/120))
    model.groupOffset = offset
    if math.floor(offset+0.5) ~= math.floor(previous+0.5) then
        widget.invalidate()
    end
    return offset ~= previous
end

local function event(_, model, e)
    if e.kind == "visibility" and not e.visible then
        model.pendingGroup, model.groupTransition = nil, nil
        model.launchPulse = nil
    elseif e.kind == "settings.changed" then
        refreshIconSize(model)
        refreshIconAppearance(model)
    elseif e.kind == "selection" and e.selected == false and model.selectedRef then
        model.selectedRef, model.clickedRef = nil, nil
        widget.invalidate()
    elseif e.kind == "frame" and e.id == LAUNCH_FRAME then
        local pulse = model.launchPulse
        if not pulse then return end
        pulse.elapsed = pulse.elapsed + math.min(50, e.deltaMs or 0)
        if pulse.elapsed >= LAUNCH_MS or not animation.requestFrame(LAUNCH_FRAME) then
            model.launchPulse = nil
        end
        widget.invalidate()
    elseif e.kind == "frame" and e.id == FRAME and not model.drag then
        local dt = math.min(50, e.deltaMs or 0)
        local transition = model.groupTransition
        if transition then
            transition.elapsed = transition.elapsed+dt
            if transition.elapsed >= GROUP_TRANSITION_MS or not animation.requestFrame(FRAME) then
                model.groupTransition = nil
            end
            widget.invalidate()
            return
        end
        local wheel = model.wheel
        if wheel and wheel.travel > 0 then
            advanceWheel(model, wheel, dt)
            return
        end
        local spin = model.spin
        if not spin then return end
        rotate(model, spin.axis, spin.speed * dt)
        spin.speed = spin.speed * math.exp(-dt / 180)
        if math.abs(spin.speed) > 0.00006 then
            animation.requestFrame(FRAME)
        else
            model.spin = nil
        end
        widget.invalidate()
    elseif e.kind == "action" then
        if e.source == "contextMenu" then
            if e.id == "appearance.toggle" and model.canBeautify then
                storage.set("nativeIconAppearance", iconAppearanceOptions(model) and "0" or "1")
                refreshIconAppearance(model)
                return
            end
            for _, percent in ipairs(sizePresets) do
                if e.id == "size." .. percent then
                    storage.set("iconSizePercent", percent)
                    refreshIconSize(model)
                    return
                end
            end
        elseif e.id == "group.toggle" then
            model.groups = widget.collectionSources() or {}
            model.groupOpen = not model.groupOpen and #model.groups > 1
            model.revealActiveGroup = model.groupOpen
            if not model.groupTransition then stop(model) end
            widget.invalidate()
        elseif e.id == GROUP_SCROLL then
            scrollGroups(model, e.delta)
        elseif e.id == "group.choose" then
            local currentIndex, targetIndex
            for i, source in ipairs(model.groups) do
                if source.active then currentIndex = i end
                if source.reference == e.value then targetIndex = i end
            end
            if targetIndex and targetIndex ~= currentIndex and widget.selectCollectionSource(e.value) then
                stop(model)
                if model.launchPulse then
                    model.launchPulse = nil
                    animation.cancelFrame(LAUNCH_FRAME)
                end
                model.groupTransition = nil
                model.pendingGroup = {reference=e.value, expiresAt=time.monotonic()+GROUP_CONFIRM_TIMEOUT_MS,
                    direction=targetIndex < (currentIndex or 1) and -1 or 1}
                model.selectedRef, model.clickedRef = nil, nil
                widget.invalidate()
            end
        elseif e.id == "group.hover" then
            model.hoveredGroup = e.targetKey
            model.hoverX, model.hoverY, model.tooltip = nil, nil, nil
            if not model.groupOpen then
                model.groups = widget.collectionSources() or {}
            end
            widget.invalidate()
        elseif e.id == "group.leave" then
            if model.hoveredGroup == e.targetKey then model.hoveredGroup = nil end
            widget.invalidate()
        elseif e.id == "down" then
            if model.groupTransition then return end
            stop(model)
            if not model.radius then return end
            model.drag = {startX=e.x, startY=e.y, x=e.x, y=e.y,
                anchor=surfacePoint(model, e.x, e.y), last=time.monotonic()}
            model.moved = false
            trackHover(model, e.x, e.y)
        elseif e.id == "move" then
            if model.drag then
                if not interaction.isPressed("globe") then
                    model.drag = nil
                    stop(model)
                else
                    sampleDrag(model, e.x, e.y, time.monotonic())
                end
            end
            trackHover(model, e.x, e.y)
        elseif e.id == "leave" then
            model.hoverX, model.hoverY = nil, nil
            hideTooltip(model)
        elseif e.id == "up" then
            if model.drag then
                sampleDrag(model, e.x, e.y, time.monotonic())
                applyDrag(model)
            end
            if model.drag and model.moved and model.spin and time.monotonic() - model.drag.last < 100 then
                animation.requestFrame(FRAME)
            else
                model.spin = nil
            end
            model.drag = nil
            trackHover(model, e.x, e.y)
        elseif e.id == "wheel" then
            local bounds = model.groupWheelBounds
            if bounds and e.x >= bounds.left and e.x <= bounds.right and
                e.y >= bounds.top and e.y <= bounds.bottom and scrollGroups(model, e.delta) then return end
            scroll(model, e)
        elseif e.id == "select" or e.id == "activate" then
            if model.groupTransition then return end
            if model.moved and e.source ~= "keyboard" then return end
            local hit = e.source ~= "keyboard" and iconAt(model, e.x, e.y)
            local item = hit and hit.point.item
            if e.id == "select" then
                local clearSelectionOnly = not hit and model.selectedRef ~= nil
                model.clickedRef = item and item.reference or nil
                if model.selectedRef ~= model.clickedRef then
                    model.selectedRef = model.clickedRef
                    widget.invalidate()
                end
                if not hit and not clearSelectionOnly then widget.openCollection() end
            elseif item and item.reference == model.clickedRef and item.availability == "available" then
                if task.start("shell.openItem", {ref=item.reference}) and animation.requestFrame(LAUNCH_FRAME) then
                    model.launchPulse = {reference=item.reference, elapsed=0}
                    widget.invalidate()
                end
            elseif not hit and not model.clickedRef then
                widget.openCollection()
            end
        end
    end
end

local function menu(_, model, request)
    model.hoverX, model.hoverY = nil, nil
    hideTooltip(model)
    if not model.groupTransition and request and request.x and request.y and widget.hasFeature("collection.renderer.itemMenu") then
        local hit = iconAt(model, request.x, request.y)
        local reference = hit and hit.point.item and hit.point.item.reference
        if model.selectedRef ~= reference then
            model.selectedRef, model.clickedRef = reference, nil
            widget.invalidate()
        end
        if reference then
            stop(model)
            return ui.menu({collectionItem=reference})
        end
    end
    local choices = {}
    local keepOpen = widget.hasFeature("interaction.contextMenu.keepOpen")
    for _, percent in ipairs(sizePresets) do
        choices[#choices+1] = {id="size." .. percent, label=percent .. "%",
            checked=model.iconSizePercent == percent, keepOpen=keepOpen}
    end
    local entries = {{label=l10n.tr("lua_widget.icon_sphere.icon_size") .. "\t" .. model.iconSizePercent .. "%",
        icon=utf8.char(0xF065), children=choices}}
    if model.canBeautify then
        local stateKey = iconAppearanceOptions(model) and "lua_widget.icon_sphere.on" or "lua_widget.icon_sphere.off"
        entries[#entries+1] = {id="appearance.toggle",
            label=l10n.tr("lua_widget.icon_sphere.native_icon_appearance") .. "\t" .. l10n.tr(stateKey),
            icon=utf8.char(0xF0D0), keepOpen=keepOpen}
    end
    return ui.menu(entries)
end

return widget.define({
    name = l10n.tr("lua_widget.icon_sphere.name"), useCustomStyle = true, lockAppearance = true,
    followPersonalizationDefault = false, showTitle = false, bg = 0, border = 0,
    alpha = 0, borderAlpha = 0, gradientEndA = 0, edgeHighlightEnabled = false, glassEnabled = false, acrylicEnabled = false,
    settings = { fields = {{
        key = "iconSizePercent", type = "range", label = l10n.tr("lua_widget.icon_sphere.icon_size") .. " (%)",
        min = MIN_ICON_SIZE, max = MAX_ICON_SIZE, step = 5, default = 100,
        agentDescription = "Sets the icon size for this sphere as a percentage of its automatic member size, from 50 to 200 in steps of 5. The default is 100. Drawing, selection highlights and pointer hit areas scale together. The Icon size menu changes the same setting.",
    }, {
        key = "nativeIconAppearance", type = "bool", label = l10n.tr("lua_widget.icon_sphere.native_icon_appearance"),
        default = true,
        agentDescription = "When enabled, icons on this sphere follow the host's Icon Beautification settings, including glass where the selected icon style supports it. The host's Icon Beautification module must also be enabled. Turn this off to use plain icon rendering on this sphere's desktop surface. The component's context menu changes the same setting.",
    }}, presets = {{
        id = "transparent", label = l10n.tr("lua_widget.icon_sphere.transparent"), default = true,
        values = {followPersonalization=false, bg=0, border=0, alpha=0, borderAlpha=0,
            gradientEndA=0, glassEnabled=false, acrylicEnabled=false, __contentTheme=0},
    }} },
    setup = setup, render = render, event = event, menu = menu,
})
