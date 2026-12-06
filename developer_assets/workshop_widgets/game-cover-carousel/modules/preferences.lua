local preferences = {}
local prefix = "carousel.setting."
local submenus = widget.hasFeature("interaction.contextMenu.submenu")
local scaleSlider = widget.hasFeature("settings.range")
local icons = {
    layoutMode=utf8.char(0xF4CB), -- layer_20_regular
    horizontalAlignment=utf8.char(0xE025), -- align_center_horizontal_20_regular
    verticalAlignment=utf8.char(0xE02B), -- align_center_vertical_20_regular
    coverFormat=utf8.char(0xF488), -- image_20_regular
    uniformCardSize=utf8.char(0xF66C), -- resize_20_regular
}
local hoverOn,hoverOff = utf8.char(0xE448),utf8.char(0xE44E)

preferences.fields = {{
    key="layoutMode",type="select",label=l10n.tr("lua_widget.game_cover_carousel.arrangement"),
    options={"stack","flat"},default="stack",
    optionLabels={l10n.tr("lua_widget.game_cover_carousel.arrangement_stack"),
        l10n.tr("lua_widget.game_cover_carousel.arrangement_flat")},
    agentDescription="Pyramid stacks covers around the wheel position. Flat keeps an equal gap between cover edges during hover. Supported hosts fade the edges of either arrangement. The default is Pyramid stack. Saved instances of the former Card stack arrangement upgrade to Pyramid stack.",
},{
    key="horizontalAlignment",type="select",label=l10n.tr("lua_widget.game_cover_carousel.alignment_horizontal"),
    options={"center","leading","trailing"},default="center",
    optionLabels={l10n.tr("lua_widget.game_cover_carousel.align_center"),
        l10n.tr("lua_widget.game_cover_carousel.align_left"),l10n.tr("lua_widget.game_cover_carousel.align_right")},
    agentDescription="Positions the deck left, centered or right in the widget. A row that extends into the scrolling edges uses the full available track.",
},{
    key="verticalAlignment",type="select",label=l10n.tr("lua_widget.game_cover_carousel.alignment_vertical"),
    options={"center","leading","trailing"},default="center",
    optionLabels={l10n.tr("lua_widget.game_cover_carousel.align_center"),
        l10n.tr("lua_widget.game_cover_carousel.align_top"),l10n.tr("lua_widget.game_cover_carousel.align_bottom")},
    agentDescription="Positions the deck at the top, centered or at the bottom of the widget. A column that extends into the scrolling edges uses the full available track.",
},{
    key="defaultHover",type="bool",label=l10n.tr("lua_widget.game_cover_carousel.default_hover"),
    default=false,
    agentDescription="Applies the hover focus to the wheel's selected cover when the pointer is away. When off, leaving the component immediately restores the resting arrangement. Hovering a cover or its nearest empty area still moves the focus. The default is off in new instances.",
},{
    key="coverScale",type=scaleSlider and "range" or "int",label=l10n.tr("lua_widget.game_cover_carousel.cover_scale"),
    min=70,max=125,step=5,default=100,
    agentDescription="Scales the comfortable default cover size from 70 to 125 percent. The default is 100 percent and uses the widget area and cover proportions. The host surface caps the size. Higher values show fewer neighboring covers when the track is full.",
},{
    key="coverFormat",type="select",label=l10n.tr("lua_widget.game_cover_carousel.format"),
    options={"auto","landscape","portrait"},default="auto",
    optionLabels={l10n.tr("lua_widget.game_cover_carousel.auto"),
        l10n.tr("lua_widget.game_cover_carousel.landscape"),l10n.tr("lua_widget.game_cover_carousel.portrait")},
    agentDescription="Chooses the artwork orientation and the aspect ratio for placeholder and uniform cards. Auto displays portrait covers in wide or square widgets and landscape covers in tall widgets. Each item has independent portrait and landscape overrides. A local or online override for the displayed orientation takes priority over automatic artwork. With Uniform card size off, cards share a base height when scrolling sideways or a base width when scrolling vertically, and the other dimension follows the artwork within the widget's space limits.",
},{
    key="uniformCardSize",type="bool",label=l10n.tr("lua_widget.game_cover_carousel.uniform_card_size"),
    default=false,
    agentDescription="Gives covers and placeholders the same base dimensions using the selected cover orientation. Artwork fills the card with a centered, aspect-preserving crop. Hover and stacking still scale cards with depth. The default is off, which lets the other dimension follow the artwork and keeps it fully visible.",
}}

function preferences.migrate(oldVersion)
    if oldVersion < 2 then
        local arrangement = storage.get("arrangement")
        if arrangement == "flat" then
            storage.set("layoutMode","flat")
        elseif arrangement == "center" or arrangement == "leading" or arrangement == "trailing" then
            storage.set("alignment",arrangement)
            storage.set("defaultHover","1")
        end
    end
    if oldVersion < 3 then
        local anchor = storage.get("alignment")
        if anchor == "leading" or anchor == "trailing" then
            storage.set("horizontalAlignment",anchor)
            storage.set("verticalAlignment",anchor)
        end
    end
    if oldVersion < 4 and storage.get("layoutMode") == "folder" then
        storage.set("layoutMode","stack")
    end
end

function preferences.appendMenu(entries)
    for _,field in ipairs(preferences.fields) do
        local value = storage.get(field.key)
        if field.type == "bool" then
            local on = value == "1"
            entries[#entries+1] = {id=prefix..field.key.."."..(on and "0" or "1"),
                label=field.label.."\t"..(on and l10n.tr("lua_widget.game_cover_carousel.on")
                    or l10n.tr("lua_widget.game_cover_carousel.off")),
                icon=icons[field.key] or (on and hoverOn or hoverOff),iconFont="fluent-regular"}
        elseif submenus and field.options then
            local children = {}
            for i,option in ipairs(field.options) do
                children[i] = {id=prefix..field.key.."."..option,
                    label=field.optionLabels[i],checked=(value or field.default)==option}
            end
            entries[#entries+1] = {label=field.label,icon=icons[field.key],iconFont="fluent-regular",
                children=children}
        end
    end
end

function preferences.applyMenu(id)
    local key,value = id:match("^carousel%.setting%.(%w+)%.(%w+)$")
    if not key then return false end
    for _,field in ipairs(preferences.fields) do
        if field.key == key then
            local valid = field.type == "bool" and (value == "0" or value == "1")
            if field.options then
                for _,option in ipairs(field.options) do
                    if value == option then valid = true end
                end
            end
            if valid then storage.set(key,value) end
            return valid
        end
    end
    return false
end

return preferences
