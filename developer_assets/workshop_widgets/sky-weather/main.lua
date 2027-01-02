local weather=module.require("modules/weather.lua")
local json=module.require("modules/json.lua")
local cities=module.require("modules/cities.lua")
local fluent={
    city=utf8.char(0xF4F8), -- location_20_regular
    refresh=utf8.char(0xF13D), -- arrow_clockwise_20_regular
    close=utf8.char(0xF369), -- dismiss_20_regular
    settings=utf8.char(0xF6A9), -- settings_20_regular
}
-- Reserve the fixed controls plus three complete city results in the panel.
local cityPanelRows=14
local function skyImage(name)
    return resource.image(name,{onDemand=true})
end
local skies={sky=skyImage("sky"),cloudy=skyImage("cloudy"),rain=skyImage("rain"),
    snow=skyImage("snow"),fog=skyImage("fog"),night=skyImage("night")}
local previousSky
local weekdayKeys={"lua_widget.sky_weather.sun_day","lua_widget.sky_weather.mon_day",
    "lua_widget.sky_weather.tue_day","lua_widget.sky_weather.wed_day","lua_widget.sky_weather.thu_day",
    "lua_widget.sky_weather.fri_day","lua_widget.sky_weather.sat_day"}
local sourceKeys={satellite="lua_widget.sky_weather.location_satellite",wifi="lua_widget.sky_weather.location_wifi",cellular="lua_widget.sky_weather.location_cellular"}
local function config()
    local selection=storage.get("citySelection")
    local valid=cities.valid(selection)
    return {location=valid and tostring(selection.lat)..","..tostring(selection.lon) or "",
        cityName=valid and (selection.device and l10n.tr("lua_widget.sky_weather.current_location") or selection.name) or nil,
        interval=math.max(600,math.min(21600,tonumber(storage.get("interval")) or 1800)),
        unit=storage.get("unit")=="f" and "f" or "c"}
end
local function skyBackgroundEnabled()
    local value=storage.get("skyBackground")
    return value~="0" and value~=false
end
local function themePalette()
    local light=widget.theme().contentTheme==1
    return {primary=light and 0x161616 or 0xFFFFFF,secondary=light and 0x565656 or 0xD0D0D0,
        card=light and 0x161616 or 0xFFFFFF,cardAlpha=light and 0.05 or 0.08,
        cool=light and 0x2378B6 or 0x76C9FF,warm=light and 0xDE821A or 0xFFBF61}
end
local function palette()
    if skyBackgroundEnabled() then
        return {primary=0xFFFFFF,secondary=0xDCEAFF,card=0x7DA8E4,cardAlpha=0.16}
    end
    return themePalette()
end
local CENTER_X={x="center"}
local TOP_Y={y="start"}
local CENTER_Y={y="center"}
local function text(x,y,value,size,color,width,bold,height,anchors)
    draw.text(x,y,tostring(value),size,color,width,bold or false,true,
        height or size*1.5,nil,nil,anchors)
end
local function center(x,y,width,value,size,color,bold)
    text(x+width/2,y,value,size,color,width,bold,nil,CENTER_X)
end
local function textAtInkTop(x,y,value,size,color,width,bold,measured,height)
    measured=measured or draw.measureText(tostring(value),size,0,bold or false)
    text(x,y,value,size,color,width,bold,
        height or measured.height,TOP_Y)
    return measured
end
local function textAtInkCenter(x,y,value,size,color,width,bold,measured)
    measured=measured or draw.measureText(tostring(value),size,0,bold or false)
    text(x,y,
        value,size,color,width,bold,measured.height,CENTER_Y)
end
local function forecastLabel(day,data)
    return day.date==data.localTime:sub(1,10) and l10n.tr("lua_widget.sky_weather.today") or l10n.tr(weekdayKeys[(weather.weekday(day.date) or 0)+1])
end
local function sun(x,y,s)
    draw.circle(x,y,s*0.45,0xFC9012,1)
    for i=1,12 do
        local t=i/12
        local color=0xFF0000+math.floor(146+53*t)*256+math.floor(15+23*t)
        draw.circle(x-s*0.075*t,y-s*0.095*t,s*(0.45-0.035*i),color,1)
    end
end
local function circularArc(commands,cx,from,sweep)
    local count=math.ceil(math.abs(sweep)/(math.pi*0.5))
    local step=sweep/count;local tangent=4/3*math.tan(step*0.25)
    for i=0,count-1 do
        local a,b=from+step*i,from+step*(i+1)
        local ax,ay,bx,by=math.cos(a),math.sin(a),math.cos(b),math.sin(b)
        commands[#commands+1]={op="cubic",x1=cx+ax-tangent*ay,y1=ay+tangent*ax,
            x2=cx+bx+tangent*by,y2=by-tangent*bx,x=cx+bx,y=by}
    end
end
-- The outer arc keeps the full disc's center; both arcs meet at identical tips.
local moonOffset=0.68
local moonScale=0.50
local moonAngle=math.acos(moonOffset*0.5)
local moonPath={{op="move",x=moonOffset*0.5,y=-math.sin(moonAngle)}}
circularArc(moonPath,0,-moonAngle,-math.pi*2+moonAngle*2)
circularArc(moonPath,moonOffset,math.pi-moonAngle,moonAngle*2)
moonPath[#moonPath+1]={op="close"}
local function moon(x,y,s)
    local commands={}
    for _,p in ipairs(moonPath) do
        local q={op=p.op}
        for k,v in pairs(p) do if k~="op" then q[k]=(k:sub(1,1)=="x" and x or y)+v*s*moonScale end end
        commands[#commands+1]=q
    end
    draw.path(commands,{fillColor=0xFFE6A2,alpha=1})
end
local function cloud(x,y,s)
    draw.circle(x-s*0.28,y+s*0.04,s*0.21,0xD7E8F9,1)
    draw.circle(x,y-s*0.10,s*0.30,0xE9F3FF,1)
    draw.circle(x+s*0.28,y+s*0.02,s*0.21,0xF6FAFF,1)
    draw.rect(x-s*0.46,y+s*0.03,s*0.94,s*0.27,0xDEECFC,s*0.13,1)
end
local function glyph(kind,x,y,s)
    if kind=="sun" then sun(x,y,s)
    elseif kind=="moon" then moon(x,y,s)
    elseif kind=="cloudSun" or kind=="cloudMoon" then
        if kind=="cloudSun" then sun(x-s*0.15,y-s*0.13,s*0.77) else moon(x-s*0.15,y-s*0.13,s*0.77) end
        cloud(x+s*0.12,y+s*0.19,s*0.74)
    elseif kind=="unknown" then
        draw.circle(x,y,s*0.35,0xD8E8F5,0.7)
        center(x-s*0.5,y-s*0.33,s,l10n.tr("lua_widget.sky_weather.unknown_glyph"),s*0.47,0x294B74,true)
    else
        cloud(x,y-s*0.12,s*0.92)
        if kind=="rain" or kind=="rainHeavy" then
            for i=1,(kind=="rainHeavy" and 4 or 3) do
                local dx=x+s*(-0.45+i*0.19)
                draw.line(dx,y+s*0.25,dx-s*0.06,y+s*0.47,s*0.065,0x79C9FF,1)
            end
        elseif kind=="snow" then
            for i=-1,1 do draw.circle(x+i*s*0.22,y+s*0.39,s*0.065,0xE5F6FF,1) end
        elseif kind=="thunder" then
            draw.path({{op="move",x=x+s*0.09,y=y+s*0.12},{op="line",x=x-s*0.12,y=y+s*0.40},
                {op="line",x=x+s*0.01,y=y+s*0.40},{op="line",x=x-s*0.10,y=y+s*0.62},
                {op="line",x=x+s*0.24,y=y+s*0.28},{op="line",x=x+s*0.10,y=y+s*0.28},{op="close"}},
                {fillColor=0xFFD367,alpha=1})
        elseif kind=="fog" then
            draw.line(x-s*0.4,y+s*0.28,x+s*0.3,y+s*0.28,s*0.055,0xD7E9FC,1)
            draw.line(x-s*0.3,y+s*0.43,x+s*0.4,y+s*0.43,s*0.055,0xD7E9FC,0.7)
        end
    end
end
local statusWeatherIcons = {
    sun = utf8.char(0xF8A1), -- weather_sunny_20_regular
    moon = utf8.char(0xF87D), -- weather_moon_20_regular
    cloudSun = utf8.char(0xF880), -- weather_partly_cloudy_day_20_regular
    cloudMoon = utf8.char(0xF883), -- weather_partly_cloudy_night_20_regular
    cloud = utf8.char(0xF86E), -- weather_cloudy_20_regular
    fog = utf8.char(0xF874), -- weather_fog_20_regular
    rain = utf8.char(0xF886), -- weather_rain_20_regular
    rainHeavy = utf8.char(0xF886),
    snow = utf8.char(0xF892), -- weather_snow_20_regular
    thunder = utf8.char(0xF8A4), -- weather_thunderstorm_20_regular
    unknown = utf8.char(0xED81), -- time_and_weather_20_regular
}
local statusThermometer = utf8.char(0xF78F) -- temperature_20_regular
local function currentTemperature(data, unit)
    local temperature = weather.temperature(data and data.temp, unit)
    if data then
        local suffix = l10n.tr(unit == "f" and "lua_widget.sky_weather.fahrenheit" or "lua_widget.sky_weather.celsius")
        temperature = temperature:gsub("°$", suffix)
    end
    return temperature
end
local function barMetrics(context, model, thickness)
    local scale = context.dpi.scaleX
    local data = model.weather.weather
    local conditionKey, kind = weather.condition(data and data.code, data and data.night)
    local condition = l10n.tr(conditionKey)
    local unit = storage.get("unit") == "f" and "f" or "c"
    local temperature = currentTemperature(data, unit)
    if context.orientation == "vertical" then
        local padding = math.min(4 * scale, thickness * 0.08)
        local width = thickness - 2 * padding
        local icon = math.min(26 * scale, width * 0.72)
        local font = math.min(13 * scale, width * 0.43)
        local label = temperature
        if draw.measureText(label, font, 0, false).width > width then
            label = weather.temperature(data and data.temp, unit)
        end
        local measured = draw.measureText(label, font, 0, false)
        font = font * math.min(1, width / math.max(1, measured.width))
        local gap = font >= 8 * scale and padding or 0
        if gap == 0 then font = 0 end
        return {kind=kind, condition=condition, temperature=temperature, primary=label,
            iconSize=icon, textSize=font, gap=gap, textWidth=width,
            extent=2*padding+icon+gap+font*1.4}
    end
    local primary, secondary = temperature, nil
    if data and thickness >= 40 * context.dpi.scaleY then
        primary = temperature .. "  " .. condition
        local today = weather.currentDays(data)
        if today and weather.finite(today.high) and weather.finite(today.low) then
            secondary = weather.temperature(today.high, unit) .. "/" .. weather.temperature(today.low, unit)
        end
    end
    local textSize = math.min(12 * scale, thickness * 0.58)
    local detailSize = 11 * scale
    local first = draw.measureText(primary, textSize, 0, false)
    local second = secondary and draw.measureText(secondary, detailSize, 0, false)
    local iconSize = math.min(17 * scale, thickness * 0.78)
    local gap = math.min(4 * scale, thickness * 0.16)
    local padding = math.min(5 * scale, thickness * 0.17)
    local textWidth = math.min(152 * scale, math.ceil(math.max(first.width, second and second.width or 0) + scale))
    return {kind = kind, temperature = temperature, condition = condition, primary = primary, secondary = secondary,
        textSize = textSize, detailSize = detailSize, first = first, second = second, iconSize = iconSize, gap = gap,
        padding = padding, textWidth = textWidth, extent = 2 * padding + iconSize + gap + textWidth}
end
local function measureBar(context, model)
    local vertical = context.orientation == "vertical"
    local thickness = vertical and context.pixelSize.width or context.pixelSize.height
    return math.ceil(barMetrics(context, model, thickness).extent /
        (vertical and context.dpi.scaleY or context.dpi.scaleX))
end
local function drawHorizontal(row, width, height, color)
    local columnWidth = math.min(row.textWidth, width - 2 * row.padding - row.iconSize - row.gap)
    local showText = columnWidth >= row.textSize * 1.5
    local contentWidth = row.iconSize + (showText and row.gap + columnWidth or 0)
    local left = (width - contentWidth) * 0.5
    local iconX = left + row.iconSize * 0.5
    local lineStep = showText and row.secondary and row.textSize * 1.25 or 0
    local firstY = (height - lineStep) * 0.5
    draw.glyph(statusWeatherIcons[row.kind], iconX, firstY, row.iconSize, color, "fluent")
    if showText then
        local x = left + row.iconSize + row.gap
        textAtInkCenter(x, firstY, row.primary, row.textSize, color, columnWidth, false, row.first)
        if row.secondary then
            local secondY = firstY + lineStep
            draw.glyph(statusThermometer, iconX, secondY, row.iconSize, color, "fluent")
            textAtInkCenter(x, secondY, row.secondary, row.detailSize, color, columnWidth, false, row.second)
        end
    end
end
local function renderBar(context, model)
    local width, height = layout.width(), layout.height()
    local vertical = context.orientation == "vertical"
    local row = barMetrics(context, model, vertical and width or height)
    local color = widget.theme().contentTheme == 1 and 0x202020 or 0xFFFFFF
    if vertical then
        local textHeight = row.textSize * 1.4
        local show = textHeight > 0 and height >= row.iconSize + row.gap + textHeight
        local step = show and row.gap + textHeight or 0
        draw.glyph(statusWeatherIcons[row.kind], width/2, (height-step)/2,
            math.min(height, row.iconSize), color, "fluent")
        if show then
            text(width/2, (height+row.iconSize+row.gap)/2, row.primary, row.textSize,
                color, row.textWidth, false, textHeight, {x="center", y="center"})
        end
    else
        drawHorizontal(row, width, height, color)
    end
    local data = model.weather.weather
    local tooltip
    if data then
        local unit = storage.get("unit") == "f" and "f" or "c"
        local details = row.condition .. " " .. row.temperature
        if weather.finite(data.feels) then
            details = details .. "\n" .. l10n.tr("lua_widget.sky_weather.feels", weather.temperature(data.feels, unit))
        end
        if row.secondary then details = details .. "\n" .. row.secondary end
        tooltip = {title = model.weather.city or config().cityName or "", text = details}
    end
    local dock = context.surface == "dock"
    local events = { contextMenu = { id = "weather.menu", scope = "component" } }
    if dock then events.click = { id = "weather.details" } end
    interaction.region({
        key = dock and "weather.dock" or "weather.statusBar",
        shape = { type = "rect", x = 0, y = 0, width = width, height = height },
        events = events, cursor = "hand",
        tooltip = tooltip,
        accessibility = { role = "button", label = row.condition .. " " .. row.temperature ..
            (row.secondary and " " .. row.secondary or "") },
    })
end
local function background(_context,m)
    if not skyBackgroundEnabled() then previousSky=nil; return end
    local w,h=layout.contentWidth(),layout.contentHeight()
    local data=m.weather.weather
    local scene=weather.background(data and data.code,nil)
    if data then scene=weather.background(data.code,data.night) end
    local bitmap=skies[scene.asset]
    if bitmap then
        -- Drawing requests only this scene's decode. Keep the previous scene
        -- while the host prepares its replacement on the background worker.
        draw.imageFit(bitmap,0,0,w,h,"cover","center",1)
        local imageStatus=resource.status(bitmap)
        if imageStatus and (imageStatus.state~="ready" or imageStatus.resident==false) then
            if previousSky and previousSky~=bitmap then
                draw.imageFit(previousSky,0,0,w,h,"cover","center",1)
            end
        else previousSky=bitmap end
    end
    if scene.night then
        draw.gradientRect(0,0,w,h,0x101C4D,0x223D71,"vertical",0,0.85)
    elseif scene.asset=="rain" then draw.gradientRect(0,0,w,h,0x243B59,0x182D50,"vertical",0,scene.heavy and 0.64 or 0.47)
    elseif scene.asset=="fog" or scene.asset=="snow" then draw.gradientRect(0,0,w,h,0x536F90,0x345572,"vertical",0,0.61)
    elseif scene.asset=="cloudy" then draw.gradientRect(0,0,w,h,scene.overcast and 0x3B4E68 or 0x3E628D,0x294766,"vertical",0,scene.overcast and 0.55 or 0.40)
    else draw.gradientRect(0,0,w,h,0x28528E,0x183E79,"vertical",0,0.64) end
    if scene.mostlyClear and not scene.night then draw.gradientRect(0,0,w,h,0x3978BD,0x285A99,"vertical",0,0.3) end
    if scene.thunder then
        local x,y,s=w*0.88,h*0.11,math.min(w,h)*0.15
        local bolt={{op="move",x=x+s*0.12,y=y},{op="line",x=x-s*0.17,y=y+s*0.52},
            {op="line",x=x,y=y+s*0.52},{op="line",x=x-s*0.08,y=y+s},
            {op="line",x=x+s*0.29,y=y+s*0.35},{op="line",x=x+s*0.10,y=y+s*0.35},{op="close"}}
        draw.path(bolt,{fillColor=0xDAE9FF,alpha=0.4})
    end
end
local function region(id,x,y,w,h,label,colors)
    interaction.region({key=id,shape={type="roundedRect",x=x,y=y,width=w,height=h,radius=h*0.22},
        cursor="hand",focusable=true,tooltip=label,accessibility={role="button",label=label},
        events={click={id=id},keyDown={id="keyboard",value=id},contextMenu={id="weather.menu"}}})
    if interaction.isHovered(id) or interaction.isFocused(id) then
        local ink=(colors or palette()).primary
        draw.rect(x,y,w,h,ink,h*0.22,0.10)
        if interaction.isFocused(id) then draw.strokeRect(x,y,w,h,ink,h*0.22,h*0.045,0.8) end
    end
end
local function status(m)
    local a=m.weather
    if a.loading then return l10n.tr("lua_widget.sky_weather.loading") end
    if a.error=="permission" then return l10n.tr("lua_widget.sky_weather.permission") end
    if a.error=="choose_city" then return l10n.tr("lua_widget.sky_weather.choose_hint") end
    if a.error=="city_missing" then return l10n.tr("lua_widget.sky_weather.no_results") end
    if a.error then return l10n.tr("lua_widget.sky_weather.network_error") end
    if a:stale() then return l10n.tr("lua_widget.sky_weather.stale") end
    return ""
end
local function percent(value)
    if not weather.finite(value) or value<0 or value>100 then return "—" end
    return tostring(weather.round(value)).."%"
end
local function renderStatusPanel(context,m)
    local w,h=layout.contentWidth(),layout.contentHeight()
    local u=math.min(context.dpi.scaleX,w/332,h/346)
    local colors=themePalette()
    local ink,muted=colors.primary,colors.secondary
    local a=m.weather
    local data,unit=a.weather,storage.get("unit")=="f" and "f" or "c"
    local function label(x,y,value,size,color,width,bold,align)
        text(x,y,value,size*u,color,width,bold,nil,{x=align or "start",y="center"})
    end
    local chooseCity=l10n.tr("lua_widget.sky_weather.choose_city")
    local city=a.city~="" and a.city or chooseCity
    local button=30*u
    local refreshX=w-2*button-4*u
    region("weather.cities",0,0,math.min(refreshX,draw.measureText(city,16*u,0,true).width+36*u),button,chooseCity,colors)
    draw.glyph(fluent.city,button/2,button/2,18*u,ink,"fluent")
    label(button,button/2,city,16,ink,refreshX-button-6*u,true)
    region("refresh",refreshX,0,button,button,l10n.tr("lua_widget.sky_weather.refresh"),colors)
    draw.glyph(fluent.refresh,refreshX+button/2,button/2,18*u,ink,"fluent")
    region("weather.close",w-button,0,button,button,l10n.tr("lua_widget.sky_weather.close"),colors)
    draw.glyph(fluent.close,w-button/2,button/2,18*u,ink,"fluent")
    local note=status(m)
    if not data then
        draw.glyph(statusWeatherIcons.unknown,w/2,h*0.34,48*u,muted,"fluent")
        draw.text(w/2,h*0.51,note,14*u,ink,w-24*u,false,false,60*u,nil,nil,{x="center",y="center"})
        local settings=a.error=="permission"
        local action=settings and l10n.tr("lua_widget.sky_weather.settings") or chooseCity
        local width=math.min(w-12*u,draw.measureText(action,14*u,0,true).width+32*u)
        local x,y=(w-width)/2,h*0.68
        draw.rect(x,y-button/2,width,button,ink,6*u,colors.cardAlpha)
        region(settings and "settings" or "weather.choose",x,y-button/2,width,button,action,colors)
        label(w/2,y,action,14,ink,width,true,"center")
        return
    end

    local condition,kind=weather.condition(data.code,data.night)
    local cy=67*u
    glyph(kind,32*u,cy,52*u)
    local temperature=currentTemperature(data,unit)
    local size=36
    local tw=draw.measureText(temperature,size*u,0,false).width
    size=size*math.min(1,114*u/tw)
    label(72*u,cy,temperature,size,ink,118*u)
    local infoX=math.max(w*0.49,86*u+math.min(tw,114*u))
    local description=l10n.tr(condition)
    local descriptionSize=15*math.min(1,(w-infoX-2*u)/draw.measureText(description,15*u,0,true).width)
    label(infoX,cy-11*u,description,descriptionSize,ink,w-infoX,true)
    label(infoX,cy+11*u,l10n.tr("lua_widget.sky_weather.feels",weather.temperature(data.feels,unit)),13,muted,w-infoX)
    local wind=weather.finite(data.wind) and data.wind>=0 and tostring(weather.round(data.wind)).." km/h" or "—"
    draw.rect(0,102*u,w,34*u,ink,8*u,colors.cardAlpha)
    label(w*0.25,119*u,l10n.tr("lua_widget.sky_weather.humidity",percent(data.humidity)),13,ink,w/2-8*u,false,"center")
    label(w*0.75,119*u,l10n.tr("lua_widget.sky_weather.wind",wind),13,ink,w/2-8*u,false,"center")
    draw.line(w/2,111*u,w/2,127*u,u,ink,0.14)

    label(6*u,156*u,l10n.tr("lua_widget.sky_weather.five_days"),13,ink,w*0.47,true)
    label(w-6*u,156*u,l10n.tr("lua_widget.sky_weather.precipitation"),12,muted,w*0.49,false,"end")
    -- Each daily range uses the same temperature scale across the forecast.
    local low,high=data.days[1].low,data.days[1].high
    for _,day in ipairs(data.days) do
        low,high=math.min(low,day.low),math.max(high,day.high)
    end
    local cached=a:stale()
    local row=(h-200*u)/5
    local track=w*0.25
    for i,day in ipairs(data.days) do
        local y=170*u+(i-0.5)*row
        local _,icon=weather.condition(day.code,false)
        local dayLabel=cached and day.date:sub(6) or forecastLabel(day,data)
        label(6*u,y,dayLabel,13,ink,w*0.18,i==1)
        glyph(icon,w*0.24,y,21*u)
        label(w*0.405,y,weather.temperature(day.low,unit),13,muted,w*0.12,false,"end")
        local start=w*0.435
        local step=(track-5*u)/math.max(1,high-low)
        draw.rect(start,y-2.5*u,track,5*u,ink,2.5*u,0.12)
        draw.gradientRect(start+(day.low-low)*step,y-2.5*u,5*u+(day.high-day.low)*step,5*u,
            colors.cool,colors.warm,"horizontal",2.5*u,1)
        label(w*0.715,y,weather.temperature(day.high,unit),13,ink,w*0.13,true)
        label(w-6*u,y,percent(day.pop),13,muted,w*0.13,false,"end")
    end
    if cached and not a.loading and a.error~="permission" then note=l10n.tr("lua_widget.sky_weather.stale") end
    if note=="" then note=l10n.tr("lua_widget.sky_weather.updated",data.localTime:match("T(%d%d:%d%d)") or data.localTime) end
    draw.line(0,h-26*u,w,h-26*u,u,ink,0.12)
    label(6*u,h-10*u,l10n.tr("lua_widget.sky_weather.provider"),11,muted,w*0.41)
    draw.text(w-6*u,h-12*u,note,11*u,muted,w*0.54,false,false,26*u,nil,nil,{x="end",y="center"})
end
local function render(_context,m)
    local w,h=layout.contentWidth(),layout.contentHeight();local short=math.min(w,h)
    local p=short*0.065;local colors=palette();local a=m.weather;local data=a.weather;local cfg=config()
    local header=short*0.07;local title=a.city~="" and a.city or l10n.tr("lua_widget.sky_weather.choose_city")
    local headerCenter=p+header*0.18
    local headerHeight=header*1.35;local headerTop=headerCenter-headerHeight*0.5
    local titleWidth=w-p*2-header*3.6
    local titleSize=header*0.68
    local measuredTitle=draw.measureText(title,titleSize,0,true)
    local titleDisplayWidth=math.min(measuredTitle.width,titleWidth-header*0.8)
    region("cities",p-header*0.22,headerTop,header*1.90+titleDisplayWidth,headerHeight,l10n.tr("lua_widget.sky_weather.choose_city"))
    draw.path({{op="move",x=p+header*0.05,y=headerCenter-header*0.09},{op="line",x=p+header*0.62,y=headerCenter-header*0.32},
        {op="line",x=p+header*0.4,y=headerCenter+header*0.32},{op="line",x=p+header*0.3,y=headerCenter+header*0.03},{op="close"}},
        {fillColor=colors.primary,alpha=1})
    textAtInkCenter(p+header*0.9,headerCenter,title,titleSize,colors.primary,
        titleWidth-header*0.8,true,measuredTitle)
    local cx=p+header*1.2+titleDisplayWidth
    draw.line(cx,headerCenter-header*0.075,cx+header*0.15,headerCenter+header*0.075,header*0.04,colors.primary,1)
    draw.line(cx+header*0.15,headerCenter+header*0.075,cx+header*0.30,headerCenter-header*0.075,header*0.04,colors.primary,1)
    local rx=w-p-header*2.25
    region("refresh",rx,headerTop,header*1.1,headerHeight,l10n.tr("lua_widget.sky_weather.refresh"))
    draw.arc(rx+header*0.55,headerCenter,header*0.23,35,290,header*0.065,colors.primary,0.9)
    draw.line(rx+header*0.78,headerCenter-header*0.08,rx+header*0.80,headerCenter-header*0.25,header*0.055,colors.primary,0.9)
    region("settings",w-p-header,headerTop,header,headerHeight,l10n.tr("lua_widget.sky_weather.settings"))
    for i=0,2 do draw.circle(w-p-header*0.74+i*header*0.23,headerCenter,header*0.035,colors.primary,1) end
    local wide=w/h>1.8
    local heroX,heroY,heroW,heroH=p,headerTop+headerHeight+short*0.045,w-p*2,h*0.235
    local fx,fy,fw,fh=p,h*0.49,w-p*2,h*0.37
    local wideCenter
    if wide then
        local bodyTop=headerTop+headerHeight+short*0.07;local bodyBottom=h-short*0.14
        wideCenter=(bodyTop+bodyBottom)*0.5
        fx=w*0.44;fw=w-fx-p;fh=bodyBottom-bodyTop;fy=wideCenter-fh*0.5
        heroW=fx-p-short*0.06;heroH=h*0.34
    end
    if not data then
        glyph("cloudSun",w*0.5,h*0.36,short*0.27)
        draw.text(p,h*0.53,status(m),short*0.041,colors.primary,w-p*2,true,false,h*0.14)
        region("cities.empty",w*0.2,h*0.68,w*0.6,short*0.12,l10n.tr("lua_widget.sky_weather.choose_city"))
        draw.rect(w*0.2,h*0.68,w*0.6,short*0.12,colors.card,short*0.027,0.34)
        center(w*0.2,h*0.70,w*0.6,l10n.tr("lua_widget.sky_weather.choose_city"),short*0.047,colors.primary,true)
    else
        local condition,kind=weather.condition(data.code,data.night)
        local icon=math.min(heroH*0.78,heroW*0.21)
        local size=math.min(heroH*0.91,heroW*0.20)
        if wide then icon=math.min(short*0.29,heroW*0.29);size=math.min(short*0.285,heroW*0.38) end
        local value=weather.temperature(data.temp,cfg.unit):gsub("°$","")
        local tx=heroX+icon*1.15;local ix=heroX+heroW*0.67
        local budget=(wide and fx-short*0.06 or ix)-tx-size*0.38
        local natural=draw.measureText(value,size,heroW,false)
        if natural.width>budget then size=size*budget/natural.width end
        local measure=draw.measureText(value,size,heroW,false)
        local numberInk=measure.ink
        local heroVisibleHeight=math.max(numberInk.height,icon*(kind=="moon" and moonScale*2*math.sin(moonAngle) or 0.9))
        local infoSize=short*(wide and 0.054 or 0.037)
        local today,tomorrow=weather.currentDays(data)
        local range=weather.temperature(today and today.high,cfg.unit).." / "..weather.temperature(today and today.low,cfg.unit)
        local feels=l10n.tr("lua_widget.sky_weather.feels",weather.temperature(data.feels,cfg.unit))
        if wide then
            local rangeInk=draw.measureText(range,infoSize,0,false).ink
            local blockHeight=heroVisibleHeight+short*0.065+infoSize*1.75+rangeInk.height
            heroY=wideCenter-blockHeight*0.5
        end
        local numberTop=heroY+(heroVisibleHeight-numberInk.height)*0.5
        glyph(kind,heroX+icon*0.5,heroY+heroVisibleHeight*0.5,icon)
        textAtInkTop(tx,numberTop,value,size,colors.primary,budget,false,measure,heroH)
        local unit=cfg.unit=="f" and l10n.tr("lua_widget.sky_weather.fahrenheit") or l10n.tr("lua_widget.sky_weather.celsius")
        local unitSize=size*0.27
        local unitMeasure=draw.measureText(unit,unitSize,0,false)
        textAtInkTop(tx+measure.width+size*0.02,numberTop,unit,unitSize,
            colors.primary,size,false,unitMeasure)
        local weatherBottom=heroY+heroVisibleHeight
        if wide then
            local infoTop=weatherBottom+short*0.065
            local conditionWidth=math.min(draw.measureText(l10n.tr(condition),infoSize,0,true).width,heroW*0.5)
            textAtInkTop(p,infoTop,l10n.tr(condition),infoSize,colors.primary,conditionWidth,true)
            textAtInkTop(p+conditionWidth+short*0.045,infoTop,feels,infoSize*0.91,colors.secondary,heroW-conditionWidth-short*0.045)
            textAtInkTop(p,infoTop+infoSize*1.75,range,infoSize,colors.secondary,heroW)
        else
            local infoTop=heroY+math.max(0,(heroVisibleHeight-infoSize*4.05)*0.5)
            textAtInkTop(ix,infoTop,l10n.tr(condition),infoSize,colors.primary,heroW*0.36,true)
            textAtInkTop(ix,infoTop+infoSize*1.65,feels,infoSize*0.91,colors.secondary,heroW*0.36)
            local rangeMeasure=textAtInkTop(ix,infoTop+infoSize*3.30,range,infoSize,colors.secondary,heroW*0.36)
            weatherBottom=math.max(weatherBottom,infoTop+infoSize*3.30+rangeMeasure.ink.height)
        end
        local count=#data.days;local gap=short*0.018
        local listTop=weatherBottom+short*0.065;local listHeight=h-short*0.15-listTop
        local rowHeight=(listHeight-gap*(count-1))/count
        local columnWidth=(fw-gap*(count-1))/count
        local rowLayout=not wide and listHeight>columnWidth*2.8 and rowHeight>=short*0.12
        if rowLayout then
            for _,d in ipairs(data.days) do
                local label=draw.measureText(forecastLabel(d,data),short*0.043,0,true)
                local high=draw.measureText(weather.temperature(d.high,cfg.unit),short*0.047,0,true)
                local low=draw.measureText(weather.temperature(d.low,cfg.unit),short*0.045,0,false)
                local inkHeight=math.max(label.ink.height,high.ink.height,low.ink.height)
                if label.width>fw*0.29 or high.width>fw*0.18 or low.width>fw*0.16 or rowHeight<inkHeight+short*0.06 then
                    rowLayout=false;break
                end
            end
        end
        if rowLayout then
            fy=listTop;fh=listHeight
        elseif not wide then
            local hint=l10n.tr("lua_widget.sky_weather.five_days")
            if today and tomorrow and tomorrow.high<today.high-2 then
                local delta=today.high-tomorrow.high
                hint=l10n.tr("lua_widget.sky_weather.cooler",weather.temperature(cfg.unit=="f" and delta*9/5 or delta,"c"))
            end
            local hintTop=weatherBottom+short*0.032
            local hintMeasure=textAtInkTop(p,hintTop,hint,short*0.034,colors.secondary,w-p*2)
            fy=hintTop+hintMeasure.ink.height+short*0.035;fh=h-short*0.14-fy
        end
        for i,d in ipairs(data.days) do
            local x,y,cw,ch
            if rowLayout then ch=rowHeight;x=fx;y=fy+(i-1)*(ch+gap);cw=fw
            else cw=(fw-gap*(count-1))/count;ch=fh;x=fx+(i-1)*(cw+gap);y=fy end
            draw.rect(x,y,cw,ch,colors.card,short*0.016,colors.cardAlpha+(i==1 and 0.06 or 0))
            local dayLabel=forecastLabel(d,data)
            local _,dayKind=weather.condition(d.code,false)
            local labelSize=math.min(short*(wide and 0.054 or 0.039),cw*0.26)
            if rowLayout then
                local rowCenter=y+ch*0.5
                textAtInkCenter(x+cw*0.05,rowCenter,dayLabel,short*0.043,colors.primary,cw*0.29,true)
                glyph(dayKind,x+cw*0.46,rowCenter,math.min(ch*0.60,short*0.13))
                textAtInkCenter(x+cw*0.65,rowCenter,weather.temperature(d.high,cfg.unit),short*0.047,colors.primary,cw*0.18,true)
                textAtInkCenter(x+cw*0.83,rowCenter,weather.temperature(d.low,cfg.unit),short*0.045,colors.secondary,cw*0.16)
            else
                center(x,y+ch*0.08,cw,dayLabel,labelSize,colors.primary,true)
                glyph(dayKind,x+cw*0.5,y+ch*0.40,math.min(cw*0.64,ch*0.24))
                center(x,y+ch*0.61,cw,weather.temperature(d.high,cfg.unit),labelSize*1.18,colors.primary,true)
                center(x,y+ch*0.81,cw,weather.temperature(d.low,cfg.unit),labelSize*1.06,colors.secondary)
            end
        end
    end
    local foot=short*0.0255
    local note=status(m)
    if note=="" and data then note=l10n.tr("lua_widget.sky_weather.updated",data.localTime:match("T(%d%d:%d%d)") or "") end
    text(p,h-short*0.077,l10n.tr("lua_widget.sky_weather.provider"),foot,colors.secondary,w*0.44)
    local noteWidth=w*0.48-p
    local measure=draw.measureText(note,foot,noteWidth,false)
    text(w-p-math.min(measure.width,noteWidth),h-short*0.077,note,foot,colors.secondary,noteWidth)
end
local function panel(context,m)
    -- The host can constrain the requested panel to the monitor work area.
    local inline=m.pickingCity==true
    local row=math.min(ui.metrics().layoutRowHeight,layout.contentHeight()/(inline and 12 or cityPanelRows))
    local colors={field="surface",border="border",selected="surfaceVariant",accent="info"}
    local function label(key,value,size,height,secondary,bold)
        return view.text({key=key,text=value,width="fill",height=height or row*0.75,fontSize=size,
            bold=bold==true,verticalAlign="center",style={foreground=secondary and "textSecondary" or "textPrimary"}})
    end
    local selected=storage.get("citySelection")
    local function cityButton(key,p)
        local active=cities.valid(selected) and math.abs(selected.lat-p.lat)<0.001 and math.abs(selected.lon-p.lon)<0.001
        return view.button({key=key,label=p.label or p.name,width="fill",height=row*1.65,
            flexShrink=0,fontSize=row*0.46,textAlign="start",padding={horizontal=row*0.32,vertical=row*0.16},textWrap="wrap",maxLines=2,
            accessibility={label=p.label or p.name},events={click={id="choose",value=p}},
            style={foreground="textPrimary",background=active and colors.selected or colors.field,
                borderColor=active and colors.accent or colors.border,borderWidth=active and 1.3 or 1,cornerRadius=row*0.20},
            hoverStyle={background=colors.selected,borderColor=colors.accent},pressedStyle={background=colors.selected}})
    end
    local items={}
    if m.query=="" then
        local recent=cities.recent(storage.get("recentCities"))
        if #recent>0 then
            items[#items+1]=label("recent.title",l10n.tr("lua_widget.sky_weather.recent"),row*0.43,row*0.82,true,true)
            for i,p in ipairs(recent) do items[#items+1]=cityButton("recent."..i,p) end
        end
        if #recent==0 then
            items[#items+1]=view.column({key="city.empty",width="fill",height=row*4,gap=row*0.20,justifyContent="center",children={
                view.text({key="city.empty.title",text=l10n.tr("lua_widget.sky_weather.search_empty_title"),width="fill",height=row*0.78,
                    fontSize=row*0.54,bold=true,textAlign="center",style={foreground="textPrimary"}}),
                view.text({key="city.empty.hint",text=l10n.tr("lua_widget.sky_weather.search_empty_hint"),width="fill",height=row*2,
                    fontSize=row*0.46,textAlign="center",textWrap="wrap",maxLines=3,verticalAlign="start",style={foreground="textSecondary"}})}})
        end
    else
        local notice=m.searchLoading and l10n.tr("lua_widget.sky_weather.searching") or
            m.searchError and l10n.tr("lua_widget.sky_weather.network_error") or
            #m.results==0 and l10n.tr("lua_widget.sky_weather.no_results") or nil
        if notice then
            local node=label("search.status",notice,row*0.50,row*1.6,true);node.textWrap="wrap";node.maxLines=2
            items[#items+1]=node
        end
        for i,p in ipairs(m.results) do items[#items+1]=cityButton("result."..i,p) end
    end
    local savedInfo=cities.valid(selected) and selected.device and selected.label or nil
    local enabled=not m.locating and widget.hasPermission("location.read")
    local info=m.locationInfo or savedInfo or (not widget.hasPermission("location.read") and
        l10n.tr("lua_widget.sky_weather.location_permission_short") or l10n.tr("lua_widget.sky_weather.location_idle"))
    local hint=label("location.info",info,row*0.40,row*0.90,true);hint.textWrap="wrap";hint.maxLines=2
    local children={
        view.text({key="picker.subtitle",text=l10n.tr("lua_widget.sky_weather.picker_subtitle"),width="fill",height=row,flexShrink=0,fontSize=row*0.43,
            textWrap="wrap",maxLines=2,verticalAlign="start",style={foreground="textSecondary"}}),
        view.searchBox({key="city.search",value=m.query,placeholder=l10n.tr("lua_widget.sky_weather.search_hint"),
            width="fill",height=row,flexShrink=0,fontSize=row*0.46,maxBytes=256,padding={horizontal=row*0.28},
            accessibility={label=l10n.tr("lua_widget.sky_weather.search_hint")},
            style={foreground="textPrimary",background=colors.field,borderColor=colors.border,borderWidth=1,cornerRadius=row*0.22},
            events={change={id="query"},submit={id="search"}}}),
        view.row({key="location.card",width="fill",height=row*2,flexShrink=0,padding={vertical=row*0.15},gap=row*0.36,alignItems="center",
            children={
                view.column({key="location.copy",width="fill",height="auto",gap=row*0.10,children={
                    label("location.title",l10n.tr("lua_widget.sky_weather.use_location"),row*0.46,row*0.65,false,true),hint}}),
                view.button({key="location",label=m.locating and l10n.tr("lua_widget.sky_weather.locating_short") or l10n.tr("lua_widget.sky_weather.locate_short"),
                    width=row*2.6,height=row,flexShrink=0,fontSize=row*0.46,enabled=enabled,textAlign="center",verticalAlign="center",
                    padding={left=row*0.18,right=row*0.18,top=0,bottom=0},
                    accessibility={label=l10n.tr("lua_widget.sky_weather.use_location")},events={click={id="locate"}},
                    style={foreground=enabled and colors.accent or "textDisabled",background=colors.field,
                        borderColor=colors.border,borderWidth=1,cornerRadius=row*0.18},hoverStyle={background=colors.selected}})
            }}),
        view.scroll({key="city.scroll",width="fill",height="fill",children={view.column({key="city.items",width="fill",height="auto",
            padding={horizontal=row*0.2,vertical=row*0.14},gap=row*0.22,children=items})}}),
        view.row({key="picker.footer",width="fill",height=row,flexShrink=0,gap=row*0.2,alignItems="center",children={
            label("picker.source","Open-Meteo · GeoNames",row*0.36,row,true),
            view.button({key="panel.settings",label=l10n.tr("lua_widget.sky_weather.settings"),width="auto",height=row,flexShrink=0,
                fontSize=row*0.46,padding=row*0.20,textAlign="center",verticalAlign="center",accessibility={label=l10n.tr("lua_widget.sky_weather.settings")},events={click={id="settings"}},
                style={foreground=colors.accent,borderWidth=0,cornerRadius=row*0.16},hoverStyle={background=colors.selected}})
            }})
    }
    if inline then
        local function navButton(id,icon,font,title)
            return view.iconButton({key=id,glyph=icon,iconFont=font,glyphInkCentered=true,
                width=row,height=row,flexShrink=0,fontSize=row*0.54,tooltip=title,
                accessibility={label=title},action={id=id},style={foreground="textPrimary",
                    borderWidth=0,cornerRadius=row*0.2},hoverStyle={background=colors.selected}})
        end
        children[1]=view.row({key="picker.nav",width="fill",height=row,gap=row*0.3,alignItems="center",children={
            navButton("weather.back",utf8.char(0xF060),"fa",l10n.tr("lua_widget.sky_weather.back")),
            label("picker.title",l10n.tr("lua_widget.sky_weather.choose_city"),row*0.52,row,false,true),
            navButton("weather.close",fluent.close,"fluent",l10n.tr("lua_widget.sky_weather.close"))}})
    end
    for i,control in ipairs(children) do
        if control.key~="city.scroll" then
            children[i]=view.column({key=control.key..".inset",width="fill",height="auto",flexShrink=0,
                padding={horizontal=row*0.2},children={control}})
        end
    end
    return view.column({key="cities.panel",width="fill",height="fill",padding={vertical=row*0.2},gap=row*0.36,children=children})
end

local function weatherPanel(context,m)
    if m.pickingCity or (context.surface=="panel" and m.cityOnly) then return panel(context,m) end
    renderStatusPanel(context,m)
end

local function setup(context)
    local m={preview=context.preview,query="",results={},searchLoading=false,locationTask=nil,locating=false}
    m.citySearch=cities.search({start=function(args)return task.start("network.request",args)end,cancel=task.cancel,
        retryDirect=true,
        decode=json.decode,encode=weather.encode,language=function()return weather.geocodingLanguage(l10n.language())end})
    m.weather=weather.new({config=config,permission=function() return widget.hasPermission("network.internet") end,
        retryDirect=true,
        language=l10n.language,now=time.now,monotonic=time.monotonic,decode=json.decode,
        start=function(args) return task.start("network.request",args) end,cancel=task.cancel,
        save=function(snapshot) storage.set("snapshot",snapshot) end})
    if context.preview then
        m.weather.city=l10n.tr("lua_widget.sky_weather.dalian")
        m.weather.weather={temp=21,feels=20,code=tonumber(storage.get("previewCode")) or 0,night=storage.get("previewNight")==true or storage.get("previewNight")=="true",localTime="2026-10-02T14:30",
            humidity=64,wind=12,days={{date="2026-10-02",high=23,low=11,code=2,pop=10},{date="2026-10-03",high=22,low=17,code=2,pop=25},
                {date="2026-10-04",high=20,low=12,code=61,pop=80},{date="2026-10-05",high=19,low=15,code=0,pop=5},{date="2026-10-06",high=23,low=11,code=0,pop=0}}}
        m.weather.updated=time.now()
        local previewTemperature=tonumber(storage.get("previewTemperature"))
        if weather.finite(previewTemperature) then m.weather.weather.temp=previewTemperature end
        local s=storage.get("previewState")
        if s=="error" then m.weather.weather=nil;m.weather.error="error"
        elseif s=="loading" then m.weather.weather=nil;m.weather.loading=true
        elseif s=="empty" then m.weather.weather=nil;m.weather.city="";m.weather.error="choose_city"
        elseif s=="permission" then m.weather.weather=nil;m.weather.error="permission"
        elseif s=="stale" then m.weather.error="error" end
    else
        m.weather:restore(storage.get("snapshot"));m.weather:refresh(false)
        schedule.every("weather.tick",60000,{whenHidden="pause"})
    end
    return m
end
local function search(m)
    m.citySearch:cancel()
    m.results={};m.searchError=nil
    if weather.trim(m.query)=="" or m.preview then m.searchLoading=false;return end
    m.citySearch:query(m.query)
    m.searchLoading=m.citySearch.loading;m.searchError=m.citySearch.error
end
local function leavePicker(m)
    m.pickingCity=false
    m.citySearch:cancel()
    if m.locationTask then task.cancel(m.locationTask);m.locationTask=nil end
    m.locating=false;m.searchLoading=false;schedule.cancel("city.search")
end
local function returnToWeather(m)
    leavePicker(m)
    -- The button release can reuse the picker tree for its visual frame.
    -- Request one fresh layout after switching back to immediate drawing.
    schedule.after("weather.details",100,{whenHidden="pause"})
end
local function choose(m,p)
    if not cities.valid(p) then return end
    if m.locationTask then task.cancel(m.locationTask);m.locationTask=nil;m.locating=false end
    storage.set("citySelection",p)
    if not p.device then storage.set("recentCities",cities.recent(storage.get("recentCities"),p)) end
    m.weather:refresh(true)
    if m.pickingCity then returnToWeather(m)
    elseif not p.device then widget.closePanel() end
end
local function cityPanelOptions(m)
    m.cityOnly=true
    return {title=l10n.tr("lua_widget.sky_weather.choose_city"),width=440,height=520}
end
local function weatherPanelOptions(m)
    m.cityOnly=false
    return {width=388,height=392,showHeader=false}
end
local function previewSurface(context,m,surface,variant)
    if variant~=nil then return nil end
    if (context.surface=="desktop" or context.surface=="preview") and surface=="panel" then
        return cityPanelOptions(m)
    end
    if context.surface=="dock" and (surface=="dock-panel" or surface=="dock-panel-vertical") then
        return weatherPanelOptions(m)
    end
    return nil
end
local function event(_context,m,e)
    if e.kind=="task.complete" then
        if m.citySearch:complete(e) then
            m.searchLoading=m.citySearch.loading;m.searchError=m.citySearch.error;m.results=m.citySearch.results
        elseif e.taskId==m.locationTask then
            m.locationTask=nil;m.locating=false
            local p=e.value
            if e.ok and type(p)=="table" then
                if not sourceKeys[p.source] then
                    m.locationInfo=l10n.tr("lua_widget.sky_weather.location_coarse")
                else
                    local detail=l10n.tr("lua_widget.sky_weather.location_accuracy",tostring(weather.round(p.accuracyMeters) or 0),l10n.tr(sourceKeys[p.source]))
                    m.locationInfo=detail
                    choose(m,{name=l10n.tr("lua_widget.sky_weather.current_location"),label=detail,lat=p.latitude,lon=p.longitude,device=true,source=p.source,accuracy=p.accuracyMeters})
                end
            else m.locationInfo=l10n.tr("lua_widget.sky_weather.location_failed") end
        else m.weather:complete(e) end
    elseif e.kind=="schedule" and e.id=="city.search" then search(m)
    elseif e.kind=="schedule" and e.id=="weather.tick" then m.weather:tick()
    elseif e.kind=="visibility" and e.visible and not m.preview then m.weather:tick()
    elseif e.kind=="settings.changed" and not e.preview and not m.preview then m.weather:tick()
    elseif (e.kind=="panel" or e.kind=="popover") and e.action=="closed" then
        schedule.cancel("weather.details")
        leavePicker(m)
    elseif e.kind=="action" then
        local id=e.id
        if id=="keyboard" then if e.key~="Enter" and e.key~="Space" then return end;id=e.value end
        if id=="cities" or id=="cities.empty" then
            widget.openPanel(cityPanelOptions(m))
        elseif id=="weather.details" then
            widget.openPanel(weatherPanelOptions(m))
        elseif id=="weather.cities" or id=="weather.choose" then
            schedule.cancel("weather.details")
            m.pickingCity=true
        elseif id=="weather.back" then returnToWeather(m)
        elseif id=="weather.close" then
            if e.surface=="panel" then widget.closePanel() else widget.closePopover() end
        elseif id=="refresh" and not m.preview then m.weather:refresh(true)
        elseif id=="settings" then widget.openSettings()
        elseif id=="choose" and not m.preview then choose(m,e.value)
        elseif id=="query" then
            m.query=tostring(e.text or ""):sub(1,256)
            m.citySearch:cancel()
            m.results={};m.searchLoading=weather.trim(m.query)~="";m.searchError=nil
            schedule.after("city.search",350,{whenHidden="pause"})
        elseif id=="search" then schedule.cancel("city.search");search(m)
        elseif id=="locate" and not m.preview and not m.locating then
            if widget.hasPermission("location.read") then
                local taskId=task.start("location.current",{timeoutMs=15000,maximumAgeMs=300000})
                m.locationTask=taskId;m.locating=taskId~=nil
                if taskId then m.locationInfo=nil end
                if not taskId then m.locationInfo=l10n.tr("lua_widget.sky_weather.location_failed") end
            end
        end
    end
    widget.invalidate()
end
local function dispose(_context,m)
    m.weather:dispose()
    m.citySearch:cancel()
    if m.locationTask then task.cancel(m.locationTask) end
    schedule.cancel("weather.tick");schedule.cancel("city.search");schedule.cancel("weather.details")
end
return widget.define({name=l10n.tr("lua_widget.sky_weather.name"),useCustomStyle=true,followPersonalizationDefault=true,showTitle=false,
    backgroundLayer={render=background,blurRadius=0},render=render,panel=weatherPanel,previewSurface=previewSurface,setup=setup,event=event,dispose=dispose,
    statusBar={mode="both",size=measureBar,render=renderBar,
        panel=weatherPanel,panelWidth=388,panelHeight=392,panelOptions={showHeader=false}},
    dock={mode="both",size=measureBar,render=renderBar},
    menu=function() return ui.menu({{id="cities",label=l10n.tr("lua_widget.sky_weather.choose_city"),icon=fluent.city,iconFont="fluent"},
        {id="refresh",label=l10n.tr("lua_widget.sky_weather.refresh"),icon=fluent.refresh,iconFont="fluent"},
        {id="settings",label=l10n.tr("lua_widget.sky_weather.settings"),icon=fluent.settings,iconFont="fluent"}}) end,
    settings={fields={{key="unit",type="select",label=l10n.tr("lua_widget.sky_weather.unit"),default="c",options={"c","f"},
        optionLabels={l10n.tr("lua_widget.sky_weather.celsius"),l10n.tr("lua_widget.sky_weather.fahrenheit")}},
        {key="interval",type="duration",label=l10n.tr("lua_widget.sky_weather.interval"),default=1800,min=600,max=21600},
        {key="skyBackground",type="bool",label=l10n.tr("lua_widget.sky_weather.sky_background"),default=true}}}})
