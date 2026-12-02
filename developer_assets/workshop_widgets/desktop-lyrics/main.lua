local clock=module.require("modules/media_clock.lua")
local mediaSession=module.require("modules/media_session.lua")
local client=module.require("modules/client.lua")
local json=module.require("modules/json.lua")
local sharedWork=module.require("modules/shared_work.lua")
local V=module.require("modules/visual.lua")
local strings=module.require("modules/strings.lua")
local Text=module.require("modules/text_layout.lua")
local FRAME="lyrics.frame"
local hasBar=widget.hasFeature("widget.bar")
local hasInkAlignment=widget.hasFeature("draw.text.inkAlignment")
local function previewPosition(lines)
    local position=tonumber(storage.get("previewPositionMs"))
    if position then return position end
    position=45500
    if storage.get("lyricMode")~="dynamic" then return position end
    local line=lines[clock.index(lines,position)]
    if not line then return position end
    local words=Text.estimateWords(line);local last=words[#words]
    if last then
        local count=math.max(1,#Text.clusters(last.text))
        return last.finish-(last.finish-last.start)/count/2
    end
    return line.finish-(line.finish-line.start)/math.max(1,#Text.clusters(line.text))/2
end
local function frames(m)
    local visual=not m.reducedMotion and m.status=="ready" and m.clock and m.clock.playing and #m.client.lines>0
    local decoding=m.client.decodeJob and m.client.enabled
    local run=not m.preview and m.mediaValid~=false and m.visible~=false and (visual or decoding)
    if run and not m.framePending then m.framePending=animation.requestFrame(FRAME)==true
    elseif not run and m.framePending then animation.cancelFrame(FRAME);m.framePending=false end
end
local function clientChanged(m,previous)
    if previous~=m.client.lines then m.snap=true;m.focus=nil;m.textCache=nil end
    if m.mediaValid and m.clock then m.status=m.client.state end
end
local function refresh(context,m)
    if m.preview then return end
    m.reducedMotion=context.accessibility and context.accessibility.reducedMotion==true
    local previous=m.client.lines
    mediaSession.update(m,m.media:value(),widget.hasPermission("media.read"),time.monotonic(),time.now())
    if m.client.sharedWork then m.client.sharedWork:refresh() end
    clientChanged(m,previous)
    frames(m)
end
local function setup(context)
    local m={preview=context.preview==true,visible=context.visible~=false,status="waiting",reducedMotion=false}
    local function networkAllowed() return widget.hasPermission("network.internet") end
    m.client=client.new({permission=networkAllowed,
        start=function(args)return task.start("network.request",args)end,cancel=task.cancel,monotonic=time.monotonic,
        decode=json.decode})
    if not m.preview and widget.hasFeature("shared.work") then
        m.client.sharedWork=sharedWork.new(shared,m.client,networkAllowed,time.monotonic,m.visible,
            widget.hasFeature("shared.work.recentCache"))
    end
    if m.preview then
        local c=strings();local lines={};local values={c.preview_before,c.preview_previous,c.preview_current,c.preview_next,
            c.preview_after,c.preview_horizon,c.preview_song,c.preview_before,c.preview_previous,c.preview_current,c.preview_next,
            c.preview_after,c.preview_horizon,c.preview_song}
        for i,value in ipairs(values) do
            local words={};local count=utf8.len(value);local n=0
            for _,code in utf8.codes(value) do
                words[#words+1]={text=utf8.char(code),start=(i-1)*7000+n*7000/count,finish=(i-1)*7000+(n+1)*7000/count};n=n+1
            end
            lines[i]={text=value,start=(i-1)*7000,finish=i*7000,words=words}
        end
        m.client.lines=lines;m.client.state="ready";m.status="ready"
        m.clock={position=45500,duration=98000,playing=false,rate=1,at=time.monotonic()}
        local sample=storage.get("previewState");m.playbackActive=sample~="waiting"
        if sample=="estimated" then for _,line in ipairs(lines) do line.words={} end end
        m.clock.position=previewPosition(lines)
        if sample=="unsupported" then m.status="unsupported";m.clock=nil
        elseif sample=="waiting" then m.status="waiting";m.clock=nil end
    else
        m.media=data.subscribe("media.current",{maxAgeMs=1000,whenHidden="pause"})
        schedule.every("lyrics.refresh",500,{whenHidden="pause"});refresh(context,m)
    end
    return m
end
local function event(context,m,e)
    local sharing=m.client.sharedWork
    if e.kind=="frame" and e.id==FRAME then
        m.framePending=false
        if m.client.decodeJob then
            local previous=m.client.lines;m.client:advanceDecode()
            if sharing then sharing:progress() end
            clientChanged(m,previous)
        end
        frames(m);widget.invalidate();return
    end
    if e.kind=="task.complete" then
        refresh(context,m)
        local previous=m.client.lines;m.client:complete(e)
        if sharing then sharing:progress() end
        clientChanged(m,previous);frames(m)
    elseif sharing and (e.kind=="shared.run" or e.kind=="shared.change" or e.kind=="shared.cancel") then
        if e.kind~="shared.cancel" then refresh(context,m) end
        local previous=m.client.lines
        sharing:event(e);clientChanged(m,previous);frames(m)
    elseif e.kind=="visibility" then
        m.visible=e.visible
        if sharing then sharing:setVisible(e.visible) end
        if e.visible then refresh(context,m) else frames(m) end
    elseif e.kind=="data.change" or (e.kind=="schedule" and e.id=="lyrics.refresh") then refresh(context,m)
    elseif e.kind=="environment" then refresh(context,m)
    elseif e.kind=="settings.changed" then
        m.textCache=nil;m.snap=true
        if m.preview and m.clock then m.clock.position=previewPosition(m.client.lines) end
    elseif e.kind=="action" then
        if e.id=="mode.scroll" or e.id=="mode.dynamic" then
            local mode=e.id=="mode.dynamic" and "dynamic" or "scroll"
            if storage.get("lyricMode")~=mode then storage.set("lyricMode",mode) end
            m.textCache=nil;m.snap=true;m.scrollIndex=nil;m.shift=nil;frames(m)
            if m.preview and m.clock then m.clock.position=previewPosition(m.client.lines) end
        elseif e.id=="retry" and not m.preview then
            refresh(context,m)
            if m.mediaValid then m.client:retry(true);m.status=m.client.state;frames(m) end
        end
    end
    widget.invalidate()
end
local function settings()
    local c=strings()
    return {presets={{id="transparent",label=c.preset_transparent,default=true,
        values={followPersonalization=false,bg=0,border=0,alpha=0,borderAlpha=0,gradientEndA=0,
            glassEnabled=false,acrylicEnabled=false,__contentTheme=0}}},fields={
        {key="lyricMode",type="select",label=c.lyric_mode,default="scroll",options={"scroll","dynamic"},
            optionLabels={c.mode_scroll,c.mode_dynamic}},
        {key="textScale",type="int",label=c.text_scale,default=100,min=60,max=200,step=5},
        {key="lineSpacing",type="int",label=c.line_spacing,default=175,min=140,max=240,step=5},
        {key="offset",type="int",label=c.offset,default=0,min=-5000,max=5000,step=50},
        {key="estimateWordTiming",type="bool",label=c.estimate_words,default=true},
        {key="hideIdlePlaceholder",type="bool",label=c.hide_idle_placeholder,default=false},
        {key="translation",type="bool",label=c.translation,default=true},
        {key="romanization",type="bool",label=c.romanization,default=false}}}
end
local function dockSize(context)
    local vertical = context.orientation == "vertical"
    local size = context.logicalSize
    local thickness = vertical and size.width or size.height
    -- Keep the Dock width stable when the active line changes.
    if vertical then return math.min(112, math.max(32, thickness * 2.8)) end
    return math.min(240, math.max(104, thickness * 4))
end

local function dockLabel(m, playhead)
    local lines = m.client.lines
    if m.status == "ready" and playhead and #lines > 0 then
        local position = playhead - (tonumber(storage.get("offset")) or 0) - (m.client.offset or 0)
        local line = lines[clock.index(lines, position)]
        if line then return (line.text:gsub("[%c]+", " ")), true end
        return strings().instrumental, false
    end
    if V.enabled("hideIdlePlaceholder", false) and not m.playbackActive then return nil end
    local c = strings()
    return ((c[m.status] or c.waiting):gsub("[%c]+", " ")), false
end

local function drawDockProgress(x, y, width, height, progress, vertical, color)
    local radius = math.min(width, height) / 2
    draw.rect(x, y, width, height, color, radius, 0.24)
    if progress <= 0 then return end
    local fillWidth = vertical and width or width * progress
    local fillHeight = vertical and height * progress or height
    draw.rect(x, y, fillWidth, fillHeight, color, math.min(fillWidth, fillHeight) / 2, 0.90)
end

local function drawDockLyricRow(label, font, color, x, y, width, height, alpha)
    if hasInkAlignment then
        draw.text(x + width / 2, y + height / 2, label, font, color, width,
            true, true, height, alpha, nil, {x = "center", y = "center"})
    else
        local measure = draw.measureText(label, font, 0, true)
        draw.text(x + (width - math.min(width, measure.width)) / 2,
            y + (height - math.min(height, measure.height)) / 2, label, font, color,
            width, true, true, height, alpha)
    end
end

local function drawWrappedDockLyric(model, label, font, color, x, y, width, height, alpha)
    local cache = model.dockLyrics
    if not cache or cache.label ~= label or cache.font ~= font or cache.width ~= width then
        cache = {label = label, font = font, width = width, layout = Text.wrap(label, font, width, draw.measureText)}
        model.dockLyrics = cache
    end
    local block = cache.layout
    local lineHeight = math.min(height, block.lineHeight)
    local count = math.min(#block.rows, math.max(1, math.floor(height / lineHeight)))
    local top = y + (height - count * lineHeight) / 2
    for index = 1, count do
        local row = block.rows[index].text
        if index == count and count < #block.rows then row = row .. "…" end
        drawDockLyricRow(row, font, color, x, top + (index - 1) * lineHeight, width, lineHeight, alpha)
    end
end

local function renderDock(context, m)
    local w, h = layout.width(), layout.height()
    local timeline = (m.preview or m.mediaValid) and m.clock
    local playhead = timeline and clock.position(timeline, time.monotonic())
    local label, active = dockLabel(m, playhead)
    interaction.region({key = "lyrics.dock", shape = {type = "rect", x = 0, y = 0, width = w, height = h},
        events = {contextMenu = {id = "lyrics.menu", scope = "component"}},
        accessibility = {role = "text", label = label or l10n.tr("lua_widget.desktop_lyrics.name")}})
    if not label then return end

    local vertical = context.orientation == "vertical"
    local scale = context.dpi.scaleX
    local thickness = vertical and w or h
    local padding = math.min(6 * scale, thickness * 0.12)
    local width, height = w - 2 * padding, h - 2 * padding
    if width < 1 or height < 1 then return end
    local color = widget.theme().contentTheme == 1 and 0x142235 or 0xFFFFFF
    if timeline and timeline.duration > 0 then
        local progress = math.max(0, math.min(1, playhead / timeline.duration))
        local rail = math.min(2 * scale, thickness * 0.08)
        local gap = math.min(4 * scale, thickness * 0.14)
        if vertical and width > rail + gap + 1 then
            drawDockProgress(w - padding - rail, padding, rail, height, progress, true, color)
            width = width - rail - gap
        elseif not vertical and height > rail + gap + 1 then
            drawDockProgress(padding, h - padding - rail, width, rail, progress, false, color)
            height = height - rail - gap
        end
    end

    local multiline = vertical or thickness >= 44 * scale
    local preferred = 14 * scale * (tonumber(storage.get("textScale")) or 100) / 100
    local fontLimit = multiline and not vertical and height * 0.35 or height * 0.74
    local font = math.max(1, math.min(preferred, thickness * (vertical and 0.34 or 0.52), fontLimit))
    local alpha = active and 1 or 0.72
    draw.pushClip(padding, padding, width, height)
    if multiline then
        drawWrappedDockLyric(m, label, font, color, padding, padding, width, height, alpha)
    else
        drawDockLyricRow(label, font, color, padding, padding, width, height, alpha)
    end
    draw.popClip()
end
return widget.define({name=strings().name,useCustomStyle=true,followPersonalizationDefault=false,showTitle=false,
    setup=setup,view=V.view,event=event,settings=settings(),
    dock=hasBar and {size=dockSize,render=renderDock} or nil,
    menu=function()
        local c=strings();local mode=storage.get("lyricMode")=="dynamic" and "dynamic" or "scroll"
        local current="\t"..l10n.tr("menu.status.current")
        local keepOpen=widget.hasFeature("interaction.contextMenu.keepOpen")
        return ui.menu({
            -- Fluent System Icons Regular: text_continuous_24, text_effects_20.
            {id="mode.scroll",label=c.mode_scroll..(mode=="scroll" and current or ""),
                icon=utf8.char(0xECFD),iconFont="fluent",keepOpen=keepOpen},
            {id="mode.dynamic",label=c.mode_dynamic..(mode=="dynamic" and current or ""),
                icon=utf8.char(0xF7DB),iconFont="fluent",keepOpen=keepOpen},
            {type="separator"},
            {id="retry",label=c.retry,icon=utf8.char(0xF13D),iconFont="fluent"}})
    end,
    dispose=function(_context,m)
        if m.media then m.media:unsubscribe() end
        m.client:dispose();animation.cancelFrame(FRAME);schedule.cancel("lyrics.refresh")
    end})
