local preferences = {}
local prefix = "carousel.setting."
local submenus = widget.hasFeature("interaction.contextMenu.submenu")
local icons = {
    layoutMode=utf8.char(0xF4CB), -- layer_20_regular
    alignment=utf8.char(0xE025), -- align_center_horizontal_20_regular
    coverFormat=utf8.char(0xF488), -- image_20_regular
}
local hoverOn,hoverOff = utf8.char(0xE448),utf8.char(0xE44E)

preferences.fields = {{
    key="layoutMode",type="select",label=l10n.tr("lua_widget.game_cover_carousel.arrangement"),
    options={"stack","folder","flat"},default="stack",
    optionLabels={l10n.tr("lua_widget.game_cover_carousel.arrangement_stack"),
        l10n.tr("lua_widget.game_cover_carousel.arrangement_folder"),
        l10n.tr("lua_widget.game_cover_carousel.arrangement_flat")},
    agentDescription="Pyramid stacks covers around the wheel position. Folder shows a front cover with the upcoming covers peeking out behind it on one side. Scrolling moves the outgoing cover through the free side. Flat keeps an equal gap between cover edges during hover. Supported hosts fade cards at the viewport edges. The default is Pyramid stack.",
},{
    key="alignment",type="select",label=l10n.tr("lua_widget.game_cover_carousel.alignment"),
    options={"center","leading","trailing"},default="center",
    optionLabels={l10n.tr("lua_widget.game_cover_carousel.align_center"),
        l10n.tr("lua_widget.game_cover_carousel.align_leading"),
        l10n.tr("lua_widget.game_cover_carousel.align_trailing")},
    agentDescription="Positions the deck across the scroll direction. Center centers it in the widget. Left or top aligns it to the left when scrolling vertically and to the top when scrolling sideways. Right or bottom aligns it to the opposite edge. The default is Center.",
},{
    key="defaultHover",type="bool",label=l10n.tr("lua_widget.game_cover_carousel.default_hover"),
    default=false,
    agentDescription="Applies the hover focus to the wheel's selected cover when the pointer is away. When off, all covers use the same emphasis until the pointer picks a cover or the nearest cover from an empty area. The default is off in new instances.",
},{
    key="coverFormat",type="select",label=l10n.tr("lua_widget.game_cover_carousel.format"),
    options={"auto","landscape","portrait"},default="auto",
    optionLabels={l10n.tr("lua_widget.game_cover_carousel.auto"),
        l10n.tr("lua_widget.game_cover_carousel.landscape"),l10n.tr("lua_widget.game_cover_carousel.portrait")},
    agentDescription="Chooses the platform artwork orientation and the shape of cards without artwork. Auto requests portrait covers in wide or square widgets and landscape covers in tall widgets. A chosen local image takes priority. Cards use a common base height when scrolling sideways and a common base width when scrolling vertically. The other side follows the artwork aspect ratio within the widget's space limits. Cards scale with depth around the active focus. Very long or narrow images stay whole inside the available card.",
}}

function preferences.migrate(oldVersion)
    if oldVersion >= 2 then return end
    local arrangement = storage.get("arrangement")
    if arrangement == "flat" then
        storage.set("layoutMode","flat")
    elseif arrangement == "center" or arrangement == "leading" or arrangement == "trailing" then
        storage.set("alignment",arrangement)
        storage.set("defaultHover","1")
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
                icon=on and hoverOn or hoverOff,iconFont="fluent-regular"}
        elseif submenus then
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
