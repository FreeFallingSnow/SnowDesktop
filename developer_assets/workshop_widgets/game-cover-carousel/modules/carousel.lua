local carousel = {}
local overlap = 0.36
local depthScale = 0.10

local function alignment(value)
    return value == "leading" and -1 or value == "trailing" and 1 or 0
end

function carousel.layout(width, height, options)
    local horizontal = width >= height
    local format,mode = options.format,options.mode
    local portrait = format == "portrait" or (format == "auto" and horizontal)
    local flat = mode == "flat"
    local alignX,alignY = alignment(options.horizontal),alignment(options.vertical)
    local crossAlignment = horizontal and alignY or alignX
    local ratio = portrait and 2/3 or 16/9
    local length = horizontal and width or height
    local room = length/2-math.min(12,length*0.035)
    -- Size the shared cross dimension from the viewport and a common cover ratio.
    -- The viewport then determines how many neighboring cards can be seen.
    local reference = horizontal and (portrait and 3/4 or 16/9) or (portrait and 3/2 or 9/16)
    local crossExtent = horizontal and height or width
    local inset = math.min(12,crossExtent*0.035)
    local usableCross = crossExtent-2*inset
    local scale = math.max(70,math.min(125,options.scale or 100))/100
    local cross = math.min(usableCross,math.min(usableCross*0.94,room*1.84/reference)*scale)
    local crossCenter = crossExtent/2+crossAlignment*(crossExtent/2-inset-cross/2)
    return {horizontal=horizontal,format=portrait and "portrait" or "landscape",
        cx=horizontal and width/2 or crossCenter,cy=horizontal and crossCenter or height/2,
        cross=cross,room=room,viewport=length/2,
        defaultSpan=cross*(horizontal and ratio or 1/ratio),maxSpan=room*2,
        flat=flat,deck=mode == "folder",alignment=crossAlignment,trackAlignment=horizontal and alignX or alignY,
        short=options.count and options.count <= 2,stackStep=math.min(4.5,inset/2),
        flatGap=math.min(8,room*0.045),
        fadeLength=options.fadeEdges and math.min(44,cross*0.25,length*0.25) or 0}
end

function carousel.nearest(position, count)
    if count == 0 then return nil end
    return math.floor(position+0.5)%count+1
end

local function spacing(geometry, a, b)
    if geometry.flat then
        return (a+b)*(1-depthScale)/2+geometry.flatGap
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
        if not card.inactive then
            local center = math.abs(axis-card.travel)
            local edge = math.max(0,center-(card.displaySpan or card.span)/2)
            if not closest or edge < distance or (edge == distance and
                (center < centerDistance or (center == centerDistance and card.travel < closest.travel))) then
                closest,distance,centerDistance = card,edge,center
            end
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

local function alignTrack(alignment, first, last, edge)
    local inset = math.min(12,edge*0.07)
    if last-first > 2*(edge-inset) then return 0 end
    if alignment == 0 then return -(first+last)/2 end
    return alignment < 0 and -edge+inset-first or edge-inset-last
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

local function coverSpan(geometry, image)
    if not image or not image.width or not image.height or image.width <= 0 or image.height <= 0 then
        return geometry.defaultSpan
    end
    local ratio = geometry.horizontal and image.width/image.height or image.height/image.width
    return math.max(geometry.cross*0.24,math.min(geometry.maxSpan,geometry.cross*ratio))
end

function carousel.deckSlot(position, flip)
    return flip and flip.progress >= 0.5 and flip.to or math.floor(position+0.5)
end

local function deckCards(geometry, position, count, imageAt, focus, flip)
    local active = carousel.deckSlot(position,flip)
    local hovered = focus and focus.axis ~= nil
    local strength = (hovered or focus and focus.defaultHover) and 1 or 0
    local previous,blend
    if focus and focus.resolve then
        local _,amount,snapshot,mix = focus.resolve(hovered and active%count+1 or nil,0,strength)
        strength,previous,blend = amount or strength,snapshot,mix
    end
    local horizontal = geometry.horizontal
    local function makeCard(slot, mainShift, lift, opacity)
        local index = slot%count+1
        local foreground = slot == active
        local span = coverSpan(geometry,imageAt(index))
        local baseScale = 1-depthScale*(1-strength)
        local old = previous and previous[index]
        if old then baseScale = old.scale+(baseScale-old.scale)*blend end
        local scale = baseScale*(1-lift*0.04)
        local main,cross = span*scale,geometry.cross*scale
        local travel = geometry.trackAlignment*(geometry.room-main/2)+mainShift
        local align = geometry.alignment*(geometry.cross-cross)/2
        local w,h = horizontal and main or cross,horizontal and cross or main
        return {index=index,slot=slot,offset=0,span=span,displaySpan=main,travel=travel,
            x=geometry.cx+(horizontal and travel or align)-w/2,
            y=geometry.cy+(horizontal and align or travel)-h/2,w=w,h=h,
            radius=math.min(9,w*0.075,h*0.075),scale=baseScale,depth=lift*0.45,opacity=opacity,
            visualKey=index,hovered=hovered and foreground,front=foreground and strength > 0,
            caption=true,inactive=not foreground}
    end
    local cards
    if flip then
        local t = flip.progress
        local ease = 1-(1-t)^2
        local incoming = makeCard(flip.to,flip.step*(1-ease)*geometry.stackStep,1-ease,1)
        local slide = math.min(geometry.room*0.76,geometry.defaultSpan*0.72)
        local outgoing = makeCard(position,-flip.step*slide*ease,0,
            1-math.max(0,(t-0.68)/0.32))
        local strip = math.min(geometry.fadeLength,slide*ease/3)
        local half = outgoing.displaySpan/2
        local leading = outgoing.travel-half < -geometry.viewport+strip
        local trailing = outgoing.travel+half > geometry.viewport-strip
        if strip >= 1 and (leading or trailing) then
            outgoing.edgeFade = {fadeLength=strip,scroll={offset=leading and math.ceil(strip) or 0,
                maximum=math.ceil(strip)*((leading and 1 or 0)+(trailing and 1 or 0)),
                orientation=horizontal and "horizontal" or "vertical"}}
        end
        cards = {incoming,outgoing}
    else
        cards = {makeCard(active,0,0,1)}
    end
    local backing = cards[1]
    local shift = geometry.stackStep*(geometry.alignment > 0 and -1 or 1)
    backing.backCount = math.min(2,count-1)
    backing.backX,backing.backY = horizontal and 0 or shift,horizontal and shift or 0
    return cards,0,nil,strength
end

function carousel.cards(geometry, position, count, imageAt, focus, flip)
    local result = {}
    if count == 0 then return result,0,nil,0 end
    if geometry.deck then return deckCards(geometry,position,count,imageAt,focus,flip) end
    local spans, visible = {}, {}
    local fades = geometry.fadeLength > 0
    local overscan = fades or geometry.flat or geometry.short
    local edge = fades and geometry.viewport or geometry.room
    local travelLimit = overscan and edge+geometry.maxSpan/2 or geometry.room
    local wrapLimit = count/2+(fades and 1 or 0)
    local reachesFade = false
    local function spanAt(slot)
        local index = slot%count+1
        local span = spans[index]
        if span then return span end
        span = coverSpan(geometry,imageAt(index))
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
                (count > 2 and distance > wrapLimit) then break end
            local index = slot%count+1
            local span = spanAt(slot)
            -- Visibility belongs to the wheel layout, independent of hover.
            local boundScale = geometry.flat and 1 or 1-depthScale*depthAt(offset,0)
            local half = span*(overscan and 1 or boundScale)/2
            local fits = overscan and travel+half > -edge and travel-half < edge
                or not overscan and travel-half >= -edge and travel+half <= edge
            if fits and (fades or not visible[index]) then
                visible[index] = true
                local outer = math.abs(travel)+span*(geometry.flat and 1-depthScale or boundScale)/2
                result[#result+1] = {index=index,slot=slot,offset=offset,travel=travel,span=span,outer=outer}
            end
            local nextSlot = slot+direction
            local step = spacing(geometry,span,spanAt(nextSlot))
            travel = travel+direction*step
            slot = nextSlot
        end
    end
    collect(anchor,center,-1)
    if count > 1 then collect(anchor+1,center+gap,1) end
    if fades then result,reachesFade = joinEdges(result,geometry) end
    if not geometry.flat and not reachesFade and count > 2 then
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
    local previous,blend,layerBlend
    if focus and focus.resolve then
        local offset,amount,snapshot,visualMix,orderMix =
            focus.resolve(hovered and hovered.index,focalOffset,strength,hovered and hovered.wrapSide)
        focalOffset,strength = offset,amount or strength
        previous,blend,layerBlend = snapshot,visualMix,orderMix
    end
    for _,card in ipairs(result) do
        local relative = card.offset-focalOffset
        local depth = depthAt(relative,geometry.alignment)
        local scale = 1-depthScale*(1+(depth-1)*strength)
        local shade,distance = 0.65+(depth-0.65)*strength,math.abs(relative)
        card.visualKey = card.wrapSide and card.wrapSide..card.index or card.index
        local old = previous and previous[card.visualKey]
        if old then
            scale = old.scale+(scale-old.scale)*blend
            shade = old.depth+(shade-old.depth)*blend
            distance = old.distance+(distance-old.distance)*layerBlend
        end
        card.scale,card.depth,card.distance = scale,shade,distance
        card.displaySpan,card.displayCross = card.span*scale,geometry.cross*scale
        card.flat,card.hovered = geometry.flat,card == hovered
    end
    if geometry.flat then placeFlat(result,position,geometry.flatGap) end
    local trackShift = 0
    if #result > 0 and
        (geometry.short or not reachesFade and geometry.trackAlignment ~= 0) then
        local first,last = math.huge,-math.huge
        for _,card in ipairs(result) do
            first = math.min(first,card.travel-card.displaySpan/2)
            last = math.max(last,card.travel+card.displaySpan/2)
        end
        trackShift = alignTrack(geometry.trackAlignment,first,last,edge)
    end
    local horizontal = geometry.horizontal
    local leading,trailing = false,false
    local displayed = {}
    for _,card in ipairs(result) do
        local span,cross = card.displaySpan,card.displayCross
        local travel = card.travel+trackShift
        if not overscan then
            -- Keep a full-size focused cover inside the boundary on hosts without fades.
            local limit = geometry.room-span/2
            travel = math.max(-limit,math.min(limit,travel))
        end
        local start,finish = travel-span/2,travel+span/2
        local inView = fades and finish > -edge and start < edge
            or not fades and start >= -edge and finish <= edge
        if inView then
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
