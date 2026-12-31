local function buildView()
    return view.text({
        key = "template.message",
        text = storage.get("message") or l10n.tr("lua_widget.template.preview_message"),
        width = "fill",
        height = "fill",
        padding = 8,
        textAlign = "center",
        textWrap = "wrap",
        overflowText = "ellipsis",
        verticalAlign = "center",
        style = { foreground = "textPrimary" },
    })
end

return widget.define({
    name = l10n.tr("lua_widget.template.name"),
    view = buildView,
})
