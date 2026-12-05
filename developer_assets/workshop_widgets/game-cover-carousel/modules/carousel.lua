local carousel = {}
local step = 0.64

function carousel.layout(width, height, format, count)
    if count == 0 or width < 4 or height < 4 then return end
    local horizontal = width >= height
    local portrait = format == "portrait" or (format == "auto" and horizontal)
    local ratio = portrait and 2/3 or 16/9
    local faceWidth = horizontal and math.min(0.86*height*ratio, 0.35*width)
        or math.min(0.88*width, 0.35*height*ratio)
    local faceHeight = faceWidth/ratio
    local length, face = horizontal and width or height, horizontal and faceWidth or faceHeight
    local margin = math.min(10, length*0.025)
    -- Budget the full-size card and a shadow margin at the farthest visible position.
    local room = (length/2 - margin - face/2)/(face*step)
    local sides = math.min(math.floor((count-1)/2), math.max(1, math.floor(room-0.2)), 127)
    local outer = math.min(room, sides+0.5, count/2)
    if count == 2 then sides, outer = 1, math.min(room, 1.5) end
    return {horizontal=horizontal, width=faceWidth, height=faceHeight, cx=width/2, cy=height/2,
        sides=sides, outer=outer, stride=face*step}
end

function carousel.nearest(position, count)
    if count == 0 then return nil end
    return math.floor(position+0.5)%count+1
end

function carousel.cards(geometry, position, count)
    local result = {}
    local focus = math.floor(position+0.5)
    local first = math.ceil(position-geometry.outer)
    local last = math.floor(position+geometry.outer)
    if count <= 2 then first, last = math.max(0,first), math.min(count-1,last) end
    for slot = first, last do
        local offset = slot-position
        local distance = math.abs(offset)
        if distance < geometry.outer then
            local scale = 1-0.075*math.min(distance,1.6)
            local w, h = geometry.width*scale, geometry.height*scale
            local travel = offset*geometry.stride
            local x = geometry.cx+(geometry.horizontal and travel or 0)-w/2
            local y = geometry.cy+(geometry.horizontal and 0 or travel)-h/2
            result[#result+1] = {
                index=slot%count+1, x=x, y=y, w=w, h=h, radius=math.min(9,w*0.075,h*0.075),
                current=slot==focus, distance=distance,
                alpha=math.min(1,(geometry.outer-distance)/(geometry.outer-geometry.sides)),
            }
        end
    end
    table.sort(result,function(a,b)
        if a.current ~= b.current then return b.current end
        return a.distance > b.distance
    end)
    return result
end

return carousel
