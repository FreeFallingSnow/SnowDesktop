local ink, cream, coral, mint = 0x4A2C33, 0xFFF5DA, 0xFA6673, 0x64D8BE
local props = {}

function props.fish(c)
    local biscuit = {{-18,0},{-10,-12,2,-12,10,-4},{18,-9},{18,9},{10,4},
        {2,13,-11,12,-18,0}}
    c.path(biscuit,0xFFCB62,ink,2.6)
    c.path({{-14,2},{-7,6,3,6,9,2},{2,11,-9,10,-14,2}},0xDF7935)
    c.path({{2,-5},{6,0,2,5}},nil,0xCF6631,2.5)
    c.dot(-8,-1,2.3,ink)
    c.oval(-2,-5,3,1.4,cream)
end

-- The cap stays seated on the neck. A fast cancel reverses the fade from
-- its current opacity. Only the bed requests frames for this transition.
function props.fade(m)
    if not m.cap then return end
    local cap=m.cap
    local u=m.reduced and 1 or math.min(1,(time.monotonic()-cap.start)/165)
    m.lid=cap.from+(cap.to-cap.from)*u*u*(3-2*u)
    if u>=1 or not animation.requestFrame("lid.fade") then
        m.lid,m.cap=cap.to,nil
    end
end

function props.lid(m,open)
    m.cap={from=m.lid or 1,to=open and 0 or 1,start=time.monotonic()}
    -- A drop is delivered on the temporary floating surface. bed.sync
    -- resumes this fade on the persistent component after the prop closes.
    if open or m.reduced then props.fade(m) end
end

function props.jar(c, alpha)
    c.oval(0,38,29,5,0x271F32,nil,nil,0.22)
    local glass = {{-19,-25},{-20,-14,-28,-20,-28,-5},{-28,25},
        {-28,41,28,41,28,25},{28,-5},{28,-20,20,-14,19,-25}}
    c.path(glass,0xD0F3ED,ink,3.2)
    c.path({{-24,0},{-18,-7,-7,1,-2,-2},{15,-8,24,-2,24,3},{24,24},
        {24,36,-24,36,-24,24}},0xD5783D)
    for _, pos in ipairs({{-13,5},{10,3},{-6,15},{14,19},{-12,25},{7,26}}) do
        props.fish(c.at(pos[1],pos[2],0.53))
    end
    c.oval(0,11,14,13,cream,ink,2)
    c.oval(0,15,6,4.5,0xC25B45)
    c.dot(-7,9,2.3,0xC25B45)
    c.dot(0,6,2.7,0xC25B45)
    c.dot(7,9,2.3,0xC25B45)
    c.path({{-22,9},{-22,-10,-22,-9,-16,-12}},nil,0xFFFFFF,4,0.89)
    c.dot(-22,15,2,cream)
    c.path({{23,6},{23,23}},nil,0xFFFFFF,2.5,0.6)
    if alpha<1 then
        c.oval(0,-23,21,6,cream,ink,2.6)
        c.oval(0,-23,17,3.6,0x875437)
    end
    if alpha<=0 then return end
    local lid = c
    lid.path({{-24,-34},{-24,-18},{0,-13,24,-18},{24,-34}},mint,ink,3,alpha)
    for x = -17, 17, 8 do
        lid.path({{x,-30},{x,-21}},nil,0x32887F,2,alpha)
    end
    lid.oval(0,-34,24,5.2,0xABF6D6,ink,3,alpha)
    lid.oval(-8,-35,8,1.6,cream,nil,nil,alpha)
end

local function stick(c, path, handle)
    c.path(path,nil,ink,7)
    c.path(path,nil,0xFFD483,2.6)
    c.path(handle,nil,ink,12)
    c.path(handle,nil,coral,6.5)
end

-- The grip and bead are the two anchors of the same drawing on both surfaces.
local gripX,gripY,beadX,beadY=17,6,189,17
local bearing=math.atan(beadY-gripY,beadX-gripX)
-- Include the full spread of the feathers even when the handle is
-- pressed into a corner and the shaft is nearly tangent to an edge.
local reach,clearance=216,24
local extent=reach+clearance
local function paint(c, hover)
    local cord = {{148,19},{169,24,160,8,174,10},{181,11,175,24,191,18}}
    c.path(cord,nil,ink,4.5)
    c.path(cord,nil,cream,1.6)
    c.path({{189,18},{199,2,212,2,232,10},{223,12},{228,14},
        {216,20,199,22,189,18}},mint,ink,2.8)
    c.path({{189,18},{202,13,214,16,225,28},{214,25},{218,29},
        {203,31,192,26,189,18}},coral,ink,2.7)
    c.path({{196,20},{207,21,212,25}},nil,0xFFC1A4,2.4)
    c.dot(beadX,beadY,7.2,ink)
    c.dot(beadX,beadY,4.7,0xFFCE50)
    c.dot(beadX-2,beadY-2,1.8,cream)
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

function props.wand(c,hover)
    c.path({{17,10},{60,14}},nil,0x241523,14,0.23)
    c.path({{54,14},{150,23}},nil,0x241523,7,0.2)
    c.oval(206,22,26,6,0x241523,nil,nil,0.21)
    paint(c,hover)
end

-- The pointer owns the end of the grip. Rotate the shaft, cord and feather
-- together. Use this very same transform for the follower's target.
local function point(w,x,y)
    x,y=x-gripX,y-gripY
    return w.x+w.cos*x-w.sin*y,w.y+w.sin*x+w.cos*y
end

local function position(w)
    w.cos,w.sin=w.scale*math.cos(w.angle),w.scale*math.sin(w.angle)
    w.endX,w.endY=point(w,beadX,beadY)
end

function props.pickup(scale)
    -- Room for a full turn about the grip, including the outer feather.
    local radius=math.min(1024,math.max(16,math.ceil(extent*scale)))
    local w={width=2*radius,height=2*radius,baseScale=scale,scale=math.min(scale,radius/extent),
        x=radius,y=radius,angle=0,vx=0,vy=0}
    position(w)
    return w
end

-- At a work-area edge the host moves the pointer off centre. Choose the
-- nearest direction that keeps the feather inside, without shortening the rod.
local function constrain(w)
    local radius=reach*w.scale
    local margin=clearance*w.scale
    local ax,ay=math.cos(w.angle+bearing),math.sin(w.angle+bearing)
    local left,right=(margin-w.x)/radius,(w.width-margin-w.x)/radius
    local top,bottom=(margin-w.y)/radius,(w.height-margin-w.y)/radius
    if ax>=left and ax<=right and ay>=top and ay<=bottom then return end
    local best=-2
    local function candidate(x,y)
        local score=ax*x+ay*y
        if x>=left and x<=right and y>=top and y<=bottom and score>best then
            best=score
            w.angle=math.atan(y,x)-bearing
        end
    end
    for _,x in ipairs({left,right}) do
        if math.abs(x)<=1 then
            local y=math.sqrt(1-x*x)
            candidate(x,y)
            candidate(x,-y)
        end
    end
    for _,y in ipairs({top,bottom}) do
        if math.abs(y)<=1 then
            local x=math.sqrt(1-y*y)
            candidate(x,y)
            candidate(-x,y)
        end
    end
end

function props.track(model,e)
    local w=model.wand
    w.width,w.height=e.width,e.height
    w.scale=math.min(w.baseScale,math.min(w.width,w.height)/(2*extent))
    w.x,w.y=e.dragX or w.x,e.dragY or w.y
    local dx,dy=e.travelX or 0,e.travelY or 0
    local distance=math.sqrt(dx*dx+dy*dy)
    if distance>0 and e.action=="dragMove" then
        w.vx=w.vx*.73+dx
        w.vy=w.vy*.73+dy
        local target=math.atan(-w.vy,-w.vx)-bearing
        local turn=math.atan(math.sin(target-w.angle),math.cos(target-w.angle))
        w.angle=w.angle+turn*math.min(.18,.015*distance)
    end
    constrain(w)
    position(w)
    if model.away then
        widget.updateFloating("wand",{followPoint={
            x=math.floor(w.endX+.5),y=math.floor(w.endY+.5),
        }})
    end
end

function props.lure(c,w)
    local brush={}
    function brush.dot(x,y,r,color)
        local u,v=point(w,x,y)
        c.dot(u,v,r*w.scale,color)
    end
    function brush.path(points,fill,stroke,width)
        local path={}
        for i,p in ipairs(points) do
            local row={}
            for j=1,#p,2 do row[j],row[j+1]=point(w,p[j],p[j+1]) end
            path[i]=row
        end
        c.path(path,fill,stroke,width*w.scale)
    end
    paint(brush,true)
end

return props
