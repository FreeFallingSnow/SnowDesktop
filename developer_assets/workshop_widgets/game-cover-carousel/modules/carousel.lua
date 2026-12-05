local carousel = {}
local overlap = 0.36
local hoverScale = 1.08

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
        -- Both neighbors can be enlarged while the pointer moves between them.
        return (a+b)*hoverScale/2+geometry.flatGap
    end
    return (a+b)/2-overlap*math.min(a,b)
end

function carousel.cards(geometry, position, count, imageAt, hoverAt)
    local result = {}
    if count == 0 then return result end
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
    local focus = math.floor(position+0.5)
    local anchor = math.floor(position)
    local gap = count > 1 and spacing(geometry,spanAt(anchor),spanAt(anchor+1)) or 0
    local center = -(position-anchor)*gap
    local function collect(slot, travel, direction)
        for _=1,128 do
            local distance = math.abs(slot-position)
            if math.abs(travel) >= geometry.room or
                (count <= 2 and (slot < 0 or slot >= count)) or
                (count > 2 and distance > count/2) then break end
            local index = slot%count+1
            local span = spanAt(slot)
            -- Keep spacing based on the shared size. Project both dimensions
            -- together so the cover keeps its aspect ratio as it moves in depth.
            local baseDepth = geometry.flat and 0 or math.min(1,distance/1.6)
            local boundScale = geometry.flat and hoverScale or 1-0.10*baseDepth
            -- At the wrap seam the same item can fit on both sides. Draw one
            -- copy, or use the other side if the first would cross the boundary.
            if not visible[index] and math.abs(travel)+span*boundScale/2 <= geometry.room then
                visible[index] = true
                local hover,front = 0,false
                if hoverAt then hover,front = hoverAt(index) end
                local depth = baseDepth*(1-hover)
                local scale = geometry.flat and 1+(hoverScale-1)*hover or 1-0.10*depth
                scale = math.min(scale,2*(geometry.room-math.abs(travel))/span)
                local horizontal = geometry.horizontal
                local w = (horizontal and span or geometry.cross)*scale
                local h = (horizontal and geometry.cross or span)*scale
                local align = geometry.alignment*geometry.cross*(1-scale)/2
                local x = geometry.cx+(horizontal and travel or align)-w/2
                local y = geometry.cy+(horizontal and align or travel)-h/2
                result[#result+1] = {
                    index=index,x=x,y=y,w=w,h=h,radius=math.min(9,w*0.075,h*0.075),
                    current=slot==focus,distance=distance,depth=depth,hover=hover,front=front,
                }
            end
            local nextSlot = slot+direction
            travel = travel+direction*spacing(geometry,span,spanAt(nextSlot))
            slot = nextSlot
        end
    end
    collect(anchor,center,-1)
    if count > 1 then collect(anchor+1,center+gap,1) end
    table.sort(result,function(a,b)
        if a.front ~= b.front then return b.front end
        if a.current ~= b.current then return b.current end
        return a.distance > b.distance
    end)
    return result
end

return carousel
