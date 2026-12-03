local FRAME = "sphere.spin"
local CAMERA_DISTANCE = 3.5
local WHEEL_ANGLE = math.rad(28) -- travel supplied by one wheel detent
local WHEEL_MAX_BUFFER = 3 * WHEEL_ANGLE
local WHEEL_PASS_ANGLE = math.rad(11)
local colors = { 0x277CC1, 0xBB6953, 0x437E73, 0x7965A2, 0x437B9E, 0x986232 }
local glyphs = { 0xF07B, 0xF15C, 0xF001, 0xF03E, 0xF0AC, 0xF073 }
local MIN_ICON_SIZE, MAX_ICON_SIZE = 50, 200
local sizePresets = {50, 75, 100, 125, 150, 200}
local desktopAppearance = {desktopAppearance = true}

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
        canBeautify = not context.preview and widget.hasFeature("draw.icon.desktopAppearance") }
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

local function project(model, cx, cy, radius, iconSize)
    if not model.projectionDirty and cx == model.cx and cy == model.cy and radius == model.radius then return end
    model.cx, model.cy, model.radius = cx, cy, radius
    local a, b, c = table.unpack(model.axes)
    for _, row in ipairs(model.projected) do
        local x, y, depth = position(row.point, a, b, c)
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
    return (model.drag and model.moved) or model.spin or (model.wheel and model.wheel.travel > 0)
end

local function hideTooltip(model)
    if model.tooltip then
        model.tooltip = nil
        widget.invalidate()
    end
end

local function hoveredItem(model)
    if model.groupOpen or not model.canShowTooltip or not model.hoverX or sphereMoving(model) or
        not interaction.isHovered("globe") then return end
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

local function groupButton(key, x, y, diameter, label, symbol, accent, theme, selected, action, value)
    local half = diameter/2
    local hot = interaction.isHovered(key)
    local light = theme.contentTheme == 1
    local fill = light and 0xF7FAFF or 0x172436
    local ink = light and 0x20364C or 0xF5FAFF
    draw.rect(x-half, y-half, diameter, diameter, fill, half, hot and 0.82 or 0.42)
    if selected then
        draw.strokeRect(x-half+1, y-half+1, diameter-2, diameter-2, accent, half-1, 1.3, 0.95)
    end
    if type(symbol) == "number" then
        draw.glyph(utf8.char(symbol), x, y, diameter*0.46, ink, "fa", 1)
    else
        draw.text(x, y, symbol, diameter*0.55, ink, diameter, true, false, diameter, 1, nil,
            {x="center", y="center"})
    end
    interaction.region({key=key, shape={type="roundedRect", x=x-half, y=y-half,
        width=diameter,height=diameter,radius=half}, cursor="hand", focusable=true,
        events={click={id=action,value=value},pointerEnter={id="group.hover"},pointerLeave={id="group.leave"}},
        accessibility={role="button",label=label}})
    return hot and {x=x,y=y,label=label} or nil
end

local function drawGroupSwitch(model, w, h, diameter, handleReserve, theme)
    local margin = math.max(3, diameter*0.18)
    local step = diameter*1.18
    local capacity = math.min(5, math.floor((h-handleReserve-2*margin-diameter)/step))
    local switchRow = math.floor((capacity+1)/2)
    local x = w-margin-diameter/2
    local firstY = (h-handleReserve-capacity*step)/2
    local function position(row)
        local distance = (row-switchRow)/math.max(switchRow,capacity-switchRow)
        return x-diameter*0.45*distance*distance, firstY+row*step
    end
    local accent = theme.accentColor or 0x5099DB
    local switchLabel = l10n.tr("lua_widget.icon_sphere.switch_group")
    local activeIndex = 1
    for i, source in ipairs(model.groups) do
        if source.active then activeIndex = i break end
    end
    local title = model.groups[activeIndex].title
    local switchX, switchY = position(switchRow)
    local hint = groupButton("group.toggle", switchX, switchY, diameter, title ~= "" and title or switchLabel,
        model.groupOpen and 0xF00D or 0xF141, accent, theme, false, "group.toggle")

    if model.groupOpen then
        local paged = #model.groups > capacity
        local pageSize = paged and capacity-1 or capacity
        local pageCount = math.ceil(#model.groups/pageSize)
        local page = (model.groupPage or math.floor((activeIndex-1)/pageSize)) % pageCount
        local first = page*pageSize+1
        for i = first, math.min(first+pageSize-1, #model.groups) do
            local source = model.groups[i]
            local row = i-first
            local memberX, memberY = position(row < switchRow and row or row+1)
            local symbol = source.title:sub(1, (utf8.offset(source.title, 2) or #source.title+1)-1)
            hint = groupButton("group.source." .. source.reference, memberX, memberY, diameter,
                source.title ~= "" and source.title or switchLabel, symbol ~= "" and symbol or 0xF07B,
                accent, theme, source.active, "group.choose", source.reference) or hint
        end
        if paged then
            local nextX, nextY = position(capacity)
            hint = groupButton("group.next", nextX, nextY, diameter,
                l10n.tr("lua_widget.icon_sphere.more_groups"), 0xF141, accent, theme, false, "group.next", page+1) or hint
        end
    end
    if hint then
        local unit = math.max(17, diameter*0.86)
        local width = math.min(w*0.54, hint.x-diameter-6)
        local xEnd = x-diameter*1.02
        local light = theme.contentTheme == 1
        draw.rect(xEnd-width, hint.y-unit/2, width, unit, light and 0xF7FAFF or 0x172436, unit*0.25, 0.94)
        draw.text(xEnd-width/2, hint.y, hint.label, unit*0.62, light and 0x20364C or 0xF5FAFF,
            width-8, true, false, unit, 1, nil, {x="center", y="center"})
    end
end

local function render(context, model)
    local changed = readCollection(model, model.preview)
    if model.canSwitchGroup and (changed or not model.groups) then
        model.groups = widget.collectionSources() or {}
    end
    if context.selected == false then model.selectedRef, model.clickedRef = nil, nil end
    local w, h = layout.width(), layout.height()
    local handleReserve = math.min(30, math.max(14, h*0.18))
    local diameter = math.min(30, math.max(16, math.min(w,h)*0.115), (h-handleReserve-6)/3.44)
    local hasGroups = model.groups and #model.groups > 1 and math.min(w,h) >= 68
    local sphereWidth = hasGroups and w-diameter*1.65 or w
    local short = math.min(sphereWidth, h)
    if short < 2 then return end
    local theme = widget.theme()
    local fg = theme.contentTheme == 1 and 0x182E43 or 0xF5FAFF
    local cx, cy = sphereWidth / 2, h / 2
    local baseRadius = short * 0.39
    local iconSize = baseRadius * model.iconScale * model.iconSizePercent / 100
    -- Fit the furthest projected side at every depth, including the selection
    -- outline. Keep the icon size fixed and move the orbit inward only as needed.
    local available = short / 2 - math.min(4, short * 0.08)
    local halfSide = iconSize * 0.58
    local radius = math.min(baseRadius, math.sqrt((available-halfSide)^2 - (available/CAMERA_DISTANCE)^2))
    applyDrag(model)
    project(model, cx, cy, radius, iconSize)
    if #model.projected == 0 then
        draw.text(cx, cy, l10n.tr("lua_widget.icon_sphere.drop"), short * 0.066, fg,
            sphereWidth * 0.9, true, true, h * 0.3, 1, nil, {x="center", y="center"})
    end
    for _, p in ipairs(model.projected) do
        local item = p.point.item
        local alpha = 0.24 + (p.depth + 1) * 0.38
        local size = p.size
        local left, top = p.x - size / 2, p.y - size / 2
        if item and item.availability == "unavailable" then alpha = alpha * 0.45 end
        if item then
            if item.reference == model.selectedRef then
                local pad = math.max(math.min(2, short * 0.04), size * 0.08)
                local side = size + 2 * pad
                local accent = theme.accentColor or 0x5099DB
                draw.rect(left-pad, top-pad, side, side, accent, side*0.22, alpha*0.24)
                draw.strokeRect(left-pad, top-pad, side, side, accent, side*0.22, math.min(1.5, short * 0.04), alpha*0.9)
            end
            draw.icon(item.reference, left, top, size, alpha, model.iconAppearance)
        else
            local index = (p.point.index - 1) % #colors + 1
            draw.rect(left, top, size, size, colors[index], size * 0.23, alpha)
            draw.glyph(utf8.char(glyphs[index]), p.x, p.y, size * 0.58, 0xFFFFFF, "fa", alpha)
        end
    end
    local hovered = hoveredItem(model)
    model.tooltip = hovered
    local anchor = hovered and model.canAnchorTooltip and {
        x=hovered.x-hovered.size/2, y=hovered.y-hovered.size/2,
        width=hovered.size, height=hovered.size,
    } or nil
    interaction.region({
        key = "globe", shape = {type="rect", x=0, y=0, width=w, height=h},
        cursor = "hand", capturePointer = true, focusable = true,
        tooltip = hovered and hovered.point.item.title or nil, tooltipAnchor = anchor,
        events = {pointerDown={id="down"}, pointerEnter={id="move"}, pointerMove={id="move"},
            pointerLeave={id="leave"}, pointerUp={id="up"},
            wheel={id="wheel"}, click={id="select"}, doubleClick={id="activate"},
            contextMenu={id="globe.menu", scope="component"}},
        accessibility = {role="button", label=l10n.tr("lua_widget.icon_sphere.open")},
    })
    if hasGroups then drawGroupSwitch(model, w, h, diameter, handleReserve, theme) end
end

local function stop(model)
    model.spin = nil
    model.wheel = nil
    animation.cancelFrame(FRAME)
end

local function event(_, model, e)
    if e.kind == "settings.changed" then
        refreshIconSize(model)
        refreshIconAppearance(model)
    elseif e.kind == "selection" and e.selected == false and model.selectedRef then
        model.selectedRef, model.clickedRef = nil, nil
        widget.invalidate()
    elseif e.kind == "frame" and e.id == FRAME and not model.drag then
        local dt = math.min(50, e.deltaMs or 0)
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
            stop(model)
            model.groupOpen = not model.groupOpen and #model.groups > 1
            model.groupPage = nil
            widget.invalidate()
        elseif e.id == "group.next" then
            model.groupPage = e.value
            widget.invalidate()
        elseif e.id == "group.choose" then
            if widget.selectCollectionSource(e.value) then
                for _, source in ipairs(model.groups) do source.active = source.reference == e.value end
                model.selectedRef, model.clickedRef = nil, nil
                widget.invalidate()
            end
        elseif e.id == "group.hover" then
            if not model.groupOpen then
                model.groups = widget.collectionSources() or {}
            end
            widget.invalidate()
        elseif e.id == "group.leave" then
            widget.invalidate()
        elseif e.id == "down" then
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
            model.hoverX, model.hoverY = e.x, e.y
            scroll(model, e)
            if sphereMoving(model) then hideTooltip(model) end
        elseif e.id == "select" or e.id == "activate" then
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
                task.start("shell.openItem", {ref=item.reference})
            elseif not hit and not model.clickedRef then
                widget.openCollection()
            end
        end
    end
end

local function menu(_, model, request)
    model.hoverX, model.hoverY = nil, nil
    hideTooltip(model)
    if request and request.x and request.y and widget.hasFeature("collection.renderer.itemMenu") then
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
        entries[#entries+1] = {id="appearance.toggle", label=l10n.tr("lua_widget.icon_sphere.native_icon_appearance"),
            icon=utf8.char(0xF0D0), checked=iconAppearanceOptions(model) ~= nil, keepOpen=keepOpen}
    end
    return ui.menu(entries)
end

return widget.define({
    name = l10n.tr("lua_widget.icon_sphere.name"), useCustomStyle = true,
    followPersonalizationDefault = false, showTitle = false, bg = 0, border = 0,
    alpha = 0, borderAlpha = 0, gradientEndA = 0, glassEnabled = false, acrylicEnabled = false,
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
