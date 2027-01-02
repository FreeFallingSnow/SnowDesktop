local logic = module.require("modules/timer.lua")
local function copy()
    return { name=l10n.tr("timer.name"), countdown=l10n.tr("timer.countdown"), stopwatch=l10n.tr("timer.stopwatch"),
        custom=l10n.tr("timer.custom"), start=l10n.tr("timer.start"), pause=l10n.tr("timer.pause"), resume=l10n.tr("timer.resume"),
        reset=l10n.tr("timer.reset"), done=l10n.tr("timer.done"), hint=l10n.tr("timer.hint"), invalid=l10n.tr("timer.invalid"),
        schedule_failed=l10n.tr("timer.schedule_failed"),
        unit=l10n.tr("timer.unit"), settings=l10n.tr("timer.settings"), one=l10n.tr("timer.one"), five=l10n.tr("timer.five"), ten=l10n.tr("timer.ten"), fifteen=l10n.tr("timer.fifteen"), twentyfive=l10n.tr("timer.twentyfive"), thirty=l10n.tr("timer.thirty") }
end
local function refresh(m)
    if m.countdown.running or m.stopwatch.running then
        if not schedule.every("visual",100,{whenHidden="pause"}) then return false end
    else schedule.cancel("visual") end
    if m.countdown.running then
        if not schedule.after("deadline",logic.deadlineDelay(m.countdown,time.monotonic()),{whenHidden="continue"}) then
            return false
        end
    else schedule.cancel("deadline") end
    return true
end
local function setup()
    local m=logic.new()
    m.mode=storage.get("mode")=="stopwatch" and "stopwatch" or "countdown"
    m.draft=storage.get("duration") or "5:00"
    return m
end
-- Canvas-like controls follow the proportions of the phone reference.
local function desktop(_,m)
    local c=copy()
    local w,h=layout.contentWidth(),layout.contentHeight()
    local side=math.min(w,h)
    local pad=side*0.075
    local topPad=side*0.04
    local gap=side*0.05
    local width=w-pad*2
    local header=side*0.16
    local tileH=(h-topPad-pad-header-gap*2)/2
    local tileW=(width-gap*2)/3
    local dark=widget.theme().contentTheme==1
    local surface=dark and 0xDEE3EC or 0x242B3F
    local accent=0x438BF5
    local cd=m.mode=="countdown"
    local t=m[m.mode]
    local function icon(id,glyph,label,size,primary,headerIcon)
        return (primary and view.iconButton or view.icon)({key=id,glyph=utf8.char(glyph),iconFont="fa",width=size,height=size,
            fontSize=size*0.43,flexShrink=0,textAlign="center",verticalAlign="center",
            glyphInkCentered=true,
            padding=nil,
            events={click={id=id}},accessibility={label=label},
            style={background=primary and accent or nil,
                foreground=primary and 0xFFFFFF or "textPrimary",cornerRadius=size/2},
            hoverStyle={opacity=0.82},pressedStyle={opacity=0.65}})
    end
    local function preset(n)
        return view.column({key="preset."..n,width=tileW,height=tileH,gap=tileH*0.04,justifyContent="center",alignItems="center",
            events={click={id="preset."..n}},accessibility={role="button",label=n.." "..c.unit},
            style={background=surface,cornerRadius=side*0.075},hoverStyle={opacity=0.85},pressedStyle={opacity=0.65},children={
                view.text({key="number."..n,text=tostring(n),width="fill",height=tileH*0.49,fontSize=math.min(tileH*0.36,tileW*0.58),flexShrink=0,
                    textAlign="center",verticalAlign="center",style={foreground="textPrimary"}}),
                view.text({key="unit."..n,text=c.unit,width="fill",height=tileH*0.24,fontSize=math.min(tileH*0.16,tileW*0.24),flexShrink=0,
                    textAlign="center",verticalAlign="center",style={foreground="textPrimary"}})}})
    end
    local children={view.row({key="header",width="fill",height=header,flexShrink=0,alignItems="center",children={
        icon("settings",0xF013,c.settings,header,false,true),
        view.text({key="title",text=cd and c.countdown or c.stopwatch,width="fill",height=header,fontSize=side*0.10,
            bold=true,textAlign="center",verticalAlign="center",style={foreground="textPrimary"}}),
        icon(cd and "mode.stopwatch" or "mode.countdown",0xF0EC,cd and c.stopwatch or c.countdown,header,false,true)}})}
    if cd and t.value==0 and not t.running and not t.done then
        children[#children+1]=view.row({key="presets.top",width="fill",height=tileH,gap=gap,children={preset(1),preset(2),preset(3)}})
        children[#children+1]=view.row({key="presets.bottom",width="fill",height=tileH,gap=gap,children={preset(5),
            view.button({key="custom",label=c.custom,width=tileW*2+gap,height=tileH,fontSize=side*0.09,bold=true,padding={horizontal=tileW*0.12,vertical=0},
                textAlign="center",action={id="custom"},style={background=accent,foreground=0xFFFFFF,cornerRadius=side*0.075},
                hoverStyle={opacity=0.85},pressedStyle={opacity=0.65}})}})
    elseif not cd and t.value==0 and not t.running then
        local size=math.min(tileH*1.8,width*0.61)
        children[#children+1]=view.column({key="start.area",width="fill",height="fill",justifyContent="center",alignItems="center",
            children={icon("toggle",0xF04B,c.start,size,true)}})
    else
        local valueHeight=side*0.36
        local valueText=t.done and c.done or logic.format(logic.value(t,time.monotonic(),cd),cd)
        local valueFont=math.max(1,side*0.25)
        local bounds=draw.measureText(valueText,{fontSize=valueFont,singleLine=true})
        local valueWidth=math.max(bounds.width,bounds.ink and bounds.ink.width or 0)
        local inkHeight=bounds.ink and bounds.ink.height or bounds.height
        valueFont=math.max(1,valueFont*math.min(1,width/math.max(1,valueWidth),valueHeight/math.max(1,inkHeight)))
        -- Balance the time between the header and actions, not the whole card.
        local size=side*0.19
        local timeSpace=(h-topPad-header-pad-size-valueHeight)/2
        local actionGap=gap
        gap=0
        children[#children+1]=view.spacer({key="time.top",width="fill",height=timeSpace,flexShrink=0})
        children[#children+1]=view.text({key="value",text=valueText,
            width="fill",height=valueHeight,flexShrink=0,fontSize=valueFont,textInkAligned=true,textAlign="center",verticalAlign="center",
            overflowText="clip",style={foreground="textPrimary"}})
        local actions={}
        children[#children+1]=view.spacer({key="time.bottom",width="fill",height=timeSpace,flexShrink=0})
        if not t.done then actions[#actions+1]=icon("toggle",t.running and 0xF04C or 0xF04B,t.running and c.pause or c.resume,size,true) end
        actions[#actions+1]=icon("reset",0xF0E2,c.reset,size,false)
        children[#children+1]=view.row({key="actions",width="fill",height=size,flexShrink=0,gap=actionGap,justifyContent="center",alignItems="center",children=actions})
    end
    return view.column({key="timer",width="fill",height="fill",padding={left=pad,right=pad,top=topPad,bottom=pad},gap=gap,children=children})
end
local function durationPanelOptions(picker)
    return {title=copy().custom,width=420,height=picker and 360 or 220}
end
local function customDuration(m)
    m.error=false
    m.picker=ui.durationPicker({key="timer.duration",value=(logic.parse(m.draft) or 300000)/1000,
        minSeconds=1,maxSeconds=359999,needConfirm=false})
    return durationPanelOptions(m.picker)
end
local function panel(_,m)
    local c=copy()
    local r=ui.metrics().layoutRowHeight
    local children
    if m.picker then
        local picker=m.picker:view({rowHeight=r})
        picker.flexShrink=0
        children={picker}
    else
        children={
            view.text({key="hint",text=m.error and (c[m.error] or c.invalid) or c.hint,width="fill",height=m.error and r*2.5 or r*1.5,flexShrink=0,
                fontSize=r*0.46,textWrap="wrap",verticalAlign="start",style={foreground="textPrimary"}}),
            view.textInput({key="duration",value=m.draft,width="fill",height=r,flexShrink=0,fontSize=r*0.46,
                padding={horizontal=r*0.3,vertical=0},events={change={id="duration"},submit={id="custom.start"}},accessibility={label=c.hint}})}
    end
    children[#children+1]=view.button({key="custom.start",label=c.start,width="fill",height=r,flexShrink=0,fontSize=r*0.46,bold=true,
        enabled=not m.countdown.running and (not m.picker or not m.picker:validation()),
        padding={horizontal=r*0.3,vertical=0},textAlign="center",action={id="custom.start"},
        style={background=0x438BF5,foreground=0xFFFFFF,cornerRadius=r*0.22},
        hoverStyle={opacity=0.85},pressedStyle={opacity=0.65}})
    local content=view.column({key="duration.panel",width="fill",height="auto",minHeight=layout.contentHeight(),
        flexShrink=0,justifyContent="center",padding=r*0.2,gap=r*0.5,children=children})
    return view.scroll({key="duration.viewport",width="fill",height="fill",children={content}})
end
local function startCountdown(m,duration)
    local previous,mode=m.countdown,m.mode
    m.countdown={value=duration,running=false,done=false}
    logic.start(m.countdown,time.monotonic())
    m.mode="countdown"
    if not refresh(m) then
        m.countdown=previous;m.mode=mode;refresh(m);m.error="schedule_failed";return false
    end
    m.error=nil
    storage.set("mode",m.mode)
    return true
end
local function event(_,m,e)
    if logic.tick(m.countdown,time.monotonic()) then
        if widget.hasPermission("notification.post") then
            task.start("notification.show",{title=copy().name,message=copy().done})
        end
        refresh(m)
    end
    if e.kind=="schedule" and e.id=="deadline" and m.countdown.running then
        if not refresh(m) then
            logic.pause(m.countdown,time.monotonic(),true);refresh(m)
            widget.openSurface("panel","schedule_failed")
        end
    end
    if e.kind=="action" then
        local id=e.id
        if m.picker then
            local result=m.picker:handle(e)
            if result then
                if id=="timer.duration:confirm" and result.value then id="custom.start"
                else widget.invalidate();return end
            end
        end
        if id=="mode.countdown" or id=="mode.stopwatch" then m.mode=id:sub(6);storage.set("mode",m.mode)
        elseif id=="settings" then widget.openSettings()
        elseif id=="custom" then
            widget.openSurface("panel","custom")
        elseif id=="duration" then m.draft=e.text or m.draft;m.error=false
        elseif id=="custom.start" then
            local duration
            if m.picker then
                if not m.picker:validation() then duration=m.picker:draftValue()*1000 end
            else duration=logic.parse(m.draft) end
            if duration and not m.countdown.running then
                if startCountdown(m,duration) then
                    m.draft=string.format("%d:%02d",math.floor(duration/60000),math.floor(duration/1000)%60)
                    storage.set("duration",m.draft);widget.closePanel()
                end
            else m.error=true end
        elseif id=="preset.1" or id=="preset.2" or id=="preset.3" or id=="preset.5" then
            if not m.countdown.running then startCountdown(m,tonumber(id:sub(8))*60000) end
        elseif id=="toggle" then
            local t=m[m.mode]
            local previous={};for key,value in pairs(t) do previous[key]=value end
            if t.running then logic.pause(t,time.monotonic(),m.mode=="countdown")
            elseif not t.done then logic.start(t,time.monotonic()) end
            if not refresh(m) then
                m[m.mode]=previous;refresh(m)
                widget.openSurface("panel","schedule_failed")
            else m.error=nil end
        elseif id=="reset" then logic.reset(m[m.mode]);refresh(m) end
    end
    widget.invalidate()
end
return widget.define({name=l10n.tr("timer.name"),useCustomStyle=true,followPersonalizationDefault=true,
    bg=0x18202A,border=0xFFFFFF,alpha=0.42,borderAlpha=0.18,gradientEndA=0.28,
    setup=setup,view=desktop,panel=panel,event=event,
    surfaceOptions=function(_,m,surface,variant)
        if surface~="panel" then return nil end
        if variant=="schedule_failed" then
            m.picker=nil;m.error="schedule_failed"
            return durationPanelOptions()
        end
        if variant and variant~="custom" then return nil end
        return customDuration(m)
    end,
    dispose=function() schedule.cancel("visual");schedule.cancel("deadline") end})
