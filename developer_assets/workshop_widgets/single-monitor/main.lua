local metrics = module.require("modules/metrics.lua")
local instruments = module.require("modules/instruments.lua")

local function copy()
    return {
        name=l10n.tr("monitor.name"), cpu=l10n.tr("monitor.cpu"), gpu=l10n.tr("monitor.gpu"),
        memory=l10n.tr("monitor.memory"), vram=l10n.tr("monitor.vram"),
        battery=l10n.tr("monitor.battery"), disk=l10n.tr("monitor.disk"), network=l10n.tr("monitor.network"),
        disk_io=l10n.tr("monitor.disk_io"), read=l10n.tr("monitor.read"), write=l10n.tr("monitor.write"),
        choose=l10n.tr("monitor.choose"), device=l10n.tr("monitor.device"), automatic=l10n.tr("monitor.automatic"),
        back=l10n.tr("monitor.back"),
        history=l10n.tr("monitor.history"),
        used=l10n.tr("monitor.used"), available=l10n.tr("monitor.available"),
        dedicated=l10n.tr("monitor.dedicated"),
        charging=l10n.tr("monitor.charging"), charged=l10n.tr("monitor.charged"),
        plugged_in=l10n.tr("monitor.plugged_in"), on_battery=l10n.tr("monitor.on_battery"), saver=l10n.tr("monitor.saver"),
        download=l10n.tr("monitor.download"), upload=l10n.tr("monitor.upload"),
        loading=l10n.tr("monitor.loading"), permission=l10n.tr("monitor.permission"),
        unavailable=l10n.tr("monitor.unavailable"), not_present=l10n.tr("monitor.not_present"),
        device_missing=l10n.tr("monitor.device_missing"), no_vram=l10n.tr("monitor.no_vram"), stale=l10n.tr("monitor.stale"),
        cpu_source=l10n.tr("monitor.processor"), memory_source=l10n.tr("monitor.physical"),
        battery_source=l10n.tr("monitor.this_device"), disk_source=l10n.tr("monitor.this_device"),
        network_source=l10n.tr("monitor.realtime_speed"),
        disk_io_source=l10n.tr("monitor.realtime_io"),
        more_info=l10n.tr("monitor.more_info"), battery_details=l10n.tr("monitor.battery_details"),
        diskCapacity=l10n.tr("monitor.disk_capacity"),
        temperature=l10n.tr("monitor.temperature"), power=l10n.tr("monitor.power"), frequency=l10n.tr("monitor.frequency"),
        charge_rate=l10n.tr("monitor.charge_rate"), discharge_rate=l10n.tr("monitor.discharge_rate"),
        remaining=l10n.tr("monitor.remaining"), voltage=l10n.tr("monitor.voltage"), current=l10n.tr("monitor.current"),
        capacity=l10n.tr("monitor.capacity"), full_capacity=l10n.tr("monitor.full_capacity"),
        design_capacity=l10n.tr("monitor.design_capacity"), health=l10n.tr("monitor.health"), cycles=l10n.tr("monitor.cycles"),
    }
end

local function byteParts(value)
    local formatted=l10n.formatBytes(value,{base=1024,maximumFractionDigits=1})
    local amount,unit=formatted:match("^(.-)"..utf8.char(0x202F).."(.+)$")
    return amount or formatted,unit or ""
end
local function capacity(used,total,reference)
    local divisor=1
    while total/divisor>=1024 do divisor=divisor*1024 end
    local _,unit=byteParts(total)
    local options={maximumFractionDigits=1,minimumFractionDigits=reference and 1 or 0}
    local left=l10n.formatNumber((reference and total or used)/divisor,options)
    local right=l10n.formatNumber(total/divisor,options)
    if reference then left=left:gsub("%d","8");right=right:gsub("%d","8") end
    return left.." / "..right.." "..unit
end
local format = {
    percent=function(value) return l10n.formatNumber(value,{maximumFractionDigits=0}).."%" end,
    quantity=function(value,unit,digits)
        local separator=(unit=="%" or unit=="") and "" or " "
        return l10n.formatNumber(value,{maximumFractionDigits=digits})..separator..unit
    end,
    duration=function(seconds) return l10n.formatDuration(seconds*1000,{style="short"}) end,
    bytes=function(value) return l10n.formatBytes(value,{base=1024,maximumFractionDigits=1}) end,
    capacity=function(used,total) return capacity(used,total,false) end,
    capacityReference=function(total) return capacity(total,total,true) end,
    rateParts=function(value)
        local amount,unit=byteParts(value)
        return amount,unit.."/s"
    end,
    rateReference=function()
        return l10n.formatNumber(1023.9,{minimumFractionDigits=1,maximumFractionDigits=1}):gsub("%d","8")
    end,
    rate=function(value) return l10n.formatBytes(value,{base=1024,maximumFractionDigits=1}).."/s" end,
}
-- FluentSystemIcons-Regular.ttf: developer_board, desktop_pulse, ram,
-- battery_9, hard_drive and globe, all at the semantic 20-unit size.
local glyphs={cpu=0xE4AC,gpu=0xE49D,memory=0xE9F3,vram=0xE9F3,battery=0xF1CD,disk=0xE6E3,network=0xF45A,disk_io=0xE6E3}
local deviceGlyph=0xE4AA -- desktop_toolbox
local function hasDevices(mode)
    return mode=="gpu" or mode=="vram"
end
local function selected(mode)
    if hasDevices(mode) then return storage.get("gpuId") or "" end
    return ""
end

local function reconcile(m)
    local mode=metrics.mode(storage.get("metric"))
    local source=metrics.sources[mode]
    local permitted=widget.hasPermission(source.permission)
    if m.mode~=mode then m.detailsOpen=false end
    m.mode=mode
    if m.topic~=source.topic or not permitted then
        if m.handle then m.handle:unsubscribe();m.handle=nil end
    end
    m.topic=source.topic
    m.blocked=not permitted and "permission" or nil
    if not m.blocked and not m.handle then
        local options={maxAgeMs=source.age,whenHidden="pause"}
        if source.topic=="system.gpu" then options.includeDetails=true end
        m.handle=data.subscribe(source.topic,options)
    end
    local setting=storage.get("moreInfo")
    m.showDetails=setting~=false and setting~="false" and setting~=0 and setting~="0"
    local extra=m.showDetails and not m.blocked and metrics.detailTopics[mode] or nil
    if mode=="disk" and not m.blocked then extra="system.storage.io" end
    if m.detailTopic~=extra then
        if m.detailHandle then m.detailHandle:unsubscribe();m.detailHandle=nil end
        m.detailTopic=extra
        if extra then m.detailHandle=data.subscribe(extra,{maxAgeMs=4000,whenHidden="pause"}) end
    end
end

local function diskReadings(m)
    local reading=m.current
    reading.temperatureView=storage.get("diskView")=="temperature"
    local snapshot=m.detailHandle and m.detailHandle:value()
    local disks=snapshot and snapshot.available and not snapshot.warmingUp and snapshot.value and snapshot.value.disks or {}
    reading.devices={}
    local names={}
    for _,disk in ipairs(disks) do
        local model=disk.model or disk.name
        local row={id=disk.id,model=model,temperature=disk.temperatureCelsius,points={}}
        if reading.temperatureView then
            local points,reason=m.detailHandle:history({metric="temperatureCelsius",diskId=disk.id})
            if not reason then
                for _,point in ipairs(points) do
                    row.points[#row.points+1]={diskTemperature=point.value,timestamp=point.timestamp,time=m.now-point.ageMs}
                end
            end
        end
        reading.devices[#reading.devices+1]=row
        if disk.model and disk.model~="" then names[#names+1]=disk.model end
    end
    if #names>0 then reading.diskModel=names[1+math.floor(m.now/7000)%#names] end
end

local function sample(m)
    m.now=time.monotonic()
    m.snapshot=m.handle and m.handle:value() or nil
    m.current=m.blocked and {status=m.blocked} or metrics.read(m.mode,m.snapshot,selected(m.mode))
    if m.mode=="disk" and not m.blocked then diskReadings(m) end
    if m.showDetails and (m.mode=="battery" or m.mode=="cpu" or m.mode=="gpu") then
        m.current.info=metrics.details(m.mode,m.current,m.snapshot,m.detailHandle and m.detailHandle:value())
    end
    -- Resolve automatic GPU selection to its actual adapter before choosing a
    -- history. Device changes and temporary gaps must not join different GPUs.
    local identity=m.mode..":"..(m.current.deviceId or selected(m.mode))
    if m.identity~=identity then
        m.history=m.histories[identity] or {}
        if metrics.sharedHistory[m.mode] then m.histories[identity]=m.history end
        m.identity=identity
    end
    metrics.append(m.history,m.now,m.current)
    local gpuMode=hasDevices(m.mode)
    local gpuHistory=gpuMode and m.current.deviceId
    if (m.handle and metrics.sharedHistory[m.mode] and (not gpuMode or gpuHistory)) then
        local points,reason=m.handle:history(gpuHistory and {adapterId=m.current.deviceId} or nil)
        if not reason then metrics.mergeHistory(m.history,m.now,m.mode,points) end
    end
    m.choices={}
    if gpuMode and m.snapshot and m.snapshot.available then
        local c,value=copy(),m.snapshot.value or {}
        local names={}
        for _,item in ipairs(value.adapters or {}) do names[item.name]=(names[item.name] or 0)+1 end
        for i,item in ipairs(value.adapters or {}) do
            if i>40 then break end
            m.choices[#m.choices+1]={id=item.id,label=item.name..
                (names[item.name]>1 and (" · "..l10n.formatNumber(i)) or "")}
        end
        if #m.choices>0 then table.insert(m.choices,1,{id="",label=c.automatic}) end
    end
end

-- Only deterministic preview fixtures receive a representative past.
-- Live instances use only real local samples and the host's shared history.
local function previewHistory(m)
    local fields=metrics.rateFields[m.mode]
    if m.current.status~="ready" or (m.mode~="cpu" and m.mode~="gpu" and not fields) then return end
    m.history={}
    local pattern={0.6,0.9,0.72,1.4,0.98,1.7,1.1,0.82,0.45,0.65,0.52,0.9,0.4,0.62,0.94,
        0.72,1.25,1.65,1.05,1.4,0.95,0.7,0.55,0.3,0.65,0.9,0.76,0.6,0.9,1}
    local latestTimestamp=m.current.timestamp or m.now
    for i,factor in ipairs(pattern) do
        local age=(#pattern-i)*2000
        local point={time=m.now-age,timestamp=latestTimestamp-age,
            value=m.current.percent and math.min(100,m.current.percent*factor)}
        if fields then
            point[fields[1]]=m.current[fields[1]]*factor
            point[fields[2]]=m.current[fields[2]]*pattern[#pattern-i+1]
        end
        m.history[i]=point
    end
end

local function setup(context)
    local m={history={},histories={},choices={},menuTargets={}}
    reconcile(m);sample(m)
    if context.preview then previewHistory(m) end
    schedule.every("monitor.sample",1000,{whenHidden="pause"})
    return m
end
local function render(_context,m)
    instruments.render(m.mode,m.current,m.history,m.now,copy(),format)
end
local function chooseMode(m,mode)
    local source=metrics.sources[mode]
    if not source then return end
    if not widget.hasPermission(source.permission) then
        widget.closePopover()
        widget.openSettings()
        return
    end
    if storage.get("metric")~=mode then storage.set("metric",mode) end
    reconcile(m);sample(m);widget.closePopover()
end
local function chooseDevice(m,id)
    if type(id)~="string" or not hasDevices(m.mode) then return end
    if storage.get("gpuId")~=id then storage.set("gpuId",id) end
    reconcile(m);sample(m)
end

local function extraAction(m)
    if hasDevices(m.mode) then return "device.open" end
    if m.mode=="battery" and m.current.info then return "battery.details" end
end

-- Keep the same grid and action order when the selected metric changes.
local columns=2
local rowHeight,rowGap,edge=1.30,0.20,0.12
local function selectorRows(m)
    local rows=math.ceil(#metrics.order/columns)+(extraAction(m) and 1 or 0)
    return rows*rowHeight+(rows-1)*rowGap+edge*2
end

local function popupScale(context)
    -- Desktop popups take physical pixels. The grid span affects only the card.
    return math.max(1,context.dpi.scaleX*context.accessibility.textScale)
end

local function choiceButton(key,label,active,r,action)
    return view.button({key=key,label=label,height=r*rowHeight,width="fill",fontSize=r*0.46,
        textAlign="start",padding={horizontal=r*0.38,vertical=0},bold=active,selected=active,
        textWrap="wrap",tooltip=label,
        style={foreground=active and "accentText" or "textPrimary",background=active and "systemAccent" or nil,
            borderWidth=0,cornerRadius=r*0.23},
        action=action,accessibility={label=active and (label.." · "..l10n.tr("menu.status.current")) or label}})
end

local function selector(m,c,r)
    local rows={}
    local extra=extraAction(m)
    local count=#metrics.order+(extra and 1 or 0)
    local initial=1
    for i,mode in ipairs(metrics.order) do
        if mode==m.mode then initial=i;break end
    end
    for start=1,#metrics.order,columns do
        local cells={}
        for i=start,math.min(start+columns-1,#metrics.order) do
            local mode=metrics.order[i]
            local key="mode."..mode
            local button=choiceButton(key,c[mode],mode==m.mode,r,{id=key})
            button.tabIndex=(i-initial+count)%count+1
            cells[#cells+1]=button
        end
        rows[#rows+1]=view.row({key="selector.row."..start,width="fill",height=r*rowHeight,gap=r*rowGap,children=cells})
    end
    if extra then
        local name=extra=="device.open" and c.device or c.battery_details
        rows[#rows+1]=view.button({key=extra,label=name.."  ›",width="fill",height=r*rowHeight,
            tabIndex=(count-initial)%count+1,fontSize=r*0.46,bold=true,textAlign="center",
            style={foreground="textPrimary",cornerRadius=r*0.23,borderWidth=0,background="surfaceVariant"},
            action={id=extra},accessibility={label=name}})
    end
    return view.scroll({key="selector.scroll",width="fill",height="fill",children={
        view.column({key="selector.root",width="fill",height="auto",padding=r*edge,gap=r*rowGap,children=rows})}})
end
local function details(m,c,r)
    local battery=m.mode=="battery"
    local title=battery and c.battery_details or c.device
    local children={}
    if battery then
        for i,item in ipairs(instruments.batteryRows(m.current.info,c,format,true)) do
            children[#children+1]=view.row({key="battery.detail."..i,width="fill",height=r,gap=r*0.25,children={
                view.text({key="battery.label."..i,text=item.label,width="fill",height=r,fontSize=r*0.4,
                    textWrap="wrap",style={foreground="textSecondary"}}),
                view.text({key="battery.value."..i,text=item.value,width=r*3.7,height=r,fontSize=r*0.44,
                    flexShrink=0,textAlign="end",textWrap="wrap",bold=true,style={foreground="textPrimary"}}),
            }})
        end
        if #children==0 then
            children[1]=view.text({key="battery.empty",text=c.unavailable,width="fill",height=r,
                fontSize=r*0.42,style={foreground="textSecondary"}})
        end
    elseif #m.choices==0 then
        children[1]=view.text({key="devices.empty",text=c[m.current.status] or c.unavailable,
            width="fill",height=r*2,textWrap="wrap",fontSize=r*0.46,style={foreground="textSecondary"}})
    else
        local current=selected(m.mode)
        for i,choice in ipairs(m.choices) do
            local button=choiceButton("device."..i,choice.label,choice.id==current,r,
                {id="device.choose",value={id=choice.id,mode=m.mode}})
            button.tabIndex=i+1
            children[i]=button
        end
    end
    -- A full-width scroll viewport lets the host put its track at the popup edge.
    local inset=r*edge
    local header=view.row({key="details.header",width="fill",height=r*rowHeight,flexShrink=0,
        padding={horizontal=inset},gap=r*0.4,children={
        view.button({key="selector.back",label=utf8.char(0x2039).."  "..c.back,tabIndex=1,width=r*2.8,height="fill",
            fontSize=r*0.46,textAlign="center",padding=0,flexShrink=0,
            style={foreground="textPrimary",background="surfaceVariant",borderWidth=0,cornerRadius=r*0.23},
            action={id="selector.back"},accessibility={label=c.back}}),
        view.text({key="details.title",text=title,width="fill",height="fill",fontSize=r*0.5,bold=true,
            textWrap="wrap",style={foreground="textPrimary"}}),
    }})
    local list=view.column({key="details.list",width="fill",height="auto",gap=r*0.15,
        padding={horizontal=inset+(battery and r*0.26 or 0)},children=children})
    return view.column({key="details.root",width="fill",height="fill",padding={vertical=inset},gap=r*rowGap,children={
        header,view.scroll({key="details.scroll",width="fill",height="fill",children={list}})}})
end
local function popover(context,m)
    -- Both pages use the original viewport. Only the list below the back button scrolls.
    local fit=math.min((context.layoutSize.height-2)/selectorRows(m),context.layoutSize.width/10.8)
    local r=math.max(ui.metrics().layoutRowHeight*0.80,fit)
    if m.detailsOpen then return details(m,copy(),r) end
    return selector(m,copy(),r)
end
local function menu(_context,m,request)
    if request.id~="monitor.menu" then return nil end
    local c,items=copy(),{}
    local currentGroup=hasDevices(m.mode)
    for _,mode in ipairs(metrics.order) do
        local label=c[mode]
        if m.mode==mode then label=label.."\t"..l10n.tr("menu.status.current") end
        items[#items+1]={id="mode."..mode,label=label,
            icon=utf8.char(glyphs[mode]),iconFont="fluent",
            keepOpen=hasDevices(mode)==currentGroup}
    end
    if currentGroup then
        local choices={}
        m.menuTargets={}
        for _,choice in ipairs(m.choices) do
            local action="device.menu."..choice.id
            m.menuTargets[action]={id=choice.id,mode=m.mode}
            choices[#choices+1]={id=action,label=choice.label,
                checked=choice.id==selected(m.mode),keepOpen=true}
        end
        items[#items+1]={type="separator"}
        if #choices>0 then
            items[#items+1]={label=c.device,children=choices,icon=utf8.char(deviceGlyph),iconFont="fluent"}
        else
            items[#items+1]={id="device.empty",label=c.device.."\t"..(c[m.current.status] or c.unavailable),
                enabled=false,icon=utf8.char(deviceGlyph),iconFont="fluent"}
        end
    end
    return ui.menu(items)
end

local function event(context,m,value)
    if value.kind=="schedule" and value.id=="monitor.sample" then reconcile(m);sample(m)
    elseif value.kind=="settings.changed" or value.kind=="environment" or value.kind=="data.change" or
            (value.kind=="visibility" and value.visible) then reconcile(m);sample(m)
    elseif value.kind=="popover" and value.action=="closed" then m.detailsOpen=false
    elseif value.kind=="action" then
        if m.mode=="disk" and (value.id=="disk.capacity" or value.id=="disk.temperature") then
            storage.set("diskView",value.id=="disk.temperature" and "temperature" or "capacity")
            sample(m)
            widget.invalidate()
        elseif value.id=="selector.open" then
            m.detailsOpen=false
            local scale=popupScale(context)
            local width=math.min(720,math.ceil(352*scale))
            local height=math.min(720,math.ceil((selectorRows(m)*28+32)*scale))
            widget.openPopover({anchorKey="monitor.selector",width=width,height=height,placement="bottomEnd"})
        elseif value.id:sub(1,5)=="mode." then chooseMode(m,value.id:sub(6))
        elseif value.id=="selector.back" then
            m.detailsOpen=false
            widget.invalidate()
        elseif value.id==extraAction(m) then
            m.detailsOpen=true
            widget.invalidate()
        elseif value.id=="device.choose" and m.detailsOpen and type(value.value)=="table" and value.value.mode==m.mode then
            chooseDevice(m,value.value.id)
            widget.closePopover()
        elseif value.id:sub(1,12)=="device.menu." and m.menuTargets[value.id]~=nil then
            local target=m.menuTargets[value.id]
            if target.mode==m.mode then chooseDevice(m,target.id) end
        end
        if context.preview then previewHistory(m) end
    end
end

local c=copy()
local labels,metricPermissions={},{}
for i,mode in ipairs(metrics.order) do
    labels[i]=c[mode]
    metricPermissions[mode]=metrics.sources[mode].permission
end
local detailPermissions={cpu=metricPermissions.cpu,gpu=metricPermissions.gpu,battery=metricPermissions.battery}
return widget.define({
    name=c.name,useCustomStyle=true,followPersonalizationDefault=true,showTitle=false,
    bg=0x142234,border=0xDFEBFF,alpha=0.34,borderAlpha=0.18,gradientEndA=0.28,
    settings={fields={
        {key="metric",label=c.choose,type="select",default="cpu",options=metrics.order,optionLabels=labels,
            permissionByValue=metricPermissions,
            agentDescription="Chooses the displayed metric. Disk switches between local volume capacities and physical drive temperatures. It cycles through available drive models and excludes network drives. GPU and VRAM share the selected adapter. In the widget settings UI, selecting a metric with missing read permission requests only its scope and switches after approval."},
        {key="moreInfo",label=c.more_info,type="bool",default=true,
            permissionValueFrom="metric",permissionByValue=detailPermissions,
            agentDescription="Shows available temperature, power and frequency in CPU or GPU mode, and battery readings and the Battery Details entry in battery mode. Enabling this from the widget settings UI requests the current metric's read scope if missing. Disabling this restores the percentage layout and releases optional CPU and GPU telemetry subscriptions."},
    }},
    setup=setup,render=render,popover=popover,menu=menu,event=event,
    dispose=function(_context,m)
        if m.handle then m.handle:unsubscribe() end
        if m.detailHandle then m.detailHandle:unsubscribe() end
        schedule.cancel("monitor.sample")
    end,
})
