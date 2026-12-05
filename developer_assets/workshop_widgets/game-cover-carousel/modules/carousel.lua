local carousel = {}
local overlap = 0.36

function carousel.layout(width, height, format)
    local horizontal = width >= height
    local portrait = format == "portrait" or (format == "auto" and horizontal)
    local ratio = portrait and 2/3 or 16/9
    local length = horizontal and width or height
    local room = length/2-math.min(12,length*0.035)
    -- Budget for both platforms at the shared size: Epic's wider portrait and
    -- Steam's wider landscape are the limiting covers when scrolling horizontally.
    local reference = horizontal and (portrait and 3/4 or 920/430) or (portrait and 3/2 or 9/16)
    local cross = math.min(horizontal and height*0.86 or width*0.88,room*0.70/reference)
    -- Three maximum-size cards fit when snapped, including the overlap and shadow margin.
    return {horizontal=horizontal,format=portrait and "portrait" or "landscape",
        cx=width/2,cy=height/2,cross=cross,room=room,
        defaultSpan=cross*(horizontal and ratio or 1/ratio),maxSpan=room*0.80}
end

function carousel.nearest(position, count)
    if count == 0 then return nil end
    return math.floor(position+0.5)%count+1
end

local function spacing(a, b)
    return (a+b)/2-overlap*math.min(a,b)
end

function carousel.cards(geometry, position, count, imageAt)
    local result = {}
    if count == 0 then return result end
    local spans = {}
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
    local gap = count > 1 and spacing(spanAt(anchor),spanAt(anchor+1)) or 0
    local center = -(position-anchor)*gap
    local function collect(slot, travel, direction)
        for _=1,128 do
            local distance = math.abs(slot-position)
            if math.abs(travel) >= geometry.room or
                (count <= 2 and (slot < 0 or slot >= count)) or
                (count > 2 and distance >= count/2) then break end
            local span = spanAt(slot)
            -- Keep spacing based on the shared size. Project both dimensions
            -- together so the cover keeps its aspect ratio as it moves in depth.
            local depth = math.min(1,distance/1.6)
            local scale = 1-0.10*depth
            if math.abs(travel)+span*scale/2 <= geometry.room then
                local horizontal = geometry.horizontal
                local w = (horizontal and span or geometry.cross)*scale
                local h = (horizontal and geometry.cross or span)*scale
                local x = geometry.cx+(horizontal and travel or 0)-w/2
                local y = geometry.cy+(horizontal and 0 or travel)-h/2
                result[#result+1] = {
                    index=slot%count+1,x=x,y=y,w=w,h=h,radius=math.min(9,w*0.075,h*0.075),
                    current=slot==focus,distance=distance,depth=depth,
                }
            end
            local nextSlot = slot+direction
            travel = travel+direction*spacing(span,spanAt(nextSlot))
            slot = nextSlot
        end
    end
    collect(anchor,center,-1)
    if count > 1 then collect(anchor+1,center+gap,1) end
    table.sort(result,function(a,b)
        if a.current ~= b.current then return b.current end
        return a.distance > b.distance
    end)
    return result
end

return carousel
