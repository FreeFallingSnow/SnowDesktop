local style = {}
local centered = {x="center",y="center"}
local leftCentered = {x="start",y="center"}
local palettes = {
    {0x7188AA,0x203451}, {0xAA765F,0x482E49}, {0x619789,0x204855},
    {0x8C779F,0x37324B}, {0x668FB5,0x1D2B50},
}

function style.imageFit(image, width, height)
    if not image.width or not image.height or image.width <= 0 or image.height <= 0 then
        return "contain"
    end
    -- Fill close ratios such as 920:430 art on a 16:9 card. Keep the whole picture
    -- when filling would crop more than one fifth of either original dimension.
    local relative = image.width*height/(image.height*width)
    return relative >= 0.8 and relative <= 1.25 and "cover" or "contain"
end

local function palette(id)
    local hash = 0
    for i=1,#id do hash = (hash*31+id:byte(i))%256 end
    return palettes[hash%#palettes+1]
end

local function controller(cx, cy, size, alpha)
    local w,h = size,size*0.52
    draw.rect(cx-w/2,cy-h/2,w,h,0xE2ECFC,h*0.37,alpha)
    local x, arm = cx-w*0.23,w*0.095
    draw.rect(x-arm,cy-h*0.055,arm*2,h*0.11,0x25344B,1,alpha)
    draw.rect(x-h*0.055,cy-arm,h*0.11,arm*2,0x25344B,1,alpha)
    draw.circle(cx+w*0.19,cy-h*0.13,h*0.085,0x25344B,alpha)
    draw.circle(cx+w*0.32,cy+h*0.10,h*0.085,0x25344B,alpha)
end

local function title(text, x, y, width, size, horizontal, alpha)
    if size < 5 or width < 4 then return end
    if horizontal then
        local minimum = size*0.70
        while size > minimum and draw.measureText(text,size,width,true).height > size*3.1 do
            size = math.max(minimum,size*0.82)
        end
    end
    local anchor = horizontal and leftCentered or centered
    local height = size*(horizontal and 3.2 or 1.7)
    draw.text(x,y+1,text,size,0x101827,width,true,not horizontal,height,alpha*0.85,nil,anchor)
    draw.text(x,y,text,size,0xF5F8FF,width,true,not horizontal,height,alpha,nil,anchor)
end

local function paintTemplate(item, x, y, w, h, radius, alpha, current)
    local colors = palette(item.id)
    draw.gradientRect(x,y,w,h,colors[1],colors[2],"diagonalDown",radius,alpha*0.80)
    draw.gradientRect(x,y,w,h,0xE6F0FF,0x25273C,"diagonalUp",radius,alpha*0.15)
    local short = math.min(w,h)
    if short < 7 then return end
    local inset = math.max(2,radius*0.42)
    draw.strokeRect(x+inset,y+inset,w-2*inset,h-2*inset,0xE9F1FF,
        math.max(0,radius-inset),0.8,alpha*0.16)
    local horizontal = w >= h
    local tile = short*(horizontal and 0.50 or 0.52)
    local iconX = horizontal and x+short*0.13+tile/2 or x+w/2
    local iconY = y+h/2
    local tileX, tileY, tileRadius = iconX-tile/2,iconY-tile/2,tile*0.24
    draw.gradientRect(tileX,tileY,tile,tile,0xECF3FF,0x161E34,"diagonalDown",tileRadius,alpha*0.29)
    draw.strokeRect(tileX+0.5,tileY+0.5,tile-1,tile-1,0xF2F6FF,tileRadius,0.8,alpha*0.30)
    local iconSize = tile*0.74
    if item.reference then
        draw.icon(item.reference,iconX-iconSize/2,iconY-iconSize/2,iconSize,alpha)
    else
        controller(iconX,iconY,iconSize,alpha)
    end
    if horizontal then
        local start = iconX+tile/2+short*0.12
        title(item.title,start,iconY,x+w-short*0.12-start,math.min(22,short*0.16),true,alpha)
    elseif current then
        title(item.title,x+w/2,y+h*0.85,w-radius*2,math.min(24,short*0.18),false,alpha)
    end
end

function style.paint(card, item, image, launchProgress)
    local x,y,w,h,r,a = card.x,card.y,card.w,card.h,card.radius,card.alpha
    local highlight = 0
    if launchProgress then
        local press = math.sin(math.pi*math.min(1,launchProgress*1.65))
        local scale = 1-0.055*press
        x,y = x+w*(1-scale)/2,y+h*(1-scale)/2
        w,h,r = w*scale,h*scale,r*scale
        highlight = math.sin(math.pi*launchProgress)^0.75
    end
    local short = math.min(w,h)
    draw.shadow(x,y,w,h,0x111323,math.min(card.current and 8 or 5,short*0.085),
        r,0,math.min(card.current and 4 or 2,short*0.04),a*(card.current and 0.30 or 0.20))
    if image then
        local fit = style.imageFit(image,w,h)
        if fit == "contain" then
            draw.gradientRect(x,y,w,h,0x273B52,0x191D31,"diagonalDown",r,a*0.85)
        end
        draw.imageFit(image.handle,x,y,w,h,fit,"center",a*0.97,"linear",0,0.5,0.5,r)
        if card.current and item.sample then
            title(item.title,x+w/2,y+h*0.84,w-r*2,math.min(20,short*0.20),false,a)
        end
    else
        paintTemplate(item,x,y,w,h,r,a,card.current)
    end
    if short > 2 then
        draw.strokeRect(x+0.5,y+0.5,w-1,h-1,0xE4ECFF,r,1,a*(card.current and 0.62 or 0.33))
        if highlight > 0 and short > 5 then
            draw.strokeRect(x+1,y+1,w-2,h-2,0xDAEFFF,r,2,a*highlight*0.88)
        end
    end
end

return style
