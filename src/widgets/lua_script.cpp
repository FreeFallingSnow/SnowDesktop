/**
 * @file lua_script.cpp
 * @brief LuaScript 控件实现
 *
 * LuaScript 是一个纯渲染控件，由 Lua 脚本驱动绘制逻辑。
 * 它不包含任何 Chrome 元素（窗口装饰、标题栏等），也不具备容器能力，
 * 完全依靠脚本引擎提供的自定义样式和渲染内容来呈现。
 * 同时负责处理选中态、悬停态、渐变底色、标题显示、缩放手柄等交互细节。
 */

#include "core/widget.h"
#include "widget/view/widget_title_layout.h"
#include "widget/view/widget_clip_geometry.h"
#include "widget/view/widget_surface_renderer.h"
#include "widget_chrome_rules.h"
#include "lua_stack.h"
#include "lua_scrollbars.h"
#include "common/types.h"
#include "app/app.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "widget/runtime/widget_engine.h"
#include "widget/view/widget_outline.h"
#include "widget/runtime/widget_instance_manifest.h"
#include "collection_renderer_binding.h"
#include "widget/preview/widget_preview_scene.h"
#include "diagnostics/performance_trace.h"
#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"
#include <optional>

void DrawLuaScrollbars(ID2D1DeviceContext* context, const RECT& frame,
    WidgetEngine& engine, const std::wstring& widgetId,
    const std::vector<LuaWidget::HostControl>& controls,
    bool hovered, bool lightTheme, float cellScale, std::string_view surface)
{
    if (controls.empty()) return;
    const bool dragging = engine.IsHostScrollbarDragging(widgetId, surface);
    for (const auto& ctrl : controls)
    {
        if (ctrl.surface != surface || !ctrl.DrawHostThumb(hovered, dragging) ||
            (ctrl.type != LuaWidget::HostControl::Type::Scroll &&
                !(ctrl.type == LuaWidget::HostControl::Type::Input && ctrl.multiline))) continue;
        const int content = ctrl.horizontal ? ctrl.contentWidth : ctrl.contentHeight;
        const int visible = ctrl.horizontal ? ctrl.viewportWidth : ctrl.viewportHeight;
        if (content <= visible || visible <= 0) continue;
        const RECT viewport{ frame.left + ctrl.rect.left, frame.top + ctrl.rect.top,
            frame.left + ctrl.rect.right, frame.top + ctrl.rect.bottom };
        const int offset = engine.RuntimeGetScrollOffset(widgetId, ctrl.id, surface);
        const auto draw = ctrl.horizontal ? DrawHorizontalScrollbarAt : DrawScrollbarAt;
        if (ctrl.clipRect)
        {
            RECT clip{};
            if (!IntersectRect(&clip, &ctrl.rect, &*ctrl.clipRect)) continue;
            context->PushAxisAlignedClip(D2D1::RectF(
                static_cast<float>(frame.left + clip.left), static_cast<float>(frame.top + clip.top),
                static_cast<float>(frame.left + clip.right), static_cast<float>(frame.top + clip.bottom)),
                D2D1_ANTIALIAS_MODE_ALIASED);
        }
        draw(context, viewport, content, visible, offset, true, lightTheme, cellScale);
        if (ctrl.clipRect) context->PopAxisAlignedClip();
    }
}

namespace
{
const std::unordered_map<std::string, std::string>
    kEmptyPreviewStorage;
}

ID2D1Geometry* LuaScript::GetCachedClipGeometry(
    ID2D1Factory1* factory, const RECT& frame, float radius)
{
    return snowdesktop::ResolveWidgetClipGeometry(factory, frame, radius,
        cachedClipGeometry_, cachedClipFrame_, cachedClipRadius_);
}

LuaScript::WidgetLoadResult LuaScript::SafeLoadWidget(WidgetEngine* engine,
    const std::wstring& id, const std::wstring& scriptPath, bool preview)
{
    WidgetLoadResult result;
    if (!engine) return result;
    __try
    {
        if (preview)
            result.ok = engine->EnsureWidgetPreviewLoaded(
                id, scriptPath, kEmptyPreviewStorage);
        else
            result.ok = engine->EnsureWidgetLoaded(id, scriptPath);
        if (result.ok) engine->ReadWidgetChrome(id, result.showTitle, result.bottomBarHover);
        result.customStyle = engine->HasCustomStyle(id);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        OutputDebugStringA("SnowDesktop: LuaScript::Draw widget init crash\n");
    }
    return result;
}

bool LuaScript::SafeRenderWidget(const std::wstring& id, const std::wstring& scriptPath,
    WidgetEngine* engine, ID2D1DeviceContext* context, RECT frame,
    int columns, int rows)
{
    if (!engine) return false;
    bool rendered = false;
    __try
    {
        engine->RenderWidget(id, scriptPath, context, frame, columns, rows);
        rendered = true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        OutputDebugStringA("SnowDesktop: LuaScript::Draw RenderWidget crash\n");
    }
    return rendered;
}

bool LuaScript::SafeRenderBackgroundLayer(const std::wstring& id,
    WidgetEngine* engine, ID2D1DeviceContext* context, RECT frame,
    int columns, int rows, float inheritedBlurRadius, float cornerRadius)
{
    if (!engine) return false;
    bool rendered = false;
    __try
    {
        rendered = engine->RenderWidgetBackgroundLayer(id, context, frame,
            columns, rows, inheritedBlurRadius, cornerRadius);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        OutputDebugStringA(
            "SnowDesktop: LuaScript::Draw backgroundLayer crash\n");
    }
    return rendered;
}

/**
 * @brief 绘制 LuaScript 控件
 *
 * 本函数完成以下绘制流程：
 *   1. 获取控件窗口矩形并进行空区域检测；
 *   2. 根据选中/悬停状态选取填充色与边框色，支持从 Personalization 配置读取；
 *   3. 加载当前实例的标题、底栏声明和自定义样式；
 *   4. 构造 LuaWidgetTheme 结构体并传递给脚本引擎，供 Lua 渲染时参考；
 *   5. 绘制圆角矩形背景；
 *   6. 设置裁剪区域，调用脚本引擎的 RenderWidget 执行 Lua 自定义绘制；
 *   7. 按滚动控件各自的显隐规则绘制滚动条；
 *   8. 按组件底栏与悬停状态决定是否绘制底栏、移动和缩放手柄；
 *   9. 若底栏可见，绘制底部渐变条（无自定义样式时）；
 *  10. 若 showTitle 为 true 且存在标题文本，则绘制控件标题；
 *  11. 在内容与渐变之上绘制普通边框和边缘高光，或键盘焦点外框；
 *  12. 无底栏时悬浮绘制左下移动手柄，并绘制右下角缩放手柄。
 *
 * @param context  Direct2D 设备上下文，用于所有绘制调用
 * @param rect     控件的原始矩形区域（未使用，实际采用 GetStandaloneWidgetFrameRect）
 * @param state    额外状态标记（state == 2 时强制视为选中态）
 */
void LuaScript::Draw(ID2D1DeviceContext* context, RECT rect, int state)
{
    DrawInternal(context, rect, state,
        app_ ? app_->widgetEngine_.get() : nullptr, false, true);
}

void LuaScript::DrawCompositionSurface(
    ID2D1DeviceContext* context, RECT rect, int state,
    bool registerBackdrop, snowdesktop::widget_runtime::WidgetSurfacePaint* surfacePaint)
{
    DrawInternal(context, rect, state,
        app_ ? app_->widgetEngine_.get() : nullptr,
        false, registerBackdrop, surfacePaint);
}

void LuaScript::DrawPreview(ID2D1DeviceContext* context, RECT frame,
    const snowdesktop::WidgetRenderOptions& options)
{
    const auto* previous = renderOptions_;
    renderOptions_ = &options;
    DrawInternal(context, frame, 0, options.luaEngine, true, false);
    renderOptions_ = previous;
}

void LuaScript::SyncStoragePresentation(WidgetEngine& engine)
{
    const auto* boundOwner = storage_->GetWidgetData();
    const auto* source = storage_->GetContentViewData();
    if (!boundOwner || !source) return;
    const auto rows = storage_->VisibleDropMembers(*source);
    engine.SyncCollectionPresentation(data_->id, boundOwner->id, rows.Count(), app_->layoutPassRevision_,
        [&](size_t row) -> const std::wstring& { return rows.KeyAt(row); },
        [&](size_t row, const std::wstring& key, LuaCollectionIconSource& icon) {
            LuaDesktopItemInfo info;
            const auto* owner = rows.search ? (*rows.search)[row].owner : source;
            if (owner && owner->type == DesktopWidgetType::FolderMapping)
            {
                const auto index = rows.search ? (*rows.search)[row].index : rows.indices ? (*rows.indices)[row] : row;
                const auto* file = index < owner->folderEntries.size() ? &owner->folderEntries[index] : nullptr;
                info.path = WideToUtf8(key);
                if (file && file->fullPath == key)
                {
                    icon.folderWidgetId = owner->id;
                    icon.folderIndex = index;
                    info.title = WideToUtf8(file->DisplayName());
                    info.type = WideToUtf8(file->typeName);
                }
                else info.title = WideToUtf8(app_->FileNameFromPath(key));
            }
            else if (const auto index = app_->FindItemIndexByKey(key); index < app_->items_.size())
            {
                const auto& item = app_->items_[index];
                info.title = WideToUtf8(item.name);
                info.path = WideToUtf8(item.parsingName.empty() ? item.layoutKey : item.parsingName);
                info.type = WideToUtf8(item.typeName);
            }
            return info;
        });
}

void LuaScript::DrawInternal(ID2D1DeviceContext* context, RECT rect,
    int state, WidgetEngine* engine, bool preview,
    bool registerBackdrop, snowdesktop::widget_runtime::WidgetSurfacePaint* surfacePaint)
{
    if (!context || !data_ || !app_) return;

    std::optional<snowdesktop::performance::Scope> recordingPhase;

    struct RestoreData { DesktopWidget*& data; DesktopWidget* previous; ~RestoreData() { data = previous; } } restore{data_, data_};
    const auto* boundCollection = data_->HasCollectionRenderer() ? data_ : nullptr;
    if (boundCollection || data_->type == DesktopWidgetType::LuaStack)
    {
        data_ = app_->ResolveLuaWidgetContent(data_);
        if (!data_) return;
    }
    const auto& presentation = preview || data_->barPlacement.Native()
        ? *data_ : app_->ResolveLuaWidgetFrameOwner(*data_);
    recordingPhase.emplace("widget.composition", "state.prepare", data_->id);
    const auto savedPageId = presentation.gridCell.pageId;
    // A stacked collection may retain a placement on another monitor.
    // The projected frame is also the frame used by its desktop surface.
    const RECT frame = preview || data_->barPlacement.Native() ? rect : app_->GetStandaloneWidgetFrameRect(*data_);
    if (IsRectEmptyRect(frame)) return;

    const bool selected = presentation.selected || state == 2;
    const bool ownsPopup = app_->luaWidgetPanelRequest_.widgetId == data_->id &&
        !app_->luaWidgetPanelAnimation_.IsHidden();
    const bool retainSelectionOutline = presentation.showOnHoverOnly ||
        (app_->keyboardNavVisualFocus_ && !app_->keyboardNavInsideWidget_);
    const bool drawFocusOutline = !preview &&
        (ownsPopup || (presentation.selected && retainSelectionOutline));
    const bool native = !preview && presentation.barPlacement.Native();
    POINT renderPointer = preview ? GetRenderPointer() : app_->lastMousePoint_;
    if (native && snowdesktop::private_pointer::CursorPosition(&renderPointer))
    {
        renderPointer.x -= app_->virtualLeft_;
        renderPointer.y -= app_->virtualTop_;
    }
    const bool touchSelection = !preview && !snowdesktop::touch_input::CanHover() &&
        !snowdesktop::private_pointer::Active();
    const bool hovered = touchSelection ? presentation.selected : PtInRect(&frame, renderPointer) != FALSE;
    const bool lightTheme = app_->IsLightContentTheme();

    // Seed the widget-local layout context before package evaluation so
    // top-level code and setup() observe the same semantic CU metrics as
    // render(). SetWidgetLayoutMetrics also stores the values after load.
    if (engine)
    {
        const POINT center = {
            (frame.left + frame.right) / 2,
            (frame.top + frame.bottom) / 2 };
        const GridPage* preloadPage = preview
            ? FindGridPage(app_->gridPages_, savedPageId)
            : nullptr;
        if (!native && !preloadPage && !preview)
        {
            for (const auto& page : app_->gridPages_)
            {
                if (PtInRect(&page.bounds, center))
                {
                    preloadPage = &page;
                    break;
                }
            }
            if (!preloadPage)
                preloadPage = FindGridPage(
                    app_->gridPages_, savedPageId);
        }
        const int preloadCellWidth = native ? Cu(92.f) : preloadPage
            ? preloadPage->cellWidth
            : std::max(1, static_cast<int>(frame.right - frame.left) /
                  std::max(1, presentation.gridSpan.columns));
        const int preloadCellHeight = native ? Cu(92.f) : preloadPage
            ? preloadPage->cellHeight
            : std::max(1, static_cast<int>(frame.bottom - frame.top) /
                  std::max(1, presentation.gridSpan.rows));
        engine->SetWidgetLayoutMetrics(data_->id,
            presentation.gridSpan.columns, presentation.gridSpan.rows,
            preloadCellWidth, preloadCellHeight,
            preloadPage ? preloadPage->gapY : Cu(8.0f),
            static_cast<int>(GetBarHeight()), app_->GetItemFontWeight(),
            preloadPage ? GetGridPageCuScale(*preloadPage) : presentation.cellScale,
            { app_->CurrentPersonalization().luaWidgetContentRowHeight });
    }

    D2D1::ColorF fillColor(0.08f, 0.10f, 0.13f, 0.36f);
    D2D1::ColorF borderColor(1.0f, 1.0f, 1.0f, 0.40f);
    float gradientEndA = 0.65f;
    float cornerRadiusCu = 12.0f;
    PersonalizationSettings effectSettings =
        app_->CurrentPersonalization();
    fillColor = D2D1::ColorF(effectSettings.widgetBgR, effectSettings.widgetBgG,
        effectSettings.widgetBgB, effectSettings.widgetAlpha);
    borderColor = D2D1::ColorF(effectSettings.widgetBorderR, effectSettings.widgetBorderG,
        effectSettings.widgetBorderB, effectSettings.widgetBorderAlpha);
    gradientEndA = effectSettings.gradientEndA;
    cornerRadiusCu = effectSettings.cornerRadius;

    bool customStyle = false;
    const auto loadResult = SafeLoadWidget(engine, data_->id, data_->packageId, preview);
    data_->showTitle = loadResult.showTitle;
    data_->bottomBarHover = loadResult.bottomBarHover;
    bool widgetOk = loadResult.ok;
    if (engine)
    {
        customStyle = loadResult.customStyle;
        if (widgetOk && !preview && boundCollection && storage_) SyncStoragePresentation(*engine);

        if (customStyle && widgetOk)
        {
            std::string fp = engine->RuntimeGetStorageValue(data_->id, "followPersonalization");
            if (fp == "1" || fp == "true")
                customStyle = false;
        }

        if (customStyle && widgetOk)
        {
            if (engine->ReadCustomAppearance(data_->id, effectSettings))
            {
                fillColor = D2D1::ColorF(effectSettings.widgetBgR, effectSettings.widgetBgG,
                    effectSettings.widgetBgB, effectSettings.widgetAlpha);
                borderColor = D2D1::ColorF(effectSettings.widgetBorderR, effectSettings.widgetBorderG,
                    effectSettings.widgetBorderB, effectSettings.widgetBorderAlpha);
                gradientEndA = effectSettings.gradientEndA;
            }
        }

        if (widgetOk)
        {
            auto colorToRgb = [](const D2D1::ColorF& color) {
                auto toByte = [](float v) {
                    v = std::max(0.0f, std::min(1.0f, v));
                    return static_cast<int>(v * 255.0f + 0.5f);
                };
                return (toByte(color.r) << 16) | (toByte(color.g) << 8) | toByte(color.b);
            };
            LuaWidgetTheme theme;
            theme.bg = colorToRgb(fillColor);
            theme.border = colorToRgb(borderColor);
            theme.alpha = fillColor.a;
            theme.borderAlpha = borderColor.a;
            theme.gradientEndA = gradientEndA;
            theme.cornerRadius = cornerRadiusCu;
            theme.contentTheme = effectSettings.contentTheme;
            engine->SetWidgetTheme(data_->id, theme);
        }
    }

    if (engine && widgetOk && !native)
    {
        const POINT center = {
            (frame.left + frame.right) / 2,
            (frame.top + frame.bottom) / 2 };
        const GridPage* realPage = nullptr;
        if (preview)
        {
            realPage = FindGridPage(
                app_->gridPages_, savedPageId);
            int cellWidth = 0;
            int cellHeight = 0;
            int gapY = 0;
            if (realPage)
            {
                cellWidth = realPage->cellWidth;
                cellHeight = realPage->cellHeight;
                gapY = realPage->gapY;
            }
            else
            {
                cellWidth = std::max(1,
                    static_cast<int>(frame.right - frame.left) /
                        std::max(1, presentation.gridSpan.columns));
                cellHeight = std::max(1,
                    static_cast<int>(frame.bottom - frame.top) /
                        std::max(1, presentation.gridSpan.rows));
                gapY = Cu(8.0f);
            }
            engine->SetWidgetLayoutMetrics(data_->id,
                presentation.gridSpan.columns, presentation.gridSpan.rows,
                cellWidth, cellHeight, gapY,
                static_cast<int>(GetBarHeight()),
                app_->GetItemFontWeight(),
                realPage ? GetGridPageCuScale(*realPage) : presentation.cellScale,
                { app_->CurrentPersonalization().luaWidgetContentRowHeight });
        }
        else
        {
            for (const auto& page : app_->gridPages_)
            {
                if (PtInRect(&page.bounds, center))
                {
                    realPage = &page;
                    break;
                }
            }
            if (!realPage)
                realPage = FindGridPage(
                    app_->gridPages_, savedPageId);
            if (realPage)
            {
                engine->SetWidgetLayoutMetrics(data_->id,
                    presentation.gridSpan.columns, presentation.gridSpan.rows,
                    realPage->cellWidth, realPage->cellHeight,
                    realPage->gapY,
                    static_cast<int>(GetBarHeight()),
                    app_->GetItemFontWeight(),
                    GetGridPageCuScale(*realPage),
                    { app_->CurrentPersonalization().luaWidgetContentRowHeight });
            }
        }

        LuaWidgetSurfaceContext surfaceContext;
        if (preview)
        {
            const UINT previewDpi = renderOptions_
                ? renderOptions_->dpi : USER_DEFAULT_SCREEN_DPI;
            surfaceContext.dpiX = previewDpi;
            surfaceContext.dpiY = previewDpi;
            surfaceContext.monitorBounds = frame;
            surfaceContext.workArea = frame;
        }
        else if (realPage)
        {
            surfaceContext.dpiX = realPage->dpiX;
            surfaceContext.dpiY = realPage->dpiY;
            surfaceContext.monitorBounds = realPage->bounds;
            surfaceContext.workArea = realPage->workArea;
            surfaceContext.monitorAvailable = true;
            surfaceContext.primaryMonitor = realPage->isPrimary;
        }
        engine->SetWidgetSurfaceContext(data_->id, surfaceContext);
    }

    recordingPhase.reset();
    recordingPhase.emplace("widget.composition", "size.validate", data_->id);
    bool incompatibleSize = false;
    if (!preview)
    {
        // The loaded VM already owns the manifest for this exact generation.
        // Resolving the package path and reparsing widget.json on each frame
        // performs synchronous filesystem work on the desktop input thread.
        const auto* loadedManifest = snowdesktop::widget_runtime::LoadedManifest(engine, data_->id);
        std::optional<LuaWidgetManifest> unloadedManifest;
        if (!loadedManifest)
        {
            // Missing/failed instances still need their authored size bounds
            // for the host placeholder. Successful hot reload replaces the VM
            // and therefore the manifest used by the next frame.
            unloadedManifest.emplace(WidgetEngine::GetWidgetManifest(data_->packageId));
            loadedManifest = &*unloadedManifest;
        }
        const auto& manifest = *loadedManifest;
        incompatibleSize = manifest.hasManifest &&
            (presentation.gridSpan.columns < manifest.minColumns || presentation.gridSpan.rows < manifest.minRows ||
             (manifest.maxColumns && presentation.gridSpan.columns > manifest.maxColumns) ||
             (manifest.maxRows && presentation.gridSpan.rows > manifest.maxRows));
        if (incompatibleSize) widgetOk = false;
    }
    recordingPhase.reset();
    recordingPhase.emplace("widget.composition", "material.record", data_->id);
    const float configuredStroke = std::clamp(
        effectSettings.widgetBorderWidth,
        kMinimumWidgetBorderWidth, kMaximumWidgetBorderWidth);
    PersonalizationSettings backgroundEffects = effectSettings;
    backgroundEffects.widgetEdgeHighlightEnabled = false;
    const auto contentBounds = app_->ToD2DRect(frame);
    Microsoft::WRL::ComPtr<ID2D1Factory> outlineFactory;
    context->GetFactory(&outlineFactory);
    const auto outline = engine && widgetOk ?
        engine->ResolveWidgetOutline(data_->id, outlineFactory.Get(), contentBounds) :
        snowdesktop::widget_runtime::WidgetOutlineGeometry{};
    const bool outlined = outline.positioned != nullptr;
    const float panelRadius = outlined ? 0.0f : static_cast<float>(Cu(cornerRadiusCu));
    bool publishBackdrop = !preview && registerBackdrop;
    if (outlined && publishBackdrop && !app_->desktopWidgetCompositionDrawInProgress_)
    {
        if (effectSettings.glassEnabled)
            app_->desktopBackdropCompositor_.AddClippedPanel(frame, outline.local.Get(),
                effectSettings.glassBlurRadius, reinterpret_cast<std::uintptr_t>(this));
        publishBackdrop = false;
    }
    if (outlined)
        context->PushLayer(D2D1::LayerParameters1(contentBounds, outline.positioned.Get()), nullptr);
    const float panelStroke = drawFocusOutline
        ? std::max(1.6f, configuredStroke) : configuredStroke;
    const D2D1_COLOR_F transparentBorder = D2D1::ColorF(0, 0.0f);
    const bool hasBackgroundLayer = engine && widgetOk &&
        engine->HasBackgroundLayer(data_->id);
    if (surfacePaint)
    {
        if (native) surfacePaint->appearance = effectSettings;
        surfacePaint->outline = outline.local;
        surfacePaint->authoredBackground = hasBackgroundLayer;
        surfacePaint->backgroundKnown = !hasBackgroundLayer;
    }
    if (hasBackgroundLayer)
    {
        PersonalizationSettings materialEffects = backgroundEffects;
        materialEffects.acrylicEnabled = false;
        app_->DrawWidgetPanelBackground(context, frame, panelRadius,
            fillColor, transparentBorder, false, panelStroke,
            &materialEffects, publishBackdrop);

        const float inheritedBlurRadius = effectSettings.glassEnabled
            ? effectSettings.glassBlurRadius : 0.0f;
        (void)SafeRenderBackgroundLayer(data_->id, engine, context, frame,
            presentation.gridSpan.columns, presentation.gridSpan.rows,
            inheritedBlurRadius, panelRadius);

        D2D1_COLOR_F transparentFill = fillColor;
        transparentFill.a = 0.0f;
        // This pass only adds noise above the authored background.
        // The material gradient was already drawn underneath it.
        backgroundEffects.panelGradient.enabled = false;
        app_->DrawWidgetPanelBackground(context, frame, panelRadius,
            transparentFill, transparentBorder, false, panelStroke,
            &backgroundEffects, false);
    }
    else
    {
        app_->DrawWidgetPanelBackground(context, frame, panelRadius,
            fillColor, transparentBorder, false, panelStroke,
            &backgroundEffects, publishBackdrop);
    }

    recordingPhase.reset();
    recordingPhase.emplace("widget.composition", "content.commands", data_->id);
    if (surfacePaint && !outlined && !preview && !selected && !hovered)
    {
        // Only interior text can be composed above the recorded body without
        // changing the rounded clip, reflection, title, or interaction layers.
        RECT allowed = frame;
        const float rim = effectSettings.widgetEdgeHighlightEnabled
            ? std::clamp(effectSettings.widgetEdgeHighlightWidth,
                kMinimumWidgetBorderWidth, kMaximumWidgetBorderWidth) : 0.0f;
        const LONG edge = static_cast<LONG>(std::ceil(std::max(panelStroke, rim))) + Cu(2.0f);
        InflateRect(&allowed, -edge, -edge);
        if (data_->showTitle && !data_->bottomBarHover)
            allowed.bottom = std::min(allowed.bottom, frame.bottom - Cu(36.0f));
        surfacePaint->nativeMarqueeBounds = allowed;
        surfacePaint->nativeMarqueeRadius = panelRadius;
    }
    auto* contentClip = panelRadius > 0.0f
        ? GetCachedClipGeometry(app_->GetD2DFactory(), frame, panelRadius) : nullptr;
    if (contentClip)
        context->PushLayer(D2D1::LayerParameters1(contentBounds, contentClip), nullptr);
    else
        context->PushAxisAlignedClip(contentBounds, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    if (engine && widgetOk && !preview && data_->collectionRenderer && !boundCollection)
    {
        std::wstring hint = data_->acceptsStorageSources ? _LW("app.storage_renderer.bind") : _LW("app.collection_renderer.bind");
        const auto* manifest = snowdesktop::widget_runtime::LoadedManifest(engine, data_->id);
        if (manifest && manifest->autoCreateOnDrop)
        {
            hint += L"\n\n";
            hint += _LFW("app.collection_renderer.create_on_drop",
                _LW(snowdesktop::collection_renderer::StorageTypeTitleKey(manifest->autoCreateOnDrop->type)));
        }
        RECT hintBounds = frame;
        if (hintBounds.right - hintBounds.left > Cu(24.0f)) InflateRect(&hintBounds, -Cu(12.0f), 0);
        app_->DrawD2DText(context, hint, hintBounds,
            GetCuTextFormatWeight(14.0f, DWRITE_FONT_WEIGHT_NORMAL, true),
            lightTheme ? D2D1::ColorF(0.09f, 0.12f, 0.17f) : D2D1::ColorF(0.96f, 0.98f, 1.0f),
            DWRITE_WORD_WRAPPING_WRAP);
    }
    else if (engine && widgetOk)
    {
        widgetOk = SafeRenderWidget(
            data_->id, data_->packageId, engine, context, frame,
            presentation.gridSpan.columns, presentation.gridSpan.rows);
        if (widgetOk)
        {
            widgetOk = engine->GetWidgetHostState(
                data_->id, data_->packageId).kind ==
                snowdesktop::widget_runtime::WidgetHostStateKind::Ready;
        }
    }
    if (!preview && !widgetOk &&
        !WidgetEngine::IsWidgetPackageInstalled(data_->packageId))
    {
        const std::string publishedFileId =
            data_->packageSourceProvider == L"steam-workshop"
            ? snowdesktop::widget::SteamPublishedFileId(
                WideToUtf8(data_->packageSourceExternalItemId))
            : std::string{};
        const bool canRecoverFromWorkshop = !publishedFileId.empty();
        const int centerY = frame.top +
            (frame.bottom - frame.top) / 2;
        const int horizontalPadding = Cu(14.0f);
        RECT titleRect{
            frame.left + horizontalPadding,
            centerY - Cu(36.0f),
            frame.right - horizontalPadding,
            centerY - Cu(7.0f),
        };
        const std::wstring title = data_->title.empty()
            ? _LW("app.widget.missing_component")
            : data_->title;
        app_->DrawD2DText(context, title, titleRect,
            GetCuTextFormatWeight(16.0f,
                DWRITE_FONT_WEIGHT_SEMI_BOLD, true),
            lightTheme
                ? D2D1::ColorF(0.09f, 0.12f, 0.17f, 0.92f)
                : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.94f));

        const RECT actionRect =
            app_->GetLuaWidgetHostActionRect(*data_);
        const bool actionHovered =
            PtInRect(&actionRect, renderPointer) != FALSE;
        if (canRecoverFromWorkshop)
        {
            app_->DrawD2DRoundedRectangle(context, actionRect,
                static_cast<float>(Cu(8.0f)),
                actionHovered
                    ? D2D1::ColorF(0.22f, 0.50f, 0.96f, 0.28f)
                    : D2D1::ColorF(0.22f, 0.50f, 0.96f, 0.16f),
                D2D1::ColorF(0.30f, 0.58f, 1.0f,
                    actionHovered ? 0.72f : 0.46f));
        }
        app_->DrawD2DText(context,
            canRecoverFromWorkshop
                ? _LW("app.widget.missing_workshop_action")
                : _LW("app.widget.missing_local_hint"),
            actionRect,
            GetCuTextFormatWeight(12.5f,
                canRecoverFromWorkshop
                    ? DWRITE_FONT_WEIGHT_SEMI_BOLD
                    : DWRITE_FONT_WEIGHT_NORMAL,
                true),
            canRecoverFromWorkshop
                ? (lightTheme
                    ? D2D1::ColorF(0.08f, 0.31f, 0.72f, 0.98f)
                    : D2D1::ColorF(0.63f, 0.79f, 1.0f, 0.98f))
                : (lightTheme
                    ? D2D1::ColorF(0.20f, 0.23f, 0.29f, 0.68f)
                    : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.64f)),
            DWRITE_WORD_WRAPPING_WRAP);
    }
    else if (!preview && !widgetOk)
    {
        using snowdesktop::widget_runtime::WidgetHostStateKind;
        const auto hostState = engine
            ? engine->GetWidgetHostState(data_->id, data_->packageId)
            : snowdesktop::widget_runtime::WidgetHostState{
                WidgetHostStateKind::LoadFailed, {} };
        std::wstring title;
        std::wstring body;
        std::wstring action;
        switch (hostState.kind)
        {
        case WidgetHostStateKind::HostUpdateRequired:
            title = _LW("app.widget.placeholder.update_title");
            body = hostState.minimumHostVersion.empty()
                ? std::wstring(_LW("app.widget.placeholder.feature_required"))
                : _LFW("settings.widgets.workshop.minimumHostVersion", Utf8ToWide(hostState.minimumHostVersion));
            action = _LW("app.interact.show_details");
            break;
        case WidgetHostStateKind::PermissionPending:
            title = _LW("app.widget.placeholder.permission_title");
            body = _LW("app.widget.placeholder.permission_pending");
            action = _LW("app.widget.placeholder.reauthorize");
            break;
        case WidgetHostStateKind::PermissionDenied:
            title = _LW("app.widget.placeholder.permission_title");
            body = _LW("app.widget.placeholder.permission_denied");
            action = _LW("app.widget.placeholder.reauthorize");
            break;
        case WidgetHostStateKind::PackageImageQuotaExceeded:
        {
            using snowdesktop::widget_runtime::PackageImageQuota;
            title = _LW("app.widget.placeholder.runtime_title");
            switch (hostState.imageQuota)
            {
            case PackageImageQuota::SingleImage:
                body = _LW("app.widget.placeholder.image_quota_single");
                break;
            case PackageImageQuota::PixelBytes:
                body = _LW("app.widget.placeholder.image_quota_pixels");
                break;
            case PackageImageQuota::EncodedBytes:
                body = _LW("app.widget.placeholder.image_quota_encoded");
                break;
            case PackageImageQuota::None:
                body = _LW("app.widget.placeholder.quota_body");
                break;
            }
            action = _LW("app.widget.placeholder.ignore_image_quota");
            break;
        }
        case WidgetHostStateKind::QuotaExceeded:
            title = _LW("app.widget.placeholder.quota_title");
            body = _LW("app.widget.placeholder.quota_body");
            action = _LW("app.widget.placeholder.reload");
            break;
        case WidgetHostStateKind::RuntimeSuspended:
            title = _LW("app.widget.placeholder.runtime_title");
            body = _LW("app.widget.placeholder.runtime_suspended");
            action = _LW("app.widget.placeholder.reload");
            break;
        case WidgetHostStateKind::LoadFailed:
        default:
            title = _LW("app.widget.placeholder.runtime_title");
            body = _LW("app.widget.placeholder.load_failed");
            action = _LW("app.widget.placeholder.reload");
            break;
        }

        if (incompatibleSize)
        {
            body = _LW("app.lua_stack.unsupported_size");
            action.clear();
        }
        const int horizontalPadding = Cu(14.0f);
        const RECT actionRect =
            app_->GetLuaWidgetHostActionRect(*data_);
        const bool actionHovered =
            PtInRect(&actionRect, renderPointer) != FALSE;
        RECT titleRect{
            frame.left + horizontalPadding,
            frame.top + Cu(13.0f),
            frame.right - horizontalPadding,
            std::min<LONG>(actionRect.top - Cu(4.0f),
                frame.top + Cu(39.0f)),
        };
        RECT bodyRect{
            titleRect.left,
            titleRect.bottom + Cu(2.0f),
            titleRect.right,
            actionRect.top - Cu(7.0f),
        };
        if (!incompatibleSize && hostState.kind == WidgetHostStateKind::HostUpdateRequired &&
            bodyRect.bottom - bodyRect.top < Cu(25.0f))
        {
            // Keep the actionable reason visible even on one-cell widgets.
            body = std::move(title);
            title.clear();
            bodyRect.top = frame.top + Cu(4.0f);
        }
        if (hostState.kind == WidgetHostStateKind::PackageImageQuotaExceeded &&
            bodyRect.bottom - bodyRect.top < Cu(25.0f))
        {
            // Small widgets use the card's available text area for the reason.
            title.clear();
            bodyRect.top = frame.top + Cu(4.0f);
            bodyRect.bottom = actionRect.top - Cu(2.0f);
        }
        if (!title.empty() && titleRect.bottom > titleRect.top)
        {
            app_->DrawD2DText(context, title, titleRect,
                GetCuTextFormatWeight(16.0f,
                    DWRITE_FONT_WEIGHT_SEMI_BOLD, false),
                lightTheme
                    ? D2D1::ColorF(0.09f, 0.12f, 0.17f, 0.94f)
                    : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.95f));
        }
        if (bodyRect.bottom > bodyRect.top)
        {
            app_->DrawD2DText(context, body, bodyRect,
                GetCuTextFormatWeight(12.0f,
                    DWRITE_FONT_WEIGHT_NORMAL, false),
                lightTheme
                    ? D2D1::ColorF(0.20f, 0.23f, 0.29f, 0.72f)
                    : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.68f),
                DWRITE_WORD_WRAPPING_WRAP);
        }
        app_->DrawD2DRoundedRectangle(context, actionRect,
            static_cast<float>(Cu(8.0f)),
            actionHovered
                ? D2D1::ColorF(0.22f, 0.50f, 0.96f, 0.28f)
                : D2D1::ColorF(0.22f, 0.50f, 0.96f, 0.16f),
            D2D1::ColorF(0.30f, 0.58f, 1.0f,
                actionHovered ? 0.72f : 0.46f));
        app_->DrawD2DText(context, action, actionRect,
            GetCuTextFormatWeight(12.5f,
                DWRITE_FONT_WEIGHT_SEMI_BOLD, true),
            lightTheme
                ? D2D1::ColorF(0.08f, 0.31f, 0.72f, 0.98f)
                : D2D1::ColorF(0.63f, 0.79f, 1.0f, 0.98f));
    }
    if (contentClip)
        context->PopLayer();
    else
        context->PopAxisAlignedClip();

    recordingPhase.reset();
    recordingPhase.emplace("widget.composition", "chrome.record", data_->id);

    if (engine && widgetOk)
    {
        auto scrollControls = engine->GetScrollControls(data_->id);
        if (surfacePaint && surfacePaint->revision != 0 &&
            !selected && !hovered && !data_->showTitle && scrollControls.empty())
            surfacePaint->appearance = effectSettings;
        DrawLuaScrollbars(context, frame, *engine, data_->id,
            scrollControls, hovered, lightTheme, GetCellScale(), "desktop");
    }

    const bool locked = snowdesktop::lua_stack::PositionLocked(app_->widgets_, presentation);
    const bool showBottomBar = (!locked || !data_->bottomBarHover) &&
        snowdesktop::widget_chrome_rules::ShowsBottomBar(
            data_->showTitle, data_->bottomBarHover, hovered);
    const bool showResizeHandle = !locked &&
        snowdesktop::widget_chrome_rules::ShowsResizeHandle(
            data_->showTitle, data_->bottomBarHover, hovered) &&
        (presentation.type != DesktopWidgetType::LuaStack || presentation.minGridSpan.columns != presentation.maxGridSpan.columns ||
         presentation.minGridSpan.rows != presentation.maxGridSpan.rows);
    const bool showCompactMoveHandle = !locked &&
        snowdesktop::widget_chrome_rules::ShowsCompactMoveHandle(
            data_->showTitle, hovered);
    const auto chromeForeground =
        snowdesktop::widget_chrome_rules::ResolveWidgetChromeForegroundStyle(
            effectSettings.contentTheme);

    if (showBottomBar)
    {
        RECT handle = app_->GetStandaloneWidgetMoveHandleRect(*data_);
        RECT gradientRect = { frame.left, std::max<LONG>(frame.top, frame.bottom - Cu(36.0f)),
                              frame.right, frame.bottom };
        if (!customStyle && gradientRect.bottom > gradientRect.top)
        {
            Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> stops;
            D2D1_GRADIENT_STOP sd[] = {
                { 0.0f, D2D1::ColorF(fillColor.r, fillColor.g, fillColor.b, 0.0f) },
                { 1.0f, D2D1::ColorF(fillColor.r, fillColor.g, fillColor.b, gradientEndA) },
            };
            if (SUCCEEDED(context->CreateGradientStopCollection(sd, 2,
                D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &stops)) && stops)
            {
                Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> brush;
                if (SUCCEEDED(context->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(
                        D2D1::Point2F(0.0f, static_cast<float>(gradientRect.top)),
                        D2D1::Point2F(0.0f, static_cast<float>(gradientRect.bottom))),
                    stops.Get(), &brush)) && brush)
                {
                    auto* factory = app_->GetD2DFactory();
                    ID2D1Geometry* clipGeo = GetCachedClipGeometry(factory, frame, panelRadius);
                    bool pushed = false;
                    if (clipGeo)
                    {
                        context->PushLayer(D2D1::LayerParameters(
                            D2D1::RectF(static_cast<float>(frame.left), static_cast<float>(frame.top),
                                static_cast<float>(frame.right), static_cast<float>(frame.bottom)),
                            clipGeo), nullptr);
                        pushed = true;
                    }
                    context->FillRectangle(app_->ToD2DRect(gradientRect), brush.Get());
                    if (pushed)
                        context->PopLayer();
                }
            }
        }

        if (!data_->title.empty())
        {
            const float bh = GetBarHeight();
            const RECT titleRect = snowdesktop::widget_title_layout::LuaTitleRect(
                handle, Cu(4.0f), Cu(bh * 0.083f), Cu(bh * 1.17f));
            auto titleWeight = static_cast<DWRITE_FONT_WEIGHT>(
                snowdesktop::font_weight_rules::RenderedWeight(
                    app_->GetItemFontWeight(), chromeForeground.darkForeground));
            IDWriteTextFormat* titleFormat = GetCuTextFormatWeight(bh * 0.542f, titleWeight, false);
            app_->DrawD2DText(context, data_->title, titleRect,
                titleFormat ? titleFormat : app_->listItemTextFormat_.Get(),
                chromeForeground.darkForeground
                    ? D2D1::ColorF(0.11f, 0.13f, 0.17f, 0.96f)
                    : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f));
        }
    }

    // Keep the outline and reflection above Lua content and the host gradient.
    if (outlined)
    {
        if (!drawFocusOutline)
        {
            snowdesktop::widget_runtime::DrawWidgetOutlineBorder(
                context, outline.positioned.Get(), borderColor, panelStroke * 2.0f);
            if (effectSettings.widgetEdgeHighlightEnabled)
                snowdesktop::widget_runtime::DrawWidgetOutlineHighlight(
                    context, outline.positioned.Get(), contentBounds, fillColor,
                    std::clamp(effectSettings.widgetEdgeHighlightWidth,
                        kMinimumWidgetBorderWidth, kMaximumWidgetBorderWidth),
                    effectSettings.widgetEdgeHighlightStrength, effectSettings.edgeLight);
        }
        context->PopLayer();
        if (drawFocusOutline)
            snowdesktop::widget_runtime::DrawWidgetOutlineBorder(
                context, outline.positioned.Get(),
                D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.90f), panelStroke);
    }
    else
    {
        app_->DrawWidgetPanelBorder(context, frame, panelRadius,
            borderColor, drawFocusOutline, panelStroke);
        if (!drawFocusOutline)
            (void)app_->DrawWidgetPanelEdgeHighlight(
                context, frame, panelRadius, fillColor, &effectSettings);
    }

    if (!showBottomBar && !showCompactMoveHandle && !showResizeHandle) return;

    // An outline can leave the handle area over the desktop wallpaper.
    const bool darkHandles = !outlined && chromeForeground.darkForeground;
    const float handleFillOpacity = selected ? 0.62f : 0.34f;
    const D2D1_COLOR_F handleFill = darkHandles
        ? D2D1::ColorF(0.06f, 0.08f, 0.12f, handleFillOpacity)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, handleFillOpacity);
    const D2D1_COLOR_F handleStroke = darkHandles
        ? D2D1::ColorF(0.06f, 0.08f, 0.12f, 0.50f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.50f);

    if (showCompactMoveHandle)
    {
        RECT move = app_->GetStandaloneWidgetCompactMoveHandleRect(*data_);
        const int dotSize = std::max(2, Cu(GetBarHeight() * 0.125f));
        const int dotGap = std::max(1, Cu(GetBarHeight() * 0.10f));
        const int gripWidth = dotSize * 3 + dotGap * 2;
        const int gripHeight = dotSize * 2 + dotGap;
        const int cx = move.left + (move.right - move.left) / 2;
        const int cy = move.top + (move.bottom - move.top) / 2;
        const int gripLeft = cx - gripWidth / 2;
        const int gripTop = cy - gripHeight / 2;
        const D2D1_COLOR_F gripFill = selected
            ? handleFill : handleStroke;
        const D2D1_COLOR_F noStroke = D2D1::ColorF(
            0.0f, 0.0f, 0.0f, 0.0f);
        for (int row = 0; row < 2; ++row)
        {
            for (int column = 0; column < 3; ++column)
            {
                const int left = gripLeft + column * (dotSize + dotGap);
                const int top = gripTop + row * (dotSize + dotGap);
                const RECT dotRect = {
                    left, top, left + dotSize, top + dotSize
                };
                app_->DrawD2DRoundedRectangle(
                    context, dotRect,
                    static_cast<float>(dotSize) / 2.0f,
                    gripFill, noStroke);
            }
        }
    }

    if (!showResizeHandle) return;
    RECT resize = app_->GetStandaloneWidgetResizeHandleRect(*data_);
    const int dot = Cu(GetBarHeight() * 0.333f);
    int cx = resize.left + (resize.right - resize.left) / 2;
    int cy = resize.top + (resize.bottom - resize.top) / 2;
    RECT dotRect = { cx - dot / 2, cy - dot / 2, cx + dot / 2, cy + dot / 2 };
    app_->DrawD2DRoundedRectangle(
        context, dotRect, static_cast<float>(Cu(4.0f * GetBarScale())),
        handleFill, handleStroke);
}
