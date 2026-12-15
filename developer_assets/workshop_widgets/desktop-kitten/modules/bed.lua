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
    c.path({{14,119},{16,175,41,181,100,181},{159,181,184,175,186,119}},
        0x329698, ink, 4)
    c.path({{19,128},{26,160,46,170,98,171},{150,173,174,156,181,127}}, 0x4FBCB0)
    c.path({{10,102},{4,135,40,150,100,150},{160,150,196,135,190,102},
        {184,116,147,128,100,128},{53,128,16,116,10,102}}, plush, ink, 4)
    c.path({{15,113},{34,130,60,130,76,131}}, nil, thread, 4)
    c.path({{185,113},{166,130,140,130,124,131}}, nil, thread, 4)
    for _, side in ipairs({-1,1}) do
        for i = 0, 3 do
            local x, y = 100 + side * (31 + 12*i), 161 - 1.5*i*i
            c.path({{x,y},{x + side*6,y-i*1.3}}, nil, 0xD7FADA, 2.5)
        end
    end
    -- Sewn fish badge on the front of the bed.
    c.path({{111,150},{122,144},{121,160},{111,155},
        {104,165,86,164,80,152},{87,140,104,140,111,150}}, 0xFFCF68, ink, 3)
    c.dot(92,151,2.3,ink)
    c.path({{101,147},{106,152,101,157}}, nil, 0xE5893C, 2.5)
end

local function glint(c)
    c.path({{0,-10},{1,-2,7,0},{1,2,0,10},{-1,2,-7,0},{-1,-2,0,-10}},
        0xFFCE5D, cream, 1.7)
end

return function(c, pose, away)
    c.oval(100,177,77,10,0x271F32,nil,nil,0.19)
    c.oval(100,105,90,44,plush,ink,4)
    c.oval(100,105,79,33,lining,ink,3)
    c.oval(100,117,68,22,0x358C8F)
    if away then
        yarn(c)
        if pose.peek > 0 then
            kitten.heart(c.at(103,48,1.1), 1)
        else
            glint(c.at(118,55,pose.blink and 0.63 or 1))
            glint(c.at(133,66,pose.blink and 0.9 or 0.55))
        end
    else
        local headY = 85 - pose.peek - pose.lift
        c.oval(100,113,49,26,0xFFAD50,ink,3)
        kitten.head(c.at(100,headY), pose)
        if not pose.happy then
            glint(c.at(23,51,pose.peek > 0 and 1.15 or 0.84))
            glint(c.at(178,65,0.75))
            glint(c.at(188,49,0.42))
        end
    end
    cushion(c)
    if not away then
        kitten.paw(c.at(66,129))
        kitten.paw(c.at(134,129))
    end
end
