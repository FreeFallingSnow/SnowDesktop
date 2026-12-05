local carousel = {}
local overlap = 0.36
local folderOverlap = 0.73
local depthScale = 0.10

function carousel.layout(width, height, format, mode, anchor, fadeEdges)
    local horizontal = width >= height
    local portrait = format == "portrait" or (format == "auto" and horizontal)
    local flat = mode == "flat"
    local folder = mode == "folder"
    local alignment = anchor == "leading" and -1 or anchor == "trailing" and 1 or 0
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
        flat=flat,folder=folder,alignment=alignment,flatGap=math.min(8,room*0.045),
        fadeLength=fadeEdges and math.min(44,cross*0.25,length*0.25) or 0}
end

function carousel.nearest(position, count)
    if count == 0 then return nil end
    return math.floor(position+0.5)%count+1
end

local function spacing(geometry, a, b)
    if geometry.flat then
        return (a+b)*(1-depthScale)/2+geometry.flatGap
    end
    return (a+b)/2-(geometry.folder and folderOverlap or overlap)*math.min(a,b)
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
        local edge = math.max(0,center-(card.displaySpan or card.span)/2)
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

local function placeFlat(cards, position, gap)
    table.sort(cards,function(a,b) return a.slot < b.slot end)
    local anchor = math.floor(position)
    local travel,center,following = 0,0,nil
    local previous
    for _,card in ipairs(cards) do
        if previous then travel = previous.travel+(previous.displaySpan+card.displaySpan)/2+gap end
        card.travel = travel
        if card.slot == anchor then center = travel end
        if card.slot == anchor+1 then following = travel end
        previous = card
    end
    if following then center = center+(following-center)*(position-anchor) end
    for _,card in ipairs(cards) do card.travel = card.travel-center end
end

local function joinEdges(cards, geometry)
    table.sort(cards,function(a,b)
        local first,second = math.abs(a.offset),math.abs(b.offset)
        if first == second then return a.offset < b.offset end
        return first < second
    end)
    local primary,allowed = {}, {}
    local edge,strip = geometry.viewport,geometry.fadeLength
    local reachesFade = false
    for _,card in ipairs(cards) do
        local original = primary[card.index]
        if not original then
            primary[card.index] = card
        elseif card.travel*original.travel < 0 and
            math.min(card.outer,original.outer) > edge-strip and
            math.max(card.outer,original.outer) > edge then
            -- Keep both end fragments when the same cover joins the loops.
            card.wrapSide = card.travel < 0 and "leading" or "trailing"
        end
        if not original or card.wrapSide then
            allowed[#allowed+1] = card
            reachesFade = reachesFade or card.outer > edge-strip
        end
    end
    return allowed,reachesFade
end

function carousel.cards(geometry, position, count, imageAt, focus)
    local result = {}
    if count == 0 then return result,0,nil,0 end
    local spans, visible = {}, {}
    local fades = geometry.fadeLength > 0
    local overscan = fades or geometry.flat
    local edge = fades and geometry.viewport or geometry.room
    local travelLimit = overscan and edge+geometry.maxSpan/2 or geometry.room
    local wrapLimit = count/2+(fades and 1 or 0)
    local reachesFade = false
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
    local progress = position-anchor
    local front = geometry.folder and math.min(geometry.room*0.55,
        (count-1)*spacing(geometry,geometry.defaultSpan,geometry.defaultSpan)/2) or 0
    local center = geometry.folder and front or -progress*gap
    local function collect(slot, travel, direction)
        for _=1,128 do
            local offset = slot-position
            local distance = math.abs(offset)
            if math.abs(travel) >= travelLimit or
                (count <= 2 and (slot < 0 or slot >= count)) or
                (geometry.folder and (slot < anchor or slot >= anchor+count)) or
                (not geometry.folder and count > 2 and distance > wrapLimit) then break end
            local index = slot%count+1
            local span = spanAt(slot)
            if geometry.folder and slot == anchor and progress > 0 then
                -- Move the outgoing cover through the free edge. The next card
                -- advances from the pile and reaches the front on the same snap.
                travel = front+(edge+span/2-front)*progress
            end
            -- Visibility belongs to the wheel layout, independent of hover.
            local boundScale = geometry.flat and 1 or 1-depthScale*depthAt(offset,0)
            local fits = overscan and math.abs(travel)-span/2 < edge
                or not overscan and math.abs(travel)+span*boundScale/2 <= geometry.room
            if fits and (fades or not visible[index]) then
                visible[index] = true
                local outer = math.abs(travel)+span*(geometry.flat and 1-depthScale or boundScale)/2
                result[#result+1] = {index=index,slot=slot,offset=offset,travel=travel,span=span,outer=outer}
            end
            local nextSlot = slot+direction
            local step = spacing(geometry,span,spanAt(nextSlot))
            travel = travel+(geometry.folder and -direction or direction)*step
            slot = nextSlot
        end
    end
    collect(anchor,center,-1)
    if count > 1 then
        local following = geometry.folder and front-(1-progress)*gap or center+gap
        collect(anchor+1,following,1)
    end
    if fades and not geometry.folder then result,reachesFade = joinEdges(result,geometry) end
    if not geometry.flat and not geometry.folder and not reachesFade and count > 2 then
        result = pairedStack(result,math.floor(position+0.5))
    end
    local hovered
    if focus then
        if focus.matches then
            local nearest
            for _,card in ipairs(result) do
                if focus.matches(card.index) then
                    local distance = math.abs(card.travel-(focus.axis or 0))
                    if not nearest or distance < nearest then hovered,nearest = card,distance end
                end
            end
        end
        hovered = hovered or carousel.closest(result,focus.axis)
    end
    local focalOffset = hovered and hovered.offset or 0
    local defaultHover = focus and focus.defaultHover
    if defaultHover == nil then defaultHover = not geometry.flat end
    local strength = (hovered or defaultHover) and 1 or 0
    if focus and focus.resolve then
        local offset,amount = focus.resolve(hovered and hovered.index,focalOffset,strength,hovered and hovered.wrapSide)
        focalOffset,strength = offset,amount or strength
    end
    for _,card in ipairs(result) do
        local relative = card.offset-focalOffset
        local depth = depthAt(relative,geometry.alignment)
        local scale = 1-depthScale*(1+(depth-1)*strength)
        card.displaySpan,card.displayCross = card.span*scale,geometry.cross*scale
        card.depth = 0.65+(depth-0.65)*strength
        card.distance,card.flat = math.abs(relative),geometry.flat
    end
    if geometry.flat then placeFlat(result,position,geometry.flatGap) end
    local horizontal = geometry.horizontal
    local leading,trailing = false,false
    local displayed = {}
    for _,card in ipairs(result) do
        local span,cross = card.displaySpan,card.displayCross
        local travel = card.travel
        if not overscan then
            -- Keep a full-size focused cover inside the boundary on hosts without fades.
            local limit = geometry.room-span/2
            travel = math.max(-limit,math.min(limit,travel))
        end
        local inView = fades and math.abs(travel)-span/2 < edge
            or not fades and math.abs(travel)+span/2 <= edge
        if inView then
            local start,finish = travel-span/2,travel+span/2
            leading = leading or fades and start < -edge+geometry.fadeLength
            trailing = trailing or fades and finish > edge-geometry.fadeLength
            local align = geometry.alignment*(geometry.cross-cross)/2
            local w,h = horizontal and span or cross,horizontal and cross or span
            card.x = geometry.cx+(horizontal and travel or align)-w/2
            card.y = geometry.cy+(horizontal and align or travel)-h/2
            card.w,card.h,card.radius = w,h,math.min(9,w*0.075,h*0.075)
            card.travel = travel
            displayed[#displayed+1] = card
        end
    end
    table.sort(displayed,function(a,b)
        if a.distance == b.distance then
            if (a == hovered) ~= (b == hovered) then return b == hovered end
            return a.offset < b.offset
        end
        return a.distance > b.distance
    end)
    local front = displayed[#displayed]
    if front then
        front.front = strength > 0
        front.caption = front.front or not geometry.flat
    end
    local fade
    if leading or trailing then
        local strip = math.ceil(geometry.fadeLength)
        local before,after = leading and strip or 0,trailing and strip or 0
        -- A fixed strip keeps the opacity continuous as a card crosses the edge.
        fade = {fadeLength=geometry.fadeLength,scroll={offset=before,maximum=before+after,
            orientation=horizontal and "horizontal" or "vertical"}}
    end
    return displayed,focalOffset,fade,strength
end

return carousel
