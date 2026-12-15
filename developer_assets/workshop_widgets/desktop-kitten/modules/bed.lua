local kitten = module.require("modules/kitten.lua")
local ink, plush, lining = 0x4A2C33, 0x63D4BE, 0x29777D
local cream, thread = 0xFFF5D9, 0xA0EED3

local function yarn(c)
    local strand = {{98,113},{127,112,150,101,137,95},{118,88,123,121,159,110}}
    c.path(strand, nil, ink, 7)
    c.path(strand, nil, 0xFF8B85, 3.5)
    c.dot(159,110,3.5,ink)
    c.dot(159,110,1.75,0xFF8B85)
    local ball = c.at(86, 99)
    ball.dot(0,0,32,ink)
    ball.dot(0,0,28,0xEF6170)
    ball.path({{-26,9},{-34,-15,-7,-36,14,-24},{13,-12,-5,10,-26,9}}, 0xFF9E8F)
    ball.path({{-26,-10},{-7,-4,6,7,11,25}}, nil, 0xB63255, 3)
    ball.path({{-20,-19},{1,-10,15,1,20,18}}, nil, 0xFFB39C, 3.6)
    ball.path({{-27,0},{-9,4,-1,16,3,27}}, nil, 0xFFB39C, 3.6)
    ball.path({{-12,-25},{6,-19,20,-7,26,6}}, nil, 0xB63255, 3)
    ball.path({{-16,22},{-13,14,-6,10,-2,9}}, nil, 0xB63255, 3)
    ball.path({{8,-4},{13,-12,20,-14}}, nil, 0xB63255, 3)
end

local function cushion(c)
    -- Soft bolster, tucked seams and a shallow dip below the kitten.
    local seam = {
        {10,117},{13,94,46,109,70,126},{88,136,133,136,158,114},
        {173,101,189,108,191,119},{197,152,153,168,101,168},
        {47,168,2,150,10,117},
    }
    c.path(seam,plush,ink,3.5)
    c.path({{11,122},{12,150,71,159,110,155},{151,153,185,142,190,119},
        {196,149,151,166,103,166},{61,166,10,155,11,122}},0x359E98)
    c.path({{17,114},{31,100,62,129,77,132},{47,132,31,110,17,114}},thread)
    c.path({{100,137},{159,133,166,96,186,116},{172,108,162,142,100,137}},thread)
    c.path({{15,129},{39,158,162,162,185,127}},nil,lining,2.3)
    for _, s in ipairs({-1,1}) do
        local x = 100 + s*59
        c.path({{x,143},{x-s*6,148,x-s*5,159}},nil,lining,2)
        c.path({{x+s*4,143},{x,152,x+s,157}},nil,thread,2)
        c.path({{x+s*19,133},{x+s*12,138,x+s*17,149}},nil,lining,1.8)
    end
    local badge = c.at(125,149,0.7)
    badge.path({{-17,0},{-9,-11,4,-10,11,-3},{20,-9},{20,7},{11,2},
        {4,11,-9,9,-17,0}}, 0xFFCF68, ink, 3)
    badge.dot(-8,-1,2.3,ink)
    badge.path({{2,-5},{6,-1,3,5}},nil,0xDF8636,2.3)
end

local function glint(c)
    c.path({{0,-10},{1,-2,7,0},{1,2,0,10},{-1,2,-7,0},{-1,-2,0,-10}},
        0xFFCE5D, cream, 1.7)
end

return function(c, pose, away)
    c.oval(100,162,76,10,0x271F32,nil,nil,0.18)
    c.oval(100,113,89,41,plush,ink,3.7)
    c.oval(100,112,81,32,thread)
    c.oval(100,116,79,30,lining,ink,2.8)
    c.oval(100,120,73,25,0xE3C7A4)
    c.oval(101,116,66,19,cream)
    if away then
        yarn(c)
        if pose.peek > 0 then
            kitten.heart(c.at(108,55,1.1), 1)
        else
            glint(c.at(118,59,pose.blink and 0.63 or 1))
            glint(c.at(133,72,pose.blink and 0.9 or 0.55))
        end
    else
        c.oval(99,122,62,15,0x845342,nil,nil,0.3)
        kitten.curled(c,pose)
        if not pose.happy then
            glint(c.at(134,39,pose.peek > 0 and 1.15 or 0.84))
            glint(c.at(151,51,0.48))
        end
    end
    cushion(c)
    if not away then
        kitten.paw(c.at(53,pose.playing and 111 or 126,0.85))
        kitten.paw(c.at(88,130,0.85))
    end
end
