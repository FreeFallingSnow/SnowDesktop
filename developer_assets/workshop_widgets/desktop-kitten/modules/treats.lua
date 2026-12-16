local ink, cream, mint = 0x4A2C33, 0xFFF5DA, 0x64D8BE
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

return props
