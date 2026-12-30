-- The bar flyout has its own layout. Desktop sizing, spectrum and hover tools
-- don't participate in it, but all actions target the same live player.
local panel = module.require("modules/panel_ui.lua")
local M = {width=352, height=186}

local function button(id, glyph, label, size, font, color, enabled, background, tooltip)
    local events = enabled and {click={id=id}} or {}
    if id == "system.audio.open" then events.wheel={id="system.audio.volume.wheel"} end
    local spec = {
        key=id, width=size, height=size, enabled=enabled, events=events,
        alignSelf=id=="player.close" and "start" or "center",
        tooltip=tooltip or label, accessibility={role="button", label=label},
        alignItems="center", justifyContent="center",
        style={cornerRadius=size/2, background=background, borderWidth=0},
        hoverStyle={opacity=0.76}, pressedStyle={opacity=0.52}, disabledStyle={opacity=0.35},
        children={view.icon({key=id..".glyph", width=size, height=size,
            glyph=glyph, iconFont="fa", glyphInkCentered=true, fontSize=font, style={foreground=color}})},
    }
    return view.column(spec)
end

local function cover(art, glyph, size, colors)
    local style={cornerRadius=size*0.16}
    if art then
        return view.image({key="player.art", source=art, alt="", fit="cover",
            width=size, height=size, flexShrink=0, style=style})
    end
    style.background=colors.cover
    return view.column({key="player.placeholder",width=size,height=size,flexShrink=0,
        alignItems="center",justifyContent="center",style=style,children={
            view.icon({key="player.note",width=size,height=size,fontSize=size*0.34,
                glyph=glyph,iconFont="fa",glyphInkCentered=true,style={foreground=0xFFFFFF}}),
        }})
end

function M.render(track, glyphs, colors, slider)
    local scale=math.min(layout.width()/M.width, layout.height()/M.height)
    local function px(n) return n*scale end
    local function text(key,value,height,font,ink,weight)
        return view.text({key=key,text=value,width="fill",height=px(height),fontSize=px(font),
            fontWeight=weight,textWrap="noWrap",overflowText="ellipsis",style={foreground=ink}})
    end
    local lines={text("player.title",track.title,25,18,colors.primary,700)}
    if track.artist~="" then
        lines[#lines+1]=text("player.artist",track.artist,20,13,colors.secondary,500)
    end
    if track.album~="" and track.album~=track.artist then
        lines[#lines+1]=text("player.album",track.album,17,11.5,colors.subtle,400)
    end
    local header=view.row({key="player.info",width="fill",height=px(70),gap=px(13),alignItems="center",
        children={
            cover(track.artwork,glyphs.music,px(70),colors),
            view.column({key="player.meta",width="fill",height="fill",gap=px(1),
                justifyContent="center",children=lines}),
            button("player.close",utf8.char(0xF00D),l10n.tr("shared.close"),px(26),px(12),colors.subtle,true),
        }})
    local children={header}
    if not track.localEmpty then
        local function timestamp(key,value,align)
            return view.text({key=key,text=value,localRefresh=true,width=px(#value>5 and 54 or 34),
                height="fill",fontSize=px(11),textAlign=align,style={foreground=value=="--:--" and colors.disabled or colors.secondary}})
        end
        children[#children+1]=view.row({key="player.timeline",width="fill",height=px(24),gap=px(7),
            alignItems="center",children={
                timestamp("player.elapsed",track.elapsed,"start"),slider(px(24)),
                timestamp("player.duration",track.duration,"end"),
            }})
    else
        children[#children+1]=view.row({key="player.import",width="fill",height=px(32),gap=px(8),
            children={panel.choice("local.files",l10n.tr("music.files"),px(28),"local.files",false,true),
                panel.choice("local.folder",l10n.tr("music.folder"),px(28),"local.folder",false,true)}})
    end
    local function tool(id,glyph,label,tip)
        return button(id,glyph,l10n.tr(label),px(32),px(15),colors.secondary,true,nil,tip)
    end
    local left={tool("system.audio.open",glyphs.sound,"shared.audio",track.volumeTip)}
    local right={tool("local.options",glyphs.options,"music.options")}
    if track.localActive then
        table.insert(right,1,tool("local.playlist",glyphs.playlist,"music.playlist"))
    end
    local function wing(key,items,align)
        return view.row({key=key,width="fill",height="fill",justifyContent=align,alignItems="center",children=items})
    end
    local function transport(id,glyph,label,allowed,primary)
        local enabled=track.permitted and allowed==true
        local ink=primary and colors.buttonText or colors.primary
        return button(id,glyph,label,px(primary and 44 or 36),
            px(primary and 18 or 16),enabled and ink or colors.disabled,
            enabled,primary and colors.button or nil)
    end
    local toggle
    if not track.session and not track.localEmpty then
        toggle=button("launcher.open",glyphs.play,l10n.tr("workshop.aurora_player.play"),
            px(44),px(18),colors.buttonText,true,colors.button)
    else
        toggle=transport("media.toggle",track.playing and glyphs.pause or glyphs.play,
            l10n.tr(track.playing and "workshop.aurora_player.pause" or "workshop.aurora_player.play"),
            track.controls.canPlayPause,true)
    end
    local center={
        transport("media.previous",glyphs.previous,l10n.tr("workshop.aurora_player.previous"),track.controls.canPrevious),
        toggle,
        transport("media.next",glyphs.next,l10n.tr("workshop.aurora_player.next"),track.controls.canNext),
    }
    children[#children+1]=view.row({key="player.controls",width="fill",height=px(44),alignItems="center",children={
        wing("player.left",left,"start"),
        view.row({key="player.transport",width=px(148),height="fill",gap=px(14),
            justifyContent="center",alignItems="center",children=center}),
        wing("player.right",right,"end"),
    }})
    return view.column({key="player",width="fill",height="fill",
        padding={horizontal=px(16),top=px(16),bottom=px(12)},justifyContent="spaceBetween",
        events={doubleClick={id="launcher.open"},contextMenu={id="media.menu",scope="component"}},
        children=children})
end

return M
