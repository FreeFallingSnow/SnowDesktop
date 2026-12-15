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

local function feather(c)
    c.path({{0,0},{-17,7,-19,23,-10,40},{-9,30,-3,28},
        {-1,34},{7,17,6,6,0,0}},mint,ink,2.6)
    c.path({{0,0},{16,2,24,21,18,39},{13,30,10,29},{11,34},
        {-1,29,-6,11,0,0}},coral,ink,2.7)
    c.path({{3,6},{12,15,14,26}},nil,0xFFBC9A,3)
    c.dot(0,0,7.8,ink)
    c.dot(0,0,5.4,0xFFCE50)
    c.dot(-2,-2,2,cream)
end

local function stick(c, path, handle)
    c.path(path,nil,ink,7)
    c.path(path,nil,0xFFD483,2.6)
    c.path(handle,nil,ink,12)
    c.path(handle,nil,coral,6.5)
end

-- A loose cord and two flat feathers share the floor with the grip.
function props.wand(c, hover)
    c.path({{17,10},{60,14}},nil,0x241523,14,0.23)
    c.path({{54,14},{150,23}},nil,0x241523,7,0.2)
    c.oval(206,22,26,6,0x241523,nil,nil,0.21)
    local cord = {{148,19},{169,24,160,8,174,10},{181,11,175,24,191,18}}
    c.path(cord,nil,ink,4.5)
    c.path(cord,nil,cream,1.6)
    c.path({{189,18},{199,2,212,2,232,10},{223,12},{228,14},
        {216,20,199,22,189,18}},mint,ink,2.8)
    c.path({{189,18},{202,13,214,16,225,28},{214,25},{218,29},
        {203,31,192,26,189,18}},coral,ink,2.7)
    c.path({{196,20},{207,21,212,25}},nil,0xFFC1A4,2.4)
    c.dot(189,17,7.2,ink)
    c.dot(189,17,4.7,0xFFCE50)
    c.dot(187,15,1.8,cream)
    stick(c,{{58,10},{149,19}},{{17,6},{61,10}})
    for _, p in ipairs({{17,6},{61,10},{149,19}}) do
        local r = p[1] == 149 and 4.2 or 6
        c.dot(p[1],p[2],r,ink)
        c.dot(p[1],p[2],r - 2.6,coral)
    end
    for x = 25, 50, 8 do
        local y = 6 + (x - 17) * 0.09
        c.path({{x+2,y-3},{x,y+3}},nil,hover and cream or 0xFFAA95,2.5)
    end
end

-- Filter the recent direction of travel on the unit circle. The mouse always
-- holds the end of the grip, even when the window is pinned to a screen edge.
local function clamp(x, hi)
    return math.max(0, math.min(hi, x))
end

function props.track(model, e)
    local w = model.wand
    local dx, dy = e.travelX or 0, e.travelY or 0
    local distance = math.sqrt(dx*dx + dy*dy)
    if distance > 0 then
        w.vx = w.vx * 0.73 + dx
        w.vy = w.vy * 0.73 + dy
        local target = math.atan(-w.vy, -w.vx)
        local turn = math.atan(math.sin(target-w.angle), math.cos(target-w.angle))
        w.angle = w.angle + turn * math.min(0.38,0.14+distance*0.01)
    end
    w.x, w.y = e.dragX or w.x, e.dragY or w.y
    local ax, ay = math.cos(w.angle), math.sin(w.angle)
    -- Compress at the work-area edge; keep the feather inside its own window.
    w.tipX, w.tipY = clamp(w.x + 79*ax, 232), clamp(w.y + 79*ay, 232)
    w.endX = math.max(16,math.min(216,w.tipX+ax*16))
    w.endY = math.max(14,math.min(201,w.tipY+21))
    if model.away then
        -- Match the centre of the bead painted by feather().
        widget.updateFloating("wand", {followPoint = {
            x = math.floor(w.endX+.5), y = math.floor(w.endY+.5),
        }})
    end
end

function props.lure(c, w)
    local gripX = w.x + (w.tipX - w.x) * 0.30
    local gripY = w.y + (w.tipY - w.y) * 0.30
    local cord = {{w.tipX,w.tipY},{w.tipX-4,w.endY,w.endX,w.endY}}
    c.path(cord,nil,ink,3)
    c.path(cord,nil,cream,1.4)
    stick(c,{{gripX,gripY},{w.tipX,w.tipY}},{{w.x,w.y},{gripX,gripY}})
    c.dot(w.x,w.y,6,ink)
    c.dot(w.x,w.y,3.3,coral)
    feather(c.at(w.endX,w.endY,.72))
end

return props
