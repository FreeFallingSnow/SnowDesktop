local M = {}
local rateFields = module.require("modules/metrics.lua").rateFields
local TEXT_ANCHORS = {
    start = { x = "start", y = "center" },
    center = { x = "center", y = "center" },
    ["end"] = { x = "end", y = "center" },
}

function M.palette()
    local dark = widget.theme().contentTheme == 1
    return {
        text = dark and 0x152334 or 0xF5F8FF,
        sub = dark and 0x48596C or 0xC1D0E2,
        track = dark and 0x64748B or 0xB6C7DD,
        trackAlpha = dark and 0.18 or 0.14,
        cpu = dark and 0x007E99 or 0x53D6F2,
        gpu = dark and 0x7050BF or 0xB8A0FF,
        memory = dark and 0x167B54 or 0x88E5AF,
        vram = dark and 0xAD4F68 or 0xF2A3AD,
        battery = dark and 0x187C49 or 0x7DE3A7,
        disk = dark and 0x2568BD or 0x78B9FF,
        network = dark and 0x096BAA or 0x65BFFF,
        upload = dark and 0xAF573D or 0xF9AE99,
        warning = dark and 0xAD5C00 or 0xFFD185,
        danger = dark and 0xBC3045 or 0xFF8B98,
    }
end

local function measure(text, size, bold, width)
    return draw.measureText(text, size, width, bold)
end

local function bounds(metric)
    return metric.ink or { left = 0, top = 0, width = metric.width, height = metric.height }
end

-- Numeric fonts depend on a stable reference, never on the current reading.
local function font(reference, size, width, height, bold, wrap)
    for _ = 1, 3 do
        local metric = measure(reference, size, bold, wrap and width or nil)
        local ink = bounds(metric)
        local factor = math.min(1, width * 0.98 / math.max(metric.width, ink.width),
            height * 0.98 / math.max(ink.height, size * 0.2))
        if factor >= 0.999 then break end
        size = size * factor
    end
    return size
end

local function text(x, y, width, height, value, size, color, bold, align, wrap)
    local metric = measure(value, size, bold, wrap and width or nil)
    local ox, oy = x, y + height / 2
    local anchors
    anchors = TEXT_ANCHORS[align or "start"]
    if align == "center" then ox = ox + width / 2 end
    if align == "end" then ox = ox + width end
    -- Measurement and drawing share one line box; leave rounding room without
    -- invoking DirectWrite's end ellipsis on values that already fit.
    draw.text(ox, oy, value, size, color, wrap and width or math.max(width, metric.width + size * 0.12),
        bold, not wrap, math.max(metric.height + size * 0.15, height + size * 0.15),
        nil, nil, anchors)
end

local function label(x, y, width, height, value, size, color, align, bold, wrap)
    local fitted = font(value, size, width, height, bold, wrap)
    text(x, y, width, height, value, fitted, color, bold, align, wrap)
end

local function path(points, color, thickness, alpha)
    if #points < 2 then return end
    local commands = { { op = "move", x = points[1][1], y = points[1][2] } }
    for i = 2, #points do commands[#commands + 1] = { op = "line", x = points[i][1], y = points[i][2] } end
    draw.path(commands, { strokeColor = color, thickness = thickness, alpha = alpha or 1 })
end

function M.icon(mode, x, y, size, color)
    local t = size * 0.075
    if mode == "cpu" or mode == "gpu" then
        draw.strokeRect(x + size * 0.20, y + size * 0.20, size * 0.60, size * 0.60, color, size * 0.08, t)
        for i = 1, 3 do
            local p = size * (0.2 + i * 0.15)
            draw.line(x + p, y, x + p, y + size * 0.2, t, color)
            draw.line(x + p, y + size * 0.8, x + p, y + size, t, color)
            draw.line(x, y + p, x + size * 0.2, y + p, t, color)
            draw.line(x + size * 0.8, y + p, x + size, y + p, t, color)
        end
        if mode == "gpu" then draw.circle(x + size * 0.5, y + size * 0.5, size * 0.12, color) end
    elseif mode == "memory" or mode == "vram" then
        draw.strokeRect(x, y + size * 0.20, size, size * 0.56, color, size * 0.05, t)
        for i = 0, 2 do draw.rect(x + size * (0.14 + i * 0.26), y + size * 0.34,
            size * 0.15, size * 0.23, color, size * 0.02) end
        for i = 1, 5 do draw.line(x + size * i / 6, y + size * 0.76,
            x + size * i / 6, y + size * 0.91, t, color) end
    elseif mode == "battery" then
        draw.strokeRect(x, y + size * 0.25, size * 0.85, size * 0.5, color, size * 0.06, t)
        draw.rect(x + size * 0.89, y + size * 0.39, size * 0.11, size * 0.22, color, size * 0.02)
        draw.rect(x + size * 0.12, y + size * 0.37, size * 0.45, size * 0.26, color, size * 0.02)
    elseif mode == "disk" then
        draw.strokeRect(x + size * 0.12, y, size * 0.76, size, color, size * 0.08, t)
        draw.arc(x + size * 0.5, y + size * 0.36, size * 0.16, 0, 360, t, color)
        draw.line(x + size * 0.26, y + size * 0.77, x + size * 0.74, y + size * 0.77, t, color)
    else
        draw.arc(x + size * 0.5, y + size * 0.5, size * 0.45, 0, 360, t, color)
        draw.line(x + size * 0.05, y + size * 0.5, x + size * 0.95, y + size * 0.5, t, color)
        draw.arc(x + size * 0.5, y + size * 0.5, size * 0.23, 0, 360, t, color)
        draw.line(x + size * 0.5, y + size * 0.05, x + size * 0.5, y + size * 0.95, t, color)
    end
end

local function history(historyValues, field, now, x, y, width, height, maximum, color, scale, palette)
    for i = 0, 2 do
        draw.line(x, y + height * i / 2, x + width, y + height * i / 2,
            scale * 0.003, palette.track, 0.2)
    end
    local latest = historyValues[#historyValues]
    if not latest then return end
    -- Keep both rate channels on the same sample clock between timer ticks.
    local gapMs = field=="diskTemperature" and 18000 or 3000
    local age = now - latest.time
    local finish = latest.timestamp + (age > gapMs and age or 0)
    local points, lastTime, endpoint = {}, nil, nil
    local function flush()
        if #points >= 2 then
            local area = { { op = "move", x = points[1][1], y = y + height } }
            for _, point in ipairs(points) do area[#area + 1] = { op = "line", x = point[1], y = point[2] } end
            area[#area + 1] = { op = "line", x = points[#points][1], y = y + height }
            area[#area + 1] = { op = "close" }
            draw.path(area, { fillColor = color, alpha = 0.10 })
            path(points, color, scale * 0.009)
        end
        points = {}
    end
    for _, entry in ipairs(historyValues) do
        local value = entry[field]
        if field=="diskTemperature" and value then value=math.max(0,value) end
        if value and entry.time >= now - 60000 then
            if lastTime and (entry.timestamp <= lastTime or entry.timestamp - lastTime > gapMs) then flush() end
            local point = { x + width * math.max(0, 1 - (finish - entry.timestamp) / 60000),
                y + height * (1 - math.min(1, value / maximum)) }
            points[#points + 1], endpoint, lastTime = point, point, entry.timestamp
        elseif entry.time >= now - 60000 then
            flush()
            lastTime, endpoint = nil, nil
        end
    end
    flush()
    if endpoint then draw.circle(endpoint[1], endpoint[2], scale * 0.014, color) end
end

local function capacityTrack(x, y, width, height, percent, color, palette, radius, vertical)
    draw.rect(x, y, width, height, palette.track, radius, palette.trackAlpha)
    if percent > 0 then
        if vertical then
            draw.pushClip(x,y+height*(1-percent/100),width,height*percent/100)
        else
            draw.pushClip(x, y, width * percent / 100, height)
        end
        draw.rect(x, y, width, height, color, radius)
        draw.popClip()
    end
    draw.strokeRect(x, y, width, height, palette.track, radius, math.min(width,height)*0.025, 0.35)
end

function M.batteryRows(info,c,format,full)
    local rows={}
    if not info then return rows end
    local function add(name,value,reference)
        if value then rows[#rows+1]={label=name,value=value,reference=reference or value} end
    end
    local function quantity(name,amount,unit,digits,reference)
        if amount then add(name,format.quantity(amount,unit,digits),reference) end
    end
    if info.power then
        local rate=math.abs(info.power)
        add(info.power>0 and c.charge_rate or c.discharge_rate,
            rate<0.05 and "<"..format.quantity(0.1,"W",1) or format.quantity(rate,"W",1),"888.8 W")
    end
    if info.remaining then add(c.remaining,format.duration(info.remaining)) end
    quantity(c.temperature,info.temperature,"°C",0,"188 °C")
    if full then
        quantity(c.voltage,info.voltage,"V",2)
        quantity(c.current,info.current,"A",2)
        quantity(c.capacity,info.capacity,"Wh",1)
        quantity(c.full_capacity,info.full,"Wh",1)
        quantity(c.design_capacity,info.design,"Wh",1)
        quantity(c.health,info.health,"%",0)
        quantity(c.cycles,info.cycles,"",0)
    end
    return rows
end

local function detailRows(mode,info,c,format)
    if not info then return {} end
    if mode=="battery" then return M.batteryRows(info,c,format,false) end
    local rows={}
    local function add(name,value,unit,digits,reference)
        if value then rows[#rows+1]={label=name,value=format.quantity(value,unit,digits),reference=reference} end
    end
    add(c.temperature,info.temperature,"°C",0,"188 °C")
    add(c.power,info.power,"W",1,"888.8 W")
    add(c.frequency,info.frequency,"GHz",2,"8.88 GHz")
    return rows
end

-- Keep each label beside its own value when there is just one reading.
local function details(rows,x,y,w,h,s,p)
    if #rows==1 then
        local item=rows[1]
        local size=s*0.070
        local left=measure(item.label,size*0.82,false).width
        local right=measure(item.reference,size,true).width
        local gap=s*0.045
        local factor=math.min(1,(w-gap)/(left+right))
        local start=x+(w-gap-(left+right)*factor)/2
        text(start,y,left*factor,h,item.label,size*0.82*factor,p.sub)
        label(start+left*factor+gap,y,right*factor,h,item.value,size*factor,p.text,"start",true)
        return
    end
    h=math.min(h,s*0.16)
    local gap=s*0.025
    local cell=(w-gap*(#rows-1))/#rows
    local nameSize,valueSize=s*0.050,s*0.064
    for _,row in ipairs(rows) do
        nameSize=math.min(nameSize,font(row.label,nameSize,cell,h*0.40,false))
        valueSize=math.min(valueSize,font(row.reference,valueSize,cell,h*0.50,true))
    end
    for i,row in ipairs(rows) do
        local left=x+(i-1)*(cell+gap)
        text(left,y,cell,h*0.40,row.label,nameSize,p.sub,false,"center")
        label(left,y+h*0.45,cell,h*0.55,row.value,valueSize,p.text,"center",true)
    end
end

local function percentage(reading,format,x,y,w,h,size,p,align)
    -- The side-by-side layout reserves a column for telemetry. Fit 0–99% to
    -- one size there, and reserve three digits only when rounding shows 100%.
    local value=format.percent(reading.percent)
    local full=format.percent(100)
    local reference=align=="start" and value~=full and format.percent(88) or full
    local unit=size/100
    local fixed=font(reference,100,w/unit,h/unit,true)*unit
    text(x,y,w,h,value,fixed,p.text,true,align or "center")
end

local function batteryState(reading,c)
    if reading.charging then return c.charging end
    if reading.acPower then return reading.percent>=100 and c.charged or c.plugged_in end
    return reading.saver and c.saver or c.on_battery
end

local function battery(reading,x,y,w,h,s,p)
    local width=math.min(w,h*3.0)
    local height=math.min(h,width*0.42)
    local body=width*0.935
    x,y=x+(w-width)/2,y+(h-height)/2
    local color=reading.percent<=20 and not reading.charging and p.danger or p.battery
    draw.strokeRect(x,y,body,height,p.sub,height*0.16,s*0.007)
    draw.rect(x+width*0.955,y+height*0.29,width*0.042,height*0.42,p.sub,height*0.045)
    local inset=math.min(s*0.017,height*0.16)
    capacityTrack(x+inset,y+inset,body-inset*2,height-inset*2,reading.percent,color,p,height*0.09)
    if reading.charging then
        local cx,cy=x+body/2,y+height/2
        path({{cx+height*0.09,cy-height*0.29},{cx-height*0.10,cy},
            {cx+height*0.10,cy},{cx-height*0.09,cy+height*0.29}},p.text,s*0.009)
    end
end

local function disk(reading,x,y,w,h,s,p,c,format,wide)
    local tall=h>w*1.65
    if not wide then
        local limit=w*(tall and 2.35 or 1.36)
        if h>limit then y,h=y+(h-limit)/2,limit end
    end
    local stroke=s*0.048
    local band=wide and w*0.49 or w
    local ringW=wide and w*0.45 or w
    local ringH=wide and h or (tall and w or h*0.76)
    local cx,cy=x+w-ringW/2,y+ringH/2
    local radius=(math.min(ringW,ringH)*0.94-stroke)/2
    draw.arc(cx,cy,radius,-90,360,stroke,p.track,p.trackAlpha)
    if reading.percent>0 then draw.arc(cx,cy,radius,-90,reading.percent*3.6,stroke,p.disk) end
    local inner=radius-stroke/2-s*0.01
    percentage(reading,format,cx-inner*0.90,cy-inner*0.40,inner*1.80,inner*0.80,inner*0.95,p)
    local used=format.capacity(reading.used,reading.total)
    if wide or tall then
        if tall then y,h=y+ringH,h-ringH end
        local free=format.bytes(math.max(0,reading.total-reading.used))
        label(x,y+h*0.10,band,h*0.14,c.available,s*0.064,p.sub,"center")
        label(x,y+h*0.26,band,h*0.31,free,s*0.154,p.text,"center",true)
        label(x,y+h*0.68,band,h*0.16,c.used.."  "..used,s*0.060,p.sub,"center")
    else
        label(x,y+ringH,band,h-ringH,used,s*0.067,p.sub,"center")
    end
end

local function volumeList(volumes,x,y,w,h,s,p,c,format)
    -- Pack columns only when they still leave room for a drive and its capacity.
    local count=#volumes
    local cols=math.max(1,math.min(count,math.floor(math.sqrt(count*w/(h*3.1))+0.5)))
    local rows=math.ceil(count/cols)
    local gap=s*0.08
    local width=(w-(cols-1)*gap)/cols
    local rowH=math.min(h/rows,width*0.64)
    y=y+(h-rowH*rows)/2
    local size=math.min(rowH*0.26,width*0.095,s*0.116)
    local barH=math.min(size*0.44,rowH*0.12)
    for i,v in ipairs(volumes) do
        local left=x+math.floor((i-1)/rows)*(width+gap)
        local top=y+((i-1)%rows)*rowH
        local percent=v.percent and format.percent(v.percent) or "—"
        local amount=v.percent and format.capacity(v.used,v.total) or c.unavailable
        local name=v.source
        if v.label~="" and width>=size*12 then name=name.."  "..v.label end
        local compact=rowH<width*0.25
        local lineH=size*1.15
        local lineY=top+rowH/2-(compact and size*0.93 or size*1.37)
        local nameW=compact and width*0.32 or width*0.65
        label(left,lineY,nameW,lineH,name,size,p.text,"start",true)
        label(left+width*0.70,lineY,width*0.30,lineH,percent,size,p.text,"end",true)
        if compact then
            label(left+width*0.34,lineY,width*0.45,lineH,amount,size*0.75,p.sub,"center")
        else
            label(left,lineY+size*1.15,width,size*0.85,amount,size*0.73,p.sub)
        end
        if v.percent then
            capacityTrack(left,lineY+size*(compact and 1.40 or 2.32),width,barH,v.percent,p.disk,p,barH/2)
        end
    end
end

local function historyChart(values,now,x,y,w,h,s,p,c,mode)
    local dot=s*0.014
    history(values,"value",now,x,y+dot,w-dot,h-dot-s*0.11,100,p[mode],s,p)
    label(x,y+h-s*0.068,w,s*0.068,c.history,s*0.049,p.sub)
end

local function gauge(mode,reading,readings,values,now,x,y,w,h,s,t,p,c,format,aspect)
    local curve=mode=="cpu" or mode=="gpu"
    local power=mode=="battery"
    local wide=aspect>=1.40
    if curve and not wide and aspect>=0.80 then
        local numberH=h*0.36
        local side=math.min(w*0.31,t*0.37)
        local leftW=w-side-t*0.038
        local offset=#readings==0 and (w-leftW)/2 or 0
        percentage(reading,format,x+offset,y,leftW,numberH,t*0.34,p,#readings==0 and "center" or "start")
        if #readings>0 then
            local rowH=math.min(t*0.095,numberH/#readings)
            local top=y+(numberH-#readings*rowH)/2
            for i,item in ipairs(readings) do
                label(x+w-side,top+(i-1)*rowH,side,rowH,item.value,t*0.059,p.text,"end",true)
            end
        end
        historyChart(values,now,x,y+h*0.41,w,h*0.59,s,p,c,mode)
        return
    end
    local verticalTrack=not curve and not power and h>w*2.05
    if not wide and not curve and not verticalTrack then
        local limit=s*(power and 1.32 or 1.05)
        if h>limit then y,h=y+(h-limit)/2,limit end
    end
    local summaryW=wide and math.min(w*0.45,s*1.08) or w
    local summaryH=wide and h or math.min(s*0.81,h*(curve and 0.50 or 0.55))
    local graphX=wide and x+summaryW+s*0.07 or x
    local graphY=wide and y or y+summaryH+s*0.045
    local graphW,graphH=x+w-graphX,y+h-graphY
    local scale=not wide and math.min(t,s*1.18) or s
    local block=math.min(summaryH,scale*0.61)
    local top=y+(summaryH-block)/2
    local numberH=block*0.60
    local numberY=curve and #readings==0 and y+(summaryH-numberH)/2 or top
    percentage(reading,format,x,numberY,summaryW,numberH,s*(wide and 0.29 or 0.36),p)
    if #readings>0 then
        details(readings,x,top+block*0.67,summaryW,block*0.33,scale,p)
    elseif power then
        label(x,top+block*0.63,summaryW,block*0.24,batteryState(reading,c),s*0.066,p.sub,"center")
    elseif not curve then
        local fixed=font(format.capacityReference(reading.total),s*0.078,summaryW,block*0.24,false)
        text(x,top+block*0.66,summaryW,block*0.24,format.capacity(reading.used,reading.total),fixed,p.sub,false,"center")
    end
    if curve then
        historyChart(values,now,graphX,graphY,graphW,graphH,s,p,c,mode)
    elseif power then
        local statusH=#readings>0 and math.min(s*0.145,graphH*0.29) or 0
        local bh=math.min(graphH-statusH,s*0.38)
        local by=graphY+(graphH-bh-statusH)/2
        battery(reading,graphX,by,graphW,bh,s,p)
        if statusH>0 then
            label(graphX,by+bh+statusH*0.20,graphW,statusH*0.80,batteryState(reading,c),s*0.060,p.sub,"center")
        end
    else
        local vram=mode=="vram"
        if verticalTrack then
            local width=s*(vram and 0.22 or 0.16)
            local cap=s*0.16
            local height=graphH-2*cap
            capacityTrack(graphX+(graphW-width)/2,graphY+cap,width,height,reading.percent,
                p[mode],p,vram and s*0.025 or width/2,true)
            label(graphX,graphY,graphW,cap,c.available,s*0.075,p.sub,"center")
            label(graphX,graphY+cap+height,graphW,cap,vram and c.dedicated or c.used,s*0.075,p.sub,"center")
            return
        end
        local barH=math.min(s*(vram and 0.13 or 0.085),graphH*0.39)
        local captionH=math.min(s*0.13,graphH*0.46)
        local by=graphY+(graphH-barH-captionH)/2
        capacityTrack(graphX,by,graphW,barH,reading.percent,p[mode],p,vram and s*0.017 or barH/2)
        if vram then
            for i=1,3 do draw.line(graphX+graphW*i/4,by+barH+s*0.012,graphX+graphW*i/4,
                by+barH+s*0.025,s*0.004,p.sub,0.6) end
            label(graphX,by+barH+s*0.02,graphW,captionH,c.dedicated,s*0.055,p.sub,"center")
        else
            local fixed=math.min(font(c.used,s*0.055,graphW*0.46,captionH,false),
                font(c.available,s*0.055,graphW*0.46,captionH,false))
            text(graphX,by+barH,graphW*0.46,captionH,c.used,fixed,p.sub)
            text(graphX+graphW*0.54,by+barH,graphW*0.46,captionH,c.available,fixed,p.sub,false,"end")
        end
    end
end

local function diskSensors(devices,now,x,y,w,h,s,p,c)
    if not devices or #devices==0 then
        label(x,y,w,h,c.unavailable,s*.062,p.sub,"center")
        return
    end
    local row=math.min(s*.40,math.max(s*.27,h/#devices))
    -- Keep the track at the widget edge and the readings inside the content inset.
    local clip={type="rect",x=0,y=y,width=layout.contentWidth(),height=h}
    -- Match the host's nearest-pixel viewport extent, including exact-fit rows.
    local extent=math.floor(row*#devices+.5)
    local scroll=interaction.scroll({key="monitor.disks",shape=clip,contentHeight=extent})
    draw.pushClip(clip.x,clip.y,clip.width,clip.height,{scroll=scroll})
    for i,drive in ipairs(devices) do
        local top=y+(i-1)*row-scroll.offset
        if top+row>y and top<y+h then
            local size=math.min(row*.22,s*.065)
            local temp=drive.temperature and string.format("%.0f °C",drive.temperature) or "—"
            label(x,top,w*.72,row*.40,drive.id.." · "..drive.model,size,p.text,"start",true)
            label(x+w*.73,top,w*.27,row*.40,temp,size*1.12,p.text,"end",true)
            if #drive.points>0 then
                history(drive.points,"diskTemperature",now,x,top+row*.45,w-s*.015,row*.38,100,p.disk,s,p)
            else
                label(x,top+row*.41,w,row*.42,c.history,size*.74,p.sub)
            end
        end
    end
    draw.popClip()
end

function M.render(mode, reading, values, now, c, format)
    local w,h=layout.contentWidth(),layout.contentHeight()
    local s=math.min(w,h)
    local pad,p=s*0.062,M.palette()
    local x,bw=pad,w-pad*2
    -- Layout is a property of the allocated aspect ratio, never the measured text.
    local aspect=math.floor(w/h*100+0.5)/100
    local t=math.min(w*1.35,h*0.89)
    local titleH,iconSize=t*0.105,t*0.065
    local titleFont=font(c[mode],t*0.064,bw*0.62-t*0.155,titleH,true)
    local titleInk=bounds(measure(c[mode],titleFont,true))
    local selectorW=titleInk.width+t*0.155
    local selectorX=x+bw-selectorW
    local titleX=selectorX+iconSize+t*0.028
    local source=reading.source or c[mode.."_source"] or ""
    if mode=="disk" then source=reading.diskModel or c.disk_source end
    if reading.stale then source=source=="" and c.stale or source.." · "..c.stale end
    if source~="" then
        draw.marqueeText({key="monitor.source",x=x,y=pad,width=selectorX-x-t*0.045,height=titleH,
            text=source,size=titleFont,bold=true,color=p.text,speed=t*0.12,gap=t*0.10,inkCentered=true})
    end
    M.icon(mode,selectorX,pad+(titleH-iconSize)/2,iconSize,p.text)
    text(titleX,pad,titleInk.width+t*0.004,titleH,c[mode],titleFont,p.text,true)
    local arrowX=titleX+titleInk.width+t*0.025
    local arrowY=pad+titleH*0.5
    path({{arrowX,arrowY-t*0.008},{arrowX+t*0.014,arrowY+t*0.007},
        {arrowX+t*0.028,arrowY-t*0.008}},p.sub,t*0.005)
    if interaction.isHovered("monitor.selector") then
        draw.line(titleX,pad+titleH,arrowX+t*0.028,pad+titleH,s*0.004,p.sub,0.6)
    end
    local y=pad+titleH+s*0.056
    local bh=h-pad-y
    local readings=detailRows(mode,reading.info,c,format)
    local diskTabs
    if mode=="disk" and reading.status~="permission" then
        local tabH=math.min(s*.135,bh*.25)
        local tabW=bw/2
        diskTabs={y=y,h=tabH,w=tabW}
        local selected=reading.temperatureView and 2 or 1
        draw.rect(x,y,bw,tabH,p.track,tabH*.32,p.trackAlpha)
        draw.rect(x+(selected-1)*tabW,y,tabW,tabH,p.disk,tabH*.32,.27)
        for i,title in ipairs({c.diskCapacity,c.temperature}) do
            label(x+(i-1)*tabW,y,tabW,tabH,title,tabH*.49,i==selected and p.text or p.sub,"center",i==selected)
        end
        y=y+tabH+s*.025
        bh=math.max(1,h-pad-y)
    end
    if diskTabs and reading.temperatureView then
        diskSensors(reading.devices,now,x,y,bw,bh,s,p,c)
    elseif reading.status~="ready" then
        local groupH=math.min(bh,s*0.60)
        local gy=y+(bh-groupH)/2
        label(x,gy,bw,groupH*0.48,"—",s*0.25,p.sub,"center",true)
        label(x,gy+groupH*0.56,bw,groupH*0.44,c[reading.status] or c.unavailable,
            s*0.059,p.sub,"center",false,true)
    elseif mode=="disk" and (#reading.volumes>1 or not reading.percent) then
        volumeList(reading.volumes,x,y,bw,bh,s,p,c,format)
    elseif mode=="disk" then
        disk(reading,x,y,bw,bh,s,p,c,format,aspect>=1.40)
    elseif rateFields[mode] then
        local fields=rateFields[mode]
        local headings=mode=="network" and {"↓ "..c.download,"↑ "..c.upload} or {c.read,c.write}
        local stacked=bw/bh<0.85
        local gap=stacked and s*0.12 or s*0.075
        local cellW=stacked and bw or (bw-gap)/2
        local cellH=stacked and (bh-gap)/2 or bh
        local top=y
        local maximum=1
        for _,entry in ipairs(values) do maximum=math.max(maximum,entry[fields[1]] or 0,entry[fields[2]] or 0) end
        local reference=format.rateReference()
        local valueFont=font(reference,s*0.205,cellW,cellH*0.25,true)
        local nameFont=math.min(font(headings[1],s*0.057,cellW,cellH*0.13,false),
            font(headings[2],s*0.057,cellW,cellH*0.13,false))
        local unitFont=font("MiB/s",s*0.051,cellW,cellH*0.13,false)
        for i,field in ipairs(fields) do
            local nx=x+(stacked and 0 or (i-1)*(cellW+gap))
            local ny=top+(stacked and (i-1)*(cellH+gap) or 0)
            local color=i==1 and p.network or p.upload
            text(nx,ny,cellW,cellH*0.13,headings[i],nameFont,color)
            local amount,unit=format.rateParts(reading[field])
            text(nx,ny+cellH*0.17,cellW,cellH*0.25,amount,valueFont,p.text,true)
            text(nx,ny+cellH*0.43,cellW,cellH*0.13,unit,unitFont,p.sub)
            history(values,field,now,nx,ny+cellH*0.64,cellW-s*0.012,cellH*0.35,
                maximum,color,s,p)
        end
    else
        gauge(mode,reading,readings,values,now,x,y,bw,bh,s,t,p,c,format,aspect)
    end
    if reading.stale then
        draw.circle(w-pad*0.62,pad*0.55,s*0.012,p.warning)
    end
    local flow=rateFields[mode]
    local summary
    if diskTabs and reading.temperatureView then
        local items={c.temperature}
        for _,drive in ipairs(reading.devices or {}) do
            items[#items+1]=drive.model.." "..(drive.temperature and string.format("%.0f °C",drive.temperature) or "—")
        end
        summary=table.concat(items,", ")
    elseif reading.status~="ready" then
        summary=c[reading.status] or c.unavailable
    elseif reading.volumes then
        local items={}
        for i,v in ipairs(reading.volumes) do
            items[i]=v.source.." "..(v.percent and (format.percent(v.percent).." "..format.capacity(v.used,v.total)) or c.unavailable)
        end
        summary=table.concat(items,", ")
    elseif flow then
        summary=c[flow[1]].." "..format.rate(reading[flow[1]])..", "..c[flow[2]].." "..format.rate(reading[flow[2]])
    else
        summary=format.percent(reading.percent)
    end
    local announced=c[mode]..": "..summary
    for _,item in ipairs(readings) do
        announced=announced..", "..item.label.." "..item.value
    end
    interaction.region({key="monitor.body",shape={type="rect",x=0,y=0,width=w,height=h},
        events={contextMenu={id="monitor.menu",scope="component"}},
        accessibility={role="group",label=announced}})
    if diskTabs then
        for i,title in ipairs({c.diskCapacity,c.temperature}) do
            local id=i==1 and "disk.capacity" or "disk.temperature"
            interaction.region({key=id,shape={type="rect",x=x+(i-1)*diskTabs.w,y=diskTabs.y,width=diskTabs.w,height=diskTabs.h},
                cursor="hand",events={click={id=id}},accessibility={role="button",label=title}})
        end
    end
    interaction.region({key="monitor.selector",shape={type="rect",x=selectorX,y=pad*0.5,
        width=selectorW,height=titleH+pad},cursor="hand",
        events={click={id="selector.open"},contextMenu={id="monitor.menu",scope="component"}},
        accessibility={role="button",label=c.choose}})
end

return M
