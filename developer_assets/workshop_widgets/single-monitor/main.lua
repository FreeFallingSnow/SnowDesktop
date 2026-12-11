local metrics = module.require("modules/metrics.lua")
local instruments = module.require("modules/instruments.lua")

local function copy()
    return {
        name=l10n.tr("monitor.name"), cpu=l10n.tr("monitor.cpu"), gpu=l10n.tr("monitor.gpu"),
        memory=l10n.tr("monitor.memory"), vram=l10n.tr("monitor.vram"),
        battery=l10n.tr("monitor.battery"), disk=l10n.tr("monitor.disk"), network=l10n.tr("monitor.network"),
        disk_io=l10n.tr("monitor.disk_io"), read=l10n.tr("monitor.read"), write=l10n.tr("monitor.write"),
        choose=l10n.tr("monitor.choose"), device=l10n.tr("monitor.device"), automatic=l10n.tr("monitor.automatic"),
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
        battery_source=l10n.tr("monitor.this_device"), network_source=l10n.tr("monitor.realtime_speed"),
        disk_io_source=l10n.tr("monitor.realtime_io"),
        more_info=l10n.tr("monitor.more_info"), battery_details=l10n.tr("monitor.battery_details"),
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
local function selected(mode)
    if mode=="gpu" or mode=="vram" then return storage.get("gpuId") or "" end
    if mode=="disk" then return storage.get("volumeId") or "" end
    return ""
end

local function reconcile(m)
    local mode=metrics.mode(storage.get("metric"))
    local source=metrics.sources[mode]
    local details=widget.hasFeature("data.system.gpu.details")
    local permitted=widget.hasPermission(source.permission)
    local available=widget.hasFeature("data."..source.topic)
    m.mode=mode
    if m.topic~=source.topic or m.details~=details or not permitted or not available then
        if m.handle then m.handle:unsubscribe();m.handle=nil end
    end
    m.topic,m.details=source.topic,details
    m.blocked=not permitted and "permission" or (not available and "unavailable" or nil)
    if not m.blocked and not m.handle then
        local options={maxAgeMs=source.age,whenHidden="pause"}
        if source.topic=="system.gpu" and details then options.includeDetails=true end
        m.handle=data.subscribe(source.topic,options)
    end
    local setting=storage.get("moreInfo")
    m.showDetails=setting~=false and setting~="false" and setting~=0 and setting~="0"
    local extra=m.showDetails and not m.blocked and metrics.detailTopics[mode] or nil
    if extra and not widget.hasFeature("data."..extra) then extra=nil end
    if m.detailTopic~=extra then
        if m.detailHandle then m.detailHandle:unsubscribe();m.detailHandle=nil end
        m.detailTopic=extra
        if extra then m.detailHandle=data.subscribe(extra,{maxAgeMs=4000,whenHidden="pause"}) end
    end
end

local function sample(m)
    m.now=time.monotonic()
    m.snapshot=m.handle and m.handle:value() or nil
    m.current=m.blocked and {status=m.blocked} or metrics.read(m.mode,m.snapshot,selected(m.mode),m.details)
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
    local gpuMode=m.mode=="gpu" or m.mode=="vram"
    local gpuHistory=gpuMode and m.current.deviceId and m.details and
        widget.hasFeature("data.system.gpu.history")
    if m.handle and metrics.sharedHistory[m.mode] and (not gpuMode or gpuHistory) and
            widget.hasFeature("data.subscription.history") then
        local points,reason=m.handle:history(gpuHistory and {adapterId=m.current.deviceId} or nil)
        if not reason then metrics.mergeHistory(m.history,m.now,m.mode,points) end
    end
    m.choices={}
    if m.snapshot and m.snapshot.available then
        local c,value=copy(),m.snapshot.value or {}
        if m.mode=="gpu" or m.mode=="vram" then
            local names={}
            for _,item in ipairs(value.adapters or {}) do names[item.name]=(names[item.name] or 0)+1 end
            for i,item in ipairs(value.adapters or {}) do
                if i>40 then break end
                m.choices[#m.choices+1]={id=item.id,label=item.name..
                    (names[item.name]>1 and (" · "..l10n.formatNumber(i)) or "")}
            end
        elseif m.mode=="disk" then
            for i,item in ipairs(value.volumes or {}) do
                if i>40 then break end
                m.choices[#m.choices+1]={id=item.id,label=item.mountPoint..
                    (item.displayName~="" and (" "..item.displayName) or "")}
            end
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
    if widget.hasFeature("settings.permissionByValue") and not widget.hasPermission(source.permission) then
        widget.closePopover()
        widget.openSettings()
        return
    end
    if storage.get("metric")~=mode then storage.set("metric",mode) end
    reconcile(m);sample(m);widget.closePopover()
end
local function chooseDevice(m,id)
    if type(id)~="string" or (m.mode~="gpu" and m.mode~="vram" and m.mode~="disk") then return end
    local key=m.mode=="disk" and "volumeId" or "gpuId"
    if storage.get(key)~=id then storage.set(key,id) end
    reconcile(m);sample(m);widget.closePanel()
end

local function popover(_context,m)
    local c,r,children=copy(),ui.metrics().layoutRowHeight,{}
    for _,mode in ipairs(metrics.order) do
        children[#children+1]=view.button({key="mode."..mode,label=c[mode],
            height=r,width="fill",fontSize=r*0.46,textAlign="start",
            padding={horizontal=r*0.38},bold=mode==m.mode,
            style={foreground="textPrimary",cornerRadius=r*0.16},
            action={id="mode."..mode},accessibility={label=c[mode]}})
        if mode==m.mode and (mode=="gpu" or mode=="vram" or mode=="disk") then
            children[#children+1]=view.button({key="device.open",label=c.device,height=r,width="fill",
                textAlign="start",padding={left=r*0.95,right=r*0.38},fontSize=r*0.46,
                style={foreground="textPrimary",cornerRadius=r*0.16},
                action={id="device.open"},accessibility={label=c.device}})
        elseif mode==m.mode and mode=="battery" and m.current.info then
            children[#children+1]=view.button({key="battery.details",label=c.battery_details,height=r,width="fill",
                textAlign="start",padding={left=r*0.95,right=r*0.38},fontSize=r*0.46,
                style={foreground="textPrimary",cornerRadius=r*0.16},
                action={id="battery.details"},accessibility={label=c.battery_details}})
        end
    end
    local initial=1
    for i,item in ipairs(children) do
        if item.key=="mode."..m.mode then initial=i;break end
    end
    -- Rotate the same cyclic traversal order so the first committed scene
    -- focuses the current metric, before any opening-animation cache exists.
    for i,item in ipairs(children) do item.tabIndex=(i-initial+#children)%#children+1 end
    return view.scroll({key="selector.scroll",width="fill",height="fill",children={
        view.column({key="selector.root",width="fill",height="auto",padding=r*0.2,gap=r*0.13,children=children})}})
end
local function panel(_context,m)
    local c,r,children=copy(),ui.metrics().layoutRowHeight,{}
    if m.mode=="battery" then
        for i,item in ipairs(instruments.batteryRows(m.current.info,c,format,true)) do
            children[#children+1]=view.row({key="battery.detail."..i,width="fill",height=r,gap=r*0.25,children={
                view.text({key="battery.label."..i,text=item.label,width="fill",height=r,fontSize=r*0.42,
                    style={foreground="textSecondary"}}),
                view.text({key="battery.value."..i,text=item.value,width="auto",height=r,fontSize=r*0.45,
                    bold=true,style={foreground="textPrimary"}}),
            }})
        end
        if #children==0 then
            children[1]=view.text({key="battery.empty",text=c.unavailable,width="fill",height=r,
                fontSize=r*0.42,style={foreground="textSecondary"}})
        end
        return view.scroll({key="battery.scroll",width="fill",height="fill",children={
            view.column({key="battery.list",width="fill",padding=r*0.35,gap=r*0.13,children=children})}})
    end
    if #m.choices==0 then
        children[1]=view.text({key="devices.empty",text=c[m.current.status] or c.unavailable,
            width="fill",height=r*2,textWrap="wrap",fontSize=r*0.46,style={foreground="textSecondary"}})
    end
    for i,choice in ipairs(m.choices) do
        children[#children+1]=view.button({key="device."..i,label=choice.label,width="fill",height=r,
            fontSize=r*0.46,textAlign="start",bold=choice.id==selected(m.mode),padding={horizontal=r*0.35},
            style={foreground="textPrimary",cornerRadius=r*0.16},
            action={id="device.choose",value={id=choice.id,mode=m.mode}},accessibility={label=choice.label}})
    end
    return view.scroll({key="devices.scroll",width="fill",height="fill",children={
        view.column({key="devices.list",width="fill",padding=r*0.2,gap=r*0.15,children=children})}})
end
local function menu(_context,m,request)
    if request.id~="monitor.menu" then return nil end
    local c,items=copy(),{}
    local keepOpen=widget.hasFeature("interaction.contextMenu.keepOpen")
    local function deviceGroup(mode)
        if mode=="gpu" or mode=="vram" then return "gpu" end
        if mode=="disk" then return "disk" end
        return ""
    end
    local currentGroup=deviceGroup(m.mode)
    for _,mode in ipairs(metrics.order) do
        local label=c[mode]
        if m.mode==mode then label=label.."\t"..l10n.tr("menu.status.current") end
        items[#items+1]={id="mode."..mode,label=label,
            icon=utf8.char(glyphs[mode]),iconFont="fluent",
            keepOpen=keepOpen and deviceGroup(mode)==currentGroup}
    end
    if currentGroup~="" then
        local choices={}
        m.menuTargets={}
        for _,choice in ipairs(m.choices) do
            local action="device.menu."..choice.id
            m.menuTargets[action]={id=choice.id,mode=m.mode}
            choices[#choices+1]={id=action,label=choice.label,
                checked=choice.id==selected(m.mode),keepOpen=keepOpen}
        end
        items[#items+1]={type="separator"}
        if #choices>0 then
            items[#items+1]={label=c.device,children=choices,icon=utf8.char(deviceGlyph),iconFont="fluent"}
        else
            items[#items+1]={id="device.open",label=c.device,icon=utf8.char(deviceGlyph),iconFont="fluent"}
        end
    end
    return ui.menu(items)
end

local function event(context,m,value)
    if value.kind=="schedule" and value.id=="monitor.sample" then reconcile(m);sample(m)
    elseif value.kind=="settings.changed" or value.kind=="environment" or value.kind=="data.change" or
            (value.kind=="visibility" and value.visible) then reconcile(m);sample(m)
    elseif value.kind=="action" then
        if value.id=="selector.open" then
            local extra=m.mode=="gpu" or m.mode=="vram" or m.mode=="disk" or (m.mode=="battery" and m.current.info)
            local rows=extra and 8 or 7
            widget.openPopover({anchorKey="monitor.selector",width=320,
                height=rows*32+40,placement="bottomEnd"})
        elseif value.id:sub(1,5)=="mode." then chooseMode(m,value.id:sub(6))
        elseif value.id=="device.open" then
            widget.closePopover();widget.openPanel({title=copy().device,width=440,height=360})
        elseif value.id=="battery.details" and m.mode=="battery" and m.current.info then
            widget.closePopover();widget.openPanel({title=copy().battery_details,width=440,height=360})
        elseif value.id=="device.choose" and type(value.value)=="table" and value.value.mode==m.mode then
            chooseDevice(m,value.value.id)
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
            agentDescription="Chooses the displayed metric. In the widget settings UI, selecting a metric with missing read permission requests only its scope and switches after approval."},
        {key="moreInfo",label=c.more_info,type="bool",default=true,
            permissionValueFrom="metric",permissionByValue=detailPermissions,
            agentDescription="Shows available temperature, power and frequency in CPU or GPU mode, and battery readings and the Battery Details entry in battery mode. Enabling this from the widget settings UI requests the current metric's read scope if missing. Disabling this restores the percentage layout and releases optional CPU and GPU telemetry subscriptions."},
    }},
    setup=setup,render=render,popover=popover,panel=panel,menu=menu,event=event,
    dispose=function(_context,m)
        if m.handle then m.handle:unsubscribe() end
        if m.detailHandle then m.detailHandle:unsubscribe() end
        schedule.cancel("monitor.sample")
    end,
})
