local ink, cream, coral, mint = 0x4A2C33, 0xFFF5DA, 0xFA6673, 0x64D8BE
local wand={}
local petSurface={surface="floating",floatingId="kitten"}
local wandSurface={surface="floating",floatingId="wand"}
local gripX,gripY,tipX,tipY,beadX,beadY=17,6,149,19,189,17
local loose={{148,19},{169,24,160,8,174,10},{181,11,175,24,191,18}}

local function cord(c,path)
    c.path(path,nil,ink,4.5)
    c.path(path,nil,cream,1.6)
end

local function stick(c, path, handle)
    c.path(path,nil,ink,7)
    c.path(path,nil,0xFFD483,2.6)
    c.path(handle,nil,ink,12)
    c.path(handle,nil,coral,6.5)
end

local function feathers(c)
    c.path({{189,18},{199,2,212,2,232,10},{223,12},{228,14},
        {216,20,199,22,189,18}},mint,ink,2.8)
    c.path({{189,18},{202,13,214,16,225,28},{214,25},{218,29},
        {203,31,192,26,189,18}},coral,ink,2.7)
    c.path({{196,20},{207,21,212,25}},nil,0xFFC1A4,2.4)
    c.dot(beadX,beadY,7.2,ink)
    c.dot(beadX,beadY,4.7,0xFFCE50)
    c.dot(beadX-2,beadY-2,1.8,cream)
end

local function shaft(c,hover)
    stick(c,{{58,10},{149,19}},{{gripX,gripY},{61,10}})
    for _, p in ipairs({{gripX,gripY},{61,10},{149,19}}) do
        local r = p[1] == 149 and 4.2 or 6
        c.dot(p[1],p[2],r,ink)
        c.dot(p[1],p[2],r - 2.6,coral)
    end
    for x = 25, 50, 8 do
        local y = 6 + (x - 17) * 0.09
        c.path({{x+2,y-3},{x,y+3}},nil,hover and cream or 0xFFAA95,2.5)
    end
end

function wand.floor(c,hover)
    c.path({{17,10},{60,14}},nil,0x241523,14,0.23)
    c.path({{54,14},{150,23}},nil,0x241523,7,0.2)
    c.oval(206,22,26,6,0x241523,nil,nil,0.21)
    cord(c,loose)
    feathers(c)
    shaft(c,hover)
end

-- Transform each rigid part around its own pivot. The drawing stays the
-- same as the floor artwork as the wrist, cord and bead move apart.
local function brush(c,px,py,angle)
    local co,si=math.cos(angle),math.sin(angle)
    local function point(x,y)
        x,y=x-px,y-py
        return x*co-y*si,x*si+y*co
    end
    local b={}
    function b.dot(x,y,r,color)
        local u,v=point(x,y)
        c.dot(u,v,r,color)
    end
    function b.path(points,fill,stroke,width)
        local path={}
        for i,p in ipairs(points) do
            local row={}
            for j=1,#p,2 do row[j],row[j+1]=point(p[j],p[j+1]) end
            path[i]=row
        end
        c.path(path,fill,stroke,width)
    end
    return b
end

local atan,sin,cos,sqrt=math.atan,math.sin,math.cos,math.sqrt
local min,max,abs=math.min,math.max,math.abs
local bearing=atan(tipY-gripY,tipX-gripX)
local radius=sqrt((tipX-gripX)^2+(tipY-gripY)^2)
local extent=240
local link=11.5
-- Reserve the cord plus the entire feather sweep, not just the rod end.
local clearance=4*link+46

local function fit(w,angle)
    local left=(clearance-w.x/w.scale)/radius
    local right=((w.width-w.x)/w.scale-clearance)/radius
    local top=(clearance-w.y/w.scale)/radius
    local bottom=((w.height-w.y)/w.scale-clearance)/radius
    local ax,ay=cos(angle+bearing),sin(angle+bearing)
    if ax>=left and ax<=right and ay>=top and ay<=bottom then return angle end
    local best=-2
    local function candidate(x,y)
        local score=ax*x+ay*y
        if x>=left and x<=right and y>=top and y<=bottom and score>best then
            best=score
            angle=atan(y,x)-bearing
        end
    end
    for _,x in ipairs({left,right}) do
        if abs(x)<=1 then
            local y=sqrt(1-x*x)
            candidate(x,y)
            candidate(x,-y)
        end
    end
    for _,y in ipairs({top,bottom}) do
        if abs(y)<=1 then
            local x=sqrt(1-y*y)
            candidate(x,y)
            candidate(-x,y)
        end
    end
    return angle
end

local function joint(x,y,length,weight)
    return {x=x,y=y,vx=0,vy=0,length=length,weight=weight}
end

function wand.pickup(scale)
    local half=min(1024,max(16,math.ceil(extent*scale)))
    -- Tip-relative positions, world velocities. The bead carries more
    -- mass than the cord. The final link is the feather's centre of mass.
    local rope={[0]=joint(0,0,0,0),joint(11,0,link,4),joint(22,-9,link,4),
        joint(31,-3,link,4),joint(40,-2,link,1),joint(62,-2,22,3)}
    return {width=2*half,height=2*half,baseScale=scale,scale=min(scale,half/extent),
        x=half,y=half,angle=0,goal=0,dx=0,dy=0,rope=rope,flat=true,
        ax=tipX-gripX,ay=tipY-gripY}
end

local function rest(w)
    w.flat=false
    for i,p in ipairs(w.rope) do
        p.x,p.y,p.vx,p.vy=0,w.rope[i-1].y+p.length,0,0
    end
end

-- Project the predicted positions onto the segment lengths, distributing
-- the correction by inverse mass. A small fixed chain needs no allocations.
local function step(rope,dt,dx,dy)
    local drag=math.exp(-4.8*dt)
    for _,p in ipairs(rope) do
        p.oldX,p.oldY=p.x-dx,p.y-dy
        p.x=p.oldX+p.vx*drag*dt
        p.y=p.oldY+(p.vy*drag+2300*dt)*dt
    end
    for pass=1,8 do
        for i,p in ipairs(rope) do
            local a=rope[i-1]
            local x,y=p.x-a.x,p.y-a.y
            local len=sqrt(x*x+y*y)
            if len<.0001 then x,y,len=0,1,1 end
            local err=1-p.length/len
            local move=pass==8 and 0 or a.weight/(a.weight+p.weight)
            a.x,a.y=a.x+x*err*move,a.y+y*err*move
            p.x,p.y=a.x+x*(1-err),a.y+y*(1-err)
        end
    end
    local moving=false
    for _,p in ipairs(rope) do
        local vx,vy=(p.x-p.oldX)/dt,(p.y-p.oldY)/dt
        local limit=max(1,sqrt(vx*vx+vy*vy)/850)
        p.vx,p.vy=vx/limit,vy/limit
        moving=moving or abs(p.x)>.25 or abs(vx)+abs(vy)>2
    end
    return moving
end

local function target(model,w)
    local bead=w.rope[4]
    w.endX=w.x+(w.ax+bead.x)*w.scale
    w.endY=w.y+(w.ay+bead.y)*w.scale
    local x,y=math.floor(w.endX+.5),math.floor(w.endY+.5)
    if model.away and (x~=w.sentX or y~=w.sentY) then
        if widget.updateFloating("wand",{followPoint={x=x,y=y}}) then
            w.sentX,w.sentY=x,y
        end
    end
    if w.cover then widget.invalidate(petSurface) end
end

function wand.settle(model)
    local w=model.wand
    w.last,w.dx,w.dy=nil,0,0
    w.angle=fit(w,w.goal)
    w.ax,w.ay=radius*cos(w.angle+bearing),radius*sin(w.angle+bearing)
    rest(w)
    target(model,w)
end

local function wake(model,w)
    if not model.reduced and animation.requestFrame("wand.swing") then
        w.last=w.last or time.monotonic()
    else
        wand.settle(model)
    end
end

function wand.track(model,e,dpi)
    local w=model.wand
    w.dpi=dpi
    w.width,w.height=e.width,e.height
    w.scale=min(w.baseScale,min(w.width,w.height)/(2*extent))
    w.x,w.y=e.dragX or w.x,e.dragY or w.y
    -- The pointer is usually stationary in window coordinates. Its screen
    -- travel already includes any change in dragX/dragY at the work-area edge.
    w.dx=w.dx+(e.travelX or 0)/w.scale
    w.dy=w.dy+(e.travelY or 0)/w.scale
    -- An edge crossing can move the grip before the next animation tick.
    -- Keep the very first published target inside the new window too.
    local angle=fit(w,w.angle)
    if angle~=w.angle then
        local ax,ay=radius*cos(angle+bearing),radius*sin(angle+bearing)
        if w.flat then
            local co,si=cos(angle-w.angle),sin(angle-w.angle)
            for _,p in ipairs(w.rope) do
                p.x,p.y=co*p.x-si*p.y,si*p.x+co*p.y
            end
        else
            w.dx,w.dy=w.dx+ax-w.ax,w.dy+ay-w.ay
        end
        w.angle,w.ax,w.ay=angle,ax,ay
    end
    wake(model,w)
    target(model,w)
end

function wand.turn(model,delta)
    local w=model.wand
    -- One 120-unit detent turns 15 degrees. Preserve fractional wheel input.
    w.goal=(w.goal-delta/120*math.rad(15))%(2*math.pi)
    wake(model,w)
end

function wand.advance(model)
    local w=model.wand
    if not w or not w.last then return end
    local now=time.monotonic()
    local elapsed=min(.067,max(.001,(now-w.last)/1000))
    w.last=nil
    local goal=fit(w,w.goal)
    local diff=atan(sin(goal-w.angle),cos(goal-w.angle))
    local nextAngle=abs(diff)>.001 and fit(w,w.angle+diff*(1-math.exp(-26*elapsed))) or goal
    -- A screen edge can block the shorter arc. Stop requesting frames at
    -- that limit and retry the stored wheel angle on the next pointer move.
    local turning=abs(diff)>.001 and abs(nextAngle-w.angle)>.00001
    w.angle=nextAngle
    local ax,ay=radius*cos(w.angle+bearing),radius*sin(w.angle+bearing)
    local count=math.ceil(elapsed*120)
    -- A coalesced mouse event can cover several rod lengths. Feed the
    -- chain a bounded tip velocity so a fast flick cannot wind it around
    -- the shaft. This never filters the grip itself.
    local dx,dy=w.dx+ax-w.ax,w.dy+ay-w.ay
    local gain=.72/(count*sqrt(1+(dx*dx+dy*dy)/(320*elapsed)^2))
    dx,dy=dx*gain,dy*gain
    w.ax,w.ay,w.dx,w.dy,w.flat=ax,ay,0,0,false
    local moving
    for i=1,count do moving=step(w.rope,elapsed/count,dx,dy) end
    if moving or turning then wake(model,w) else rest(w) end
    target(model,w)
end

-- A drag window normally sits above its follower. When the toy is farther
-- away, composite the overlapping artwork in the pet window under its fur.
-- The follower reports the actual bead offset in its own monitor's DIPs.
function wand.depth(w,e,dpi)
    if not w then return end
    local old=w.cover
    w.cover=nil
    if e and w.sentX and w.dpi and e.offsetY<(old and 3 or -5) then
        local ratio=dpi/w.dpi
        local width,height=e.width*ratio,e.height*ratio
        local x=w.sentX-e.offsetX*ratio-width/2
        local y=w.sentY-e.offsetY*ratio-height/2
        if x<w.width and x+width>0 and y<w.height and y+height>0 then
            w.cover={x=x,y=y,width=width,height=height}
        end
    end
    if old or w.cover then widget.invalidate(wandSurface) end
end

local function paint(c,w)
    local handle=c.at(w.x,w.y,w.scale)
    local rod=brush(handle,gripX,gripY,w.angle)
    if w.flat then
        cord(rod,loose)
        feathers(rod)
    else
        local p=w.rope
        local tip=handle.at(w.ax,w.ay)
        local line={{0,0}}
        for i=1,3 do
            local a,b=p[i],p[i+1]
            line[i+1]={a.x,a.y,(a.x+b.x)/2,(a.y+b.y)/2}
        end
        local bead,tail=p[4],p[5]
        line[5]={bead.x,bead.y}
        cord(tip,line)
        local angle=atan(tail.y-bead.y,tail.x-bead.x)
        feathers(brush(tip.at(bead.x,bead.y),beadX,beadY,angle))
    end
    shaft(rod,true)
end

wand.behind=paint

local wheel={wheel={id="wand.turn"}}
function wand.draw(c,w)
    local b=w.cover
    if b then
        local top,bottom=max(0,b.y),min(w.height,b.y+b.height)
        local left,right=max(0,b.x),min(w.width,b.x+b.width)
        -- Most of the transparent drag surface is empty. Reject strips
        -- outside the rod, cord and feathers before building any paths.
        local tx,ty=w.x+w.ax*w.scale,w.y+w.ay*w.scale
        local pad,reach=8*w.scale,clearance*w.scale
        local x0,y0=min(w.x-pad,tx-reach),min(w.y-pad,ty-reach)
        local x1,y1=max(w.x+pad,tx+reach),max(w.y+pad,ty+reach)
        local function strip(x,y,width,height)
            if width<=0 or height<=0 or x>=x1 or y>=y1 or x+width<=x0 or y+height<=y0 then return end
            draw.pushClip(c.x+x*c.scale,c.y+y*c.scale,width*c.scale,height*c.scale)
            paint(c,w)
            draw.popClip()
        end
        strip(0,0,w.width,top)
        strip(0,bottom,w.width,w.height-bottom)
        strip(0,top,left,bottom-top)
        strip(right,top,w.width-right,bottom-top)
    else
        paint(c,w)
    end
    -- Only the grip takes wheel input. The rest of the drag surface stays
    -- transparent to hit testing, including the sweeping feathers.
    interaction.region({key="wand.grip",cursor="hand",events=wheel,
        shape={type="circle",x=c.x+w.x*c.scale,y=c.y+w.y*c.scale,radius=24*c.scale}})
end

return wand
