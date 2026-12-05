local style = {}
local gradientStops = widget.hasFeature("draw.gradientRect.stops")
local centered = {x="center",y="center"}
local leftCentered = {x="start",y="center"}
local palettes = {
    {0x365B91,0x243655,0x101928,0xA9CDFF},
    {0x76526E,0x482D4B,0x211528,0xF2BDCC},
    {0x2D6868,0x1E4248,0x12232D,0xA2E1CD},
    {0x66558D,0x392E5F,0x201A32,0xCDBFFF},
    {0x875C58,0x4B3748,0x261B2E,0xEFB99C},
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

local function paintTemplateBackground(colors, x, y, w, h, radius)
    if gradientStops then
        draw.gradientRect(x,y,w,h,{{0,colors[1]},{0.50,colors[2]},{1,colors[3]}},"diagonalDown",radius)
    else
        draw.gradientRect(x,y,w,h,colors[1],colors[3],"diagonalDown",radius)
    end
    if math.min(w,h) < 28 then return end
    draw.gradientRect(x,y,w,h,colors[3],colors[4],"diagonalUp",radius,0.14)
    draw.path({
        {op="move",x=x,y=y+h*0.76},
        {op="cubic",x1=x+w*0.36,y1=y+h*0.69,x2=x+w*0.68,y2=y+h*0.43,x=x+w,y=y+h*0.25},
        {op="line",x=x+w,y=y+h*0.53},
        {op="cubic",x1=x+w*0.65,y1=y+h*0.77,x2=x+w*0.35,y2=y+h*0.87,x=x,y=y+h*0.90},
        {op="close"},
    },{fillColor=colors[4],alpha=0.13})
    local engraving = {}
    for line=0,4 do
        local offset = h*0.025*line
        engraving[#engraving+1] = {op="move",x=x+w*0.08,y=y+h*0.72+offset}
        engraving[#engraving+1] = {op="cubic",x1=x+w*0.46,y1=y+h*0.65+offset,
            x2=x+w*0.65,y2=y+h*0.48+offset,x=x+w*0.91,y=y+h*0.31+offset}
    end
    for row=0,2 do
        for column=0,3 do
            local px,py = x+w*(0.75+0.048*column),y+h*(0.11+0.038*row)
            engraving[#engraving+1] = {op="move",x=px,y=py}
            engraving[#engraving+1] = {op="line",x=px+1.4,y=py}
        end
    end
    draw.path(engraving,{strokeColor=colors[4],thickness=0.9,alpha=0.27})
end

local function paintTemplate(item, x, y, w, h, radius, front)
    paintTemplateBackground(palette(item.id),x,y,w,h,radius)
    local short = math.min(w,h)
    if short < 7 then return end
    local horizontal = w >= h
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

function style.paint(card, item, image, launchProgress, imageFit)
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
        draw.gradientRect(x,y,w,h,0x273B52,0x191D31,"diagonalDown",r)
        draw.imageFit(image.handle,x,y,w,h,imageFit,"center",1,"linear",0,0.5,0.5,r)
        if card.caption and item.sample then
            title(item.title,x+w/2,y+h*0.81,w-r*2,math.min(20,short*0.20),false)
        end
    else
        paintTemplate(item,x,y,w,h,r,card.caption or card.flat)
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
