local carousel = {}
local overlap = 0.36
local depthScale = 0.10

function carousel.layout(width, height, format, arrangement)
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
    local cross = math.min(horizontal and height*0.86 or width*0.88,room*(flat and 0.50 or 0.70)/reference)
    -- Reserve room for three cards and their spacing when snapped.
    return {horizontal=horizontal,format=portrait and "portrait" or "landscape",
        cx=width/2,cy=height/2,cross=cross,room=room,
        defaultSpan=cross*(horizontal and ratio or 1/ratio),maxSpan=room*(flat and 0.56 or 0.80),
        flat=flat,alignment=alignment,flatGap=math.min(6,room*0.04)}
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

function carousel.cards(geometry, position, count, imageAt, focus)
    local result = {}
    if count == 0 then return result,0 end
    local spans, visible = {}, {}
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
    local hovered
    local function collect(slot, travel, direction)
        for _=1,128 do
            local offset = slot-position
            local distance = math.abs(offset)
            if math.abs(travel) >= geometry.room or
                (count <= 2 and (slot < 0 or slot >= count)) or
                (count > 2 and distance > count/2) then break end
            local index = slot%count+1
            local span = spanAt(slot)
            -- Visibility belongs to the wheel layout, independent of hover.
            local boundScale = geometry.flat and 1 or 1-depthScale*depthAt(offset,0)
            -- At the wrap seam the same item can fit on both sides. Draw one
            -- copy, or use the other side if the first would cross the boundary.
            if not visible[index] and math.abs(travel)+span*boundScale/2 <= geometry.room then
                visible[index] = true
                local card = {index=index,offset=offset,travel=travel,span=span}
                result[#result+1] = card
                if focus and focus.matches(index) then hovered = card end
            end
            local nextSlot = slot+direction
            travel = travel+direction*spacing(geometry,span,spanAt(nextSlot))
            slot = nextSlot
        end
    end
    collect(anchor,center,-1)
    if count > 1 then collect(anchor+1,center+gap,1) end
    local focalOffset = hovered and hovered.offset or 0
    if focus and focus.from then
        focalOffset = focus.from+(focalOffset-focus.from)*focus.blend
    end
    local horizontal = geometry.horizontal
    for _,card in ipairs(result) do
        local relative = card.offset-focalOffset
        local depth = depthAt(relative,geometry.alignment)
        local scale = 1-depthScale*depth
        local span,cross = card.span*scale,geometry.cross*scale
        -- Keep a full-size focused cover inside the boundary at the outer slots.
        local limit = geometry.room-span/2
        local travel = math.max(-limit,math.min(limit,card.travel))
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
    return result,focalOffset
end

return carousel
