local carousel = {}
local overlap = 0.36
local depthScale = 0.10

function carousel.layout(width, height, format, arrangement, fadeEdges)
    local horizontal = width >= height
    local portrait = format == "portrait" or (format == "auto" and horizontal)
    local flat = arrangement == "flat"
    local alignment = arrangement == "leading" and -1 or arrangement == "trailing" and 1 or 0
    local ratio = portrait and 2/3 or 16/9
    local length = horizontal and width or height
    local room = length/2-math.min(12,length*0.035)
    -- Budget for both platforms at the shared size: Epic's wider portrait and
    -- Steam's wider landscape are the limiting covers when scrolling horizontally.
    local reference = horizontal and (portrait and 3/4 or 920/430) or (portrait and 3/2 or 9/16)
    local crossExtent = horizontal and height or width
    local cross = math.min(crossExtent*(horizontal and 0.86 or 0.88),room*(flat and 0.50 or 0.70)/reference)
    local inset = math.min(10,crossExtent*0.035)
    local crossCenter = crossExtent/2+alignment*(crossExtent/2-inset-cross/2)
    -- Reserve room for three cards and their spacing when snapped.
    return {horizontal=horizontal,format=portrait and "portrait" or "landscape",
        cx=horizontal and width/2 or crossCenter,cy=horizontal and crossCenter or height/2,
        cross=cross,room=room,viewport=length/2,
        defaultSpan=cross*(horizontal and ratio or 1/ratio),maxSpan=room*(flat and 0.56 or 0.80),
        flat=flat,alignment=alignment,flatGap=math.min(3,room*0.025),
        fadeLength=flat and fadeEdges and math.min(44,cross*0.25) or 0}
end

function carousel.nearest(position, count)
    if count == 0 then return nil end
    return math.floor(position+0.5)%count+1
end

local function spacing(geometry, a, b)
    if geometry.flat then
        return (a+b)/2+geometry.flatGap
    end
    return (a+b)/2-overlap*math.min(a,b)
end

local function depthAt(offset, alignment)
    local distance = math.abs(offset)
    if alignment == 0 then return math.min(1,distance/1.6) end
    -- With an anchored edge, the cards before the focus recede a little less.
    -- Their free edges then read as separate layers even at equal distances.
    local depth = distance/(distance+0.62)
    return offset < 0 and depth*0.74 or depth
end

function carousel.closest(cards, axis)
    if not axis then return end
    local closest,distance,centerDistance
    for _,card in ipairs(cards) do
        local center = math.abs(axis-card.travel)
        local edge = math.max(0,center-card.span/2)
        if not closest or edge < distance or (edge == distance and
            (center < centerDistance or (center == centerDistance and card.travel < closest.travel))) then
            closest,distance,centerDistance = card,edge,center
        end
    end
    return closest
end

local function pairedStack(cards, center)
    local slots = {}
    for _,card in ipairs(cards) do slots[card.slot] = true end
    local pair = 1
    while slots[center-pair] and slots[center+pair] do pair = pair+1 end
    -- Keep the immediate cards moving through the viewport even if a full
    -- first pair cannot fit at an intermediate wheel position.
    if pair == 1 then return cards end
    local paired = {}
    for _,card in ipairs(cards) do
        if math.abs(card.slot-center) < pair then paired[#paired+1] = card end
    end
    return paired
end

function carousel.cards(geometry, position, count, imageAt, focus)
    local result = {}
    if count == 0 then return result,0 end
    local spans, visible = {}, {}
    local fades = geometry.fadeLength > 0
    local travelLimit = fades and geometry.viewport+geometry.maxSpan/2 or geometry.room
    local function spanAt(slot)
        local index = slot%count+1
        local span = spans[index]
        if span then return span end
        local image = imageAt(index)
        span = geometry.defaultSpan
        if image and image.width and image.height and image.width > 0 and image.height > 0 then
            local ratio = geometry.horizontal and image.width/image.height or image.height/image.width
            span = math.max(geometry.cross*0.24,math.min(geometry.maxSpan,geometry.cross*ratio))
        end
        spans[index] = span
        return span
    end
    local anchor = math.floor(position)
    local gap = count > 1 and spacing(geometry,spanAt(anchor),spanAt(anchor+1)) or 0
    local center = -(position-anchor)*gap
    local function collect(slot, travel, direction)
        for _=1,128 do
            local offset = slot-position
            local distance = math.abs(offset)
            if math.abs(travel) >= travelLimit or
                (count <= 2 and (slot < 0 or slot >= count)) or
                (count > 2 and distance > count/2) then break end
            local index = slot%count+1
            local span = spanAt(slot)
            -- Visibility belongs to the wheel layout, independent of hover.
            local boundScale = geometry.flat and 1 or 1-depthScale*depthAt(offset,0)
            -- At the wrap seam the same item can fit on both sides. Draw one
            -- copy, or use the other side if the first would cross the boundary.
            local fits = fades and math.abs(travel)-span/2 < geometry.viewport
                or not fades and math.abs(travel)+span*boundScale/2 <= geometry.room
            if not visible[index] and fits then
                visible[index] = true
                result[#result+1] = {index=index,slot=slot,offset=offset,travel=travel,span=span}
            end
            local nextSlot = slot+direction
            travel = travel+direction*spacing(geometry,span,spanAt(nextSlot))
            slot = nextSlot
        end
    end
    collect(anchor,center,-1)
    if count > 1 then collect(anchor+1,center+gap,1) end
    if not geometry.flat and count > 2 then result = pairedStack(result,math.floor(position+0.5)) end
    local hovered
    if focus then
        if focus.matches then
            for _,card in ipairs(result) do
                if focus.matches(card.index) then
                    hovered = card
                    break
                end
            end
        end
        hovered = hovered or carousel.closest(result,focus.axis)
    end
    local focalOffset = hovered and hovered.offset or 0
    if focus and focus.resolve then focalOffset = focus.resolve(hovered and hovered.index,focalOffset) end
    local horizontal = geometry.horizontal
    local leading,trailing = 0,0
    for _,card in ipairs(result) do
        local relative = card.offset-focalOffset
        local depth = depthAt(relative,geometry.alignment)
        local scale = 1-depthScale*depth
        local span,cross = card.span*scale,geometry.cross*scale
        -- Keep a full-size focused cover inside the boundary at the outer slots.
        local travel = card.travel
        if fades then
            local start,finish = travel-span/2,travel+span/2
            if start < geometry.viewport and finish > -geometry.viewport then
                leading = math.max(leading,-geometry.viewport-start)
                trailing = math.max(trailing,finish-geometry.viewport)
            end
        else
            local limit = geometry.room-span/2
            travel = math.max(-limit,math.min(limit,travel))
        end
        local align = geometry.alignment*(geometry.cross-cross)/2
        local w,h = horizontal and span or cross,horizontal and cross or span
        card.x = geometry.cx+(horizontal and travel or align)-w/2
        card.y = geometry.cy+(horizontal and align or travel)-h/2
        card.w,card.h,card.radius = w,h,math.min(9,w*0.075,h*0.075)
        card.depth,card.distance = depth,math.abs(relative)
    end
    table.sort(result,function(a,b)
        if (a == hovered) ~= (b == hovered) then return b == hovered end
        if a.distance == b.distance then return a.offset < b.offset end
        return a.distance > b.distance
    end)
    local front = result[#result]
    if front then front.front = true end
    local fade
    if leading > 0 or trailing > 0 then
        leading,trailing = math.ceil(leading),math.ceil(trailing)
        -- The two virtual overflow distances map to the native scroll fade's
        -- distance from its start and end.
        fade = {fadeLength=geometry.fadeLength,scroll={offset=leading,maximum=leading+trailing,
            orientation=horizontal and "horizontal" or "vertical"}}
    end
    return result,focalOffset,fade
end

return carousel
