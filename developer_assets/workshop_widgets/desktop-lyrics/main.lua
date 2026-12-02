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
    -- Keep the Dock extent stable when the active line changes.
    if vertical then return math.min(148, math.max(72, thickness * 3.0)) end
    return math.min(224, math.max(104, thickness * 4))
end

local function dockLabel(m, media)
    local lines = m.client.lines
    if m.status == "ready" and media and #lines > 0 then
        local line = lines[clock.index(lines, media)]
        if line then return (line.text:gsub("[%c]+", " ")), line end
        return strings().instrumental
    end
    if V.enabled("hideIdlePlaceholder", false) and not m.playbackActive then return nil end
    local c = strings()
    return ((c[m.status] or c.waiting):gsub("[%c]+", " "))
end

local function lineProgress(media, start, finish)
    if media >= finish then return 1 end
    if media <= start then return 0 end
    return (media - start) / (finish - start)
end

local function segmentProgress(segment, media)
    local word = segment.word
    local duration = word.finish - word.start
    return lineProgress(media, word.start + duration * segment.from, word.start + duration * segment.to)
end

local function paintDockLyricRow(row, font, color, accent, x, y, width, height, media)
    local left = x + math.max(0, (width - row.width) / 2)
    local function paint(ink, alpha)
        if hasInkAlignment then
            draw.text(x + width / 2, y + height / 2, row.text, font, ink, width,
                true, true, height, alpha, nil, {x = "center", y = "center"})
        else
            draw.text(left, y + math.max(0, (height - row.inkHeight) / 2),
                row.text, font, ink, width, true, true, height, alpha)
        end
    end
    local segments = row.segments
    paint(color, segments and #segments > 0 and 0.55 or 0.82)
    if not media or not segments then return end

    -- One accent pass covers the sung prefix, including the current partial glyph.
    local sung = 0
    for _, segment in ipairs(segments) do
        local part = segmentProgress(segment, media)
        if part > 0 then
            sung = math.max(sung, segment.x1 + (segment.x2 - segment.x1) * part)
        end
    end
    if sung > 0 then
        draw.pushClip(left - 1, y, math.min(sung, width) + 1, height)
        paint(accent, 1)
        draw.popClip()
    end
end

local function dockLyricLayout(m, label, line, font, width, vertical)
    local estimate = V.enabled("estimateWordTiming", true)
    local key = vertical and "vertical" or "horizontal"
    m.dockLyrics = m.dockLyrics or {}
    local entry = m.dockLyrics[key]
    if entry and entry.label == label and entry.line == line and entry.font == font and
        entry.width == width and entry.estimate == estimate then return entry.layout end

    local block = vertical and Text.vertical(label, font) or Text.wrap(label, font, width, draw.measureText)
    if line then
        local words = estimate and Text.estimateWords(line) or line.words
        block.timed = Text.words(block, {text = label, words = words}, draw.measureText)
    end
    for _, row in ipairs(block.rows) do
        local rowFont = font
        if vertical and block.hasWords then
            local measured = draw.measureText(row.text, font, 0, true)
            if measured.width + 1 > width then
                rowFont = math.max(1, font * width / (measured.width + 1))
                row.font = rowFont
            end
        end
        if not hasInkAlignment then
            local measured = draw.measureText(row.text, rowFont, 0, true)
            row.inkHeight = measured.height
            if vertical then row.width = measured.width end
        end
    end
    m.dockLyrics[key] = {label = label, line = line, font = font, width = width, estimate = estimate, layout = block}
    return block
end

local function dockLyricPage(block, media, rowsPerPage)
    if not media then return 1 end
    local first = 1
    for row = rowsPerPage + 1, #block.rows, rowsPerPage do
        for index = row, math.min(#block.rows, row + rowsPerPage - 1) do
            local segments = block.rows[index].segments
            local segment = segments and segments[1]
            if segment then
                local word = segment.word
                if media < word.start + (word.finish - word.start) * segment.from then return first end
                first = row
                break
            end
        end
    end
    return first
end

local function paintDockLyricGlyph(row, font, color, accent, x, y, width, height, media)
    local cx, cy = x + width / 2, y + height / 2
    local function paint(ink, alpha)
        if hasInkAlignment then
            draw.text(cx, cy, row.text, font, ink, width, true, true,
                nil, alpha, nil, {x = "center", y = "center"})
        else
            draw.text(cx - row.width / 2, cy - row.inkHeight / 2,
                row.text, font, ink, width, true, true, nil, alpha)
        end
    end
    local timed = media and #row.segments > 0
    paint(color, timed and 0.55 or 0.82)
    if not timed then return end
    local progress = 0
    for _, segment in ipairs(row.segments) do
        progress = math.max(progress, segmentProgress(segment, media))
    end
    if progress > 0 then
        draw.pushClip(x, y, width, height * progress)
        paint(accent, 1)
        draw.popClip()
    end
end

local function renderVerticalDock(m, label, line, media, preferred, color, accent, padding, width, height, scale)
    local progress = line and lineProgress(media, line.start, line.finish)
    local rail = progress and math.min(2 * scale, width * 0.12) or 0
    local railGap = rail > 0 and math.min(4 * scale, width * 0.14) or 0
    local textWidth = width - rail - railGap
    if textWidth < 1 then return end
    local font = math.max(1, math.min(preferred, textWidth * 0.68, height * 0.72))
    local block = dockLyricLayout(m, label, line, font, textWidth, true)
    local cellWidth = block.hasWords and textWidth or math.min(textWidth, font * 1.42)
    local cellHeight = math.min(height, block.lineHeight)
    local rows = math.max(1, math.floor(height / cellHeight))
    local columns = math.max(1, math.min(2, math.floor(textWidth / cellWidth)))
    local capacity = rows * columns
    local first = 1
    if progress and #block.rows > capacity then
        if block.timed then
            first = dockLyricPage(block, media, capacity)
        else
            local pages = math.ceil(#block.rows / capacity)
            first = 1 + math.min(pages - 1, math.floor(progress * pages)) * capacity
        end
    end
    local count = math.min(#block.rows - first + 1, capacity)
    local columnCount = math.ceil(count / rows)
    local left = padding + (textWidth - columnCount * cellWidth) / 2
    local top = padding + (height - math.min(rows, count) * cellHeight) / 2
    local overflow = not line and #block.rows > capacity
    local ellipsis
    if overflow then
        ellipsis = {text = "…", segments = {}}
        if not hasInkAlignment then
            local measured = draw.measureText(ellipsis.text, font, 0, true)
            ellipsis.width, ellipsis.inkHeight = measured.width, measured.height
        end
    end

    draw.pushClip(padding, padding, textWidth, height)
    for i = 0, count - 1 do
        local x = left + (columnCount - 1 - math.floor(i / rows)) * cellWidth
        local y = top + (i % rows) * cellHeight
        local row = overflow and i == count - 1 and ellipsis or block.rows[first + i]
        paintDockLyricGlyph(row, row.font or font, color, accent, x, y, cellWidth, cellHeight, media)
    end
    draw.popClip()
    if progress then
        local x = padding + textWidth + railGap
        draw.rect(x, padding, rail, height, color, rail / 2, 0.2)
        if progress > 0 then draw.rect(x, padding, rail, height * progress, accent, rail / 2) end
    end
end

local function renderDock(context, m)
    local w, h = layout.width(), layout.height()
    local timeline = (m.preview or m.mediaValid) and m.clock
    local media = timeline and (clock.position(timeline, time.monotonic()) -
        (tonumber(storage.get("offset")) or 0) - (m.client.offset or 0))
    local label, line = dockLabel(m, media)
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

    local light = widget.theme().contentTheme == 1
    local color, accent = light and 0x142235 or 0xFFFFFF, light and 0x0759A6 or 0x9EDEFF
    local preferred = 14 * scale * (tonumber(storage.get("textScale")) or 100) / 100
    if vertical then
        renderVerticalDock(m, label, line, media, preferred, color, accent, padding, width, height, scale)
        return
    end
    local multiline = thickness >= 44 * scale
    local fontLimit = multiline and height * 0.35 or height * 0.74
    local font = math.max(1, math.min(preferred, thickness * 0.52, fontLimit))
    local block = dockLyricLayout(m, label, line, font, width, false)
    local lineHeight = math.min(height, block.lineHeight)
    local rowsPerPage = multiline and math.max(1, math.floor(height / lineHeight)) or 1
    local first = dockLyricPage(block, line and media, rowsPerPage)
    local count = math.min(#block.rows - first + 1, rowsPerPage)
    local top = padding + (height - count * lineHeight) / 2

    draw.pushClip(padding, padding, width, height)
    for i = 1, count do
        paintDockLyricRow(block.rows[first + i - 1], font, color, accent,
            padding, top + (i - 1) * lineHeight, width, lineHeight, media)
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
