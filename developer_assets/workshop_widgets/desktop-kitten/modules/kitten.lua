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
    local ear = pose.held and 7 or pose.playing and -5 or 0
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
        eye(c.at(s*27, 4 + pose.lookY), pose.blink, pose.happy, gaze)
        c.oval(s*41,17,10,5.4,pink,nil,nil,0.76)
        c.path({{s*49,14},{s*71,10}}, nil, ink, 2.6)
        c.path({{s*49,21},{s*69,26}}, nil, ink, 2.6)
    end
    local nose = c.at(gaze * 0.5, 12)
    if pose.held or pose.chew then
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
    local x, y = 152 + swish*9, 96 + swish*9
    local curve = {
        {116,158}, {161,184,174,132,x-4,y+11},
        {x-19,y+3,x-8,y-16,x+7,y-7},
        {x+19,y,x+26,y+15,179+swish*6,129+swish*3},
        {195,169,157,194,110,178},
    }
    c.path(curve, orange)
    c.path({{x-4,y+11},curve[3],{x+14,y-3,x+18,y+4,x+21,y+9},
        {x+17,y+15,x+10,y+18,x+4,y+18}}, cream)
    c.path({{161+swish*3,132},{169,135,177+swish*3,133},
        {179+swish*3,142},{172,144,165,143,161+swish*3,139}}, stripe)
    c.path({{151,161},{154,167,164,171},{159,176},{151,174,146,165}}, stripe)
    c.path(curve, nil, ink, 3.4)
end

local function foreleg(c, bend, fur)
    local bottom = bend and 39 or 57
    local reach = bend and -10 or 0
    c.path({{-11,-3},{-12,15,reach-7,bottom-11,reach-7,bottom},
        {reach+8,bottom},{reach+6,bottom-17,12,18,10,0}}, fur)
    c.path({{-11,-3},{-12,15,reach-7,bottom-11,reach-7,bottom}},nil,ink,2.8)
    c.path({{reach+8,bottom},{reach+6,bottom-17,12,18,10,0}},nil,ink,2.8)
    if fur == orange then
        c.path({{-9,10},{4,12,6,20,-9,17}},stripe)
        c.path({{reach-6,bottom-15},{reach,bottom-9,reach+7,bottom-17},
            {reach+7,bottom},{reach-6,bottom}},cream)
    end
    kitten.paw(c.at(reach-2, bottom, 0.83))
end

function kitten.sitting(c, pose)
    local lift = pose.lift
    c.oval(103,182,68-lift,7,0x271F32,nil,nil,pose.held and 0.08 or 0.22)
    local cat = c.at(0,-lift)
    tail(cat,pose.swish)
    -- The spine curves from the nape down to the haunch. The far leg is
    -- behind the chest, and the white bib continues down the near leg.
    local body = {
        {53,65},{55,93,39,94,50,126},{56,150,78,161,91,166},
        {109,184,150,180,151,153},{154,128,141,113,124,100},
        {111,90,108,71,94,62},
    }
    cat.path(body,orange,ink,3.4)
    cat.path({{112,89},{105,88,94,93,94,103},{103,100,113,100,118,98}},stripe)
    cat.path({{124,104},{114,101,106,110,104,117},{113,114,125,113,133,112}},stripe)
    cat.path({{146,131},{129,123,119,126,116,130},{134,133,143,140,148,142}},stripe)
    cat.path({{149,149},{136,142,129,142,126,146},{137,148,143,155,149,157}},stripe)
    cat.path({{137,141},{132,117,97,122,105,155},{106,164,117,165,109,170}},
        nil,ink,3)
    cat.path({{137,139},{132,125,112,122,106,139},{109,132,136,135,137,139}},0xFFBC66)
    cat.path({{145,165},{135,181,116,177,97,179},{85,173,106,164,117,170}},orange)
    cat.path({{142,171},{131,181,105,176,96,179},{83,170,98,164,111,168}},nil,ink,3)
    kitten.paw(cat.at(100,174,0.85))
    cat.path({{55,80},{54,95,41,103,55,128},{63,143,76,147,85,137},
        {108,109,93,100,99,78}},cream)
    foreleg(cat.at(59,118),pose.held or pose.left,cream)
    foreleg(cat.at(85,121),pose.held or pose.right,orange)
    cat.path({{75,114},{78,127,89,131,95,117},{88,107,81,110,75,114}},cream)
    cat.path({{52,78},{68,85,88,83,104,72},{106,82},
        {93,91,69,94,51,87}},0xE54E50,ink,2.8)
    cat.dot(70,92,8,ink)
    cat.dot(70,92,6,0xFFCA39)
    cat.dot(68,90,1.8,cream)
    cat.dot(71,94,1.8,ink)
    cat.path({{71,94},{71,98}},nil,ink,1.6)
    kitten.head(cat.at(72 + pose.gaze,54 - pose.peek,0.66),pose)
end

-- Low stalking posture. Diagonal pairs of feet lift together during pursuit.
function kitten.chasing(c, pose)
    local stride = pose.left and -1 or 1
    c.oval(100,177,80,7,0x271F32,nil,nil,0.2)
    local cat = c.at(0,stride * 2)
    local tip = 156 + stride * 7
    local curve = {{144,109},{178,103,184,45,tip,44},
        {tip-18,45,tip-20,21,tip+1,22},{198,21,202,91,163,119}}
    cat.path(curve,orange,ink,3.5)
    cat.path({{tip,42},{tip-16,43,tip-16,23,tip+1,24},
        {tip+7,25},{tip+3,33,tip+7,43}},cream)
    cat.path({{169,55},{176,55,186,49},{188,58},{182,63,172,64}},stripe)
    cat.path({{170,78},{179,80,187,76},{185,86},{176,90,166,87}},stripe)
    foreleg(cat.at(90,117,0.93),pose.right,orange)
    foreleg(cat.at(130,117,0.93),pose.left,cream)
    cat.path({{48,97},{77,88,119,75,145,90},{169,100,167,137,154,148},
        {147,155,144,164,141,172},{128,171},{126,160,129,148,125,141},
        {97,145,72,150,58,135},{44,121,48,97}},orange,ink,3.5)
    cat.path({{117,141},{108,126,122,106,144,116}},nil,0xB75231,3)
    cat.path({{94,88},{93,107,102,105,107,86}},stripe)
    cat.path({{115,86},{116,104,124,104,128,87}},stripe)
    cat.path({{152,99},{126,96,131,104,158,109}},stripe)
    cat.path({{160,119},{138,111,134,120,160,128}},stripe)
    cat.path({{57,107},{76,123,93,139,115,139},{74,156,52,131,57,107}},cream)
    kitten.paw(cat.at(135 + stride * 5,pose.right and 162 or 172,0.83))
    foreleg(cat.at(65,118),pose.left,cream)
    cat.path({{42,107},{62,117,75,109,84,103}},nil,0xDF484A,7)
    cat.dot(58,114,7,ink)
    cat.dot(58,114,5,0xFFCB54)
    kitten.head(cat.at(58,80 - pose.peek,0.67),pose)
end

function kitten.curled(c, pose)
    local back = {
        {47,107},{45,80,77,60,105,60},{141,57,164,75,166,100},
        {168,122,139,131,107,130},{65,132,44,126,47,107},
    }
    c.path(back,orange,ink,3.5)
    c.path({{101,62},{127,60,149,69,158,83},{131,67,108,73,93,78}},0xFFD175)
    c.path({{110,62},{100,69,99,80,101,86},{115,67,119,64,122,63}},stripe)
    c.path({{130,65},{120,71,115,81,117,88},{126,77,132,74,139,70}},stripe)
    c.path({{148,75},{137,76,129,84,129,90},{141,85,146,83,155,83}},stripe)
    c.path({{148,104},{139,84,118,89,113,110}},nil,0xB75D33,2.5)
    -- The white tail tip lies against the folded back feet.
    c.path({{164,94},{177,127,136,143,99,125},{85,116,98,104,109,108},
        {137,119,156,107,155,98}},orange,ink,3.2)
    c.path({{114,111},{106,110,98,106,96,115},{94,124,112,128,119,128},
        {113,121,117,118,114,111}},cream)
    c.path({{127,114},{122,119,125,127,131,130},{138,129},{131,119,135,113}},stripe)
    c.path({{145,110},{143,116,148,124,153,124},{159,119},{153,117,151,112,151,107}},stripe)
    c.oval(71,121,30,10,cream,ink,2.7)
    kitten.head(c.at(70,94-pose.peek-pose.lift,0.69),pose)
end

function kitten.heart(c, alpha)
    c.path({{0,10},{-22,-4,-8,-17,0,-8},{8,-17,22,-4,0,10}},
        0xFF6274, ink, 2.6, alpha)
    c.oval(-6,-5,2.5,1.6,cream,nil,nil,alpha)
end

return kitten
