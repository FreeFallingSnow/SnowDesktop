local player = module.require("modules/local_queue.lua")
local panel=module.require("modules/panel_ui.lua")
local barPlayer=module.require("modules/bar_player.lua")
local playbackOptions=module.require("modules/playback_options.lua")
local M = {}
-- Fluent System Icons Regular, matching the host's embedded font.
local fluent = {
    play = utf8.char(0xF605), -- play_20_regular
    remove = utf8.char(0xF369), -- dismiss_20_regular
    first = utf8.char(0xE32D), -- chevron_double_up_20_regular
    last = utf8.char(0xE329), -- chevron_double_down_20_regular
    source = utf8.char(0xE854), -- music_note_2_20_regular
    files = utf8.char(0xECD5), -- text_bullet_list_add_20_regular
    folder = utf8.char(0xF41C), -- folder_add_20_regular
    playlist = utf8.char(0xECE2), -- text_bullet_list_square_20_regular
    audio = utf8.char(0xEB42), -- speaker_2_20_regular
    options = utf8.char(0xF587), -- options_20_regular
}
local function readChunks(prefix)
    local count = tonumber(storage.get(prefix.."Count"))
    if not count then return nil end
    local result = {}
    for i=1,math.min(count,128) do
        for _, item in ipairs(storage.get(prefix..i) or {}) do result[#result+1]=item end
    end
    return result
end
local function savePlaylist(sources, tracks)
    local previous={source=tonumber(storage.get("sourceCount")) or 0,playlist=tonumber(storage.get("playlistCount")) or 0}
    local ok=pcall(storage.transaction,function(tx)
        for prefix, items in pairs({source=sources, playlist=tracks}) do
            local count=math.ceil(#items/16)
            for i=1,count do
                local chunk={}
                for j=(i-1)*16+1,math.min(i*16,#items) do
                    local item=items[j]
                    chunk[#chunk+1]={handle=item.handle,name=item.name,child=item.child,kind=item.kind}
                end
                tx:set(prefix..i,chunk)
            end
            for i=count+1,previous[prefix] do tx:remove(prefix..i) end
            tx:set(prefix.."Count",count)
        end
        tx:remove("sources")
    end)
    return ok
end
local function preferences(p)
    storage.transaction(function(tx)
        tx:set("shuffle",p.shuffle);tx:set("repeatMode",p.repeatMode);tx:set("playbackRate",p.playbackRate)
    end)
end
function M.setup(context)
    local p=player.new({start=function(name,args) return task.start(name,args) end,
        cancel=function(id) return task.cancel(id) end,save=savePlaylist,preferences=preferences})
    p.volume=math.max(0,math.min(1,tonumber(storage.get("volume")) or 1))
    p.playbackRate=math.max(0.25,math.min(4,tonumber(storage.get("playbackRate")) or 1))
    p:setMode(storage.get("shuffle")==true,storage.get("repeatMode"))
    local model={player=p,preview=context.preview==true,panelKind="playlist",source="system"}
    if storage.get("playbackSource")=="local" then model.source="local" end
    if model.preview then
        for _, key in ipairs({"music.preview_track","music.preview_second","music.preview_third"}) do
            p:append("preview."..key,l10n.tr(key))
        end
        p.index=1;p.status="paused";p.position=42000;p.duration=214000
        p.title=p.tracks[1].name;p.artist=l10n.tr("music.preview_artist");p.album=l10n.tr("music.preview_album")
        if storage.get("previewEmpty")=="1" then p.tracks={};p.index=0;p.title=nil;p.artist=nil;p.album=nil;p.position=0;p.duration=0 end
    else
        local sources=readChunks("source") or storage.get("sources")
        local tracks=readChunks("playlist")
        if type(sources)=="table" then
            if tracks then p:restore(sources,tracks) else p:ingest(sources,true) end
        end
    end
    return model
end
local function text(key,value,size,color,extra)
    local spec={key=key,text=value,width="fill",height=size*1.5,fontSize=size,
        textWrap="noWrap",style={foreground=color}}
    for k,v in pairs(extra or {}) do spec[k]=v end
    return view.text(spec)
end
local function modeKey(p)
    return p.shuffle and "shuffle" or p.repeatMode=="track" and "loop" or p.repeatMode=="list" and "repeat" or "sequential"
end
local rates={0.25,0.5,0.75,1,1.25,1.5,2,3,4}

function M.filtered(model)
    local terms,indices={},{}
    for term in (model.searchText or ""):lower():gmatch("%S+") do terms[#terms+1]=term end
    for i,track in ipairs(model.player.tracks) do
        local name=track.name:lower()
        local matches=true
        for _,term in ipairs(terms) do if not name:find(term,1,true) then matches=false;break end end
        if matches then indices[#indices+1]=i end
    end
    return indices,#terms>0
end

function M.search(model,text)
    if type(text)~="string" or #text>256 or text==(model.searchText or "") then return false end
    model.searchText=text;model.drag=nil;model.suppressClick=nil
    model.searchRevision=(model.searchRevision or 0)+1
    return true
end

local function dragValid(model)
    local drag=model.drag
    if not drag or drag.query~=(model.searchText or "") or #drag.keys~=#model.player.tracks then return false end
    for i,key in ipairs(drag.keys) do if model.player.tracks[i].key~=key then return false end end
    return true
end

function M.beginDrag(model,key,y)
    model.drag=nil
    local indices=M.filtered(model)
    for visible,index in ipairs(indices) do
        if model.player.tracks[index].key==key then
            local keys={}
            for i,track in ipairs(model.player.tracks) do keys[i]=track.key end
            model.drag={key=key,from=index,to=index,visibleFrom=visible,indices=indices,keys=keys,
                query=model.searchText or "",y=y}
            model.suppressClick=nil;return true
        end
    end
    return false
end

function M.updateDrag(model,y,offset)
    if not dragValid(model) then model.drag=nil;return false end
    local drag=model.drag
    drag.moved=drag.moved or math.abs(y-drag.y)>model.itemExtent*0.15
    local _,boundary=player.dropTarget(drag.visibleFrom,#drag.indices,
        y-model.listTop+(offset or 0),model.itemExtent)
    drag.boundary=boundary
    drag.to=boundary and drag.indices[boundary<drag.visibleFrom and boundary+1 or boundary] or drag.from
    return true
end

function M.finishDrag(model)
    local drag=model.drag
    local valid=dragValid(model)
    model.drag=nil
    if not valid then return false end
    model.suppressClick=drag.moved
    if drag.moved then model.player:move(drag.from,drag.to) end
    return true
end

-- Keep the original title and opener so a panel action resizes that same
-- window through the host transition, including a quick change back.
function M.preparePage(model, page, start)
    -- An external opener can queue a replacement before the host closes the
    -- current panel. In-panel navigation keeps the same root and anchor.
    if start then model.replacingPanel=model.panelOpen and model.panelRoot~=page end
    if start or not model.panelRoot then model.panelRoot=page end
    model.returnPage=not start and page=="playlist" and model.panelKind or nil
    model.panelKind=page
    model.drag=nil
    local row=ui.metrics().layoutRowHeight
    local fromBar=model.panelRoot=="player"
    local title=fromBar and l10n.tr("workshop.aurora_player.name") or
        model.panelRoot=="options" and l10n.tr("music.options") or l10n.tr("music.playlist")
    local width,height=barPlayer.width,barPlayer.height
    if fromBar then
        -- Anchored panel dimensions are logical pixels, including transitions
        -- triggered inside the panel where row metrics are already DPI scaled.
        if page=="options" then
            if model.source=="local" then
                height=392
            else
                local modes=model.systemOptions()
                height=132+(modes.shuffle and 102 or 0)+(modes.repeatMode and 102 or 0)+(modes.rate and 132 or 0)
            end
        elseif page=="playlist" then
            height=118+35*math.max(1,math.min(#model.player.tracks,7))
        elseif page=="audio" then
            height=model.source=="local" and 528 or 420
        end
    elseif page=="options" then
        width,height=row*12.3+36,row*13.2+74
    elseif page=="playlist" then
        width,height=row*13.7+36,row*(3.28+math.max(1,math.min(#model.player.tracks,7))*1.25)+74
    elseif page=="audio" then
        width,height=row*12+36,row*(model.source=="local" and 15 or 11)+74
    end
    return {title=title,width=math.floor(width),height=math.floor(height),
        showHeader=not fromBar,padding=fromBar and (page=="player" and 0 or 12) or nil}
end

function M.openPage(page, start, surface)
    local navigation=not start and "inside" or nil
    if widget.openSurface(surface or "panel",page,navigation) then widget.invalidate() end
end

function M.panel(_context,model,systemSession,systemPermission)
    local p=model.player
    if (model.drag and not model.preview) then
        if not dragValid(model) or not interaction.isPressed(model.drag.key) then model.drag=nil end
    end
    local row=ui.metrics().layoutRowHeight
    local c=panel.theme()
    local primary,secondary,accent,surface=c.primary,c.secondary,c.accent,c.surface
    local function label(key,value) return panel.text(key,value,row,{style={foreground=c.secondary}}) end
    local function command(id,key,enabled) return panel.choice("music."..id,l10n.tr(key),row,"local."..id,false,enabled) end
    local children={}
    if model.panelKind=="options" then
        if model.panelRoot=="player" then
            children[#children+1]=view.row({key="options.title",width="fill",height=row,gap=row*0.2,alignItems="center",children={
                panel.iconButton("options.back",0xF060,l10n.tr("workshop.aurora_player.name"),row,"local.back"),
                panel.text("options.heading",l10n.tr("music.options"),row,{fontWeight=600}),
            }})
        end
        children[#children+1]=label("source.label",l10n.tr("workshop.aurora_player.source"))
        children[#children+1]=view.row({key="source.selector",width="fill",height=row*1.12,gap=row*0.2,children={
            panel.choice("source.system",l10n.tr("workshop.aurora_player.source_system"),row,"local.source.system",model.source=="system"),
            panel.choice("source.local",l10n.tr("workshop.aurora_player.source_local"),row,"local.source.local",model.source=="local",true),
        }})
        if model.source=="local" then
        local modes={}
        local labels={sequential="music.sequential",["repeat"]="music.repeat",loop="music.loop",shuffle="music.shuffle"}
        for _, keys in ipairs({{"sequential","repeat"},{"loop","shuffle"}}) do
            local choices={}
            for _,key in ipairs(keys) do choices[#choices+1]=panel.choice("mode."..key,l10n.tr(labels[key]),row,
                "local.mode."..key,modeKey(p)==key,true) end
            modes[#modes+1]=view.row({key="mode.row."..keys[1],width="fill",height=row*1.12,gap=row*0.2,children=choices})
        end
        children[#children+1]=view.spacer({key="options.section.gap",width="fill",height=row*0.16})
        children[#children+1]=label("local.preferences",l10n.tr("music.local_settings"))
        local localSettings={label("mode.label",l10n.tr("music.mode")),modes[1],modes[2],
            view.row({key="rate.row",width="fill",height=row*1.2,gap=row*0.25,alignItems="center",children={
                panel.text("rate.label",l10n.tr("music.rate"),row),
                panel.iconButton("rate.down",0xF068,l10n.tr("music.slower"),row,"local.rate.down",p.playbackRate>rates[1]),
                panel.text("rate.value",p.playbackRate.."×",row,{width=row*1.5,textAlign="center",fontWeight=600}),
                panel.iconButton("rate.up",0xF067,l10n.tr("music.faster"),row,"local.rate.up",p.playbackRate<rates[#rates]),
            }})}
        children[#children+1]=panel.well("local.preferences.card",row,localSettings)
        children[#children+1]=view.row({key="options.add",width="fill",height=row*1.12,gap=row*0.2,children={
            command("files","music.files",true),command("folder","music.folder",true),
        }})
        children[#children+1]=command("playlist","music.playlist",true)
        else
            for _,child in ipairs(playbackOptions.view(systemSession,systemPermission,row)) do
                children[#children+1]=child
            end
        end
    else
        local indices,searching=M.filtered(model)
        local count=searching and tostring(#indices).." / "..#p.tracks or tostring(#p.tracks)
        local toolbar={
            panel.text("playlist.subtitle",count.."  "..l10n.tr("music.tracks"),row,{style={foreground=c.secondary}}),
            panel.iconButton("playlist.add.files",0xF067,l10n.tr("music.files"),row*1.1,"local.files",true),
            panel.iconButton("playlist.add.folder",0xF07B,l10n.tr("music.folder"),row*1.1,"local.folder",true),
            view.button({key="music.clear",label=l10n.tr("music.clear"),width="auto",height=row,
                fontSize=row*0.41,padding={horizontal=row*0.4},textAlign="center",enabled=#p.sources>0,
                style={foreground=c.secondary,background=c.surface,borderWidth=0,cornerRadius=row*0.3},
                events={click={id="local.clear"}}}),
        }
        if model.returnPage then
            local backLabel=model.returnPage=="options" and l10n.tr("music.options") or l10n.tr("workshop.aurora_player.name")
            table.insert(toolbar,1,panel.iconButton("playlist.back",0xF060,backLabel,row,"local.back"))
        end
        children[#children+1]=view.row({key="playlist.toolbar",width="fill",height=row*1.12,
            padding={horizontal=row*0.3},gap=row*0.2,alignItems="center",children=toolbar})
        do
            local searchChildren={view.searchBox({key="playlist.search",width="fill",height=row,value=model.searchText or "",
                placeholder=l10n.tr("music.search"),maxBytes=256,fontSize=row*0.43,padding={horizontal=row*0.4},
                style={foreground=c.primary,background=c.surface,borderWidth=0,cornerRadius=row*0.3},
                events={change={id="local.search"}},accessibility={label=l10n.tr("music.search")}})}
            if model.searchText and model.searchText~="" then
                searchChildren[#searchChildren+1]=panel.iconButton("playlist.search.clear",0xF00D,
                    l10n.tr("music.clear_search"),row,"local.search.clear")
            end
            children[#children+1]=view.row({key="playlist.search.row",width="fill",height=row,
                padding={horizontal=row*0.3},gap=row*0.2,children=searchChildren})
        end
        local extent=row*1.25
        local viewport=math.max(row,layout.contentHeight()-row*(3.28))
        local listKey=model.listKey or "playlist.list"
        local range=view.virtualRange({key=listKey,itemCount=#indices,itemExtent=extent,viewportExtent=viewport,overscan=1})
        model.listOffset=range.offset;model.itemExtent=extent
        model.listTop=row*(2.98);model.listViewport=viewport
        local items={}
        local indexWidth=row*math.max(0.5,#tostring(math.max(1,#p.tracks))*0.25)
        for visible=math.max(1,range.firstIndex),range.lastIndex do
            local i=indices[visible]
            local track=p.tracks[i]
            local color=i==p.index and accent or primary
            local drag=model.drag
            local dragging=drag and drag.moved and drag.from==i
            local boundary=drag and drag.moved and drag.boundary
            local layers={view.column({key=track.key..".padding",width="fill",height="fill",padding={vertical=row*0.07,horizontal=row*0.3},children={
                view.row({key=track.key..".row",width="fill",height="fill",padding={horizontal=row*0.3},gap=row*0.2,justifyContent="start",
                    alignItems="center",style={background=i==p.index and c.selected or c.surface,cornerRadius=row*0.3,borderWidth=0,opacity=dragging and 0.45 or 1},children={
                        text(track.key..".index",tostring(i),row*0.4,color,{width=indexWidth,minWidth=indexWidth,flexShrink=0,textAlign="start"}),
                        text(track.key..".title",track.name,row*0.43,color,{minWidth=0,textAlign="start"}),
                        view.icon({key=track.key..".grip",glyph=utf8.char(0xF0C9),iconFont="fa",width=row*0.5,height=row*0.6,flexShrink=0,
                            glyphInkCentered=true,
                            fontSize=row*0.35,style={foreground=secondary}}),
                    }})}})
            }
            if boundary==visible or (boundary==0 and visible==1) then
                layers[#layers+1]=view.column({key=track.key..".drop",width="fill",height="fill",
                    padding={horizontal=row*0.3},justifyContent=boundary==0 and "start" or "end",children={
                        view.row({key=track.key..".drop.line",width="fill",height=row*0.12,alignItems="center",children={
                            view.shape({key=track.key..".drop.head",shape="circle",width=row*0.12,height=row*0.12,style={background=accent}}),
                            view.box({key=track.key..".drop.rule",width="fill",height=row*0.075,style={background=accent,cornerRadius=row*0.04}}),
                        }})}})
            end
            items[#items+1]=view.listItem({key=track.key,width="fill",height=extent,style={borderWidth=0},
                capturePointer=true,events={click={id="local.track",value=track.key},contextMenu={id="local.track.menu",value=track.key},
                    pointerDown={id="local.drag.start",value=track.key},pointerMove={id="local.drag.move"},pointerUp={id="local.drag.end"}},
                accessibility={label=track.name},children={
                    view.stack({key=track.key..".layers",width="fill",height="fill",children=layers})}})
        end
        children[#children+1]=view.virtualList({key=listKey,width="fill",height=viewport,itemCount=#indices,itemExtent=extent,
            firstIndex=range.firstIndex,children=items,emptyContent=view.column({key="playlist.empty.inset",width="fill",height="fill",
                padding={horizontal=row*0.3},children={label("playlist.empty",l10n.tr(#p.tracks>0 and searching and "music.no_matches" or "music.empty"))}})})
    end
    local content=view.column({key="playlist.surface",width="fill",height=model.panelKind=="options" and "auto" or "fill",
        padding=model.panelKind=="options" and row*0.2 or {vertical=row*0.2},gap=row*0.28,children=children})
    if model.panelKind=="options" then
        return view.scroll({key="options.scroll",width="fill",height="fill",children={content}})
    end
    return content
end
local function indexOf(p,key)
    for i,track in ipairs(p.tracks) do if track.key==key then return i end end
end
function M.playTrack(model,key,host)
    local index=indexOf(model.player,key)
    if not index or not M.select(model,"local",host) then return false end
    model.player:play(index)
    return true
end
function M.event(_context,model,e)
    local p=model.player
    if model.preview then return false end
    if e.kind=="task.complete" then
        if not p.pending[e.taskId] then return false end
        p:complete(e)
    elseif e.kind=="audio.state" then
        if e.playbackId~=p.playbackId then return false end
        p:audio(e);model.updatedAtMs=time.now()
    elseif e.kind=="audio.command" then
        if e.playbackId~=p.playbackId then return false end
        p:command(e)
    elseif e.kind=="panel" and e.action=="opened" then
        model.panelOpen,model.replacingPanel=true,nil
        return false
    elseif e.kind=="panel" and e.action=="closed" then
        model.drag,model.panelOpen=nil,false
        if not model.replacingPanel then
            model.panelRoot,model.panelKind,model.returnPage=nil,nil,nil
        end
        model.replacingPanel=nil
    elseif e.kind=="action" then
        if type(e.id)~="string" or e.id:sub(1,6)~="local." then return false end
        local id=e.id:sub(7)
        if id=="search" or id=="search.clear" then
            if M.search(model,id=="search.clear" and "" or e.text) then
                view.scrollTo(model.listKey or "playlist.list",0)
                widget.invalidate()
            end
            return true
        end
        if id=="source.system" or id=="source.local" then
            local changed=M.select(model,id=="source.local" and "local" or "system")
            if changed and model.panelRoot=="player" then M.openPage("options")
            else widget.invalidate() end
            return true
        end
        if id=="options" or id=="playlist" or id=="back" then
            local inside=e.surface=="panel" and model.panelRoot~=nil
            local page=id=="back" and (model.returnPage or "player") or id
            M.openPage(page,not inside)
            return true
        end
        if model.source~="local" and (id:sub(1,5)=="mode." or id:sub(1,5)=="rate.") then return true end
        if id=="files" or id=="folder" or id=="import" then
            if not M.allowed() then widget.openSettings();return true end
            M.select(model,"local")
        end
        if id=="import" and e.action=="fileDrop" then p:ingest(e.items)
        elseif id=="files" then p:pick(false)
        elseif id=="folder" then p:pick(true)
        elseif id=="toggle" then p:toggle()
        elseif id=="previous" then p:step(-1)
        elseif id=="next" then p:step(1)
        elseif id=="stop" then p:stop()
        elseif id=="seek" and tonumber(e.controlValue) then
            model.seekPreview=e.controlValue
            if e.source~="pointer" then p:seek(e.controlValue);model.seekPreview=nil end
        elseif id=="seek.commit" and model.seekPreview then p:seek(model.seekPreview);model.seekPreview=nil
        elseif id=="volume" and tonumber(e.controlValue) then
            p.volume=math.max(0,math.min(1,e.controlValue))
            if e.source~="pointer" then p:setVolume(p.volume);storage.set("volume",p.volume) end
        elseif id=="volume.commit" then p:setVolume(p.volume);storage.set("volume",p.volume)
        elseif id=="mode.sequential" then p:setMode(false,"none")
        elseif id=="mode.repeat" then p:setMode(false,"list")
        elseif id=="mode.loop" then p:setMode(false,"track")
        elseif id=="mode.shuffle" then p:setMode(true,"list")
        elseif id=="rate.down" or id=="rate.up" then
            local target=id=="rate.up" and rates[#rates] or rates[1]
            if id=="rate.up" then
                for _,rate in ipairs(rates) do if rate>p.playbackRate+0.001 then target=rate;break end end
            else
                for i=#rates,1,-1 do if rates[i]<p.playbackRate-0.001 then target=rates[i];break end end
            end
            p:setRate(target)
        elseif id and id:sub(1,5)=="rate." then p:setRate(tonumber(id:sub(6)) or 1)
        elseif id=="track" then
            if not model.suppressClick then M.playTrack(model,e.value) end
            model.suppressClick=nil
        elseif id=="track.remove" then local i=indexOf(p,e.value);if i then p:remove(i) end
        elseif id=="track.top" then local i=indexOf(p,e.value);if i then p:move(i,1) end
        elseif id=="track.bottom" then local i=indexOf(p,e.value);if i then p:move(i,#p.tracks) end
        elseif id=="drag.start" and e.button==1 then
            M.beginDrag(model,e.value,e.y)
        elseif id=="drag.move" and model.drag then
            local indices=M.filtered(model)
            local range=view.virtualRange({key=model.listKey or "playlist.list",itemCount=#indices,itemExtent=model.itemExtent,
                viewportExtent=model.listViewport,overscan=1})
            M.updateDrag(model,e.y,range.offset)
        elseif id=="drag.end" and model.drag then
            M.finishDrag(model)
        elseif id=="clear" then p:clear();M.search(model,"");model.drag=nil end
    else return false end
    widget.invalidate()
    return true
end

function M.allowed()
    return widget.hasPermission("audio.playback") and
        widget.hasPermission("filesystem.userSelected.read")
end

function M.isLocal(model)
    return (model and model.source=="local")
end

function M.select(model, source, host)
    source=source=="local" and "local" or "system"
    if model.source==source then return true end
    if source=="local" and model.beforeLocal then pcall(model.beforeLocal) end
    -- Remove our SMTC session before returning to system media control.
    if source=="system" then model.player:stop() end
    model.drag=nil
    model.source=source
    if host then host.persist(source) else storage.set("playbackSource",source) end
    return true
end

function M.session(model)
    local p=model.player
    local track=p.tracks[p.index]
    if not track then return nil end
    return {id="aurora.local:"..track.key, title=p.title or track.name,
        artist=p.artist or l10n.tr("music.unknown_artist"), album=p.album or "",
        sourceName=l10n.tr("workshop.aurora_player.source_local"), playbackStatus=p.status,
        controls={canPlayPause=true,canPrevious=true,canNext=true,canStop=p.playbackId~=nil,
            canSeek=p.playbackId~=nil and p.canSeek,canChangePlaybackRate=true,
            canToggleShuffle=true,canChangeRepeatMode=true},
        timeline={positionMs=p.position,durationMs=p.duration,minimumSeekMs=0,
            maximumSeekMs=p.duration,updatedAtMs=model.updatedAtMs or 0,
            playbackRate=p.playbackRate}, playbackRate=p.playbackRate,shuffle=p.shuffle,repeatMode=p.repeatMode}
end

function M.notice(model)
    local p=model.player
    if not M.allowed() then return l10n.tr("music.permissions") end
    if p.error then return l10n.tr(p.error=="audioDecodeFailed" and "music.codec_error" or "music.error") end
    if p.scanning then return l10n.tr("music.importing") end
    if #p.tracks==0 then return l10n.tr("music.drop") end
end

function M.control(model, name, arguments)
    if model.preview or not M.allowed() then return false end
    local p=model.player
    if name=="media.previous" then p:step(-1)
    elseif name=="media.next" then p:step(1)
    elseif name=="media.stop" then p:stop()
    elseif name=="media.toggle" then p:toggle()
    elseif name=="media.seek" and p.playbackId and p.canSeek then
        return p:start("audio.seek",{playbackId=p.playbackId,positionMs=arguments.positionMs})
    elseif name=="media.setRate" then p:setRate(arguments.rate)
    elseif name=="media.setShuffle" then p:setMode(arguments.shuffle,p.repeatMode)
    elseif name=="media.setRepeat" then p:setMode(p.shuffle,arguments.mode) end
    widget.invalidate()
    return true
end

function M.menu(_context,model,request)
    if request.id~="local.track.menu" then return nil end
    return ui.menu({{id="local.track",label=l10n.tr("music.play"),icon=fluent.play,iconFont="fluent"},
        {id="local.track.remove",label=l10n.tr("music.remove"),icon=fluent.remove,iconFont="fluent"},{type="separator"},
        {id="local.track.top",label=l10n.tr("music.move_top"),icon=fluent.first,iconFont="fluent"},
        {id="local.track.bottom",label=l10n.tr("music.move_bottom"),icon=fluent.last,iconFont="fluent"}})
end

function M.menuItems(model)
    return {{label=l10n.tr("workshop.aurora_player.source"),icon=fluent.source,iconFont="fluent",children={
        {id="local.source.system",label=l10n.tr("workshop.aurora_player.source_system"),checked=model.source=="system"},
        {id="local.source.local",label=l10n.tr("workshop.aurora_player.source_local"),checked=model.source=="local",enabled=true},
    }},{id="local.files",label=l10n.tr("music.files"),icon=fluent.files,iconFont="fluent",enabled=true},
        {id="local.folder",label=l10n.tr("music.folder"),icon=fluent.folder,iconFont="fluent",enabled=true},
        {id="local.playlist",label=l10n.tr("music.playlist"),icon=fluent.playlist,iconFont="fluent",enabled=true},
        {id="system.audio.menu",label=l10n.tr("shared.audio"),icon=fluent.audio,iconFont="fluent",enabled=true},
        {id="local.options",label=l10n.tr("music.options"),icon=fluent.options,iconFont="fluent",enabled=true}}
end

return M
