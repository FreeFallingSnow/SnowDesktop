local json=module.require("modules/json.lua")
local lyrics=module.require("modules/lyrics.lua")
local M={}

local function songKey(song)
    local title=lyrics.normal(lyrics.title(song.title))
    local artist=lyrics.normal(song.artist)
    local album=lyrics.normal(song.album)
    if title=="" or (artist=="" and album=="") then return nil end
    local key=json.encode({title,artist,album,math.floor(song.duration+0.5)})
    if #key<=512 then return key end
end

local function encodeSnapshot(client,candidate)
    -- Bound the Lua work for both producer and subscriber. Larger transcripts
    -- can still use each instance's existing provider pipeline.
    local items=#client.lines
    for _,line in ipairs(client.lines) do
        items=items+#line.words
        if items>3000 then return nil end
    end
    local ok,payload=pcall(json.encode,{
        lines=client.lines,offset=client.offset or 0,candidate=candidate,
        state=client.state,failures=client.failures,
        nextTry=client.nextTry~=math.huge and client.nextTry or 0,
    })
    if ok and #payload<=1048576 then return payload end
end

function M.new(api,client,permission,monotonic,visible,recentCache)
    local self={visible=visible,revision=0}
    local function publish(payload,complete,retain)
        if recentCache then return api.publish(self.id,self.run,payload,complete,retain==true) end
        return api.publish(self.id,self.run,payload,complete)
    end

    function self:stopRun()
        if self.run then client:stopLookup() end
        self.run=nil;self.started=false;self.publishedLines=nil
    end

    function self:leave()
        self:stopRun()
        if self.id then api.unsubscribe(self.id) end
        self.id=nil;self.revision=0;self.candidate=nil;self.localOnly=false
    end

    function self:useLocal(keepLookup)
        if keepLookup then self.run=nil end
        self:leave();self.localOnly=true
    end

    function self:deny()
        self:leave()
        if client.state~="network_permission" then
            client:clear();client.state="network_permission"
        end
    end

    function self:read()
        local payload,revision,running,retained=api.value(self.id)
        if type(revision)~="number" then return false,revision end
        if not self.run and payload and revision~=self.revision then
            local ok,snapshot=pcall(json.decode,payload)
            if not ok or type(snapshot)~="table" or type(snapshot.lines)~="table" then return false end
            if snapshot.candidate and snapshot.candidate~=self.candidate then
                client:accept(snapshot,false)
                self.candidate=snapshot.candidate
            end
            client.state=snapshot.state
            client.failures=snapshot.failures
            client.nextTry=snapshot.state=="instrumental" and math.huge or snapshot.nextTry
        end
        self.revision=revision
        if running and client.state=="idle" then client.state="loading" end
        return true,running,retained
    end

    function self:request(force)
        if not self.visible then return true end
        if not permission() then self:deny();return true end
        if self.localOnly then return false end
        if not self.id then
            local key=songKey(client.song)
            local err
            if key and recentCache then self.id,err=api.subscribe("lyrics.lookup",key,10)
            elseif key then self.id,err=api.subscribe("lyrics.lookup",key) end
            if err=="previewUnavailable" then return true end
            if not self.id then self:useLocal();return false end
        end
        local ok,running,retained=self:read()
        if not ok then
            if running=="previewUnavailable" then return true end
            self:useLocal();return false
        end
        if running or (not force and (retained or monotonic()<client.nextTry)) then return true end
        local maxAge=not recentCache and not force and client.state=="ready" and 600000 or 0
        local requested,err=api.request(self.id,maxAge)
        if err=="previewUnavailable" then return true end
        if not requested then self:useLocal();return false end
        if #client.lines==0 then client.state="loading" end
        return true
    end

    function self:progress()
        if not self.run or not self.started or not self.visible then return end
        if not permission() then self:deny();return end
        local complete=not client:busy()
        if client.lines~=self.publishedLines then
            self.serial=self.serial+1
            self.candidate=tostring(self.run)..":"..tostring(self.serial)
        elseif not complete then return end
        local payload=encodeSnapshot(client,self.candidate)
        local ok,err
        if payload then
            local retain=complete and client.state=="ready" and #client.lines>0
            ok,err=publish(payload,complete,retain)
        end
        if ok then
            self.publishedLines=client.lines
            if complete then self.run=nil;self.started=false end
        elseif err=="staleRun" then
            self:stopRun()
        elseif err~="previewUnavailable" then
            -- Release waiters even when a result exceeds the share budget.
            if not publish('{"localOnly":true}',true) then
                publish(nil,true)
            end
            self:useLocal(true)
        end
    end

    function self:refresh()
        if self.id and not permission() then self:deny();return end
        if not self.run or self.started or not self.visible or not client.enabled then return end
        self.started=true;self.publishedLines=client.lines;self.serial=0
        client:begin()
        self:progress()
    end

    function self:setVisible(visibleNow)
        self.visible=visibleNow
        if not visibleNow then self:stopRun() end
    end

    function self:event(event)
        if not self.id or event.subscriptionId~=self.id then return end
        if event.kind=="shared.cancel" then
            if event.runId==self.run then self:stopRun() end
            return
        end
        if not permission() then self:deny();return end
        local ok,readStatus=self:read()
        if not ok then
            if readStatus=="previewUnavailable" then return end
            self:useLocal()
            if self.visible then client:retry(true) end
        elseif event.kind=="shared.run" then
            self.run=event.runId
            self:refresh()
        end
    end
    return self
end

return M
