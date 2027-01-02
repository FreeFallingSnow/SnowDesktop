local logic=module.require("modules/countdown.lua")
local navigation=module.require("modules/navigation.lua")
local function copyText()
    return {
        name=l10n.tr("countdown.name"),empty=l10n.tr("countdown.empty"),deleted=l10n.tr("countdown.deleted"),
        permission=l10n.tr("countdown.permission"),unavailable=l10n.tr("countdown.unavailable"),
        choose=l10n.tr("countdown.choose"),create=l10n.tr("countdown.create"),unlink=l10n.tr("countdown.unlink"),
        manage=l10n.tr("countdown.manage"),title=l10n.tr("countdown.title"),date=l10n.tr("countdown.date"),
        pick=l10n.tr("countdown.pick"),filter=l10n.tr("countdown.filter"),previous=l10n.tr("countdown.previous"),
        next=l10n.tr("countdown.next"),no_events=l10n.tr("countdown.no_events"),
        write_permission=l10n.tr("countdown.write_permission"),save_failed=l10n.tr("countdown.save_failed"),
        invalid_title=l10n.tr("countdown.invalid_title"),invalid_date=l10n.tr("countdown.invalid_date"),
        saving=l10n.tr("countdown.saving"),today=l10n.tr("countdown.today"),remaining=l10n.tr("countdown.remaining"),
        elapsed=l10n.tr("countdown.elapsed"),days=l10n.tr("countdown.days"),back=l10n.tr("countdown.back"),
        page_previous=l10n.tr("countdown.page_previous"),page_next=l10n.tr("countdown.page_next"),
    }
end
local function today()
    local p=time.parts(time.now(),"local")
    return string.format("%04d-%02d-%02d",p.year,p.month,p.day)
end
local function text(key,s,r,secondary)
    return view.text({key=key,text=s,width="fill",height=r,fontSize=r*0.46,
        verticalAlign="center",overflowText="ellipsis",style={foreground=secondary and "textSecondary" or "textPrimary"}})
end
local function button(key,s,r,enabled)
    return view.button({key=key,label=s,height=r,width="fill",fontSize=r*0.46,textAlign="center",
        padding={horizontal=r*0.3},
        style={foreground="textPrimary",cornerRadius=r*0.12},
        action={id=key},enabled=enabled~=false,accessibility={label=s}})
end
local function browse(m,date,keepPage)
    local first,last=logic.monthRange(date)
    if not keepPage or first~=m.first then m.page=1;m.offset=0 end
    m.listRevision=(m.listRevision or 0)+1
    if m.browse then m.browse:unsubscribe() end
    m.first,m.last=first,last
    local options={fromDate=m.first,toDate=m.last,whenHidden="pause",maxAgeMs=86400000}
    options.query=m.filter;options.offset=m.offset or 0;options.limit=40
    m.browse=data.subscribe("calendar.events",options)
end
local function leavePage(m)
    m.picker=nil
    if m.browse then m.browse:unsubscribe();m.browse=nil end
end
local function managePanelOptions()
    return {title=copyText().manage,width=520,height=640}
end
local function preparePicker(m,target)
    m.pickerTarget=target
    m.picker=ui.datePicker({key="countdown.date",value=target=="month" and m.first or m.date,todayDate=today(),allowClear=false})
end
local function setup()
    local m={mode="manage",title="",date=today(),filter="",today=today(),alive=true}
    m.navigation=navigation.new({
        changePage=function(page)
            leavePage(m);m.mode=page;m.error=nil
            if page=="choose" and m.navigation.isOpen then browse(m,m.first or today()) end
        end,
        openPanel=function()
            if not widget.openSurface("panel",m.mode,true) then m.navigation:closed()
            elseif m.mode=="choose" then browse(m,m.first or today()) end
        end,
        leavePage=function() leavePage(m) end})
    m.link=logic.new({getId=function() return storage.get("eventId") end,
        setId=function(id) if id=="" then storage.remove("eventId") else storage.set("eventId",id) end end,
        canRead=function() return widget.hasPermission("calendar.read") end,
        canWrite=function() return widget.hasPermission("calendar.write") end,
        subscribe=function(options) return data.subscribe("calendar.events",options) end,
        start=function(args) return task.start("calendar.create",args) end,cancel=function(id) task.cancel(id) end})
    schedule.every("countdown.day",30000,{whenHidden="pause"})
    return m
end
local function measure(value,size,bold)
    local bounds=draw.measureText(value,{fontSize=size,weight=bold and 700 or nil,singleLine=true})
    return math.max(bounds.width,bounds.ink and bounds.ink.width or 0),bounds
end
local function fitNumber(value,size,limit)
    local width,bounds=measure(value,size,true)
    if width>limit and width>0 then
        size=math.max(1,size*limit/width)
        width,bounds=measure(value,size,true)
    end
    return size,math.ceil(width),bounds
end
local function desktop(context,m)
    local c=copyText();local w,h=layout.contentWidth(),layout.contentHeight()
    local unit=math.min(w,h);local pad=unit*0.07
    local status,item=m.link:current();local children={}
    if status=="ready" then
        local delta=logic.difference(item.date,m.today)
        if not delta then status="unavailable" else
            local title=text("event.title",item.title,unit*0.14,false)
            title.fontSize=unit*0.09;title.textAlign="center"
            local value=delta==0 and c.today or tostring(math.abs(delta))
            local number=text("event.days",value,unit*0.38,false)
            number.bold=true;number.textAlign="center";number.overflowText="clip"
            number.textInkAligned=true
            local date=text("event.date",item.date,unit*0.14,false);date.fontSize=title.fontSize;date.textAlign="center"
            local contentWidth=math.max(1,w-pad*2)
            local countRow=number
            if delta==0 then
                number.fontSize=fitNumber(value,math.max(1,unit*0.16),contentWidth)
            else
                local state=delta>0 and c.remaining or c.elapsed
                local function sideSize(size)
                    local left=measure(state,size)
                    local right=measure(c.days,size)
                    return math.max(left,right)
                end
                local labelSize=math.max(1,unit*0.08)
                local sideWidth=sideSize(labelSize)
                if sideWidth>contentWidth*0.30 then
                    labelSize=math.max(1,labelSize*contentWidth*0.30/sideWidth)
                    sideWidth=sideSize(labelSize)
                end
                sideWidth=math.ceil(sideWidth)
                local prefix=text("event.status",state,unit*0.20,false)
                local suffix=text("event.unit",c.days,unit*0.20,false)
                prefix.fontSize=labelSize;prefix.width=sideWidth;prefix.flexShrink=0;prefix.textAlign="end"
                suffix.fontSize=labelSize;suffix.width=sideWidth;suffix.flexShrink=0
                prefix.textInkAligned=true;suffix.textInkAligned=true
                local gap=unit*0.025
                local bounds
                number.fontSize,number.width,bounds=fitNumber(value,math.max(1,unit*0.34),
                    math.max(1,math.floor(contentWidth-sideWidth*2-gap*2)))
                number.flexShrink=0
                number.height=math.max(number.height,math.ceil(bounds.height))
                -- Center both labels 20% above the bottom of the visible digits.
                local labelOffset=(bounds.ink and bounds.ink.height or bounds.height)*0.30
                prefix.margin={top=labelOffset*2}
                suffix.margin={top=labelOffset*2}
                countRow=view.row({key="event.count",height=number.height,gap=gap,
                    justifyContent="center",alignItems="center",children={prefix,number,suffix}})
            end
            local sideHeight=math.max(0,(h-pad*2-number.height)/2)
            children={view.column({key="event.heading",height=sideHeight,justifyContent="center",children={title}}),
                countRow,view.column({key="event.footer",height=sideHeight,justifyContent="center",children={date}})}
        end
    end
    if status~="ready" then
        local hint=text("status",c[status],unit*0.30,true)
        hint.textWrap="wrap";hint.maxLines=3;hint.textAlign="center";hint.fontSize=unit*0.085
        children={hint,button("choose",c.choose,unit*0.18,widget.hasPermission("calendar.read")),
            button("create",c.create,unit*0.18,widget.hasPermission("calendar.write"))}
    end
    return view.column({key="countdown.card",width="fill",height="fill",padding=pad,gap=status=="ready" and 0 or unit*0.015,
        justifyContent="center",children=children,events=status=="ready" and {click={id="manage"}} or nil,
        accessibility={role="group",label=c.manage}})
end
local function panel(context,m)
    local c=copyText();local r=ui.metrics().layoutRowHeight;local children={}
    if m.picker then children={m.picker:view({rowHeight=r})}
    elseif m.mode=="create" then
        local valid=m.title:match("%S")~=nil and #m.title<=512;local dateValid=logic.parts(m.date)~=nil
        children={text("label.title",c.title,r),view.textInput({key="input.title",value=m.title,
            height=r,fontSize=r*0.46,style={foreground="textPrimary"},maxBytes=512,action={id="title"},validationState=valid and "none" or "error",
            validationMessage=valid and "" or c.invalid_title,enabled=not m.link.pending,accessibility={label=c.title}})}
        if not valid then children[#children+1]=text("error.title",c.invalid_title,r,true) end
        children[#children+1]=text("label.date",c.date,r)
        children[#children+1]=view.textInput({key="input.date",value=m.date,height=r,fontSize=r*0.46,style={foreground="textPrimary"},maxBytes=10,
            action={id="date"},validationState=dateValid and "none" or "error",validationMessage=dateValid and "" or c.invalid_date,
            enabled=not m.link.pending,accessibility={label=c.date}})
        if not dateValid then children[#children+1]=text("error.date",c.invalid_date,r,true) end
        children[#children+1]=button("pick.create",c.pick,r,not m.link.pending)
        if not widget.hasPermission("calendar.write") then children[#children+1]=text("write.error",c.write_permission,r,true) end
        if m.error then children[#children+1]=text("save.error",c[m.error] or c.save_failed,r,true) end
        children[#children+1]=button("save",m.link.pending and c.saving or c.create,r,
            valid and dateValid and not m.link.pending and widget.hasPermission("calendar.write"))
    elseif m.mode=="choose" then
        children={view.row({key="month.nav",height=r,gap=r*0.25,children={button("previous",c.previous,r),
            button("pick.month",(m.first or today()):sub(1,7),r),button("next",c.next,r)}}),
            view.searchBox({key="filter",value=m.filter,height=r,fontSize=r*0.46,style={foreground="textPrimary"},maxBytes=512,
                placeholder=c.filter,action={id="filter"},accessibility={label=c.filter}})}
        local s=m.browse and m.browse:value()
        if not widget.hasPermission("calendar.read") then children[#children+1]=text("permission",c.permission,r,true)
        elseif not s or not s.available or not s.value then children[#children+1]=text("unavailable",c.unavailable,r,true)
        else
            local matches=s.value.events or {}
            local pages=math.max(1,math.ceil((s.value.total or #matches)/40))
            m.page=math.floor((m.offset or 0)/40)+1
            for _,item in ipairs(matches) do
                children[#children+1]=button("bind:"..item.id,item.date.."  "..item.title,r)
            end
            if #matches==0 then children[#children+1]=text("no.events",c.no_events,r,true) end
            if pages>1 then children[#children+1]=view.row({key="pages",height=r,gap=r*0.25,children={
                button("page.previous",c.page_previous,r,m.page>1),
                text("page.number",tostring(m.page).." / "..tostring(pages),r,true),
                button("page.next",c.page_next,r,m.page<pages)}}) end
        end
    else
        local status,item=m.link:current()
        local summary=text("linked.title",item and item.title or c[status],r)
        summary.textWrap="wrap";summary.maxLines=2;summary.height=r*1.5
        children={summary}
        if item then children[#children+1]=text("linked.date",item.date,r,true) end
        children[#children+1]=button("choose",c.choose,r,widget.hasPermission("calendar.read"))
        children[#children+1]=button("create",c.create,r,widget.hasPermission("calendar.write"))
        if m.link.id~="" then children[#children+1]=button("unlink",c.unlink,r) end
        if not widget.hasPermission("calendar.write") then children[#children+1]=text("write.error",c.write_permission,r,true) end
    end
    local page=m.picker and "picker" or m.mode
    local frame={}
    if page~="manage" then
        local back=button("panel.back",c.back,r,not m.link.pending);back.width=r*2
        local heading=text("panel.heading",page=="picker" and c.pick or c[page],r)
        heading.textWrap="wrap"
        frame[#frame+1]=view.row({key="panel.navigation",width="fill",height=r,flexShrink=0,gap=r*0.3,
            children={back,heading}})
    end
    if page=="choose" then
        for _=1,2 do
            local control=table.remove(children,1);control.flexShrink=0;frame[#frame+1]=control
        end
    end
    for i,control in ipairs(frame) do
        frame[i]=view.column({key=control.key..".inset",width="fill",height="auto",flexShrink=0,
            padding={horizontal=r*0.2},children={control}})
    end
    -- Each page owns its offset; only replacing search results resets the list.
    local scrollKey="countdown.scroll."..page
    if page=="choose" then scrollKey=scrollKey..":"..tostring(m.listRevision or 0) end
    frame[#frame+1]=view.scroll({key=scrollKey,width="fill",height="fill",children={
        view.column({key="countdown.body."..page,width="fill",height="auto",padding={horizontal=r*0.2,vertical=r*0.1},gap=r*0.3,children=children})}})
    return view.column({key="countdown.panel",width="fill",height="fill",padding={vertical=r*0.2},gap=r*0.3,children=frame})
end
local function event(context,m,e)
    if not m.alive then return end
    if m.picker then
        local result=m.picker:handle(e)
        if result then
            if result.changed then
                if m.pickerTarget=="month" then browse(m,result.value) else m.date=result.value end
                m.picker=nil
            end
            widget.invalidate();return
        end
    end
    if e.kind=="task.complete" then
        local ok,err=m.link:complete(e)
        if ok then
            if m.navigation.isOpen then m.navigation:show("manage") else m.mode="manage" end
            m.title="";m.error=nil
        elseif err then m.error=err end
    elseif e.kind=="schedule" or e.kind=="environment" or e.kind=="visibility" then
        m.today=today()
        if e.kind=="visibility" and e.visible then m.link:refresh() end
    elseif e.kind=="panel" and e.action=="closed" then
        m.navigation:closed()
    elseif e.kind=="data.change" and m.browse then
        local s=m.browse:value()
        if s and s.available and s.value and (m.offset or 0)>0 and m.offset>=s.value.total then
            m.offset=math.max(0,math.floor((s.value.total-1)/40)*40);browse(m,m.first,true)
        end
    elseif e.kind=="action" then
        local id=e.id
        if m.link.pending then return end
        if id=="manage" or id=="choose" or id=="create" then m.navigation:show(id)
        elseif id=="panel.back" then
            if m.picker then m.picker=nil else m.navigation:show("manage") end
        elseif id=="unlink" then m.link:bind("")
        elseif id=="title" then m.title=e.text or m.title
        elseif id=="date" then m.date=e.text or m.date
        elseif id=="filter" then
            m.filter=e.text or m.filter;m.page=1;m.listRevision=(m.listRevision or 0)+1
            browse(m,m.first)
        elseif id=="page.previous" then
            m.offset=math.max(0,(m.offset or 0)-40);browse(m,m.first,true)
        elseif id=="page.next" then
            do
                local s=m.browse and m.browse:value()
                if s and s.available and s.value and s.value.hasMore then
                    m.offset=s.value.nextOffset;browse(m,m.first,true)
                end
            end
        elseif id=="pick.create" or id=="pick.month" then
            preparePicker(m,id=="pick.month" and "month" or "create")
        elseif id=="previous" or id=="next" then
            local y,month=logic.parts(m.first);local n=(y-1)*12+month-1+(id=="next" and 1 or -1)
            if n>=0 and n<9999*12 then browse(m,string.format("%04d-%02d-01",math.floor(n/12)+1,n%12+1)) end
        elseif id=="save" then local ok,err=m.link:create(m.title,m.date);m.error=not ok and err or nil
        elseif type(id)=="string" and id:sub(1,5)=="bind:" and widget.hasPermission("calendar.read") then
            local target=id:sub(6);local s=m.browse and m.browse:value()
            if s and s.available and s.value then
                for _,item in ipairs(s.value.events or {}) do
                    if item.id==target then m.link:bind(target);m.navigation:show("manage");break end
                end
            end
        end
    end
    widget.invalidate()
end
local function dispose(context,m)
    m.alive=false;m.navigation:dispose();m.link:dispose();schedule.cancel("countdown.day")
end
return widget.define({name=l10n.tr("countdown.name"),useCustomStyle=true,followPersonalizationDefault=true,
    bg=0x18202A,border=0xFFFFFF,alpha=0.42,borderAlpha=0.18,gradientEndA=0.28,
    setup=setup,view=desktop,panel=panel,event=event,dispose=dispose,
    surfaceOptions=function(_,m,surface,variant,live)
        if surface~="panel" then return nil end
        local page=variant or "manage"
        if page~="manage" and page~="create" and page~="date" and not (page=="choose" and live) then return nil end
        m.mode=page=="date" and "create" or page
        if variant=="date" then
            preparePicker(m,"create")
            if not m.picker then return nil end
        end
        return managePanelOptions()
    end})
