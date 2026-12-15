local ink, orange, stripe = 0x4A2C33, 0xFFAD50, 0xDC672D
local cream, shade, pink = 0xFFFAEA, 0xF3D5BD, 0xFF938F
local kitten = {}

local function eye(c, asleep, happy, gaze)
    if asleep or happy then
        local arc = happy and -9 or 8
        c.path({{-8, 1}, {0, arc, 8, 1}}, nil, ink, 4.5)
        c.dot(-8, 1, 2.25, ink)
        c.dot(8, 1, 2.25, ink)
    else
        c.oval(gaze, 0, 8.4, 10, ink)
        c.oval(gaze + 1, 5.1, 5, 2.9, 0x9A5540)
        c.dot(gaze - 2.5, -3.9, 3.1, 0xFFFFFF)
        c.dot(gaze + 3, 1.3, 1.35, 0xFFEDD2)
    end
end

function kitten.head(c, pose)
    local ear = pose.held and 7 or 0
    local outline = {
        {-59,-11}, {-60,-29,-61,-58 + ear,-52,-62 + ear},
        {-45,-65 + ear,-27,-51,-20,-43},
        {-13,-45,-6,-45,-3,-45}, {-7,-52,-8,-55}, {1,-54,6,-46},
        {14,-45,20,-43}, {30,-53,46,-65 + ear,52,-62 + ear},
        {61,-57 + ear,60,-29,59,-11},
        {65,-2,69,15,59,27}, {49,42,28,46,0,46},
        {-28,46,-49,42,-59,27}, {-69,15,-65,-2,-59,-11},
    }
    c.path(outline, orange)
    c.path({{-58,-24},{-56,-42,-55,-56 + ear,-50,-59 + ear},
        {-43,-60 + ear,-32,-51,-22,-42},{-49,-46,-58,-24}}, 0xFFD580)
    for _, s in ipairs({-1, 1}) do
        c.path({{s*49,-51 + ear},{s*45,-52 + ear,s*35,-43,s*33,-39},
            {s*43,-36,s*51,-28},{s*53,-43,s*49,-51 + ear}}, pink, stripe, 2.2)
        c.path({{s*54,-17},{s*31,-10,s*45,-6},{s*56,-7,s*60,-10}}, stripe)
        c.path({{s*60,-2},{s*37,0,s*46,6},{s*58,7,s*64,4}}, stripe)
        c.path({{s*20,-42},{s*14,-26,s*25,-19,s*26,-39}}, stripe)
        c.oval(s*27,-14,5,2.4,0xFFE2A0)
    end
    c.path({{-6,-44},{-6,-19,6,-19,6,-44}}, stripe)
    -- Cream blaze, chin and warm reflected light.
    c.path({{-64,9},{-51,3,-40,13,-25,9},{-9,5,-10,-14,0,-14},
        {10,-14,9,5,25,9},{40,13,51,3,64,9},{64,34,38,46,0,46},
        {-38,46,-64,34,-64,9}}, cream)
    c.path({{-59,26},{-37,45,37,45,59,26},{48,42,22,46,0,46},
        {-22,46,-48,42,-59,26}}, shade)
    c.path(outline, nil, ink, 4)
    local gaze = pose.gaze
    for _, s in ipairs({-1, 1}) do
        eye(c.at(s*27, 4), pose.blink, pose.happy, gaze)
        c.oval(s*41,17,10,5.4,pink,nil,nil,0.76)
        c.path({{s*49,14},{s*71,10}}, nil, ink, 2.6)
        c.path({{s*49,21},{s*69,26}}, nil, ink, 2.6)
    end
    local nose = c.at(gaze * 0.5, 12)
    if pose.held then
        nose.oval(0, 12, 4.2, 5.1, ink)
        nose.oval(0, 14, 2.6, 2, pink)
    else
        if pose.happy then
            nose.path({{-7,9},{-6,24,6,24,7,9}}, pink, ink, 2.8)
        end
        nose.path({{-11,6},{-9,12,-3,12,0,6},{3,12,9,12,11,6}}, nil, ink, 3)
    end
    nose.path({{-4,-1},{0,-3,4,-1},{6,1,0,5},{-6,1,-4,-1}}, pink, ink, 2.4)
end

function kitten.paw(c)
    c.oval(0, 0, 13, 10.5, cream, ink, 3.3)
    for _, x in ipairs({-4, 4}) do
        c.path({{x,5},{x-1,8,x,10}}, nil, 0xAE7766, 1.9)
    end
end

local function tail(c, swish)
    local y = 127 + 9 * swish
    local x = 168 + 3 * swish
    local curve = {
        {118,155}, {146,166,147,y+10,x-12,y-1},
        {x-9,y-7,x-6,y-10,x,y-11},
        {x+21,y-17,194,y+14,176,y+16},
        {165,y+18,176,191,116,179},
    }
    c.path(curve, orange)
    c.path({{143,153},{147,148,150,143+swish*5},
        {153,150,160,155,168,156+swish*3},
        {166,162,162,166},{152,163,146,159,143,153}}, stripe)
    c.path({{x-12,y-1},curve[3],curve[4],{166,y+17,x+1,y+3,x-12,y-1}}, cream)
    c.path(curve, nil, ink, 4)
end

function kitten.sitting(c, pose)
    local lift = pose.lift
    c.oval(92, 184, 69 - lift, 8, 0x271F32, nil, nil, pose.held and 0.08 or 0.22)
    local cat = c.at(0, -lift)
    tail(cat, pose.swish)
    cat.path({{55,106},{42,123,30,148,34,169},{38,189,72,181,88,181},
        {106,181,136,188,143,168},{148,149,133,122,121,106}}, orange, ink, 4)
    for _, s in ipairs({-1,1}) do
        cat.path({{88+s*49,139},{88+s*25,142,88+s*53,151}}, stripe)
        cat.oval(88+s*42, 175, 14, 8, cream, ink, 3.3)
    end
    cat.oval(88,149,32,30,cream)
    cat.path({{53,116},{73,123,103,123,123,116},{120,134},
        {104,140,72,140,56,134}}, 0xE54E50, ink, 3)
    cat.dot(88,139,10.3,ink)
    cat.dot(88,139,7.7,0xFFCA39)
    cat.dot(85,136,2.3,cream)
    cat.dot(89,142,2.4,ink)
    cat.path({{89,142},{89,147}},nil,ink,1.8)
    for _, s in ipairs({-1,1}) do
        local dy = pose.held and -10 or 0
        local x = 88 + s * (pose.held and 26 or 16)
        cat.path({{88+s*31,148},{x+s*12,159+dy,x+s*10,173+dy}}, nil, ink, 3)
        cat.path({{88+s*6,153},{x-s*10,173+dy}}, nil, ink, 3)
        kitten.paw(cat.at(x, 175+dy))
    end
    kitten.head(cat.at(88, 82 - pose.peek), pose)
end

function kitten.heart(c, alpha)
    c.path({{0,10},{-22,-4,-8,-17,0,-8},{8,-17,22,-4,0,10}},
        0xFF6274, ink, 2.6, alpha)
    c.oval(-6,-5,2.5,1.6,cream,nil,nil,alpha)
end

return kitten
