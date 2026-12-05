local online = {}
local json = module.require("modules/json.lua")
local api = "https://www.steamgriddb.com/api/v2"
local keyPageUrl = "https://www.steamgriddb.com/profile/preferences/api"
local feature = "task.game.artwork.steamGridDb"
local canOpenKeyPage = widget.hasFeature("task.shell.openUri")
local canResetScroll = widget.hasFeature("view.scroll.programmatic")
local thumbnailRepair = "online.thumbnailRepair"
local resultsKey = "online.results"
local imagesPerPage = 6

online.supported = widget.hasFeature(feature) and widget.hasFeature("widget.panel")
    and widget.hasFeature("view.surface.panel") and widget.hasFeature("view.inputControls")
    and widget.hasFeature("task.network.secretReference") and widget.hasFeature("settings.secretReference")

local labels = {
    title=l10n.tr("lua_widget.game_cover_carousel.online_search"),
    key=l10n.tr("lua_widget.game_cover_carousel.steamgriddb_key"),
    keyHint=l10n.tr("lua_widget.game_cover_carousel.steamgriddb_key_hint"),
    keyMissing=l10n.tr("lua_widget.game_cover_carousel.steamgriddb_key_missing"),
    getKey=l10n.tr("lua_widget.game_cover_carousel.steamgriddb_open_key_page"),
    keyPagePermission=l10n.tr("lua_widget.game_cover_carousel.steamgriddb_key_page_permission"),
    keyPageError=l10n.tr("lua_widget.game_cover_carousel.steamgriddb_key_page_failed"),
    permission=l10n.tr("lua_widget.game_cover_carousel.online_permission"),
    query=l10n.tr("lua_widget.game_cover_carousel.online_game_name"),
    search=l10n.tr("lua_widget.game_cover_carousel.online_find"),
    loading=l10n.tr("lua_widget.game_cover_carousel.online_loading"),
    emptyGames=l10n.tr("lua_widget.game_cover_carousel.online_no_games"),
    emptyCovers=l10n.tr("lua_widget.game_cover_carousel.online_no_covers"),
    error=l10n.tr("lua_widget.game_cover_carousel.online_failed"),
    saveError=l10n.tr("lua_widget.game_cover_carousel.online_save_failed"),
    savedLandscape=l10n.tr("lua_widget.game_cover_carousel.online_saved_landscape"),
    savedPortrait=l10n.tr("lua_widget.game_cover_carousel.online_saved_portrait"),
    choose=l10n.tr("lua_widget.game_cover_carousel.online_use_cover"),
    settings=l10n.tr("lua_widget.game_cover_carousel.online_settings"),
    back=l10n.tr("lua_widget.game_cover_carousel.online_back"),
    previous=l10n.tr("lua_widget.game_cover_carousel.online_previous"),
    next=l10n.tr("lua_widget.game_cover_carousel.online_next"),
    portrait=l10n.tr("lua_widget.game_cover_carousel.portrait"),
    landscape=l10n.tr("lua_widget.game_cover_carousel.landscape"),
}

online.settings = {key="steamGridDbKey",type="password",label=labels.key,description=labels.keyHint,
    agentDescription="Optional SteamGridDB API key for the right-click online cover picker. The host protects the secret and injects it only into requests to SteamGridDB. The picker sends the visible search query, lists static cover artwork, and stores the selected asset for the current item and the selected cover orientation."}

local function trim(value)
    return value:match("^%s*(.-)%s*$")
end

local function encode(value)
    return (value:gsub("[^A-Za-z0-9%-._~]",function(byte) return ("%%%02X"):format(byte:byte()) end))
end

local function assetPath(url, directory)
    if type(url) ~= "string" then return end
    local hash,ext = url:match("^https://cdn2%.steamgriddb%.com/"..directory.."/([0-9a-f]+)%.([a-z]+)$")
    if hash and #hash == 32 and (ext == "png" or ext == "jpg" or ext == "jpeg" or ext == "webp") then
        return directory.."/"..hash.."."..ext
    end
end

function online.cancel(state)
    if not state then return end
    if state.thumbnailRepairScheduled then
        schedule.cancel(thumbnailRepair)
        state.thumbnailRepairScheduled = nil
    end
    for _,key in ipairs({"request","thumbnail","choice"}) do
        local pending = state[key]
        if pending then task.cancel(pending.id);state[key] = nil end
    end
end

local function request(state, path, kind)
    if not widget.hasPermission("network.internet") then state.notice = labels.permission;return end
    local secret = storage.get(online.settings.key)
    if not secret then state.notice = labels.keyMissing;return end
    local id = task.start("network.request",{url=api..path,maxBytes=128*1024,timeoutMs=12000,
        headers={Authorization={secretRef=secret,prefix="Bearer "}}})
    if id then state.request = {id=id,kind=kind};state.notice = labels.loading
    else state.notice = labels.error end
end

local function search(state)
    online.cancel(state)
    state.game,state.games,state.covers = nil,{},{}
    local query = trim(state.query)
    state.notice = labels.query
    if #query > 0 and #query <= 256 then
        request(state,"/search/autocomplete/"..encode(query),"games")
    end
end

local function grids(state)
    online.cancel(state)
    state.covers,state.matches,state.page,state.hasNext = {},{},0,false
    local dimensions = state.format == "landscape" and "920x430,460x215" or "600x900"
    request(state,"/grids/game/"..state.game.id.."?dimensions="..dimensions..
        "&types=static&nsfw=false&humor=false&epilepsy=false","covers")
end

function online.open(item, format)
    local name = item.title
    if #name > 256 then name = name:sub(1,(utf8.offset(name,0,257) or 257)-1) end
    local state = {item=item.id,title=name,query=name,format=format or "portrait",games={},covers={},page=0}
    widget.openPanel({title=labels.title,width=530,height=580})
    search(state)
    return state
end

local function thumbnailReady(cover)
    return cover.image and resource.status(cover.image).state == "ready"
end

local function nextThumbnail(state)
    if state.thumbnail then return end
    for _,cover in ipairs(state.covers) do
        if cover.image and not thumbnailReady(cover) then
            cover.image,cover.attempted = nil,false
        end
        if cover.thumbnail and not cover.image and not cover.attempted then
            cover.attempted = true
            local id = task.start("game.artwork",{provider="steamgriddb",
                asset=cover.thumbnail,maxDimension=256})
            if id then state.thumbnail = {id=id,cover=cover};return end
        end
    end
end

function online.onSchedule(state, id)
    if not state or id ~= thumbnailRepair then return end
    state.thumbnailRepairScheduled = nil
    nextThumbnail(state)
end

local function readGames(state, data)
    for _,game in ipairs(data) do
        local id = type(game) == "table" and type(game.id) == "number" and math.tointeger(game.id)
        if id and id > 0 and
            type(game.name) == "string" and #game.name > 0 and #game.name <= 256 then
            state.games[#state.games+1] = {id=id,name=game.name}
            if #state.games == 8 then break end
        end
    end
    if #state.games == 0 then state.notice = labels.emptyGames end
end

local function showPage(state, page)
    online.cancel(state)
    local first = page*imagesPerPage+1
    state.covers,state.page,state.hasNext = {},page,#state.matches >= first+imagesPerPage
    for i=first,math.min(#state.matches,first+imagesPerPage-1) do
        local cover = state.matches[i]
        if not thumbnailReady(cover) then
            cover.image,cover.attempted = nil,false
        end
        state.covers[#state.covers+1] = cover
    end
    if #state.covers == 0 then state.notice = labels.emptyCovers end
    if canResetScroll then view.scrollTo(resultsKey,0) end
    nextThumbnail(state)
end

local function readCovers(state, data)
    local seen = {}
    for _,entry in ipairs(data) do
        local path = type(entry) == "table" and assetPath(entry.url,"grid")
        if path and not seen[path] and type(entry.width) == "number" and type(entry.height) == "number" and
            entry.width > 0 and entry.width <= 32768 and entry.height > 0 and entry.height <= 32768 then
            seen[path] = true
            state.matches[#state.matches+1] = {path=path,thumbnail=assetPath(entry.thumb,"thumb"),
                dimensions=("%d × %d"):format(math.floor(entry.width),math.floor(entry.height))}
            if #state.matches == 48 then break end
        end
    end
    showPage(state,0)
end

function online.complete(state, event, save)
    if not state then return end
    local pending = state.request
    if state.keyPageTask and state.keyPageTask == event.taskId then
        state.keyPageTask = nil
        if not event.ok then
            local denied = event.error == "permissionDenied" or event.error == "permissionRevoked"
            state.keyPageNotice = denied and labels.keyPagePermission or labels.keyPageError
        end
    elseif pending and pending.id == event.taskId then
        state.request,state.notice = nil,nil
        if not event.ok then
            if event.status == 401 or event.status == 403 or event.error == "secretUnavailable" then
                state.notice = labels.keyHint
            elseif event.error == "permissionRevoked" then state.notice = labels.permission
            else state.notice = labels.error end
            return
        end
        local ok,result = pcall(json.decode,event.value.body)
        if not ok or type(result) ~= "table" or result.success ~= true or type(result.data) ~= "table" then
            state.notice = labels.error
            return
        end
        if pending.kind == "games" then readGames(state,result.data) else readCovers(state,result.data) end
    elseif state.thumbnail and state.thumbnail.id == event.taskId then
        if event.ok then state.thumbnail.cover.image = event.value.image end
        state.thumbnail = nil
        nextThumbnail(state)
    elseif state.choice and state.choice.id == event.taskId then
        local choice = state.choice
        state.choice = nil
        if event.ok and event.value.image and save(state.item,choice.format,choice.path,event.value) then
            state.notice = choice.format == "landscape" and labels.savedLandscape or labels.savedPortrait
            nextThumbnail(state)
        else
            state.notice = labels.saveError
        end
    end
end

function online.action(state, event)
    if not state then return end
    local id,value = event.id,event.value
    if id == "online.query" and type(event.text) == "string" then
        state.query = event.text
    elseif id == "online.find" then
        if type(event.text) == "string" then state.query = event.text end
        search(state)
    elseif id == "online.game" and state.games[tonumber(value) or 0] then
        state.game = state.games[tonumber(value)]
        grids(state)
    elseif id == "online.back" then
        online.cancel(state)
        state.game,state.notice,state.covers = nil,nil,{}
    elseif id == "online.format" and value ~= state.format and (value == "portrait" or value == "landscape") then
        state.format = value
        if state.game then grids(state) end
    elseif id == "online.page" and state.game and ((value == -1 and state.page > 0) or
        (value == 1 and state.hasNext)) then
        state.notice = nil
        showPage(state,state.page+value)
    elseif id == "online.settings" then
        widget.closePanel()
        widget.openSettings()
    elseif id == "online.getKey" and canOpenKeyPage and not state.keyPageTask then
        if widget.hasPermission("shell.launch") then
            state.keyPageTask = task.start("shell.openUri",{url=keyPageUrl})
            state.keyPageNotice = not state.keyPageTask and labels.keyPageError or nil
        else
            state.keyPageNotice = labels.keyPagePermission
        end
    elseif id == "online.choose" and not state.choice then
        for _,cover in ipairs(state.covers) do
            if cover.path == value then
                local taskId = task.start("game.artwork",{provider="steamgriddb",asset=cover.path,maxDimension=640})
                if taskId then
                    state.choice = {id=taskId,path=cover.path,format=state.format}
                    state.notice = labels.loading
                else
                    state.notice = labels.saveError
                end
                break
            end
        end
    end
end

local function button(key, text, id, value, width, enabled, textAlign)
    return view.button({key=key,label=text,width=width or "auto",height=34,flexShrink=0,
        enabled=enabled,padding={horizontal=10},textAlign=textAlign or "center",
        style={background="surface",foreground="textPrimary",borderColor="border",borderWidth=1,cornerRadius=7},
        hoverStyle={background="surfaceVariant"},events={click={id=id,value=value}}})
end

local function text(key, label, size, color)
    return view.text({key=key,text=label,width="fill",height="auto",fontSize=size,flexShrink=0,
        textWrap="wrap",maxLines=3,style={foreground=color or "textPrimary"}})
end

function online.panel(state)
    if not state then return end
    local children = {text("online.target",state.title,16),
        view.row({key="online.searchRow",width="fill",height=36,gap=8,flexShrink=0,children={
            view.searchBox({key="online.searchInput",value=state.query,placeholder=labels.query,width="fill",height=34,maxBytes=256,
                padding={horizontal=10},accessibility={label=labels.query},
                events={change={id="online.query"},submit={id="online.find"}},
                style={background="surface",foreground="textPrimary",borderColor="border",borderWidth=1,cornerRadius=7}}),
            button("online.searchButton",labels.search,"online.find"),
        }})}
    local filters = {
        button("online.landscapeButton",labels.landscape,"online.format","landscape",nil,state.format ~= "landscape"),
        button("online.portraitButton",labels.portrait,"online.format","portrait",nil,state.format ~= "portrait"),
    }
    if state.game then
        children[#children+1] = text("online.gameName",state.game.name,14,"textSecondary")
        table.insert(filters,1,button("online.backButton",labels.back,"online.back"))
    end
    children[#children+1] = view.row({key="online.filters",width="fill",height=34,gap=8,flexShrink=0,children=filters})
    if state.notice then children[#children+1] = text("online.notice",state.notice,13,"textSecondary") end
    local needsSetup = not widget.hasPermission("network.internet") or not storage.get(online.settings.key)
        or state.notice == labels.keyHint
    local getKey = canOpenKeyPage and button("online.getKeyButton",labels.getKey,"online.getKey",
        nil,nil,not state.keyPageTask)
    if needsSetup then
        local actions = {button("online.settingsButton",labels.settings,"online.settings")}
        if getKey then actions[#actions+1] = getKey end
        children[#children+1] = view.row({key="online.setupActions",width="fill",height=34,gap=8,
            flexShrink=0,children=actions})
    end
    if state.keyPageNotice then
        children[#children+1] = text("online.keyPageNotice",state.keyPageNotice,13,"textSecondary")
    end
    local results,missingImages = {},false
    if state.game then
        for _,cover in ipairs(state.covers) do
            local key = "online.cover."..cover.path
            local ready = thumbnailReady(cover)
            if cover.image and not ready then missingImages = true end
            local art = ready and view.image({key=key..".art",source=cover.image,width="fill",height=138,
                fit="contain",alt=state.game.name}) or
                view.box({key=key..".art",width="fill",height=138,style={background="surfaceVariant",cornerRadius=7}})
            results[#results+1] = view.column({key=key,width="fill",height=198,gap=5,children={art,
                text(key..".size",cover.dimensions,12,"textSecondary"),
                button(key..".use",labels.choose,"online.choose",cover.path,"fill",not state.choice),
            }})
        end
    else
        for i,game in ipairs(state.games) do
            results[#results+1] = button("online.result."..i,game.name,"online.game",i,"fill",nil,"start")
        end
    end
    if missingImages and not state.thumbnail and not state.thumbnailRepairScheduled then
        state.thumbnailRepairScheduled = schedule.after(thumbnailRepair,1)
    end
    local list = state.game and view.grid({key="online.coverGrid",width="fill",height="auto",columns=3,gap=10,children=results})
        or view.column({key="online.games",width="fill",height="auto",gap=6,children=results})
    children[#children+1] = view.scroll({key=resultsKey,width="fill",height="fill",children={list}})
    local footer = {text("online.source","SteamGridDB",12,"textSecondary")}
    if getKey and not needsSetup then footer[#footer+1] = getKey end
    if state.game and (state.page > 0 or state.hasNext) then
        footer[#footer+1] = button("online.previousButton",labels.previous,"online.page",-1,nil,state.page > 0)
        footer[#footer+1] = button("online.nextButton",labels.next,"online.page",1,nil,state.hasNext)
    end
    children[#children+1] = view.row({key="online.footer",width="fill",height=34,alignItems="center",gap=8,children=footer})
    return view.column({key="online.panel",width="fill",height="fill",padding=15,gap=9,children=children})
end

return online
