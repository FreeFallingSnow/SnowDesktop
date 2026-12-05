local style = {}
local centered = {x="center",y="center"}
local leftCentered = {x="start",y="center"}
local palettes = {
    {0x344F7D,0x18223A,0x87BBFA}, {0x69516A,0x30233B,0xEBA6D0},
    {0x2A5D59,0x172D35,0xA1DDCB}, {0x534573,0x22253C,0xC5B5F0},
    {0x365F7B,0x212B47,0xAAC8F7},
}

local function palette(id)
    local hash = 0
    for i=1,#id do hash = (hash*31+id:byte(i))%256 end
    return palettes[hash%#palettes+1]
end

local function controller(cx, cy, size)
    local w,h = size,size*0.52
    draw.gradientRect(cx-w/2,cy-h/2,w,h,0xE2ECFC,0x9DAFCB,"diagonalDown",h*0.37)
    local x, arm = cx-w*0.23,w*0.095
    draw.rect(x-arm,cy-h*0.055,arm*2,h*0.11,0x25344B,1)
    draw.rect(x-h*0.055,cy-arm,h*0.11,arm*2,0x25344B,1)
    draw.circle(cx+w*0.19,cy-h*0.13,h*0.085,0x25344B)
    draw.circle(cx+w*0.32,cy+h*0.10,h*0.085,0x25344B)
end

local function title(text, x, y, width, size, alignLeft)
    if size < 5 or width < 4 then return end
    local minimum = size*0.70
    while size > minimum and draw.measureText(text,size,width,true).height > size*3.1 do
        size = math.max(minimum,size*0.82)
    end
    local anchor = alignLeft and leftCentered or centered
    local height = size*3.2
    draw.text(x,y+1,text,size,0x101827,width,true,false,height,0.85,nil,anchor)
    draw.text(x,y,text,size,0xF5F8FF,width,true,false,height,1,nil,anchor)
end

local function paintTemplate(item, x, y, w, h, radius, front, horizontal)
    local colors = palette(item.id)
    draw.gradientRect(x,y,w,h,colors[1],colors[2],"diagonalDown",radius)
    local short = math.min(w,h)
    if short < 7 then return end
    for line=0,2 do
        local offset = h*(0.04*line)
        draw.path({
            {op="move",x=x+w*0.08,y=y+h*0.65+offset},
            {op="cubic",x1=x+w*0.30,y1=y+h*0.42+offset,x2=x+w*0.68,y2=y+h*0.58+offset,
                x=x+w*0.92,y=y+h*0.25+offset},
        },{strokeColor=colors[3],thickness=1,alpha=0.24-0.05*line})
    end
    local iconSize = short*(horizontal and 0.56 or 0.62)
    local iconX = horizontal and x+short*0.12+iconSize/2 or x+w/2
    local iconY = y+h*(horizontal and 0.5 or 0.44)
    if item.reference then
        draw.icon(item.reference,iconX-iconSize/2,iconY-iconSize/2,iconSize)
    else
        controller(iconX,iconY,iconSize)
    end
    if horizontal then
        local start = iconX+iconSize/2+short*0.09
        title(item.title,start,iconY,x+w-short*0.12-start,math.min(22,short*0.16),true)
    elseif front then
        title(item.title,x+w/2,y+h*0.81,w*0.86,math.min(24,short*0.17),false)
    end
end

local function paintCover(card, image, x, y, w, h, radius)
    draw.gradientRect(x,y,w,h,0x273B52,0x191D31,"diagonalDown",radius)
    if card.originalWidth and image.width and image.height and image.width > 0 and image.height > 0 then
        local scale = math.min(card.originalWidth/image.width,card.originalHeight/image.height)
        local width = w*image.width*scale/card.originalWidth
        local height = h*image.height*scale/card.originalHeight
        draw.imageFit(image.handle,x+(w-width)/2,y+(h-height)/2,width,height,
            "fill","center",1,"linear",0,0.5,0.5,radius)
    else
        draw.imageFit(image.handle,x,y,w,h,"contain","center",1,"linear",0,0.5,0.5,radius)
    end
end

function style.paint(card, item, image, launchProgress)
    local x,y,w,h,r = card.x,card.y,card.w,card.h,card.radius
    local highlight = 0
    if launchProgress then
        local press = math.sin(math.pi*math.min(1,launchProgress*1.65))
        local scale = 1-0.055*press
        x,y = x+w*(1-scale)/2,y+h*(1-scale)/2
        w,h,r = w*scale,h*scale,r*scale
        highlight = math.sin(math.pi*launchProgress)^0.75
    end
    local short = math.min(w,h)
    local depth = card.depth
    draw.shadow(x,y,w,h,0x111323,math.min(9-4*depth,short*0.085),
        r,0,math.min(4-2*depth,short*0.04),0.45-0.19*depth)
    if image then
        paintCover(card,image,x,y,w,h,r)
        if card.caption and item.sample then
            title(item.title,x+w/2,y+h*0.81,w-r*2,math.min(20,short*0.20),false)
        end
    else
        local horizontal = (card.originalWidth or w) >= (card.originalHeight or h)
        paintTemplate(item,x,y,w,h,r,card.caption or card.flat,horizontal)
    end
    if depth > 0 then
        draw.rect(x,y,w,h,0x172034,r,0.14*depth)
    end
    if short > 2 then
        draw.strokeRect(x+0.5,y+0.5,w-1,h-1,0xE4ECFF,r,1,0.46-0.23*depth+(card.hovered and 0.10 or 0))
        if highlight > 0 and short > 5 then
            draw.strokeRect(x+1,y+1,w-2,h-2,0xDAEFFF,r,2,highlight*0.88)
        end
    end
end

return style
